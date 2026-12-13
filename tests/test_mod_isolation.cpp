#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "anomaly_service/anomaly_service.hpp"
#include "anomaly_service/specialscene_manifest.hpp"
#include "ark/core/arm64_trampoline.hpp"
#include "ark/core/binding_profile.hpp"
#include "ark/core/crash_breadcrumb.hpp"
#include "ark/core/crc32.hpp"
#include "ark/core/crypto.hpp"
#include "ark/core/json.hpp"
#include "ark/core/native_hook_registry.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "ark/core/signature_resolver.hpp"
#include "ark/core/trampoline_slot_pool.hpp"
#include "ark/core/vfs.hpp"
#include "ark_abi_assertions.h"
#include "ark_gameplay_api.h"
#include "ark_input_pipeline_api.h"
#include "ark_modes_api.h"
#include "ark_replay_api.h"
#include "ark_ui_tree_api.h"
#include "audio_service/fmod_audio_service.hpp"
#include "chart_pipeline/chart_compilation_service.hpp"
#include "chart_service/live_catalog_service.hpp"
#include "cocos312/game_string.hpp"
#include "cocos312/node_abi.hpp"
#include "data/amod_package.hpp"
#include "data/atomic_document_store.hpp"
#include "data/zip_archive.hpp"
#include "extensions/first_party_extensions.hpp"
#include "game/platform_bindings.hpp"
#include "game/resolved_bindings.hpp"
#include "game/targets.hpp"
#include "game/views.hpp"
#include "gameplay_service/gameplay_context.hpp"
#include "gameplay_service/gameplay_events.hpp"
#include "gameplay_service/gameplay_telemetry.hpp"
#include "graphics_service/graphics_media_service.hpp"
#include "history_service/history_service.hpp"
#include "hook_service/hook_arbitration_service.hpp"
#include "host/gameplay_probe.hpp"
#include "host/kernel_modules.hpp"
#include "host/main_thread_dispatcher.hpp"
#include "host/module_registry.hpp"
#include "host/runtime_host.hpp"
#include "host/script_engine.hpp"
#include "host/service_locator.hpp"
#include "host/typed_event_bus.hpp"
#include "i18n_theme_service/i18n_theme_service.hpp"
#include "input_pipeline/advanced_input_service.hpp"
#include "ipc_service/ipc_bridge_service.hpp"
#include "lifecycle/director_tick_service.hpp"
#include "mod_discovery/hot_reload_manager.hpp"
#include "mod_discovery/mod_scanner.hpp"
#include "net_service/net_service.hpp"
#include "platform_bridge/platform_bridge_service.hpp"
#include "registry_service/registry_service.hpp"
#include "safety_service/crash_guard.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "script_host/bindings/lua_bindings.hpp"
#include "script_host/lua_script_host.hpp"

extern "C" {
#include "lua.h"
}
#include "storage_service/mod_storage_service.hpp"
#include "storage_service/settings_registry.hpp"
#include "support/test_files.hpp"
#include "script_host/bindings/lua_bind_common.hpp"
#include "support/test_assert.hpp"
#include "support/test_dso.hpp"
#include "support/test_elf.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_lua_host.hpp"
#include "support/test_nodes.hpp"
#include "ui_service/cocos_bridge.hpp"
#include "ui_service/native_menu_service.hpp"
#include "ui_service/scene_lifecycle_service.hpp"
#include "ui_service/touch_router_service.hpp"
#include "ui_service/tween_engine.hpp"
#include "vfs_service/vfs_hook_service.hpp"

namespace ark::tests {

namespace {

namespace fs = std::filesystem;

} // namespace

void test_lua_per_mod_env_readonly_ark_and_upvalue_identity() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    const fs::path tmp = fs::temp_directory_path() / "ark_m76_lua_sandbox";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);

    MainThreadDispatcher dispatcher;
    dispatcher.bind_current_thread_as_main();
    ModStorageService storage((tmp / "storage").generic_string());
    IpcBridgeService ipc(nullptr, &dispatcher);
    ModBus bus;

    ark::tests::TestLuaBindings bindings{};
    bindings.storage = &storage;
    bindings.ipc = &ipc;
    bindings.mod_bus = &bus;

    ark::tests::TestLuaHost lua(bindings);
    lua.set_mod_capabilities("mod.unpriv", ARK_CAP_NONE);
    lua.set_mod_capabilities("mod.priv", ARK_CAP_LOCAL_IPC);
    lua.set_mod_experimental_apis("mod.unpriv", true);
    lua.set_mod_experimental_apis("mod.priv", true);

    std::string err;

    // 1. Per-mod _ENV & stdlib isolation + locked string metatable
    ARK_CHECK(lua.execute_script("mod.alpha", 10, R"LUA(
        GLOBAL_SECRET = "alpha_only"
        _G.SHARED_PROBE = 42
        table.evil_poison = "bad"
        string.upper = function() return "HIJACKED" end
        assert(string.upper("ok") == "HIJACKED")
        -- Global string metatable is locked & backed by pristine copy, so method syntax stays intact
        assert(("ok"):upper() == "OK")
        assert(getmetatable("") == "ark_locked")
        local ok_mt = pcall(setmetatable, "", {})
        assert(not ok_mt)
    )LUA", &err));

    ARK_CHECK(lua.execute_script("mod.beta", 20, R"LUA(
        assert(GLOBAL_SECRET == nil)
        assert(_G.SHARED_PROBE == nil)
        assert(table.evil_poison == nil)
        assert(string.upper("ok") == "OK")
        assert(("ok"):upper() == "OK")
        assert(getmetatable("") == "ark_locked")
    )LUA", &err));

    // 2. Read-only `ark` proxy enforcement (type=="table", pairs safe, rawset/setmetatable blocked)
    ARK_CHECK(lua.execute_script("mod.beta", 20, R"LUA(
        assert(type(ark) == "table")
        assert(type(ark.vfs) == "table")
        assert(type(ark.storage) == "table")
        assert(type(ark.ui) == "table")
        assert(type(ark.ui.tree) == "table")
        assert(type(ark.ui.csb) == "table")
        assert(type(ark.scenes) == "table")
        assert(ark.GameScene == nil and ark.Now == nil and ark.mods == nil and ark.mod_settings == nil)
        assert(getmetatable(ark) == "ark_readonly")
        assert(getmetatable(ark.storage) == "ark_readonly")
        assert(getmetatable(ark.scenes) == "ark_readonly")

        local seen = {}
        for k, _ in pairs(ark) do seen[k] = true end
        assert(seen.vfs and seen.storage and seen.ipc and seen.scenes and seen.dispatch)

        -- pairs() must never leak a mutable backing table as its state return value
        local _, state = pairs(ark)
        assert(not pcall(function() state.evil = 1 end))
        assert(not pcall(rawset, state, "evil", 1))

        -- Direct assignment & rawset & setmetatable all rejected across root, namespaces, subtables, scenes
        assert(not pcall(function() ark.evil = 1 end))
        assert(not pcall(function() ark.storage.set = function() end end))
        assert(not pcall(function() ark.ui.tree.dump = 1 end))
        assert(not pcall(function() ark.scenes.current = 1 end))

        assert(not pcall(rawset, ark, "evil", 1))
        assert(not pcall(rawset, ark.storage, "set", 1))
        assert(not pcall(rawset, ark.ui.tree, "dump", 1))
        assert(not pcall(rawset, ark.scenes, "current", 1))

        assert(not pcall(setmetatable, ark, {}))
        assert(not pcall(setmetatable, ark.storage, {}))
        assert(not pcall(setmetatable, ark.scenes, {}))

        -- Normal user tables still support rawset cleanly
        local user_tbl = {}
        rawset(user_tbl, "k", 99)
        assert(user_tbl.k == 99)
    )LUA", &err));

    // 3. Confused-deputy defense via ark.dispatch.register / ark.dispatch.call
    //    AND coroutine privilege-escalation defense
    ARK_CHECK(lua.execute_script("mod.unpriv", 10, R"LUA(
        assert(ark.dispatch.register("mod.unpriv:try_ipc", function()
            local ok, ierr = ark.ipc.start_server(0)
            return { ok = ok, err = tostring(ierr) }
        end))
        assert(ark.dispatch.register("mod.unpriv:write_secret", function(req)
            return { ok = ark.storage.set(req.k, req.v) }
        end))
        local co = coroutine.create(function()
            coroutine.yield("ready")
            local ok, ierr = ark.ipc.start_server(0)
            ark.storage.set("coro_mark", "from_unpriv_coro")
            return ok, ierr
        end)
        assert(ark.dispatch.register("mod.unpriv:step_coro", function()
            local r, v1, v2 = coroutine.resume(co)
            return { resumed = r, v1 = v1, v2 = tostring(v2) }
        end))
    )LUA", &err));

    ARK_CHECK(lua.execute_script("mod.priv", 20, R"LUA(
        -- Direct call into unprivileged mod's RPC handler from privileged mod MUST still run as mod.unpriv!
        local ipc_res = assert(ark.dispatch.call("mod.unpriv:try_ipc", {}))
        assert(ipc_res.ok == false, "confused-deputy IPC call must be denied")
        assert(ipc_res.err:find("ARK_CAP_LOCAL_IPC") ~= nil or ipc_res.err:find("capability") ~= nil or #ipc_res.err > 0)

        -- Storage write from unprivileged handler goes to mod.unpriv's namespace, NOT mod.priv's
        local wres = assert(ark.dispatch.call("mod.unpriv:write_secret", { k = "origin", v = "from_unpriv" }))
        assert(wres.ok == true)

        -- Meanwhile mod.priv itself CAN start & stop the IPC server with its own upvalue identity
        local own_ok, own_port = ark.ipc.start_server(0)
        assert(own_ok == true and own_port > 0, tostring(own_port))
        assert(ark.ipc.stop_server() == true)

        -- Coroutine privilege-escalation test: resume unpriv coroutine inside priv's frame callback
        local r1 = assert(ark.dispatch.call("mod.unpriv:step_coro", {}))
        assert(r1.resumed == true and r1.v1 == "ready")
        _G.coro_done = false
        ark.events.on_frame(function()
            if not _G.coro_done then
                _G.coro_done = true
                local r2 = assert(ark.dispatch.call("mod.unpriv:step_coro", {}))
                assert(r2.resumed == true)
                assert(r2.v1 == false, "coroutine resume in privileged callback must NOT elevate privileges")
                assert(r2.v2 ~= nil)
            end
        end)
    )LUA", &err));

    lua.dispatch_frame(0.016f);
    ARK_CHECK(lua.execute_script("mod.priv", 20, "assert(_G.coro_done == true)", &err));
    ARK_CHECK(!ipc.is_running());

    // Verify storage isolation from C++ side
    ARK_CHECK(storage.get_string("mod.unpriv", "origin") == std::optional<std::string>("from_unpriv"));
    ARK_CHECK(!storage.get_string("mod.priv", "origin").has_value());
    ARK_CHECK(storage.get_string("mod.unpriv", "coro_mark") == std::optional<std::string>("from_unpriv_coro"));
    ARK_CHECK(!storage.get_string("mod.priv", "coro_mark").has_value());

    // 4. Unloading mod.unpriv automatically unregisters its dispatch endpoints cleanly
    lua.remove_callbacks_for_mod("mod.unpriv");
    ARK_CHECK(lua.execute_script("mod.priv", 20, R"LUA(
        local res, derr = ark.dispatch.call("mod.unpriv:write_secret", { k = "post_unload", v = "should_fail" })
        assert(res == nil and derr == "handler_not_found")
    )LUA", &err));
    ARK_CHECK(!storage.get_string("mod.unpriv", "post_unload").has_value());
    ARK_CHECK(!storage.get_string("mod.priv", "post_unload").has_value());

    ipc.stop_server();
    fs::remove_all(tmp, ec);
}

void test_single_mod_hot_reload_and_vm_memory_guard() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    const fs::path tmp = fs::temp_directory_path() / "ark_m77_single_reload";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    const fs::path mods_dir = tmp / "mods";
    fs::create_directories(tmp / "system" / "ark.mod_manager", ec);
    fs::create_directories(mods_dir / "lib.core", ec);
    fs::create_directories(mods_dir / "app.hud", ec);
    fs::create_directories(mods_dir / "demo.unrelated" / "assets" / "img", ec);

    auto write_text = [](const fs::path& p, std::string_view text) {
        std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
        ofs.write(text.data(), static_cast<std::streamsize>(text.size()));
    };

    write_text(tmp / "system" / "ark.mod_manager" / "mod.json",
               R"({"id":"ark.mod_manager","name":"Mgr","version":"1.0.0","priority":-1000,"entry_script":"main.lua"})");
    write_text(tmp / "system" / "ark.mod_manager" / "main.lua", "MGR_ALIVE = true\n");

    write_text(mods_dir / "lib.core" / "mod.json",
               R"({"id":"lib.core","name":"Core Lib","version":"1.0.0","priority":10,"entry_script":"main.lua"})");
    write_text(mods_dir / "lib.core" / "main.lua", R"LUA(
        local n = (ark.storage.get_num("boots") or 0) + 1
        ark.storage.set_num("boots", n)
        assert(ark.dispatch.register("lib.core:version", function()
            return "v1"
        end))
    )LUA");

    write_text(mods_dir / "app.hud" / "mod.json",
               R"({"id":"app.hud","name":"App HUD","version":"1.0.0","priority":20,"entry_script":"main.lua","dependencies":{"lib.core":"1.0.0"}})");
    write_text(mods_dir / "app.hud" / "main.lua", R"LUA(
        local n = (ark.storage.get_num("boots") or 0) + 1
        ark.storage.set_num("boots", n)
        local ver = assert(ark.dispatch.call("lib.core:version", {}))
        ark.storage.set("seen_core_ver", ver)
    )LUA");

    write_text(mods_dir / "demo.unrelated" / "mod.json",
               R"({"id":"demo.unrelated","name":"Unrelated","version":"1.0.0","priority":30,"entry_script":"main.lua","asset_root":"assets"})");
    write_text(mods_dir / "demo.unrelated" / "assets" / "img" / "unrelated.png", "PNG");
    write_text(mods_dir / "demo.unrelated" / "main.lua", R"LUA(
        local n = (ark.storage.get_num("boots") or 0) + 1
        ark.storage.set_num("boots", n)
        UNRELATED_TAG = "v1"
        UNRELATED_TICKS = 0
        ark.events.on_frame(function() UNRELATED_TICKS = UNRELATED_TICKS + 1 end)
    )LUA");

    VirtualFileSystem vfs(nullptr);
    ModStorageService storage((tmp / "storage").generic_string());
    ModBus bus;
    CrashGuard cg((tmp / "crash_guard.state").generic_string());
    MainThreadDispatcher dispatcher;

    ark::tests::TestLuaBindings sb{};
    sb.vfs = &vfs;
    sb.storage = &storage;
    sb.mod_bus = &bus;
    sb.crash_guard = &cg;
    ark::tests::TestLuaHost lua(sb);

    std::vector<std::string> unload_order;
    HotReloadConfig hrc{};
    hrc.mods_root_dir = mods_dir.generic_string();
    hrc.system_mods_root_dir = (tmp / "system").generic_string();
    hrc.state_file_path = (tmp / "mods.state").generic_string();
    hrc.vfs = &vfs;
    hrc.main_thread = &dispatcher;
    hrc.script_engine = &lua;
    hrc.crash_guard = &cg;
    hrc.on_mod_unload = [&](std::string_view mid) { unload_order.emplace_back(mid); };
    HotReloadManager mgr(std::move(hrc));
    lua.set_manager_bindings(&mgr, &cg);

    // 1. Cold initial load
    const auto init = mgr.load_initial_mods();
    ARK_CHECK(init.discovered == 4 && init.loaded == 4 && init.quarantined == 0);
    ARK_CHECK(storage.get_number("lib.core", "boots") == std::optional<double>(1.0));
    ARK_CHECK(storage.get_number("app.hud", "boots") == std::optional<double>(1.0));
    ARK_CHECK(storage.get_number("demo.unrelated", "boots") == std::optional<double>(1.0));
    ARK_CHECK(storage.get_string("app.hud", "seen_core_ver") == std::optional<std::string>("v1"));
    ARK_CHECK(vfs.resolve("img/unrelated.png").has_value());
    lua.dispatch_frame(0.016f);

    std::string err;
    ARK_CHECK(lua.execute_script("demo.unrelated", 30,
                                 "assert(UNRELATED_TAG == 'v1' and UNRELATED_TICKS == 1)", &err));

    // 2. Protected system mod cannot be single-mod hot reloaded
    const auto sys_r = mgr.reload_mod("ark.mod_manager");
    ARK_CHECK(!sys_r.ok && !sys_r.error.empty());

    // 3. Edit ONLY demo.unrelated -> reload_mod("demo.unrelated") leaves lib.core & app.hud untouched!
    unload_order.clear();
    write_text(mods_dir / "demo.unrelated" / "main.lua", R"LUA(
        local n = (ark.storage.get_num("boots") or 0) + 1
        ark.storage.set_num("boots", n)
        UNRELATED_TAG = "v2"
        UNRELATED_TICKS = 10
        ark.events.on_frame(function() UNRELATED_TICKS = UNRELATED_TICKS + 1 end)
    )LUA");
    const auto r_unrel = mgr.reload_mod("demo.unrelated");
    ARK_CHECK(r_unrel.ok);
    ARK_CHECK(r_unrel.reloaded_ids.size() == 1 && r_unrel.reloaded_ids[0] == "demo.unrelated");
    ARK_CHECK(r_unrel.unaffected_ids.size() == 2);
    ARK_CHECK(unload_order.size() == 1 && unload_order[0] == "demo.unrelated");
    ARK_CHECK(storage.get_number("lib.core", "boots") == std::optional<double>(1.0));
    ARK_CHECK(storage.get_number("app.hud", "boots") == std::optional<double>(1.0));
    ARK_CHECK(storage.get_number("demo.unrelated", "boots") == std::optional<double>(2.0));
    lua.dispatch_frame(0.016f);
    ARK_CHECK(lua.execute_script("demo.unrelated", 30,
                                 "assert(UNRELATED_TAG == 'v2' and UNRELATED_TICKS == 11)", &err));

    // 4. Edit lib.core -> Lua ark.manager.reload_mod("lib.core") tears down app.hud THEN lib.core,
    //    reloads lib.core THEN app.hud, while demo.unrelated stays 100% live (UNRELATED_TICKS keeps counting)!
    unload_order.clear();
    write_text(mods_dir / "lib.core" / "main.lua", R"LUA(
        local n = (ark.storage.get_num("boots") or 0) + 1
        ark.storage.set_num("boots", n)
        assert(ark.dispatch.register("lib.core:version", function()
            return "v2"
        end))
    )LUA");
    ARK_CHECK(lua.execute_script("ark.mod_manager", -1000, R"LUA(
        assert(ark.manager.vm_memory_bytes() > 0)
        local r = ark.manager.reload_mod("lib.core")
        assert(r.ok == true, tostring(r.error))
        assert(#r.reloaded_ids == 2 and r.reloaded_ids[1] == "lib.core" and r.reloaded_ids[2] == "app.hud")
        assert(#r.unaffected_ids == 1 and r.unaffected_ids[1] == "demo.unrelated")
    )LUA", &err));
    ARK_CHECK(unload_order.size() == 2 && unload_order[0] == "app.hud" && unload_order[1] == "lib.core");
    ARK_CHECK(storage.get_number("lib.core", "boots") == std::optional<double>(2.0));
    ARK_CHECK(storage.get_number("app.hud", "boots") == std::optional<double>(2.0));
    ARK_CHECK(storage.get_number("demo.unrelated", "boots") == std::optional<double>(2.0)); // UNTOUCHED!
    ARK_CHECK(storage.get_string("app.hud", "seen_core_ver") == std::optional<std::string>("v2"));
    lua.dispatch_frame(0.016f);
    ARK_CHECK(lua.execute_script("demo.unrelated", 30, "assert(UNRELATED_TICKS == 12)", &err));

    // 5. Faulty edit in lib.core quarantines lib.core, leaves app.hud cleanly stopped, AND keeps demo.unrelated alive!
    write_text(mods_dir / "lib.core" / "main.lua", "error('broken lib.core update')\n");
    const auto r_bad = mgr.reload_mod("lib.core");
    ARK_CHECK(!r_bad.ok && r_bad.error.find("broken lib.core update") != std::string::npos);
    ARK_CHECK(cg.is_quarantined("lib.core"));
    ARK_CHECK(storage.get_number("demo.unrelated", "boots") == std::optional<double>(2.0));
    lua.dispatch_frame(0.016f);
    ARK_CHECK(lua.execute_script("demo.unrelated", 30, "assert(UNRELATED_TICKS == 13)", &err));

    // 6. Repair lib.core & toggle enable/disable via set_mod_enabled -> demo.unrelated NEVER restarts!
    write_text(mods_dir / "lib.core" / "main.lua", R"LUA(
        local n = (ark.storage.get_num("boots") or 0) + 1
        ark.storage.set_num("boots", n)
        assert(ark.dispatch.register("lib.core:version", function() return "v3" end))
    )LUA");
    ARK_CHECK(mgr.set_mod_enabled("lib.core", true));
    ARK_CHECK(!cg.is_quarantined("lib.core"));
    ARK_CHECK(storage.get_string("app.hud", "seen_core_ver") == std::optional<std::string>("v3"));
    ARK_CHECK(storage.get_number("demo.unrelated", "boots") == std::optional<double>(2.0));

    ARK_CHECK(mgr.set_mod_enabled("lib.core", false));
    ARK_CHECK(storage.get_number("demo.unrelated", "boots") == std::optional<double>(2.0));
    lua.dispatch_frame(0.016f);
    ARK_CHECK(lua.execute_script("demo.unrelated", 30, "assert(UNRELATED_TICKS == 14)", &err));

    // 7. Bounded Lua VM allocator OOM guard + memory reclamation telemetry (backs ADR-001)
    {
        ark::tests::TestLuaBindings mem_b{};
        mem_b.max_vm_memory_bytes = 2u * 1024u * 1024u; // 2 MiB hard ceiling
        ark::tests::TestLuaHost bounded_lua(mem_b);
        const size_t base_mem = bounded_lua.vm_memory_bytes();
        ARK_CHECK(base_mem > 0 && base_mem < 512u * 1024u);

        ARK_CHECK(bounded_lua.execute_script("mod.healthy", 10, "SAFE_VAL = 777", &err));
        const size_t after_1_env = bounded_lua.vm_memory_bytes();
        ARK_CHECK(after_1_env > base_mem);
        ARK_CHECK(bounded_lua.mod_env_count() == 1);

        std::string oom_err;
        const bool oom_ok = bounded_lua.execute_script("mod.oom", 20, R"LUA(
            local chunks = {}
            local s = string.rep("A", 4096)
            for i = 1, 2000 do
                chunks[i] = s .. tostring(i)
            end
        )LUA", &oom_err);
        ARK_CHECK(!oom_ok);
        ARK_CHECK(oom_err.find("not enough memory") != std::string::npos);

        // Clean up runaway mod + collect garbage -> memory drops back cleanly & healthy mod stays intact!
        bounded_lua.remove_callbacks_for_mod("mod.oom");
        bounded_lua.collect_garbage();
        ARK_CHECK(bounded_lua.vm_memory_bytes() < 1024u * 1024u);
        ARK_CHECK(bounded_lua.mod_env_count() == 1);
        ARK_CHECK(bounded_lua.execute_script("mod.healthy", 10, "assert(SAFE_VAL == 777)", &err));

        // Measure 20 isolated mod _ENV footprint and confirm full reclamation on unload
        for (int i = 0; i < 20; ++i) {
            ARK_CHECK(bounded_lua.execute_script("mod.bench_" + std::to_string(i), i, "X = " + std::to_string(i), &err));
        }
        ARK_CHECK(bounded_lua.mod_env_count() == 21);
        const size_t mem_with_20 = bounded_lua.vm_memory_bytes();
        for (int i = 0; i < 20; ++i) {
            bounded_lua.remove_callbacks_for_mod("mod.bench_" + std::to_string(i));
        }
        bounded_lua.collect_garbage();
        const size_t mem_after_unload = bounded_lua.vm_memory_bytes();
        ARK_CHECK(bounded_lua.mod_env_count() == 1);
        ARK_CHECK(mem_after_unload < mem_with_20);
        ARK_CHECK((mem_with_20 - after_1_env) / 20u < 80u * 1024u); // Lua state plus lazy bindings.
        ARK_CHECK(mem_after_unload <= after_1_env + 4096u);
    }

    fs::remove_all(tmp, ec);
}

void test_semver_range_and_manifest_v2_v3_parsing() {
    using namespace ark::core;
    using namespace ark::runtime;

    // 1. SemVerRange parsing & matching semantics
    {
        const auto caret0 = SemVerRange::parse("^0.5.0");
        ARK_CHECK(caret0.has_value());
        ARK_CHECK(caret0->matches({0, 5, 0}));
        ARK_CHECK(caret0->matches({0, 5, 9}));
        ARK_CHECK(!caret0->matches({0, 4, 9}));
        ARK_CHECK(!caret0->matches({0, 6, 0}));

        const auto caret1 = SemVerRange::parse("^1.2.3");
        ARK_CHECK(caret1.has_value());
        ARK_CHECK(caret1->matches({1, 2, 3}));
        ARK_CHECK(caret1->matches({1, 9, 0}));
        ARK_CHECK(!caret1->matches({1, 2, 2}));
        ARK_CHECK(!caret1->matches({2, 0, 0}));

        const auto band = SemVerRange::parse(">=0.5.0, <1.0.0");
        ARK_CHECK(band.has_value());
        ARK_CHECK(band->matches({0, 5, 0}));
        ARK_CHECK(band->matches({0, 9, 9}));
        ARK_CHECK(!band->matches({0, 4, 9}));
        ARK_CHECK(!band->matches({1, 0, 0}));

        const auto tilde = SemVerRange::parse("~0.5.1");
        ARK_CHECK(tilde.has_value());
        ARK_CHECK(tilde->matches({0, 5, 1}));
        ARK_CHECK(tilde->matches({0, 5, 8}));
        ARK_CHECK(!tilde->matches({0, 5, 0}));
        ARK_CHECK(!tilde->matches({0, 6, 0}));

        const auto wild = SemVerRange::parse("*");
        ARK_CHECK(wild.has_value() && wild->matches({9, 9, 9}));
        ARK_CHECK(!SemVerRange::parse("").has_value());
        ARK_CHECK(!SemVerRange::parse("not-a-semver").has_value());
    }

    // 2. ModScanner Manifest v2 validation (strict unknown permissions, manifest_version, loader_api)
    {
        std::string err;
        auto good_v2 = ModScanner::parse_manifest_json(R"({
            "manifest_version": 2,
            "id": "demo.v2",
            "name": "Demo V2",
            "version": "1.0.0",
            "loader_api": "^0.5.0",
            "entry_script": "main.lua",
            "permissions": ["community_server", "timeline_control"]
        })", "/tmp/demo_v2", &err);
        ARK_CHECK(good_v2.has_value());
        ARK_CHECK(good_v2->manifest.manifest_version == 2);
        ARK_CHECK(good_v2->manifest.loader_api == "^0.5.0");
        ARK_CHECK((good_v2->manifest.capabilities & ARK_CAP_COMMUNITY_SERVER) != 0);
        ARK_CHECK((good_v2->manifest.capabilities & ARK_CAP_TIMELINE_CONTROL) != 0);
        ARK_CHECK(good_v2->manifest.requires_user_consent());
        ARK_CHECK(good_v2->manifest.requires_offline_sandbox());

        auto bad_ver = ModScanner::parse_manifest_json(
            R"({"manifest_version": 4, "id": "bad.v", "version": "1.0.0"})", "/tmp/bad", &err);
        ARK_CHECK(!bad_ver.has_value());

        // Manifest v3 positive & negative checks (depends, abi_min, required_binding_keys, provided_capabilities)
        auto good_v3 = ModScanner::parse_manifest_json(R"({
            "manifest_version": 3,
            "id": "demo.ext_v3",
            "name": "Demo Native Ext V3",
            "version": "1.0.0",
            "loader_api": "^1.2.0",
            "abi_min": "2.0",
            "extension_group": "play",
            "safe_mode_required": true,
            "entry_script": "libdemo_ext.so",
            "permissions": ["hud_overlay"],
            "depends": ["ark.modes"],
            "required_binding_keys": ["symbol:GameModel::seek", "rtti:StorySceneV2"],
            "provided_capabilities": ["demo_ext_cap"]
        })", "", &err);
        ARK_CHECK(good_v3.has_value());
        ARK_CHECK(good_v3->manifest.manifest_version == 3);
        ARK_CHECK(good_v3->manifest.entry_script == "libdemo_ext.so");
        ARK_CHECK(good_v3->manifest.asset_root.empty());
        ARK_CHECK(good_v3->manifest.abi_min == "2.0");
        ARK_CHECK(good_v3->manifest.abi_min_packed == ARK_API_MAKE_VERSION(2u, 0u));
        ARK_CHECK(good_v3->manifest.safe_mode_required);
        ARK_CHECK(good_v3->manifest.dependencies.size() == 1u && good_v3->manifest.dependencies[0].id == "ark.modes");
        ARK_CHECK(good_v3->manifest.required_binding_keys.size() == 2u);
        ARK_CHECK(good_v3->manifest.provided_capabilities.size() == 1u &&
                  good_v3->manifest.provided_capabilities[0] == "demo_ext_cap");

        ARK_CHECK(!ModScanner::parse_manifest_json(
            R"({"manifest_version": 3, "id": "bad.abi", "version": "1.0.0", "abi_min": "0.9"})", "/tmp/bad", &err).has_value());
        ARK_CHECK(!ModScanner::parse_manifest_json(
            R"({"manifest_version": 3, "id": "bad.key", "version": "1.0.0", "required_binding_keys": ["bogus:Foo"]})", "/tmp/bad", &err).has_value());
        ARK_CHECK(!ModScanner::parse_manifest_json(
            R"({"manifest_version": 3, "id": "bad.self", "version": "1.0.0", "depends": ["bad.self"]})", "/tmp/bad", &err).has_value());
        ARK_CHECK(!ModScanner::parse_manifest_json(
            R"({"manifest_version": 3, "id": "bad.cap", "version": "1.0.0", "provided_capabilities": ["BadCap"]})", "/tmp/bad", &err).has_value());

        auto bad_safe_mode = ModScanner::parse_manifest_json(
            R"({"manifest_version": 3, "id": "bad.safe_mode", "safe_mode_required": "true"})", "/tmp/bad", &err);
        ARK_CHECK(!bad_safe_mode.has_value());

        auto bad_api = ModScanner::parse_manifest_json(
            R"({"manifest_version": 2, "id": "bad.a", "version": "1.0.0", "loader_api": "invalid"})", "/tmp/bad", &err);
        ARK_CHECK(!bad_api.has_value());

        auto bad_perm = ModScanner::parse_manifest_json(
            R"({"manifest_version": 2, "id": "bad.p", "version": "1.0.0", "permissions": ["nonexistent_perm"]})", "/tmp/bad", &err);
        ARK_CHECK(!bad_perm.has_value());

        // ModResolver directly validates loader_api against provided host API version
        auto plan_ok = ModResolver::resolve({good_v2->manifest}, {0, 5, 0});
        ARK_CHECK(plan_ok.ok());
        auto plan_fail = ModResolver::resolve({good_v2->manifest}, {0, 6, 0});
        ARK_CHECK(!plan_fail.ok());
    }
}

void test_permission_consent_escalation_and_persistence() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    // End-to-end HotReloadManager + LuaScriptHost + NetService consent & escalation workflow
    const fs::path tmp = fs::temp_directory_path() / "ark_m79_manifest_v2_test";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    const fs::path mods_dir = tmp / "mods";
    const fs::path state_file = tmp / "mod_state.cfg";
    fs::create_directories(tmp / "system" / "ark.mod_manager", ec);
    fs::create_directories(mods_dir / "demo.safe_v2", ec);
    fs::create_directories(mods_dir / "demo.future_api", ec);
    fs::create_directories(mods_dir / "demo.community_v2", ec);

    auto write_text = [](const fs::path& p, std::string_view content) {
        std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
        ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
    };

    write_text(tmp / "system" / "ark.mod_manager" / "mod.json", R"({
        "manifest_version": 2,
        "id": "ark.mod_manager",
        "name": "Mod Manager",
        "version": "0.5.0",
        "loader_api": "^0.5.0",
        "priority": -1000,
        "entry_script": "main.lua",
        "permissions": ["vfs_overlay", "file_import", "platform_ui"]
    })");
    write_text(tmp / "system" / "ark.mod_manager" / "main.lua", "MGR_READY = true\n");

    write_text(mods_dir / "demo.safe_v2" / "mod.json", R"({
        "manifest_version": 2,
        "id": "demo.safe_v2",
        "name": "Safe V2 HUD",
        "version": "1.0.0",
        "loader_api": "^0.5.0",
        "priority": 10,
        "entry_script": "main.lua",
        "permissions": ["hud_overlay"]
    })");
    write_text(mods_dir / "demo.safe_v2" / "main.lua", R"LUA(
        ark.storage.set_num("safe_boots", (ark.storage.get_num("safe_boots") or 0) + 1)
    )LUA");

    write_text(mods_dir / "demo.future_api" / "mod.json", R"({
        "manifest_version": 2,
        "id": "demo.future_api",
        "name": "Future API Mod",
        "version": "1.0.0",
        "loader_api": ">=2.0.0",
        "priority": 20,
        "entry_script": "main.lua",
        "permissions": ["hud_overlay"]
    })");
    write_text(mods_dir / "demo.future_api" / "main.lua", "ark.storage.set_num('future_ran', 1)\n");

    write_text(mods_dir / "demo.community_v2" / "mod.json", R"({
        "manifest_version": 2,
        "id": "demo.community_v2",
        "name": "Community Server Mod",
        "version": "1.0.0",
        "loader_api": ">=0.5.0 <1.0.0",
        "priority": 30,
        "entry_script": "main.lua",
        "permissions": ["community_server"]
    })");
    write_text(mods_dir / "demo.community_v2" / "main.lua", R"LUA(
        ark.storage.set_num("community_boots", (ark.storage.get_num("community_boots") or 0) + 1)
        local ok, err = ark.net.set_community_profile({
            id = "m79.community",
            name = "M79 Community",
            api_origin = "https://m79-community.example.org/api",
            allow_custom_song_scores = true,
            activate = true
        })
        assert(ok, tostring(err))
    )LUA");

    VirtualFileSystem vfs;
    ModStorageService storage((tmp / "storage").generic_string());
    OnlineSyncIsolator iso;
    MainThreadDispatcher main_thread;
    NetService net((tmp / "net").generic_string(), nullptr, &main_thread);
    CrashGuard cg((tmp / "crash.state").generic_string());

    ark::tests::TestLuaBindings sb{};
    sb.vfs = &vfs;
    sb.storage = &storage;
    sb.isolator = &iso;
    sb.net = &net;
    sb.crash_guard = &cg;
    ark::tests::TestLuaHost lua(sb);

    HotReloadConfig hrc{};
    hrc.mods_root_dir = mods_dir.generic_string();
    hrc.system_mods_root_dir = (tmp / "system").generic_string();
    hrc.state_file_path = state_file.generic_string();
    hrc.loader_api_version = {0, 5, 0};
    hrc.enforce_permission_consent = true;
    hrc.vfs = &vfs;
    hrc.main_thread = &main_thread;
    hrc.script_engine = &lua;
    hrc.crash_guard = &cg;
    HotReloadManager mgr(hrc);
    lua.set_manager_bindings(&mgr, &cg);

    const auto boot = mgr.load_initial_mods();
    ARK_CHECK(boot.discovered == 4);
    // Only ark.mod_manager + demo.safe_v2 load; demo.future_api is API-incompatible and demo.community_v2 awaits consent!
    ARK_CHECK(boot.loaded == 2);
    ARK_CHECK(storage.get_number("demo.safe_v2", "safe_boots") == std::optional<double>(1.0));
    ARK_CHECK(!storage.get_number("demo.future_api", "future_ran").has_value());
    ARK_CHECK(!storage.get_number("demo.community_v2", "community_boots").has_value());
    ARK_CHECK(net.network_mode() == ARK_NET_MODE_OFFICIAL);

    auto find_state = [&](std::string_view id) -> std::optional<ModRuntimeState> {
        for (const auto& m : mgr.list_mods()) {
            if (m.id == id) return m;
        }
        return std::nullopt;
    };
    const auto st_future = find_state("demo.future_api");
    ARK_CHECK(st_future && st_future->incompatible_api && !st_future->loaded);
    const auto st_comm = find_state("demo.community_v2");
    ARK_CHECK(st_comm && st_comm->awaiting_consent && !st_comm->loaded &&
              st_comm->pending_permissions.size() == 1 &&
              st_comm->pending_permissions[0] == "community_server");

    // Non-manager user mod MUST NOT be allowed to self-grant permissions!
    std::string err;
    ARK_CHECK(lua.execute_script("demo.safe_v2", 10, R"LUA(
        local ok, why = ark.manager.grant_permissions("demo.community_v2")
        assert(ok == false and type(why) == "string" and why:find("ark.mod_manager", 1, true))
        local rok, rwhy = ark.manager.revoke_permissions("demo.community_v2")
        assert(rok == false and type(rwhy) == "string")
    )LUA", &err));
    ARK_CHECK(mgr.granted_mod_permissions("demo.community_v2") == ARK_CAP_NONE);

    // Built-in ark.mod_manager inspects list_mods() metadata and grants user consent -> loads ONLY demo.community_v2!
    ARK_CHECK(lua.execute_script("ark.mod_manager", -1000, R"LUA(
        local mods = ark.manager.list_mods()
        local found_comm = nil
        for _, m in ipairs(mods) do
            if m.id == "demo.community_v2" then found_comm = m end
        end
        assert(found_comm ~= nil and found_comm.awaiting_consent == true)
        assert(found_comm.manifest_version == 2 and found_comm.loader_api == ">=0.5.0 <1.0.0")
        assert(#found_comm.pending_permissions == 1 and found_comm.pending_permissions[1] == "community_server")
        local ok = ark.manager.grant_permissions("demo.community_v2")
        assert(ok == true)
        assert(ark.manager.get_granted_permissions("demo.community_v2") == ark.CAP_COMMUNITY_SERVER)
    )LUA", &err));

    ARK_CHECK(storage.get_number("demo.community_v2", "community_boots") == std::optional<double>(1.0));
    ARK_CHECK(storage.get_number("demo.safe_v2", "safe_boots") == std::optional<double>(1.0)); // untouched!
    ARK_CHECK(net.network_mode() == ARK_NET_MODE_COMMUNITY);
    const auto st_comm_after = find_state("demo.community_v2");
    ARK_CHECK(st_comm_after && st_comm_after->loaded && !st_comm_after->awaiting_consent &&
              st_comm_after->pending_permissions.empty());

    // Permission escalation on mod update -> adding `native_hook` MUST re-trigger awaiting_consent!
    write_text(mods_dir / "demo.community_v2" / "mod.json", R"({
        "manifest_version": 2,
        "id": "demo.community_v2",
        "name": "Community Server Mod",
        "version": "1.1.0",
        "loader_api": ">=0.5.0 <1.0.0",
        "priority": 30,
        "entry_script": "main.lua",
        "permissions": ["community_server", "native_hook"]
    })");
    const auto esc_r = mgr.reload_mod("demo.community_v2");
    ARK_CHECK(!esc_r.ok && esc_r.error.find("native_hook") != std::string::npos);
    const auto st_comm_esc = find_state("demo.community_v2");
    ARK_CHECK(st_comm_esc && !st_comm_esc->loaded && st_comm_esc->awaiting_consent &&
              st_comm_esc->pending_permissions.size() == 1 &&
              st_comm_esc->pending_permissions[0] == "native_hook");

    // Verify persisted consent survives restart into a brand-new HotReloadManager instance
    {
        ark::tests::TestLuaHost lua2(sb);
        HotReloadConfig hrc2 = hrc;
        hrc2.script_engine = &lua2;
        HotReloadManager mgr2(hrc2);
        ARK_CHECK(mgr2.granted_mod_permissions("demo.community_v2") == ARK_CAP_COMMUNITY_SERVER);
        // Restore single permission -> loads automatically without re-prompting!
        write_text(mods_dir / "demo.community_v2" / "mod.json", R"({
            "manifest_version": 2,
            "id": "demo.community_v2",
            "name": "Community Server Mod",
            "version": "1.0.0",
            "loader_api": ">=0.5.0 <1.0.0",
            "priority": 30,
            "entry_script": "main.lua",
            "permissions": ["community_server"]
        })");
        const auto boot2 = mgr2.load_initial_mods();
        ARK_CHECK(boot2.loaded == 3); // ark.mod_manager + demo.safe_v2 + demo.community_v2
        ARK_CHECK(mgr2.revoke_mod_permissions("demo.community_v2"));
        ARK_CHECK(mgr2.granted_mod_permissions("demo.community_v2") == ARK_CAP_NONE);
    }

    fs::remove_all(tmp, ec);
}

void test_unified_versioned_atomic_persistence() {
    using namespace ark::core;
    using namespace ark::runtime;
    using namespace ark::runtime::data;
    namespace fs = std::filesystem;

    const fs::path tmp = fs::temp_directory_path() / "ark_m8_8_atomic_persistence_test";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);

    // 1. AtomicDocumentStore: namespaced CRUD, path-traversal guard, CRC-32 & schema migration
    {
        AtomicDocumentStore store(tmp / "store");
        ARK_CHECK(!is_valid_document_namespace("../escape"));
        ARK_CHECK(!is_valid_document_namespace("bad/ns"));
        ARK_CHECK(is_valid_document_namespace("settings.v1"));

        json::JsonObject v1_payload;
        v1_payload.emplace_back("theme", json::JsonVal{std::string("dark")});
        v1_payload.emplace_back("volume", json::JsonVal{0.75});
        std::string err;
        ARK_CHECK(store.save("user_prefs", 1, json::JsonVal{std::move(v1_payload)}, &err));
        ARK_CHECK(store.exists("user_prefs"));
        ARK_CHECK((store.list_namespaces() == std::vector<std::string>{"user_prefs"}));

        // Exact schema v1 load
        const auto loaded_v1 = store.load("user_prefs", 1);
        ARK_CHECK(loaded_v1.ok() && loaded_v1.schema_version == 1 && !loaded_v1.migrated);
        ARK_CHECK(loaded_v1.payload.find("theme")->as_str() == "dark");

        // In-place schema migration v1 -> v2 persisted atomically
        const auto migrated = store.load(
            "user_prefs", 2,
            [](uint32_t from_v, json::JsonVal& io) -> bool {
                if (from_v != 1 || !io.is_obj()) return false;
                auto& obj = std::get<json::JsonObject>(io.v);
                obj.emplace_back("migrated_from", json::JsonVal{static_cast<double>(from_v)});
                return true;
            },
            /*persist_migrated=*/true);
        ARK_CHECK(migrated.ok() && migrated.migrated && migrated.schema_version == 2);
        ARK_CHECK(migrated.payload.find("migrated_from")->as_int() == 1);

        // Reloading at v2 now sees schema_version==2 without re-migrating
        const auto reloaded_v2 = store.load("user_prefs", 2);
        ARK_CHECK(reloaded_v2.ok() && !reloaded_v2.migrated && reloaded_v2.schema_version == 2);

        // Forward schema fail-closed (reader only supports v1, file is v2)
        const auto too_new = store.load("user_prefs", 1);
        ARK_CHECK(too_new.status == DocumentLoadStatus::UnsupportedSchema);

        // Tamper 1 byte in payload -> CRC-32 mismatch rejected fail-closed!
        const fs::path doc_file = store.path_for("user_prefs");
        std::string raw;
        ARK_CHECK(read_file_bytes(doc_file, raw));
        const size_t pos = raw.find("dark");
        ARK_CHECK(pos != std::string::npos);
        raw[pos] = 'D';
        ARK_CHECK(atomic_write_file(doc_file, raw));
        const auto corrupted = store.load("user_prefs", 2);
        ARK_CHECK(corrupted.status == DocumentLoadStatus::Corrupted);

        ARK_CHECK(store.remove("user_prefs"));
        ARK_CHECK(!store.exists("user_prefs"));
    }

    // 2. SettingsRegistry: legacy settings.cfg read -> atomic ARKDOC upgrade & reload
    {
        const fs::path cfg_path = tmp / "settings.cfg";
        ARK_CHECK(atomic_write_file(cfg_path, "I:fps_limit=2\nF:audio_gain=0.85\nMI:mod.a::flag=1\n"));
        SettingsRegistry reg;
        ARK_CHECK(reg.load_from_file(cfg_path.generic_string()));
        ARK_CHECK(reg.save_to_file(cfg_path.generic_string()));

        // Verify persisted file is now a valid CRC-32 verified ARKDOC v1 document
        const auto doc = load_versioned_document(cfg_path, "settings", 1);
        ARK_CHECK(doc.ok() && doc.schema_version == 1);
        ARK_CHECK(doc.payload.find("options")->find("fps_limit")->as_int() == 2);

        SettingsRegistry reg2;
        ARK_CHECK(reg2.load_from_file(cfg_path.generic_string()));
        SettingItemSpec fps_spec;
        fps_spec.id = "fps_limit";
        fps_spec.owner_mod_id = "ark.test";
        fps_spec.category = "gameplay";
        fps_spec.title = "FPS";
        fps_spec.type = SettingControlType::Toggle;
        fps_spec.options = {"30", "60", "120"};
        fps_spec.default_option = 0;
        ARK_CHECK(reg2.register_item(std::move(fps_spec)));
        ARK_CHECK(reg2.get_option("fps_limit") == std::optional<int32_t>(2));
    }

    // 3. ModStorageService & HistoryService: ARKDOC atomic round-trip
    {
        ModStorageService ms((tmp / "mod_data").generic_string());
        ARK_CHECK(ms.set_string("demo.m88", "k1", "hello\nworld"));
        ARK_CHECK(ms.save_mod("demo.m88"));
        const auto doc = load_versioned_document(tmp / "mod_data" / "demo.m88.dat", "mod_storage.demo.m88", 1);
        ARK_CHECK(doc.ok() && doc.payload.find("k1")->as_str() == "hello\nworld");

        ModStorageService ms2((tmp / "mod_data").generic_string());
        ARK_CHECK(ms2.get_string("demo.m88", "k1") == std::optional<std::string>("hello\nworld"));

        const fs::path hist_path = tmp / "mod_data" / "offline_history.dat";
        {
            HistoryService hs(hist_path.generic_string());
            hs.set_display_name("ArcTester");
            hs.set_selected_partner(4);
            CompletedRunRecord run;
            run.song_id = "song_m88";
            run.difficulty = 2;
            run.score = 9950000;
            run.max_pure = 500;
            run.pure = 10;
            run.max_combo = 510;
            run.hp = 100.0f;
            (void)hs.record_run(run);
        }
        const auto hdoc = load_versioned_document(hist_path, "offline_history", 1);
        ARK_CHECK(hdoc.ok());
        HistoryService hs2(hist_path.generic_string());
        ARK_CHECK(hs2.profile().display_name == "ArcTester" && hs2.selected_partner() == 4);
        const auto best = hs2.get_best("song_m88", 2);
        ARK_CHECK(best.has_value() && best->best_score == 9950000);
    }

    // 4. OnlineSyncIsolator (purge queue + local_score_song_ids), CrashGuard, NetService & ReplayGhostService
    {
        OnlineSyncIsolator iso;
        const fs::path local_ids = tmp / "mod_data" / "local_score_song_ids.dat";
        iso.set_local_score_ids_path(local_ids.generic_string());
        ARK_CHECK(iso.register_protected_song("custom_m88", true));
        ARK_CHECK(load_versioned_document(local_ids, "local_score_song_ids", 1).ok());

        OnlineSyncIsolator iso2;
        iso2.set_local_score_ids_path(local_ids.generic_string());
        ARK_CHECK(iso2.is_protected_song("custom_m88"));

        const fs::path cache_dir = tmp / "cache";
        {
            CrashGuard cg(cache_dir.generic_string());
            (void)cg.begin_boot();
            cg.record_mod_error("bad.m88", "test fault", true);
            cg.mark_boot_stable();
        }
        ARK_CHECK(load_versioned_document(cache_dir / "boot_sentinel.dat", "boot_sentinel", 1).ok());
        ARK_CHECK(load_versioned_document(cache_dir / "quarantine.dat", "crash_quarantine", 1).ok());
        CrashGuard cg2(cache_dir.generic_string());
        (void)cg2.begin_boot();
        ARK_CHECK(cg2.is_quarantined("bad.m88"));

        // Versioned ARKDOC net_endpoints.cfg loading
        const fs::path net_cfg = tmp / "net_endpoints.cfg";
        json::JsonObject net_payload;
        net_payload.emplace_back("network_mode", json::JsonVal{std::string("offline")});
        ARK_CHECK(save_versioned_document(net_cfg, "net_endpoints", 1, json::JsonVal{std::move(net_payload)}));
        NetService net(net_cfg.generic_string());
        ARK_CHECK(net.network_mode() == ARK_NET_MODE_OFFLINE);
    }

    fs::remove_all(tmp, ec);
}

void test_mod_storage_preserves_unreadable_documents() {
    using namespace ark::runtime;
    using namespace ark::runtime::data;
    namespace fs = std::filesystem;

    const auto root = fs::temp_directory_path() / "ark_storage_preserves_documents";
    std::error_code ec;
    fs::remove_all(root, ec);
    ModStorageService storage(root.generic_string());
    const auto payload = ark::core::json::parse(R"({"key":"original"})");
    ARK_CHECK(payload.has_value());
    const auto future = root / "future.dat";
    const auto corrupt = root / "corrupt.dat";
    ARK_CHECK(save_versioned_document(future, "mod_storage.future", 2, *payload));
    ARK_CHECK(save_versioned_document(corrupt, "mod_storage.corrupt", 1, *payload));
    std::string corrupt_bytes;
    ARK_CHECK(read_file_bytes(corrupt, corrupt_bytes));
    const auto pos = corrupt_bytes.find("original");
    ARK_CHECK(pos != std::string::npos);
    corrupt_bytes[pos] = 'O';
    ARK_CHECK(atomic_write_file(corrupt, corrupt_bytes));

    for (const std::string_view id : {"future", "corrupt"}) {
        const auto path = storage.file_path_for(id);
        std::string original;
        ARK_CHECK(read_file_bytes(path, original));
        ARK_CHECK(!storage.save_mod(id));
        ARK_CHECK(!storage.load_mod(id));
        ARK_CHECK(!storage.get_string(id, "key"));
        ARK_CHECK(!storage.set_string(id, "key", "replacement"));
        ARK_CHECK(!storage.save_mod(id));
        ARK_CHECK(storage.save_all());
        std::string after;
        ARK_CHECK(read_file_bytes(path, after));
        ARK_CHECK(after == original);
    }

    const auto unreadable = root / "unreadable.dat";
    ARK_CHECK(atomic_write_file(unreadable / "keep.txt", "keep"));
    const auto document = load_versioned_document(unreadable, "mod_storage.unreadable", 1);
    ARK_CHECK(document.status == DocumentLoadStatus::IoError);
    ARK_CHECK(!storage.load_mod("unreadable"));
    ARK_CHECK(!storage.set_string("unreadable", "key", "replacement"));
    ARK_CHECK(!storage.save_mod("unreadable"));
    ARK_CHECK(fs::is_regular_file(unreadable / "keep.txt"));

    const auto legacy = root / "legacy.dat";
    ARK_CHECK(atomic_write_file(legacy, "key=legacy\\nvalue\r\n"));
    ARK_CHECK(storage.load_mod("legacy"));
    ARK_CHECK(storage.get_string("legacy", "key") == "legacy\nvalue");
    ARK_CHECK(storage.save_mod("legacy"));
    ARK_CHECK(load_versioned_document(legacy, "mod_storage.legacy", 1).ok());
    ARK_CHECK(storage.load_mod("new"));
    ARK_CHECK(storage.set_string("new", "key", "created"));
    ARK_CHECK(storage.save_all());
    ModStorageService reopened(root.generic_string());
    ARK_CHECK(reopened.get_string("new", "key") == "created");

    ARK_CHECK(storage.clear_mod("future"));
    ARK_CHECK(storage.load_mod("future"));
    ARK_CHECK(storage.list_entries("future").empty());
    fs::remove_all(root, ec);
}

void test_mod_storage_private_file_commit() {
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    const auto root = fs::temp_directory_path() / "ark_storage_private_file_commit";
    std::error_code ec;
    fs::remove_all(root, ec);
    ModStorageService storage(root.generic_string());
    constexpr auto owner = "demo.storage";
    constexpr auto filename = "state.bin";
    ARK_CHECK(storage.write_file(owner, filename, "old"));
    ARK_CHECK(storage.write_file(owner, filename, "new"));
    ARK_CHECK(storage.read_file(owner, filename) == "new");

    ARK_CHECK(storage.write_file(owner, "directory/keep.txt", "keep"));
    std::string error;
    ARK_CHECK(!storage.write_file(owner, "directory", "discard", &error));
    ARK_CHECK(!error.empty());
    ARK_CHECK(storage.read_file(owner, "directory/keep.txt") == "keep");

    const std::string first(256 * 1024, 'a');
    const std::string second(256 * 1024, 'b');
    bool first_written = false;
    bool second_written = false;
    std::thread first_writer([&] { first_written = storage.write_file(owner, filename, first); });
    std::thread second_writer([&] { second_written = storage.write_file(owner, filename, second); });
    first_writer.join();
    second_writer.join();
    ARK_CHECK(first_written && second_written);
    const auto saved = storage.read_file(owner, filename);
    ARK_CHECK(saved == first || saved == second);
    fs::remove_all(root, ec);
}

void test_crash_breadcrumb_nesting_sanitization_and_slot_reclamation() {
    using namespace ark::core;

    // 1. Async-signal-safe CrashBreadcrumb stack, nesting, sanitization, overflow & thread isolation
    CrashBreadcrumb::reset_for_testing();
    ARK_CHECK(!CrashBreadcrumb::current_thread_snapshot().valid);
    {
        CrashBreadcrumb::Scope outer("mod.outer", "lua.load");
        auto s1 = CrashBreadcrumb::current_thread_snapshot();
        ARK_CHECK(s1.valid && std::string_view(s1.mod_id) == "mod.outer" &&
                  std::string_view(s1.phase) == "lua.load" && s1.depth == 1);
        {
            CrashBreadcrumb::Scope inner("mod.inner\nbad", "lua.on_frame");
            auto s2 = CrashBreadcrumb::current_thread_snapshot();
            ARK_CHECK(s2.valid && std::string_view(s2.mod_id) == "mod.inner bad" &&
                      std::string_view(s2.phase) == "lua.on_frame" && s2.depth == 2);

            // Verify another thread does not clobber main thread's breadcrumb
            bool other_ok = false;
            std::thread worker([&]() {
                CrashBreadcrumb::Scope w("mod.worker", "modbus.event");
                auto ws = CrashBreadcrumb::current_thread_snapshot();
                other_ok = ws.valid && std::string_view(ws.mod_id) == "mod.worker" && ws.depth == 1;
            });
            worker.join();
            ARK_CHECK(other_ok);

            char report[256]{};
            const size_t n = CrashBreadcrumb::format_crash_report(11, report, sizeof(report));
            ARK_CHECK(n > 0);
            const std::string rep(report, n);
            ARK_CHECK(rep.find("ARKCRASH1\n") == 0);
            ARK_CHECK(rep.find("mod_id=mod.inner bad\n") != std::string::npos);
            ARK_CHECK(rep.find("phase=lua.on_frame\n") != std::string::npos);
            ARK_CHECK(rep.find("signal=11\n") != std::string::npos);
        }
        auto s3 = CrashBreadcrumb::current_thread_snapshot();
        ARK_CHECK(s3.valid && std::string_view(s3.mod_id) == "mod.outer" && s3.depth == 1);

        // Overflow beyond kMaxDepth must balance cleanly on pop
        for (size_t i = 0; i < CrashBreadcrumb::kMaxDepth + 4; ++i) {
            CrashBreadcrumb::push("mod.deep", "deep.phase");
        }
        for (size_t i = 0; i < CrashBreadcrumb::kMaxDepth + 4; ++i) {
            CrashBreadcrumb::pop();
        }
        auto s4 = CrashBreadcrumb::current_thread_snapshot();
        ARK_CHECK(s4.valid && std::string_view(s4.mod_id) == "mod.outer" && s4.depth == 1);
    }
    ARK_CHECK(!CrashBreadcrumb::current_thread_snapshot().valid);

    // 1b. High-contention slot reclamation stress test (> kMaxThreads concurrent threads)
    {
        CrashBreadcrumb::reset_for_testing();
        constexpr int kThreads = 24;
        constexpr int kIters = 400;
        std::atomic<int> failures{0};
        std::atomic<bool> start_flag{false};
        std::vector<std::thread> workers;
        workers.reserve(kThreads);
        for (int t = 0; t < kThreads; ++t) {
            workers.emplace_back([&, t]() {
                const std::string outer_id = "mod.stress." + std::to_string(t);
                const std::string inner_id = "mod.inner." + std::to_string(t);
                while (!start_flag.load(std::memory_order_acquire)) {
                    std::this_thread::yield();
                }
                for (int i = 0; i < kIters; ++i) {
                    {
                        CrashBreadcrumb::Scope outer(outer_id, "outer");
                        const auto s1 = CrashBreadcrumb::current_thread_snapshot();
                        if (s1.valid && (std::string_view(s1.mod_id) != outer_id || s1.depth != 1u)) {
                            failures.fetch_add(1, std::memory_order_relaxed);
                        }
                        {
                            CrashBreadcrumb::Scope inner(inner_id, "inner");
                            const auto s2 = CrashBreadcrumb::current_thread_snapshot();
                            const uint32_t expected_depth = s1.valid ? 2u : 1u;
                            if (s1.valid && !s2.valid) {
                                failures.fetch_add(1, std::memory_order_relaxed);
                            }
                            if (s2.valid && (std::string_view(s2.mod_id) != inner_id || s2.depth != expected_depth)) {
                                failures.fetch_add(1, std::memory_order_relaxed);
                            }
                        }
                        const auto s3 = CrashBreadcrumb::current_thread_snapshot();
                        if (s1.valid) {
                            if (!s3.valid || std::string_view(s3.mod_id) != outer_id || s3.depth != 1u) {
                                failures.fetch_add(1, std::memory_order_relaxed);
                            }
                        } else if (s3.valid) {
                            failures.fetch_add(1, std::memory_order_relaxed);
                        }
                    }
                    if (CrashBreadcrumb::current_thread_snapshot().valid) {
                        failures.fetch_add(1, std::memory_order_relaxed);
                    }
                }
            });
        }
        start_flag.store(true, std::memory_order_release);
        for (auto& w : workers) w.join();
        ARK_CHECK(failures.load() == 0);

        // All kMaxThreads slots must be cleanly reclaimable with zero stuck depth after contention.
        std::atomic<int> active_ready{0};
        std::atomic<bool> release_flag{false};
        std::atomic<int> exact_ok{0};
        std::vector<std::thread> exact_workers;
        exact_workers.reserve(CrashBreadcrumb::kMaxThreads);
        for (size_t t = 0; t < CrashBreadcrumb::kMaxThreads; ++t) {
            exact_workers.emplace_back([&, t]() {
                const std::string mid = "mod.exact." + std::to_string(t);
                CrashBreadcrumb::Scope scope(mid, "exact");
                const auto snap = CrashBreadcrumb::current_thread_snapshot();
                if (snap.valid && std::string_view(snap.mod_id) == mid && snap.depth == 1u) {
                    exact_ok.fetch_add(1, std::memory_order_relaxed);
                }
                active_ready.fetch_add(1, std::memory_order_release);
                while (!release_flag.load(std::memory_order_acquire)) {
                    std::this_thread::yield();
                }
            });
        }
        while (active_ready.load(std::memory_order_acquire) < static_cast<int>(CrashBreadcrumb::kMaxThreads)) {
            std::this_thread::yield();
        }
        release_flag.store(true, std::memory_order_release);
        for (auto& w : exact_workers) w.join();
        ARK_CHECK(exact_ok.load() == static_cast<int>(CrashBreadcrumb::kMaxThreads));
    }

    CrashBreadcrumb::reset_for_testing();
}

void test_crash_guard_targeted_quarantine_and_safe_mode_escalation() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    CrashBreadcrumb::reset_for_testing();

    // CrashGuard targeted single-mod quarantine via ARKCRASH1 (without needlessly triggering Safe Mode)
    const fs::path tmp = fs::temp_directory_path() / "ark_test_m8_9_attribution";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);

    // 2a. Post-boot gameplay crash attributed via CrashBreadcrumb::format_crash_report
    {
        CrashGuard cg(tmp.generic_string());
        auto st = cg.begin_boot();
        ARK_CHECK(!st.safe_mode);
        cg.mark_boot_stable();

        CrashBreadcrumb::Scope culprit_scope("mod.crashy_hud", "lua.on_frame");
        char report[256]{};
        const size_t n = CrashBreadcrumb::format_crash_report(11, report, sizeof(report));
        std::ofstream ofs(cg.crash_marker_path(), std::ios::binary | std::ios::trunc);
        ofs.write(report, static_cast<std::streamsize>(n));
    }
    {
        CrashGuard cg(tmp.generic_string());
        const auto st = cg.begin_boot();
        ARK_CHECK(!st.safe_mode);
        ARK_CHECK(st.consecutive_crashes == 0);
        ARK_CHECK(st.targeted_quarantine_applied);
        ARK_CHECK(st.last_culprit_mod == "mod.crashy_hud");
        ARK_CHECK(st.last_crash_phase == "lua.on_frame");
        ARK_CHECK(st.last_crash_signal == 11);
        ARK_CHECK(cg.is_quarantined("mod.crashy_hud"));
        const auto info = cg.quarantine_info("mod.crashy_hud");
        ARK_CHECK(info.has_value() && info->reason.find("lua.on_frame") != std::string::npos);
        cg.mark_boot_stable();
    }

    // 2b. Two back-to-back attributed boot crashes from DISTINCT mods isolate both without global Safe Mode
    {
        CrashGuard cg(tmp.generic_string());
        (void)cg.begin_boot();
        CrashBreadcrumb::Scope bc("mod.boot_bad_1", "native.init");
        char report[256]{};
        const size_t n = CrashBreadcrumb::format_crash_report(6, report, sizeof(report));
        std::ofstream ofs(cg.crash_marker_path(), std::ios::binary | std::ios::trunc);
        ofs.write(report, static_cast<std::streamsize>(n));
    }
    {
        CrashGuard cg(tmp.generic_string());
        const auto st1 = cg.begin_boot();
        ARK_CHECK(!st1.safe_mode && st1.targeted_quarantine_applied && cg.is_quarantined("mod.boot_bad_1"));
        // Second distinct mod crashes during this boot
        CrashBreadcrumb::Scope bc("mod.boot_bad_2", "boot.load_lua");
        char report[256]{};
        const size_t n = CrashBreadcrumb::format_crash_report(11, report, sizeof(report));
        std::ofstream ofs(cg.crash_marker_path(), std::ios::binary | std::ios::trunc);
        ofs.write(report, static_cast<std::streamsize>(n));
    }
    {
        CrashGuard cg(tmp.generic_string());
        const auto st2 = cg.begin_boot();
        ARK_CHECK(!st2.safe_mode);
        ARK_CHECK(st2.targeted_quarantine_applied);
        ARK_CHECK(cg.is_quarantined("mod.boot_bad_1"));
        ARK_CHECK(cg.is_quarantined("mod.boot_bad_2"));
        // Now simulate an UNATTRIBUTED host crash -> must escalate into Safe Mode!
        char report[256]{};
        const size_t n = CrashBreadcrumb::format_crash_report(11, report, sizeof(report));
        std::ofstream ofs(cg.crash_marker_path(), std::ios::binary | std::ios::trunc);
        ofs.write(report, static_cast<std::streamsize>(n));
    }
    {
        CrashGuard cg(tmp.generic_string());
        const auto st3 = cg.begin_boot();
        ARK_CHECK(st3.safe_mode);
        ARK_CHECK(!st3.targeted_quarantine_applied);
        ARK_CHECK(st3.last_culprit_mod.empty());
        ARK_CHECK(!cg.is_quarantined("native_signal_crash"));
        cg.exit_safe_mode();
        cg.mark_boot_stable();
    }

    CrashBreadcrumb::reset_for_testing();
    fs::remove_all(tmp, ec);
}

void test_lua_per_mod_resource_accounting_and_manager_metrics() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    const fs::path tmp = fs::temp_directory_path() / "ark_test_lua_mod_metrics";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);

    // LuaScriptHost per-mod resource accounting (timing, alloc delta, nested callbacks, errors & Lua API)
    {
        CrashGuard cg(tmp.generic_string());
        (void)cg.begin_boot();
        ARK_CHECK(cg.record_mod_error("mod.quarantined_demo", "fatal load fault", true));
        ModBus bus;
        ScriptHostConfig cfg;
        cfg.mod_bus = &bus;
        LuaScriptHost host(std::move(cfg));
        lua_bind::register_root(host);
        lua_bind::register_events(host);
        lua_bind::register_json(host);
        lua_bind::register_manager(host);
        host.set_manager_bindings(nullptr, &cg);

        std::string err;
        ARK_CHECK(host.execute_script(
            "mod.heavy", 10,
            R"lua(
                local stash = {}
                ark.events.on_frame(function(dt)
                    local t = {}
                    for i = 1, 200 do
                        t[i] = string.rep("x", 32) .. tostring(i)
                    end
                    stash[#stash + 1] = t
                end)
                assert(ark.dispatch.register("mod.heavy:ping", function(payload)
                    local tmp = {}
                    for i = 1, 100 do tmp[i] = tostring(payload) .. tostring(i) end
                    return { n = #tmp }
                end))
            )lua",
            &err));

        ARK_CHECK(host.execute_script(
            "mod.light", 10,
            R"lua(
                local count = 0
                ark.events.on_frame(function(dt)
                    count = count + 1
                    if count == 1 then
                        ark.dispatch.call("mod.heavy:ping", "hello")
                    end
                end)
            )lua",
            &err));

        ARK_CHECK(host.execute_script(
            "mod.faulty", 10,
            R"lua(
                ark.events.on_frame(function(dt)
                    error("intentional m89 fault")
                end)
            )lua",
            &err));

        for (int i = 0; i < 5; ++i) {
            host.dispatch_frame(0.016f);
        }

        const auto heavy = host.mod_metrics("mod.heavy");
        const auto light = host.mod_metrics("mod.light");
        const auto faulty = host.mod_metrics("mod.faulty");
        ARK_CHECK(heavy.has_value() && light.has_value() && faulty.has_value());
        // mod.heavy: 1 load + 5 on_frame + 1 nested mod event = 7 calls
        ARK_CHECK(heavy->callback_count == 7);
        ARK_CHECK(heavy->frame_callback_count == 5);
        ARK_CHECK(heavy->error_count == 0);
        ARK_CHECK(heavy->total_alloc_bytes > light->total_alloc_bytes);
        ARK_CHECK(heavy->net_alloc_bytes > 0);
        ARK_CHECK(heavy->last_phase == "lua.on_frame");

        // mod.light: 1 load + 5 on_frame = 6 calls
        ARK_CHECK(light->callback_count == 6);
        ARK_CHECK(light->frame_callback_count == 5);
        ARK_CHECK(light->error_count == 0);

        // mod.faulty: 1 load + 5 failing frames
        ARK_CHECK(faulty->frame_callback_count == 5);
        ARK_CHECK(faulty->error_count == 5);

        // Verify Lua ark.manager.mod_metrics(), crash_status(), and reset_mod_metrics()
        ARK_CHECK(host.execute_script(
            "mod.inspector", 10,
            R"lua(
                local all = ark.manager.mod_metrics()
                assert(type(all) == "table" and #all >= 3, "expected >=3 mod metrics")
                local h = ark.manager.mod_metrics("mod.heavy")
                assert(h ~= nil and h.frame_callback_count == 5 and h.total_alloc_bytes > 0)
                local cs = ark.manager.crash_status()
                assert(type(cs) == "table" and cs.safe_mode == false and cs.quarantined_count == 1)
                assert(ark.manager.reset_mod_metrics("mod.faulty") == true)
                assert(ark.manager.mod_metrics("mod.faulty") == nil)
            )lua",
            &err));
        ARK_CHECK(!host.mod_metrics("mod.faulty").has_value());
    }

    CrashBreadcrumb::reset_for_testing();
    fs::remove_all(tmp, ec);
}

void test_lua_script_host_component_decomposition() {
    using namespace ark::core;
    using namespace ark::runtime;

    // 1. Standalone LuaScriptHost (zero domain services / zero TestLuaHost) tests
    //    domain-free LuaEventDispatcher payload pushers + safe fallbacks.
    {
        ScriptHostConfig cfg{};
        cfg.build_id = "test-m106";
        LuaScriptHost standalone(cfg);
        lua_bind::register_root(standalone);
        lua_bind::register_events(standalone);

        std::string err;
        ARK_CHECK(standalone.execute_script(
            "mod.ev", 10,
            R"lua(
                _G.note_hits = 0
                _G.last_judge = -1
                _G.frame_hits = 0
                _G.last_paused = true
                _G.last_custom_tag = ""
                ark.events.on_note_judged(function(j, el, stats, ev)
                    _G.note_hits = _G.note_hits + 1
                    _G.last_judge = j
                    assert(type(stats) == "table" and type(ev) == "table")
                end)
                ark.events.on_frame(function(dt, state)
                    _G.frame_hits = _G.frame_hits + 1
                    _G.last_paused = state.paused
                    _G.last_custom_tag = state.custom_tag or ""
                end)
            )lua",
            &err));

        // Fallback dispatch when no domain pusher is registered must still invoke cleanly
        ARK_CHECK(standalone.dispatch_event_payload(idl::LuaEventSlot::NoteJudged, nullptr));
        standalone.dispatch_frame(0.016f);
        auto r0 = standalone.eval_repl("mod.ev", "note_hits .. ':' .. frame_hits .. ':' .. tostring(last_paused)");
        ARK_CHECK(r0.ok && r0.result == "1:1:false");

        // Register domain-free erased payload pushers and verify typed dispatch
        struct CustomNotePayload { int judge; int el; };
        standalone.set_event_payload_pusher(
            idl::LuaEventSlot::NoteJudged,
            [](lua_State* L, const void* raw) {
                const auto* p = static_cast<const CustomNotePayload*>(raw);
                lua_pushinteger(L, p ? p->judge : 0);
                lua_pushinteger(L, p ? p->el : 0);
                lua_newtable(L);
                lua_newtable(L);
            });
        standalone.set_event_payload_pusher(
            idl::LuaEventSlot::FrameTick,
            [](lua_State* L, const void* raw) {
                const float dt = raw ? *static_cast<const float*>(raw) : 0.0f;
                lua_pushnumber(L, dt);
                lua_newtable(L);
                lua_pushboolean(L, 1);
                lua_setfield(L, -2, "paused");
                lua_pushliteral(L, "m106_ok");
                lua_setfield(L, -2, "custom_tag");
            });

        const CustomNotePayload np{2, 1};
        ARK_CHECK(standalone.dispatch_event_payload(idl::LuaEventSlot::NoteJudged, &np));
        standalone.dispatch_frame(0.016f);

        auto r1 = standalone.eval_repl("mod.ev", "last_judge");
        auto r2 = standalone.eval_repl("mod.ev", "tostring(last_paused) .. ':' .. last_custom_tag");
        ARK_CHECK(r1.ok && r1.result == "2");
        ARK_CHECK(r2.ok && r2.result == "true:m106_ok");
    }

    // 2. Full LuaScriptHost component integration: LuaSceneRegistry, LuaModInteropRegistry,
    //    LuaDebugSession, LuaSandboxEnv & LuaVmCore lifecycle isolation.
    {
        ModBus bus;
        ark::tests::TestLuaBindings bindings{};
        bindings.mod_bus = &bus;
        ark::tests::TestLuaHost lua(bindings);

        // Scene stack & custom scene encapsulation via LuaSceneRegistry
        lua.dispatch_scene_enter("MainMenuScene", 101);
        lua.dispatch_scene_enter("GameScene", 202);
        ARK_CHECK(lua.scenes().top_primary_scene().has_value());
        ARK_CHECK(lua.scenes().top_primary_scene()->first == "GameScene");
        ARK_CHECK(lua.scenes().latest_root_for_role("MainMenu") == 101);
        ARK_CHECK(lua.scenes().latest_role_for_root(202) == "GameScene");

        std::string err;
        ARK_CHECK(lua.execute_script(
            "mod.owner_a", 10,
            R"lua(
                local tid = ark.scenes.register_type("overlay", {
                    description = "M10.6 test overlay",
                    objects = { Panel = { label = "init" } },
                    on_update = function(self, dt)
                        self.Panel.label = "ticked"
                    end
                })
                assert(tid == "mod.owner_a:overlay")
                local sc = ark.scenes.open("overlay")
                assert(sc ~= nil and sc.valid == true and sc.Panel.label == "init")
                assert(ark.dispatch.register("mod.owner_a:ping", function(req)
                    _G.last_msg = "mod.owner_b:" .. tostring(req.msg)
                    return "pong"
                end))
            )lua",
            &err));

        ARK_CHECK(lua.scenes().has_custom_type("mod.owner_a:overlay"));
        ARK_CHECK(lua.scenes().latest_active_custom_root("mod.owner_a:overlay").has_value());

        lua.dispatch_frame(0.016f);
        auto lbl = lua.eval_repl("mod.owner_a", "ark.scenes.current().Panel.label");
        ARK_CHECK(lbl.ok && lbl.result == "ticked");

        // Mod B consumes Mod A's dispatch RPC endpoint and registers its own
        ARK_CHECK(lua.execute_script(
            "mod.owner_b", 20,
            R"lua(
                assert(ark.dispatch.call("mod.owner_a:ping", { msg = "hello" }) == "pong")
                assert(ark.dispatch.register("mod.owner_b:keep", function() return 7 end))
            )lua",
            &err));
        auto msg = lua.eval_repl("mod.owner_a", "last_msg");
        ARK_CHECK(msg.ok && msg.result == "mod.owner_b:hello");

        // DAP breakpoint + LuaVmCore active mod attribution via LuaDebugSession
        int stop_hits = 0;
        std::string stop_mod;
        lua.set_debug_stop_callback([&](const LuaScriptHost::LuaDebugStopEvent& ev) {
            ++stop_hits;
            stop_mod = ev.mod_id;
        });
        const auto bps = lua.set_debug_breakpoints("mod.dbg", {2});
        ARK_CHECK(bps.size() == 1 && bps[0] == 2);
        ARK_CHECK(lua.execute_script(
            "mod.dbg", 15,
            "local x = 10\nlocal y = x + 32\n_G.dbg_out = y\n",
            &err));
        ARK_CHECK(stop_hits >= 1 && stop_mod == "mod.dbg");
        ARK_CHECK(lua.last_debug_stop().has_value() && lua.last_debug_stop()->line == 2);
        ARK_CHECK(lua.vm().memory_bytes() > 0);
        ARK_CHECK(lua.mod_metrics("mod.dbg").has_value());

        // Pruning mod.owner_a cleans up its scenes & dispatch endpoints while keeping mod.owner_b intact!
        lua.remove_callbacks_for_mod("mod.owner_a");
        ARK_CHECK(!lua.scenes().has_custom_type("mod.owner_a:overlay"));
        ARK_CHECK(!lua.scenes().latest_active_custom_root("mod.owner_a:overlay").has_value());
        ARK_CHECK(lua.execute_script(
            "mod.owner_b", 20,
            R"lua(
                local r, derr = ark.dispatch.call("mod.owner_a:ping", { msg = "x" })
                assert(r == nil and derr == "handler_not_found")
                assert(ark.dispatch.call("mod.owner_b:keep", {}) == 7)
            )lua",
            &err));

        // reset_vm() preserves configured breakpoints while clearing active state & rotating token
        const auto old_tok = lua.vm_token();
        lua.reset_vm();
        ARK_CHECK(lua.vm_token() != old_tok);
        ARK_CHECK(!lua.last_debug_stop().has_value());
        ARK_CHECK(lua.list_debug_breakpoints().count("mod.dbg") == 1);
        std::string resp;
        ARK_CHECK(bus.call_dispatch("mod.owner_b:keep", 0, "{}", resp) == ARK_DISPATCH_NOT_FOUND);
        ARK_CHECK(lua.mod_env_count() == 0);
    }
}

void test_fine_grained_sandbox_policy_and_server_detection() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    // 1. Official vs. Community server URL classification (domain-suffix safe)
    ARK_CHECK(NetService::is_official_url("https://arcapi-v4.lowiro.com/latte/28/score/song"));
    ARK_CHECK(NetService::is_official_url("https://lowiro.com/api"));
    ARK_CHECK(NetService::is_official_url("https://auth-v2.lowiro.com/token"));
    ARK_CHECK(!NetService::is_official_url("https://community.charts.example/api"));
    ARK_CHECK(!NetService::is_official_url("https://lowiro.com.evil.test/api"));
    ARK_CHECK(!NetService::is_official_url("http://192.168.1.50:8080/api"));

    // 2. Exhaustive sandbox policy matrix across HACK / FUN / FIX / HELP / VIS and runtime EDIT override
    auto check_policy = [](ModCategory cat, bool decl_sb, bool official, bool high_risk_edit,
                           std::string_view exp_disp, bool exp_sb, bool exp_warn) {
        ModManifest m{};
        m.id = "policy.test";
        m.mod_type = cat;
        m.declared_sandbox = decl_sb;
        const auto res = m.evaluate_sandbox_policy(official, high_risk_edit);
        ARK_CHECK(ModManifest::mod_category_code(res.display_type) == exp_disp);
        ARK_CHECK(res.sandbox_enforced == exp_sb);
        ARK_CHECK(res.risk_warning == exp_warn);
    };

    // HACK: forced sandbox on BOTH official and community regardless of declared switch
    check_policy(ModCategory::Hack, false, true,  false, "HACK", true,  true);
    check_policy(ModCategory::Hack, true,  true,  false, "HACK", true,  true);
    check_policy(ModCategory::Hack, false, false, false, "HACK", true,  false);
    check_policy(ModCategory::Hack, true,  false, false, "HACK", true,  false);

    // FUN / FIX / HELP: honor declared sandbox; risk warning on official ONLY
    for (const ModCategory cat : {ModCategory::Fun, ModCategory::Fix, ModCategory::Help}) {
        const std::string_view code = ModManifest::mod_category_code(cat);
        check_policy(cat, false, true,  false, code, false, true);
        check_policy(cat, true,  true,  false, code, true,  true);
        check_policy(cat, false, false, false, code, false, false);
        check_policy(cat, true,  false, false, code, true,  false);
    }

    // VIS: honor declared sandbox; NO risk warning on official OR community
    check_policy(ModCategory::Vis, false, true,  false, "VIS", false, false);
    check_policy(ModCategory::Vis, true,  true,  false, "VIS", true,  false);
    check_policy(ModCategory::Vis, false, false, false, "VIS", false, false);
    check_policy(ModCategory::Vis, true,  false, false, "VIS", true,  false);

    // High-risk EDIT escalation (judgement / upload packet modification):
    // Always displayed as EDIT; forced sandbox on official; honors declared sandbox on community WITH risk warning
    check_policy(ModCategory::Vis,  false, true,  true, "EDIT", true,  true);
    check_policy(ModCategory::Vis,  false, false, true, "EDIT", false, true);
    check_policy(ModCategory::Vis,  true,  false, true, "EDIT", true,  true);
    check_policy(ModCategory::Fun,  false, true,  true, "EDIT", true,  true);
    check_policy(ModCategory::Fun,  false, false, true, "EDIT", false, true);
    check_policy(ModCategory::Hack, false, false, true, "EDIT", true,  true);

    // 3. Manifest parsing for type / boolean sandbox / native_entry + invalid type rejection
    {
        std::string err;
        const auto parsed = ModScanner::parse_manifest_json(
            R"({"id":"demo.hybrid","name":"Hybrid","version":"1.0.0","type":"FIX","sandbox":false,"native_entry":"libdemo.so","entry_script":"main.lua"})",
            "/tmp/demo", &err);
        ARK_CHECK(parsed.has_value());
        ARK_CHECK(parsed->manifest.effective_declared_category() == ModCategory::Fix);
        ARK_CHECK(!parsed->manifest.effective_declared_sandbox());
        ARK_CHECK(parsed->manifest.native_entry == "/tmp/demo/libdemo.so");
        ARK_CHECK(parsed->manifest.entry_script == "/tmp/demo/main.lua");
        ARK_CHECK(parsed->manifest.is_hybrid_mod());

        const auto bad = ModScanner::parse_manifest_json(
            R"({"id":"demo.bad","name":"Bad","version":"1.0.0","type":"INVALID_TYPE","sandbox":true,"entry_script":"main.lua"})",
            "/tmp/bad", &err);
        ARK_CHECK(!bad.has_value());
    }

    // 4. End-to-end RuntimeHost: live server URL switching + runtime EDIT escalation via HookArbitration & AdvancedInput
    const fs::path tmp = fs::temp_directory_path() /
                         ("ark_sandbox_policy_test_" +
                          std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code ec;
    fs::remove_all(tmp, ec);
    const fs::path mods_dir = tmp / "mods";
    fs::create_directories(mods_dir, ec);

    auto write_file = [](const fs::path& p, const std::string& content) {
        std::error_code wec;
        fs::create_directories(p.parent_path(), wec);
        std::ofstream ofs(p, std::ios::binary);
        ofs << content;
    };

    write_file(mods_dir / "demo.vis" / "mod.json",
               R"({"id":"demo.vis","name":"Vis Skin","version":"1.0.0","type":"VIS","sandbox":false,"entry_script":"main.lua"})");
    write_file(mods_dir / "demo.vis" / "main.lua", "-- visual mod\n");

    write_file(mods_dir / "demo.fun" / "mod.json",
               R"({"id":"demo.fun","name":"Fun Helper","version":"1.0.0","type":"FUN","sandbox":false,"entry_script":"main.lua"})");
    write_file(mods_dir / "demo.fun" / "main.lua", "-- fun mod\n");

    write_file(mods_dir / "demo.hack" / "mod.json",
               R"({"id":"demo.hack","name":"Cheat Tool","version":"1.0.0","type":"HACK","sandbox":false,"entry_script":"main.lua"})");
    write_file(mods_dir / "demo.hack" / "main.lua", "-- hack mod\n");

    {
        RuntimeHostConfig cfg;
        cfg.platform = "host-test";
        cfg.base_files_dir = tmp.generic_string();
        cfg.auto_provision_builtin_manager = false;
        cfg.image = std::make_unique<DummyBinaryImage>();
        cfg.hook_backend = std::make_unique<WritableVTableHookBackend>();
        cfg.logger = std::make_unique<ConsoleLogger>();
        cfg.storage = std::make_unique<TempDirectoryStorage>(tmp);
        cfg.create_node_ops = [](const IBinaryImage&, ILogger*, const RttiResolver*) {
            return std::make_unique<MockNodeOps>();
        };

        RuntimeHost host;
        const auto s = host.start(std::move(cfg));
        ARK_CHECK(host.is_started() && s.error.empty());

        auto* mgr = host.hot_reload();
        auto* net = host.module_registry().service<NetService>();
        auto* hooks = host.module_registry().service<HookArbitrationService>();
        auto* input = host.module_registry().service<AdvancedInputService>();
        ARK_CHECK(mgr && net && hooks && input);

        auto find_mod = [&](std::string_view id) -> std::optional<ModRuntimeState> {
            for (const auto& m : mgr->list_mods()) {
                if (m.id == id) return m;
            }
            return std::nullopt;
        };

        // Default is official server (lowiro.com)
        ARK_CHECK(mgr->server_environment().is_official);
        const auto vis0 = find_mod("demo.vis");
        const auto fun0 = find_mod("demo.fun");
        const auto hack0 = find_mod("demo.hack");
        ARK_CHECK(vis0 && vis0->display_type == "VIS" && !vis0->sandbox_enforced && !vis0->risk_warning);
        ARK_CHECK(fun0 && fun0->display_type == "FUN" && !fun0->sandbox_enforced && fun0->risk_warning);
        ARK_CHECK(hack0 && hack0->display_type == "HACK" && hack0->sandbox_enforced && hack0->risk_warning);

        // Runtime high-risk escalation: demo.vis modifies upload packet hook; demo.fun enables autoplay
        std::string hook_err;
        const auto hh = hooks->add_modifier(
            "ark:net.http_request", "demo.vis", 0,
            [](HookPayload&) { return true; }, &hook_err);
        ARK_CHECK(hh != kInvalidHookHandle);
        input->set_autoplay("demo.fun", true);

        const auto vis1 = find_mod("demo.vis");
        const auto fun1 = find_mod("demo.fun");
        ARK_CHECK(vis1 && vis1->high_risk_edit && vis1->display_type == "EDIT" &&
                  vis1->sandbox_enforced && vis1->risk_warning);
        ARK_CHECK(fun1 && fun1->high_risk_edit && fun1->display_type == "EDIT" &&
                  fun1->sandbox_enforced && fun1->risk_warning);

        // Observe non-lowiro.com actual connected URL -> automatically switches to community server mode!
        net->observe_connected_server_url("https://community.arc-charts.example/v1/compose");
        ARK_CHECK(!mgr->server_environment().is_official);
        ARK_CHECK(mgr->server_environment().connected_url == "https://community.arc-charts.example/v1/compose");

        const auto vis2 = find_mod("demo.vis");
        const auto hack2 = find_mod("demo.hack");
        // EDIT mod on community keeps display_type=EDIT + risk_warning=true, honors declared sandbox=false
        ARK_CHECK(vis2 && vis2->display_type == "EDIT" && !vis2->sandbox_enforced && vis2->risk_warning);
        // HACK mod on community STILL enforces sandbox=true!
        ARK_CHECK(hack2 && hack2->display_type == "HACK" && hack2->sandbox_enforced && !hack2->risk_warning);

        // Verify Lua ark.manager.server_info() and ark.manager.list_mods() expose all fields accurately
        std::string lua_err;
        ARK_CHECK(host.lua_host()->execute_script("demo.vis", 0, R"LUA(
            local info = ark.manager.server_info()
            assert(info.is_official == false)
            assert(info.connected_url == "https://community.arc-charts.example/v1/compose")
            local found = {}
            for _, m in ipairs(ark.manager.list_mods()) do found[m.id] = m end
            assert(found["demo.vis"].declared_type == "VIS")
            assert(found["demo.vis"].display_type == "EDIT")
            assert(found["demo.vis"].high_risk_edit == true)
            assert(found["demo.vis"].sandbox_enforced == false)
            assert(found["demo.vis"].risk_warning == true)
            assert(found["demo.hack"].sandbox_enforced == true)
        )LUA", &lua_err));

        // Switch back to official lowiro.com URL -> EDIT immediately re-enforces sandbox!
        net->observe_connected_server_url("https://arcapi-v4.lowiro.com/latte/28/score/song");
        ARK_CHECK(mgr->server_environment().is_official);
        const auto vis3 = find_mod("demo.vis");
        ARK_CHECK(vis3 && vis3->display_type == "EDIT" && vis3->sandbox_enforced && vis3->risk_warning);

        host.shutdown();
    }

    fs::remove_all(tmp, ec);
}

void test_lua_vm_budget_and_retirement() {
    runtime::LuaScriptHost host;
    std::string error;
    ARK_CHECK(host.execute_script("ark.mod_manager", 0, "system_value = 41", &error));
    ARK_CHECK(host.execute_script("a", 0, "value = 3", &error));
    ARK_CHECK(host.execute_script("b", 0, "value = 9", &error));
    std::weak_ptr<runtime::LuaVmToken> user_token;
    {
        std::lock_guard lock(host.vm_mutex());
        runtime::LuaScriptHost::ScopedVm a(host, "a");
        user_token = host.vm_token();
        runtime::LuaScriptHost::ScopedVm b(host, "b");
        ARK_CHECK(a.state() && b.state() && a.state() != b.state());
        ARK_CHECK(host.vm_token() != user_token.lock());
    }
    ARK_CHECK(!host.execute_script("a", 0, "too_big = string.rep('x', 17 * 1024 * 1024)", &error));
    ARK_CHECK(error.find("memory") != std::string::npos);
    host.remove_callbacks_for_mod("a");
    ARK_CHECK(user_token.expired());
    ARK_CHECK(host.execute_script("b", 0, "assert(value == 9)", &error));
    ARK_CHECK(host.execute_script("ark.mod_manager", 0, "assert(system_value == 41)", &error));
    ARK_CHECK(host.execute_script("a", 0, "assert(value == nil)", &error));
    host.set_mod_memory_limit("a", 32);
    ARK_CHECK(host.execute_script("a", 0, "large = string.rep('x', 10 * 1024 * 1024)", &error));
}

namespace {
struct ReloadFixture {
    fs::path root = files::make_temp_dir("ark_reload");
    TestLuaHost lua;
    runtime::SettingsRegistry settings;
    std::vector<std::string> stopped;

    runtime::HotReloadConfig config() {
        runtime::HotReloadConfig cfg;
        cfg.base_files_dir = root.string();
        cfg.mods_root_dir = (root / "mods").string();
        cfg.state_file_path = (root / "mods_state.dat").string();
        cfg.script_engine = &lua;
        cfg.on_mod_discovered = [this](const auto& mf) { settings.sync_declarative_mod_settings(mf); };
        cfg.on_mod_unload = [this](auto id) {
            stopped.emplace_back(id);
            settings.unregister_mod(id);
        };
        return cfg;
    }

    void write(const std::string& id, int version, const std::string& extra = "", const std::string& body = "ok = true") {
        const auto dir = root / "mods" / id;
        files::write_text_file(dir / "mod.json", "{\"id\":\"" + id + "\",\"version\":\"" +
            std::to_string(version) + ".0.0\",\"entry_script\":\"main.lua\"" + extra + "}");
        files::write_text_file(dir / "main.lua", body);
    }

    ~ReloadFixture() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};
} // namespace

void test_reload_uses_live_versions_and_quarantines_dependents() {
    ReloadFixture f;
    f.write("lib.base", 1);
    f.write("app.demo", 1, R"(,"dependencies":{"lib.base":"1.0.0"})");
    f.write("top.demo", 1, R"(,"dependencies":{"app.demo":"1.0.0"})");
    f.write("other.demo", 1, "", "marker = 42");
    runtime::HotReloadManager mgr(f.config());
    ARK_CHECK(mgr.load_initial_mods().loaded == 4);
    f.write("lib.base", 2);
    f.write("app.demo", 2, R"(,"dependencies":{"lib.base":"2.0.0"})");
    ARK_CHECK(!mgr.reload_mod("app.demo").ok);
    ARK_CHECK(f.stopped.empty());
    for (const auto& m : mgr.list_mods()) {
        ARK_CHECK(m.loaded && m.version == "1.0.0");
    }
    ARK_CHECK(mgr.rollback_and_quarantine("lib.base", "fixture"));
    const std::vector<std::string> expected{"top.demo", "app.demo", "lib.base"};
    ARK_CHECK(f.stopped == expected);
    ARK_CHECK(f.lua.mod_env_count() == 1);
    std::string error;
    ARK_CHECK(f.lua.execute_script("other.demo", 0, "assert(marker == 42)", &error));
}

void test_reload_applies_removed_dependency_settings_and_reports_failure() {
    ReloadFixture f;
    f.write("lib.base", 1);
    f.write("app.demo", 1, R"(,"dependencies":{"lib.base":"1.0.0"})");
    runtime::HotReloadManager mgr(f.config());
    ARK_CHECK(mgr.load_initial_mods().loaded == 2);
    f.write("app.demo", 2, R"(,"settings":{"hud":{"type":"bool","name":"HUD","default":true}})");
    ARK_CHECK(mgr.set_mod_enabled("lib.base", false));
    ARK_CHECK(f.settings.has_mod_config("app.demo"));
    for (const auto& m : mgr.list_mods()) {
        if (m.id == "app.demo") ARK_CHECK(m.loaded && m.version == "2.0.0");
        if (m.id == "lib.base") ARK_CHECK(!m.loaded);
    }
    ARK_CHECK(mgr.set_mod_enabled("app.demo", false));
    f.write("app.demo", 3, "", "error('fixture')");
    std::string error;
    ARK_CHECK(!mgr.set_mod_enabled("app.demo", true, &error));
    ARK_CHECK(!error.empty() && f.lua.mod_env_count() == 0);
}

void test_reload_diamond_stops_once_and_recovers_after_provider_failure() {
    ReloadFixture f;
    f.write("lib.base", 1);
    for (const auto& id : {"left.demo", "right.demo"}) {
        f.write(id, 1, R"(,"dependencies":{"lib.base":"1.0.0"})");
    }
    f.write("top.demo", 1, R"(,"dependencies":{"left.demo":"1.0.0","right.demo":"1.0.0"})");
    runtime::HotReloadManager mgr(f.config());
    ARK_CHECK(mgr.load_initial_mods().loaded == 4);
    f.write("lib.base", 2, "", "error('provider failed')");
    const auto failed = mgr.reload_mod("lib.base");
    ARK_CHECK(!failed.ok && failed.error.find("provider failed") != std::string::npos);
    // The last entry is cleanup of the failed replacement.
    ARK_CHECK(f.stopped.size() == 5 && f.stopped.front() == "top.demo");
    ARK_CHECK(f.stopped[3] == "lib.base" && f.stopped.back() == "lib.base");
    ARK_CHECK(f.lua.mod_env_count() == 0);
    for (const auto& m : mgr.list_mods()) {
        ARK_CHECK(!m.loaded && m.last_error.find("provider failed") != std::string::npos);
    }
    f.write("lib.base", 2);
    const auto repaired = mgr.reload_mod("lib.base");
    ARK_CHECK(repaired.ok && repaired.reloaded_ids.size() == 4);
    ARK_CHECK(repaired.reloaded_ids.front() == "lib.base" && repaired.reloaded_ids.back() == "top.demo");
    ARK_CHECK(f.lua.mod_env_count() == 4);
}

void test_reload_distinguishes_invalid_dependent_from_deletion() {
    ReloadFixture f;
    f.write("lib.base", 1, "", "marker = 41");
    f.write("app.demo", 1, R"(,"dependencies":{"lib.base":"1.0.0"})", "marker = 42");
    f.write("other.demo", 1);
    std::vector<std::string> deleted;
    auto config = f.config();
    config.on_mod_deleted = [&](auto id) { deleted.emplace_back(id); };
    runtime::HotReloadManager mgr(std::move(config));
    ARK_CHECK(mgr.load_initial_mods().loaded == 3);

    f.write("lib.base", 2);
    const auto dependent = f.root / "mods/app.demo";
    files::write_text_file(dependent / "mod.json", "{");
    const auto failed = mgr.reload_mod("lib.base");
    ARK_CHECK(!failed.ok && failed.error.find("app.demo") != std::string::npos);
    ARK_CHECK(f.stopped.empty() && deleted.empty());
    std::string error;
    ARK_CHECK(f.lua.execute_script("lib.base", 0, "assert(marker == 41)", &error));
    ARK_CHECK(f.lua.execute_script("app.demo", 0, "assert(marker == 42)", &error));

    ARK_CHECK(mgr.reload_mod("other.demo").ok);
    fs::remove_all(dependent);
    const auto retry = mgr.reload_mod("lib.base");
    ARK_CHECK(retry.ok && retry.reloaded_ids == std::vector<std::string>{"lib.base"});
    ARK_CHECK(deleted == std::vector<std::string>{"app.demo"});
    ARK_CHECK(f.lua.mod_env_count() == 2);
}

void test_reload_preserves_live_state_on_conflict_or_invalid_manifest() {
    ReloadFixture f;
    f.write("theme.base", 1, "", "marker = 42");
    f.write("theme.extra", 1, R"(,"incompatibilities":{"theme.base":"^2.0.0"})");
    runtime::HotReloadManager mgr(f.config());
    ARK_CHECK(mgr.load_initial_mods().loaded == 2);
    f.write("theme.base", 2);
    ARK_CHECK(mgr.reload_mod("theme.extra").ok);
    std::string error;
    ARK_CHECK(f.lua.execute_script("theme.base", 0, "assert(marker == 42)", &error));
    files::write_text_file(f.root / "mods/theme.extra/mod.json", "{");
    const auto bad = mgr.reload_mod("theme.extra");
    ARK_CHECK(!bad.ok && !bad.error.empty());
    ARK_CHECK(f.lua.mod_env_count() == 2);
    ARK_CHECK(f.lua.execute_script("theme.extra", 0, "assert(ok)", &error));
}

void test_sandbox_observer_receives_initial_mode_and_transitions() {
    ReloadFixture f;
    f.write("demo.visual", 1, R"(,"type":"VIS","sandbox":false)");
    std::vector<ArkSandboxMode> modes;
    runtime::HotReloadManager mgr(f.config());
    auto observe = [&](ArkSandboxMode mode) {
        ARK_CHECK(mode == mgr.effective_sandbox_mode() && mode == f.lua.sandbox_mode());
        modes.push_back(mode);
    };
    mgr.set_sandbox_changed_callback(observe);
    ARK_CHECK(mgr.load_initial_mods().loaded == 1);
    ARK_CHECK(mgr.reload_all_mods().loaded == 1);
    ARK_CHECK(mgr.reload_mod("demo.visual").ok);
    ARK_CHECK(modes.size() == 1 && modes.front() == ARK_SANDBOX_STANDARD);
    mgr.report_mod_high_risk_edit("demo.visual", "fixture");
    mgr.report_mod_high_risk_edit("demo.visual", "fixture");
    ARK_CHECK(modes.size() == 2 && modes.back() == ARK_SANDBOX_OFFLINE);
    mgr.set_sandbox_changed_callback({});
    modes.clear();
    mgr.set_sandbox_changed_callback(observe);
    ARK_CHECK(modes.size() == 1 && modes.front() == ARK_SANDBOX_OFFLINE);
    // A runtime edit belongs to the retiring script. The replacement never made that edit.
    ARK_CHECK(mgr.reload_mod("demo.visual").ok);
    const std::vector<ArkSandboxMode> expected{ARK_SANDBOX_OFFLINE, ARK_SANDBOX_STANDARD};
    ARK_CHECK(modes == expected);
    ARK_CHECK(!mgr.list_mods().front().high_risk_edit);
}

ARK_REGISTER_TEST(mod_isolation, test_sandbox_observer_receives_initial_mode_and_transitions);
ARK_REGISTER_TEST(mod_isolation, test_reload_diamond_stops_once_and_recovers_after_provider_failure);
ARK_REGISTER_TEST(mod_isolation, test_reload_distinguishes_invalid_dependent_from_deletion);
ARK_REGISTER_TEST(mod_isolation, test_reload_preserves_live_state_on_conflict_or_invalid_manifest);
ARK_REGISTER_TEST(mod_isolation, test_reload_uses_live_versions_and_quarantines_dependents);
ARK_REGISTER_TEST(mod_isolation, test_reload_applies_removed_dependency_settings_and_reports_failure);
void test_lua_callback_release_and_result_recovery() {
    using namespace runtime::lua_bind;
    runtime::LuaScriptHost host;
    std::string error;
    ARK_CHECK(host.execute_script("demo", 0, "ready = true", &error));
    std::shared_ptr<LuaRefGuard> callback;
    {
        std::lock_guard lock(host.vm_mutex());
        runtime::LuaScriptHost::ScopedVm selected(host, "demo");
        auto* L = selected.state();
        ARK_CHECK(L && luaL_loadstring(L, "return 42") == LUA_OK);
        callback = retain_lua_ref(L, &host, -1);
        lua_pop(L, 1);
    }
    auto invoke = [&](auto read) {
        invoke_lua_callback_ret(&host, callback, "demo", "result conversion", 0, 1,
                                [](lua_State*) {}, read, false);
    };
    invoke([](lua_State* L) { luaL_checktype(L, -1, LUA_TTABLE); });
    int value = 0;
    invoke([&](lua_State* L) { value = static_cast<int>(luaL_checkinteger(L, -1)); });
    ARK_CHECK(value == 42);

    const int ref = callback->ref;
    std::future<void> release;
    {
        std::lock_guard lock(host.vm_mutex());
        release = std::async(std::launch::async, [guard = std::move(callback)]() mutable { guard.reset(); });
        ARK_CHECK(release.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    }
    release.get();
    std::lock_guard lock(host.vm_mutex());
    runtime::LuaScriptHost::ScopedVm selected(host, "demo");
    auto* L = selected.state();
    ARK_CHECK(lua_gettop(L) == 0);
    lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
    ARK_CHECK(!lua_isfunction(L, -1));
    lua_pop(L, 1);
}

ARK_REGISTER_TEST(mod_isolation, test_lua_callback_release_and_result_recovery);

void test_lua_callback_recovers_after_allocation_failure() {
    using runtime::lua_bind::protected_invoke;
    struct Allocator {
        lua_Alloc allocate;
        void* context;
    } allocator{};
    std::unique_ptr<lua_State, decltype(&lua_close)> vm(luaL_newstate(), lua_close);
    auto* L = vm.get();
    ARK_CHECK(L != nullptr);
    allocator.allocate = lua_getallocf(L, &allocator.context);
    lua_pushinteger(L, 42);
    lua_setallocf(L, [](void* ud, void* ptr, size_t old_size, size_t size) -> void* {
        auto& a = *static_cast<Allocator*>(ud);
        if (size >= 65536) return nullptr;
        return a.allocate(a.context, ptr, old_size, size);
    }, &allocator);
    auto prepare = [](lua_State* state) { lua_newuserdatauv(state, 65536, 0); };
    std::string error;
    ARK_CHECK(!protected_invoke(L, prepare, &error));
    ARK_CHECK(!error.empty() && lua_gettop(L) == 1 && lua_tointeger(L, 1) == 42);
    lua_setallocf(L, allocator.allocate, allocator.context);
    ARK_CHECK(protected_invoke(L, prepare));
    ARK_CHECK(lua_gettop(L) == 1);
}

ARK_REGISTER_TEST(mod_isolation, test_lua_callback_recovers_after_allocation_failure);
ARK_REGISTER_TEST(mod_isolation, test_lua_vm_budget_and_retirement);
ARK_REGISTER_TEST(mod_isolation, test_lua_per_mod_env_readonly_ark_and_upvalue_identity);
ARK_REGISTER_TEST(mod_isolation, test_single_mod_hot_reload_and_vm_memory_guard);
ARK_REGISTER_TEST(mod_isolation, test_semver_range_and_manifest_v2_v3_parsing);
ARK_REGISTER_TEST(mod_isolation, test_permission_consent_escalation_and_persistence);
ARK_REGISTER_TEST(mod_isolation, test_unified_versioned_atomic_persistence);
ARK_REGISTER_TEST(mod_isolation, test_mod_storage_preserves_unreadable_documents);
ARK_REGISTER_TEST(mod_isolation, test_mod_storage_private_file_commit);
ARK_REGISTER_TEST(mod_isolation, test_crash_breadcrumb_nesting_sanitization_and_slot_reclamation);
ARK_REGISTER_TEST(mod_isolation, test_crash_guard_targeted_quarantine_and_safe_mode_escalation);
ARK_REGISTER_TEST(mod_isolation, test_lua_per_mod_resource_accounting_and_manager_metrics);
ARK_REGISTER_TEST(mod_isolation, test_lua_script_host_component_decomposition);
ARK_REGISTER_TEST(mod_isolation, test_fine_grained_sandbox_policy_and_server_detection);

} // namespace ark::tests
