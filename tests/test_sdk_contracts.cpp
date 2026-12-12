#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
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
#include "ark/core/loader.hpp"
#include "ark/core/native_hook_registry.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "ark/core/signature_resolver.hpp"
#include "ark/core/trampoline_slot_pool.hpp"
#include "ark/core/vfs.hpp"
#include "ark_abi_assertions.h"
#include "ark_api.h"
#include "ark_sdk.hpp"
#include "ark_gameplay_api.h"
#include "ark_input_pipeline_api.h"
#include "ark_live_art_api.h"
#include "ark_modes_api.h"
#include "ark_partner_api.h"
#include "ark_replay_api.h"
#include "ark_runtime_services_api.h"
#include "ark_story_vn_api.h"
#include "ark_ui_tree_api.h"
#include "audio_service/audio_port.hpp"
#include "audio_service/fmod_audio_service.hpp"
#include "chart_pipeline/chart_compilation_service.hpp"
#include "chart_service/catalog_port.hpp"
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
#include "game/views/gameplay_views.hpp"
#include "gameplay_service/gameplay_c_abi_bridge.hpp"
#include "gameplay_service/gameplay_context.hpp"
#include "gameplay_service/gameplay_events.hpp"
#include "gameplay_service/gameplay_port.hpp"
#include "gameplay_service/gameplay_telemetry.hpp"
#include "graphics_service/graphics_media_service.hpp"
#include "history_service/history_service.hpp"
#include "host/gameplay_probe.hpp"
#include "host/kernel_modules.hpp"
#include "host/main_thread_dispatcher.hpp"
#include "host/module_manifests.generated.hpp"
#include "host/module_registry.hpp"
#include "host/runtime_host.hpp"
#include "host/runtime_services_port.hpp"
#include "host/scene_events.hpp"
#include "host/script_engine.hpp"
#include "host/service_locator.hpp"
#include "host/typed_event_bus.hpp"
#include "host/vfs_cache_port.hpp"
#include "i18n_theme_service/i18n_theme_service.hpp"
#include "input_pipeline/advanced_input_service.hpp"
#include "ipc_service/ipc_bridge_service.hpp"
#include "lifecycle/director_tick_service.hpp"
#include "mod_discovery/hot_reload_manager.hpp"
#include "mod_discovery/mod_scanner.hpp"
#include "net_service/net_service.hpp"
#include "platform_bridge/platform_bridge_service.hpp"
#include "registry_service/registry_port.hpp"
#include "registry_service/registry_service.hpp"
#include "safety_service/crash_guard.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "script_host/bindings/lua_bindings.hpp"
#include "script_host/lua_script_host.hpp"
#include "song_select_service/song_select_port.hpp"
#include "storage_service/mod_storage_service.hpp"
#include "storage_service/settings_registry.hpp"
#include "support/test_assert.hpp"
#include "support/test_dso.hpp"
#include "support/test_elf.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_lua_host.hpp"
#include "support/test_nodes.hpp"
#include "ui_service/cocos_bridge.hpp"
#include "ui_service/native_menu_service.hpp"
#include "ui_service/scene_lifecycle_port.hpp"
#include "ui_service/scene_lifecycle_service.hpp"
#include "ui_service/touch_router_service.hpp"
#include "ui_service/tween_engine.hpp"
#include "ui_service/ui_bridge_port.hpp"
#include "vfs_service/vfs_hook_service.hpp"

namespace ark::tests {

namespace {

namespace fs = std::filesystem;

static int open_calls = 0;
static int gated_calls = 0;
static int lua_open_ping(lua_State*) {
    ++open_calls;
    return 0;
}
static int lua_gated_secret(lua_State*) {
    ++gated_calls;
    return 0;
}

struct BridgeTestState {
    const ArkHostLuaBridgeAPI* api = nullptr;
    const ArkModContext* owner_ctx = nullptr;
    std::string last_caller;
    ArkLuaCallbackRef retained_cb = ARK_INVALID_LUA_CALLBACK_REF;
    int invoke_count = 0;
};

ArkValue mk_str(std::string_view sv) noexcept {
    ArkValue v{};
    v.type = ARK_VAL_STRING;
    v.str_val = ArkStringView{sv.data() ? sv.data() : "", sv.size()};
    return v;
}

ArkValue mk_int(int64_t x) noexcept {
    ArkValue v{};
    v.type = ARK_VAL_INT;
    v.int_val = x;
    v.num_val = static_cast<double>(x);
    return v;
}

ArkValue mk_num(double x) noexcept {
    ArkValue v{};
    v.type = ARK_VAL_NUMBER;
    v.num_val = x;
    return v;
}

ArkValue mk_bool(bool b) noexcept {
    ArkValue v{};
    v.type = ARK_VAL_BOOL;
    v.bool_val = b;
    return v;
}

ArkValue mk_tbl(ArkLuaTableHandle h) noexcept {
    ArkValue v{};
    v.type = ARK_VAL_TABLE;
    v.table_handle = h;
    return v;
}

bool fn_echo(ArkLuaCallContext* call, const char* caller_mod_id,
             const ArkValue* args, size_t argc, void* ud) {
    auto* st = static_cast<BridgeTestState*>(ud);
    st->last_caller = caller_mod_id ? caller_mod_id : "";

    const ArkValue c = mk_str(st->last_caller);
    st->api->lua_push_result(call, &c);

    if (argc >= 1 && args[0].type == ARK_VAL_TABLE) {
        ArkValue x{};
        const bool has_x = st->api->lua_table_get_field(call, args[0].table_handle, "x", &x);
        const size_t arr_len = st->api->lua_table_length(call, args[0].table_handle);
        ArkValue item1{};
        (void)st->api->lua_table_get_index(call, args[0].table_handle, 1, &item1);

        const ArkLuaTableHandle out = st->api->lua_create_table(call, 1, 3);
        const ArkValue vx = mk_int(has_x && x.type == ARK_VAL_INT ? (x.int_val * 2) : -1);
        const ArkValue vl = mk_int(static_cast<int64_t>(arr_len));
        const ArkValue vb = mk_bool(true);
        const ArkValue vn = mk_num(3.5);
        st->api->lua_table_set_field(call, out, "doubled_x", &vx);
        st->api->lua_table_set_field(call, out, "arr_len", &vl);
        st->api->lua_table_set_field(call, out, "ok", &vb);
        st->api->lua_table_set_field(call, out, "half", &vn);
        if (item1.type == ARK_VAL_STRING) {
            st->api->lua_table_set_index(call, out, 1, &item1);
        }
        const ArkValue ov = mk_tbl(out);
        st->api->lua_push_result(call, &ov);
    }
    return true;
}

bool fn_raise_err(ArkLuaCallContext* call, const char* /*caller*/,
                  const ArkValue* /*args*/, size_t /*argc*/, void* ud) {
    auto* st = static_cast<BridgeTestState*>(ud);
    // Verify C++ RAII local is cleanly destroyed before lua_error longjmps!
    std::string local_msg = "controlled native bridge error";
    st->api->lua_set_error(call, local_msg.c_str());
    return false;
}

bool fn_register_cb(ArkLuaCallContext* call, const char* /*caller*/,
                    const ArkValue* args, size_t argc, void* ud) {
    auto* st = static_cast<BridgeTestState*>(ud);
    if (argc < 1 || args[0].type != ARK_VAL_CALLBACK) {
        st->api->lua_set_error(call, "callback function required");
        return false;
    }
    if (st->retained_cb != ARK_INVALID_LUA_CALLBACK_REF) {
        st->api->lua_release_callback(st->owner_ctx, st->retained_cb);
    }
    st->retained_cb = st->api->lua_retain_callback(st->owner_ctx, call, args[0].callback_ref);
    const ArkValue ok = mk_bool(st->retained_cb != ARK_INVALID_LUA_CALLBACK_REF);
    st->api->lua_push_result(call, &ok);
    return true;
}

bool fn_noop_ok(ArkLuaCallContext* call, const char* /*caller*/,
                const ArkValue* /*args*/, size_t /*argc*/, void* ud) {
    auto* st = static_cast<BridgeTestState*>(ud);
    const ArkValue ok = mk_bool(true);
    st->api->lua_push_result(call, &ok);
    return true;
}

} // namespace

void test_lean_core_and_modbus_c_abi() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    // 1. Core ArkHostAPI is converged at v2.2 (18-method bootstrap + 8 layered host ModBus tables)
    static_assert(ARK_API_VERSION_MAJOR == 2u && ARK_API_VERSION_MINOR == 2u,
                  "Core C-ABI is converged at v2.2 via single-source IDL (ADR-005 / ADR-R4)");

    // 2. RuntimeHost exports "ark:gameplay" on ModBus automatically during startup
    const fs::path tmp = fs::temp_directory_path() / "ark_m7_5_modbus_cabi_test";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp / "mods", ec);
    fs::create_directories(tmp / "cache", ec);
    fs::create_directories(tmp / "logs", ec);

    {
        RuntimeHostConfig cfg;
        ark::runtime::configure_first_party_extensions(cfg);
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
        (void)host.start(std::move(cfg));
        ARK_CHECK(host.is_started());
        ARK_CHECK(host.loader() != nullptr);
        ARK_CHECK(host.gameplay_c_abi_bridge() != nullptr);
        ARK_CHECK(host.service<IRuntimeServicesRegistryPort>() != nullptr);

        const ArkHostAPI& api = host.loader()->host_api();
        ArkModApiExport gp_exp{};
        ARK_CHECK(api.import_mod_api(ARK_GAMEPLAY_API_MOD_ID, ARK_GAMEPLAY_API_NAME,
                                     ARK_GAMEPLAY_API_VERSION, &gp_exp));
        ARK_CHECK(gp_exp.api_table != nullptr && gp_exp.struct_size == sizeof(ArkGameplayAPI));
        const auto* gp = static_cast<const ArkGameplayAPI*>(gp_exp.api_table);
        ARK_CHECK(gp->api_version == ARK_GAMEPLAY_API_VERSION);
        ARK_CHECK(gp->get_selected_partner != nullptr);
        ARK_CHECK(gp->launch_song_ex != nullptr);
        ARK_CHECK(gp->get_selected_partner() == 0);

        // M10.2: Verify ark:runtime_services facade populated by owning modules (storage/registry/catalog/audio/vfs)
        ArkModApiExport rs_exp{};
        ARK_CHECK(api.import_mod_api(ARK_RUNTIME_SERVICES_API_MOD_ID, ARK_RUNTIME_SERVICES_API_NAME,
                                     ARK_RUNTIME_SERVICES_API_VERSION, &rs_exp));
        ARK_CHECK(rs_exp.api_table != nullptr && rs_exp.struct_size == sizeof(ArkRuntimeServicesAPI));
        const auto* rs = static_cast<const ArkRuntimeServicesAPI*>(rs_exp.api_table);
        ARK_CHECK(rs->storage_set_string != nullptr && rs->storage_get_string != nullptr);
        ARK_CHECK(rs->registry_has_capability != nullptr && rs->registry_is_module_active != nullptr);
        ARK_CHECK(rs->hooks_dispatch_observers != nullptr && rs->settings_register_category != nullptr);
        ARK_CHECK(rs->catalog_get_local_custom_song != nullptr && rs->audio_play_sfx_file != nullptr);
        ARK_CHECK(rs->vfs_purge_game_path_cache != nullptr && rs->read_game_std_string != nullptr);
        ARK_CHECK(rs->storage_set_string("test.m10_2", "k", "v_ok"));
        char kv_buf[32]{};
        size_t kv_len = 0;
        ARK_CHECK(rs->storage_get_string("test.m10_2", "k", kv_buf, sizeof(kv_buf), &kv_len));
        ARK_CHECK(std::string_view(kv_buf, kv_len) == "v_ok");
        ARK_CHECK(rs->registry_has_capability("registry"));
        ARK_CHECK(rs->registry_is_module_active("c_abi_bridge"));

        // On dummy image (no real baseline), geometry is gracefully NOT exported so native mods degrade cleanly.
        ArkModApiExport geom_exp{};
        ARK_CHECK(!api.import_mod_api(ARK_GEOMETRY_API_MOD_ID, ARK_GEOMETRY_API_NAME,
                                      ARK_GEOMETRY_API_VERSION, &geom_exp));

        // Note judged subscription flows through GameplayCAbiBridge -> ModBus "ark:gameplay"
        int received_judge = -1;
        const uint64_t h = gp->subscribe_note_judged(
            [](const ArkNoteJudgedInfo* info, void* ud) {
                if (info) *static_cast<int*>(ud) = info->judge_type;
            },
            &received_judge);
        ARK_CHECK(h != 0);
        ArkNoteJudgedInfo info{};
        info.judge_type = 1;
        host.gameplay_c_abi_bridge()->dispatch_note_judged(info);
        ARK_CHECK(received_judge == 1);
        gp->unsubscribe_note_judged(h);

        host.shutdown();
    }

    // 3. Standalone GameplayCAbiBridge with geometry_enabled = true exports BOTH "ark:gameplay" & "ark:geometry"
    //    and routes custom note registration + track lane/mesh calls end-to-end via ModBus.
    {
        ModBus bus;
        auto ops = std::make_unique<MockNodeOps>();
        CocosBridge cocos(std::move(ops));
        OnlineSyncIsolator isolator;
        GameplayContext gctx(&cocos, &isolator);
        NotePipelineService note_pipe;

        GameplayCAbiBridgeConfig bcfg{};
        bcfg.gameplay = &gctx;
        bcfg.note_pipeline = &note_pipe;
        bcfg.cocos_bridge = &cocos;
        bcfg.geometry_enabled = true;
        bcfg.track_touch_ok = true;

        GameplayCAbiBridge bridge(std::move(bcfg));
        ARK_CHECK(bridge.export_to_mod_bus(bus));
        ARK_CHECK(bridge.geometry_exported());

        ArkModApiExport geom_exp{};
        ARK_CHECK(bus.import_native_api(ARK_GEOMETRY_API_MOD_ID, ARK_GEOMETRY_API_NAME,
                                        ARK_GEOMETRY_API_VERSION, &geom_exp));
        ARK_CHECK(geom_exp.api_table != nullptr && geom_exp.struct_size == sizeof(ArkGeometryAPI));
        const auto* geom = static_cast<const ArkGeometryAPI*>(geom_exp.api_table);
        ARK_CHECK(geom->project_world_to_screen != nullptr);
        ARK_CHECK(geom->register_track_lane != nullptr);
        ARK_CHECK(geom->register_track_mesh_3d != nullptr);
        ARK_CHECK(geom->register_custom_note_type != nullptr);
        ARK_CHECK(geom->read_track_touches != nullptr);

        // Register a custom note type via ModBus "ark:geometry" and verify NotePipelineService receives it
        ArkCustomNoteTypeDesc desc{};
        desc.id = "m75_test_tap";
        desc.aff_keyword = "m75tap";
        desc.carrier = ARK_NOTE_CARRIER_TAP;
        desc.early_ms = 100;
        desc.late_ms = 100;
        desc.parse = [](const ArkCustomAffParseInput*, ArkCustomAffParseOutput* out, void*) -> bool {
            if (!out) return false;
            out->time_ms = 1000;
            out->end_ms = 1000;
            out->carrier_lane = 2;
            return true;
        };
        ARK_CHECK(geom->register_custom_note_type("mod.m75", &desc));
        ARK_CHECK(note_pipe.has_aff_keyword("m75tap"));
        geom->unregister_mod_note_types("mod.m75");
        ARK_CHECK(!note_pipe.has_aff_keyword("m75tap"));

        // Unexport removes both domain APIs cleanly from ModBus
        bridge.unexport();
        ARK_CHECK(!bus.import_native_api(ARK_GEOMETRY_API_MOD_ID, ARK_GEOMETRY_API_NAME,
                                         ARK_GEOMETRY_API_VERSION, &geom_exp));
        ArkModApiExport gp_exp{};
        ARK_CHECK(!bus.import_native_api(ARK_GAMEPLAY_API_MOD_ID, ARK_GAMEPLAY_API_NAME,
                                         ARK_GAMEPLAY_API_VERSION, &gp_exp));
    }

    fs::remove_all(tmp, ec);
}

void test_declarative_bindings_and_module_self_registration() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    // 1. Bare LuaScriptHost constructed with lean ScriptHostConfig (0 domain services, 0 ScriptHostBindings)
    {
        open_calls = 0;
        gated_calls = 0;

        // The Lua default must match the version configured by the build.
        {
            LuaScriptHost default_ver_host(ScriptHostConfig{});
            lua_bind::register_root(default_ver_host);
            std::string ver_err;
            ARK_CHECK(default_ver_host.execute_script(
                "mod.ver_check", 10, "assert(ark.get_version() == \"" ARK_LOADER_VERSION "\")",
                &ver_err));
        }

        ScriptHostConfig cfg;
        cfg.loader_version = "0.7.8-test";
        LuaScriptHost host(cfg);
        ARK_CHECK(host.list_bindings().empty());

        static constexpr LuaFunctionSpec kExtFuncs[] = {
            {"ping", lua_open_ping, ARK_CAP_NONE, LuaAccessTier::Standard,
             LuaThreadAffinity::Any, "() -> nil", "0.7", "Open demo ping", false},
            {"secret_op", lua_gated_secret, ARK_CAP_LOCAL_IPC, LuaAccessTier::Privileged,
             LuaThreadAffinity::MainGl, "() -> nil", "0.7", "Declaratively gated privileged op", true},
        };
        host.register_namespace({"ext.demo", kExtFuncs, std::size(kExtFuncs), "0.7", "Declarative nested demo namespace"});
        lua_bind::register_root(host);
        lua_bind::register_registry(host);
        lua_bind::register_profile(host);
        lua_bind::register_platform(host);
        lua_bind::register_events(host);

        const auto ext_meta = host.list_bindings("ext.demo");
        ARK_CHECK(ext_meta.size() == 2);
        ARK_CHECK(ext_meta[0].namespace_path == "ext.demo" && ext_meta[0].name == "ping");
        ARK_CHECK(ext_meta[1].name == "secret_op" && ext_meta[1].required_capability == ARK_CAP_LOCAL_IPC &&
                  ext_meta[1].tier == LuaAccessTier::Privileged);

        // Unprivileged mod: ping succeeds, secret_op rejected automatically by declarative gate
        std::string err;
        ARK_CHECK(host.execute_script("mod.unpriv", 10, R"LUA(
            assert(ark.get_version() == "0.7.8-test")
            assert(ark.get_build_id() == "")
            assert(ark.get_sandbox_mode() == "standard")
            local profile = ark.profile.get()
            assert(profile.display_name == "Offline Player" and profile.total_plays == 0)
            assert(next(ark.platform.status()) == nil)
            assert(not pcall(ark.events.on_frame, {}))
            assert(type(ark.ext) == "table" and type(ark.ext.demo) == "table")
            ark.ext.demo.ping()
            local ok, why = ark.ext.demo.secret_op()
            assert(ok == nil and type(why) == "string" and why:find("missing required capability", 1, true))
            -- Nested declarative namespace is also read-only
            local mut_ok = pcall(function() ark.ext.demo.ping = function() end end)
            assert(not mut_ok)
        )LUA", &err));
        ARK_CHECK(open_calls == 1 && gated_calls == 0);

        // Privileged mod: declarative gate permits call
        host.set_mod_capabilities("mod.priv", ARK_CAP_LOCAL_IPC);
        ARK_CHECK(host.execute_script("mod.priv", 20, R"LUA(
            ark.ext.demo.secret_op()
            local entries = ark.registry.api_metadata("ext.demo")
            assert(#entries == 2)
            assert(entries[2].name == "secret_op" and entries[2].tier == "privileged" and entries[2].capability == ark.CAP_LOCAL_IPC)
        )LUA", &err));
        ARK_CHECK(gated_calls == 1);

        // reset_vm() replays all declarative namespaces & hooks cleanly
        host.reset_vm();
        ARK_CHECK(host.execute_script("mod.priv", 20, R"LUA(
            ark.ext.demo.ping()
            ark.ext.demo.secret_op()
        )LUA", &err));
        ARK_CHECK(open_calls == 2 && gated_calls == 2);
    }

    // 2. ModuleRegistry::register_lua_bindings() self-registration in topological DAG order
    {
        struct DemoService { int magic = 42; };
        DemoService svc;
        std::vector<std::string> reg_order;

        class BaseMod final : public IRuntimeModule {
        public:
            DemoService* svc_;
            std::vector<std::string>* order_;
            BaseMod(DemoService* s, std::vector<std::string>* o) : svc_(s), order_(o) {}
            std::string_view id() const noexcept override { return "demo_base"; }
            bool on_init(RuntimeContext&) override { return true; }
            void register_lua(ILuaBindingRegistrar& reg) override {
                order_->push_back("demo_base");
                reg.provide_service(svc_);
            }
        };

        class ChildMod final : public IRuntimeModule {
        public:
            std::vector<std::string>* order_;
            bool saw_base_service = false;
            explicit ChildMod(std::vector<std::string>* o) : order_(o) {}
            std::string_view id() const noexcept override { return "demo_child"; }
            std::vector<std::string_view> depends_on() const override { return {"demo_base"}; }
            bool on_init(RuntimeContext&) override { return true; }
            void register_lua(ILuaBindingRegistrar& reg) override {
                order_->push_back("demo_child");
                auto* s = reg.service<DemoService>();
                saw_base_service = (s != nullptr && s->magic == 42);
            }
        };

        ModuleRegistry mr;
        auto child = std::make_unique<ChildMod>(&reg_order);
        auto* child_raw = child.get();
        // Register child before base to confirm DAG topological sort orders register_lua too
        ARK_CHECK(mr.register_module(std::move(child)));
        ARK_CHECK(mr.register_module(std::make_unique<BaseMod>(&svc, &reg_order)));
        RuntimeContext rctx;
        ARK_CHECK(mr.start(rctx).ok);

        LuaScriptHost host(ScriptHostConfig{});
        mr.register_lua_bindings(host);
        ARK_CHECK(reg_order.size() == 2 && reg_order[0] == "demo_base" && reg_order[1] == "demo_child");
        ARK_CHECK(child_raw->saw_base_service);
        ARK_CHECK(host.service<DemoService>() == &svc);
        mr.shutdown();
    }

    // 3. Full RuntimeHost self-registers all 44 namespaces & 650+ functions cleanly via IRuntimeModule::register_lua
    const fs::path tmp_root = fs::temp_directory_path() / "ark_m78_runtime_host_test";
    std::error_code ec;
    fs::remove_all(tmp_root, ec);
    fs::create_directories(tmp_root / "mods", ec);

    {
        class TempStorage final : public IStorageProvider {
        public:
            explicit TempStorage(fs::path root) : root_(std::move(root)) {}
            std::string mods_root_dir() const override { return (root_ / "mods").generic_string(); }
            std::string cache_dir() const override { return (root_ / "cache").generic_string(); }
            std::string logs_dir() const override { return (root_ / "logs").generic_string(); }
            bool file_exists(std::string_view p) const override {
                std::error_code e;
                return fs::exists(fs::path(p), e);
            }
        private:
            fs::path root_;
        };

        RuntimeHostConfig cfg;
        ark::runtime::configure_first_party_extensions(cfg);
#ifdef ARK_EXT_REPLAY_PLUGIN_PATH
        cfg.open_first_party_extension = make_test_first_party_dso_opener();
#endif
        cfg.platform = "host-m78";
        cfg.base_files_dir = tmp_root.generic_string();
        cfg.auto_provision_builtin_manager = false;
        cfg.image = std::make_unique<DummyBinaryImage>();
        cfg.hook_backend = std::make_unique<WritableVTableHookBackend>();
        cfg.logger = std::make_unique<ConsoleLogger>();
        cfg.storage = std::make_unique<TempStorage>(tmp_root);
        cfg.create_node_ops = [](const IBinaryImage&, ILogger*, const RttiResolver*) {
            return std::make_unique<MockNodeOps>();
        };

        RuntimeHost host;
        (void)host.start(std::move(cfg));
        ARK_CHECK(host.is_started() && host.lua_host() != nullptr);

        const auto all_meta = host.lua_host()->list_bindings();
        ARK_CHECK(all_meta.size() >= 650);

        std::string err;
        ARK_CHECK(host.lua_host()->execute_script("mod.introspect", 10, R"LUA(
            local all = ark.registry.api_metadata()
            assert(#all >= 650, "expected >= 650 declarative bindings, got " .. tostring(#all))
            local ns_set = {}
            for _, item in ipairs(all) do
                ns_set[item.namespace] = (ns_set[item.namespace] or 0) + 1
            end
            for _, req in ipairs({"", "vfs", "ui", "ui.tree", "ui.csb", "scenes", "game", "net", "registry", "json", "dispatch", "live_art", "modes", "replay"}) do
                assert(ns_set[req] and ns_set[req] > 0, "missing namespace in metadata: " .. req)
            end
            local vfs_meta = ark.registry.api_metadata("vfs")
            assert(#vfs_meta >= 5)
            assert(type(ark.json.encode({a = 1})) == "string")
            assert(ark.JUDGE_PURE ~= nil and ark.CAP_LOCAL_IPC ~= nil)
            assert(type(ark.scenes.list) == "function")
        )LUA", &err));

        host.shutdown();
    }

    fs::remove_all(tmp_root, ec);
}

extern "C" uint32_t ark_c11_abi_smoke_check(const ArkHostAPI* host);
extern "C" uint32_t ark_c11_layered_host_abi_smoke_check(const ArkHostVfsAPI* vfs_api,
                                                         const ArkHostLifecycleAPI* lifecycle_api,
                                                         const ArkHostHookAPI* hook_api,
                                                         const ArkHostBindingAPI* binding_api,
                                                         const ArkHostLuaBridgeAPI* lua_bridge_api,
                                                         const ArkCapabilitiesAPI* cap_api);

void test_c_abi_v1_freeze_and_layout_locks() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    // 1. Converged v2.2 C-ABI (ADR-005 / ADR-R4) version packing & decoupled Lua loader_api (ADR-003)
    static_assert(ARK_API_VERSION_PACKED == ARK_API_MAKE_VERSION(2u, 2u));
    static_assert(ARK_API_VERSION_MAJOR_OF(ARK_API_VERSION_PACKED) == 2u);
    static_assert(ARK_API_VERSION_MINOR_OF(ARK_API_VERSION_PACKED) == 2u);
    ARK_CHECK(ModManifest::current_loader_api_version() == (SemVer{1, 2, 0}));
    ARK_CHECK(ModManifest::current_c_abi_version() == ARK_API_VERSION_PACKED);

    // 2. ARK_API_HAS_FIELD forward/backward negotiation helper
    ArkHostAPI partial{};
    partial.api_version = ARK_API_VERSION_PACKED;
    partial.struct_size = static_cast<uint32_t>(offsetof(ArkHostAPI, get_network_mode));
    const ArkHostAPI* partial_ptr = &partial;
    const ArkHostAPI* null_api = nullptr;
    ARK_CHECK(ARK_API_HAS_FIELD(partial_ptr, ArkHostAPI, get_sandbox_mode));
    ARK_CHECK(!ARK_API_HAS_FIELD(partial_ptr, ArkHostAPI, get_network_mode));
    ARK_CHECK(!ARK_API_HAS_FIELD(null_api, ArkHostAPI, log));

    // 3. Full RuntimeHost startup: C11 linkage check, live get_network_mode(), uniform ModBus exports
    const fs::path tmp = fs::temp_directory_path() / "ark_m7_14_c_abi_v1_test";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp / "mods", ec);
    fs::create_directories(tmp / "cache", ec);
    fs::create_directories(tmp / "logs", ec);

    RuntimeHostConfig cfg;
    ark::runtime::configure_first_party_extensions(cfg);
    cfg.open_first_party_extension = make_test_first_party_dso_opener();
    cfg.platform = "host-test";
    cfg.base_files_dir = tmp.generic_string();
    cfg.auto_provision_builtin_manager = true;
    cfg.image = std::make_unique<DummyBinaryImage>();
    cfg.hook_backend = std::make_unique<WritableVTableHookBackend>();
    cfg.logger = std::make_unique<ConsoleLogger>();
    cfg.storage = std::make_unique<TempDirectoryStorage>(tmp);
    cfg.create_node_ops = [](const IBinaryImage&, ILogger*, const RttiResolver*) {
        return std::make_unique<MockNodeOps>();
    };

    RuntimeHost host;
    const auto summary = host.start(std::move(cfg));
    ARK_CHECK(summary.error.empty() && host.is_started());
    ARK_CHECK(host.loader() != nullptr && host.net_service() != nullptr);

    const ArkHostAPI& api = host.loader()->host_api();
    ARK_CHECK(api.api_version == ARK_API_VERSION_PACKED);
    ARK_CHECK(api.struct_size == sizeof(ArkHostAPI));
    ARK_CHECK(ark_c11_abi_smoke_check(&api) == ARK_API_VERSION_PACKED);
    ARK_CHECK(ARK_API_HAS_FIELD(&api, ArkHostAPI, get_network_mode) && api.get_network_mode != nullptr);
    ARK_CHECK(ARK_API_HAS_FIELD(&api, ArkHostAPI, unsubscribe_mod_event) && api.unsubscribe_mod_event != nullptr);

    // Network mode stays synchronized between NetService and core ArkHostAPI::get_network_mode()
    std::string net_err;
    ARK_CHECK(api.get_network_mode() == ARK_NET_MODE_OFFICIAL);
    ARK_CHECK(host.net_service()->set_network_mode(ARK_NET_MODE_OFFLINE, net_err));
    ARK_CHECK(api.get_network_mode() == ARK_NET_MODE_OFFLINE);
    CommunityServerProfile comm{};
    comm.id = "community.demo";
    comm.name = "Demo Community";
    comm.api_origin = "https://community.example.test";
    ARK_CHECK(host.net_service()->configure_community_server("test.m714", comm, true, net_err));
    ARK_CHECK(api.get_network_mode() == ARK_NET_MODE_COMMUNITY);
    ARK_CHECK(host.net_service()->set_network_mode(ARK_NET_MODE_OFFICIAL, net_err));
    ARK_CHECK(api.get_network_mode() == ARK_NET_MODE_OFFICIAL);

    // Every exported first-party ModBus API uses owner "ark", packed v1.x version, and uniform header
    const auto exported = host.loader()->mod_bus().list_native_apis();
    ARK_CHECK(exported.size() >= 8u);
    struct TableHeader {
        uint32_t api_version;
        uint32_t struct_size;
    };
    for (const auto& rec : exported) {
        ARK_CHECK(rec.owner_mod_id == "ark");
        ARK_CHECK(ARK_API_VERSION_MAJOR_OF(rec.api_version) == 1u);
        ARK_CHECK(ARK_API_VERSION_MINOR_OF(rec.api_version) < 256u);
        ARK_CHECK(rec.api_table != nullptr && rec.struct_size >= sizeof(TableHeader));
        TableHeader hdr{};
        std::memcpy(&hdr, rec.api_table, sizeof(hdr));
        ARK_CHECK(hdr.api_version == rec.api_version);
        ARK_CHECK(hdr.struct_size == rec.struct_size);
    }

    // Spot-check normalized ModBus keys & minor versions (story_vn, modes, gameplay, live_catalog)
    ArkModApiExport exp{};
    ARK_CHECK(api.import_mod_api(ARK_STORY_VN_API_MOD_ID, ARK_STORY_VN_API_NAME,
                                 ARK_STORY_VN_API_VERSION, &exp));
    ARK_CHECK(exp.api_version == 0x00010001u && exp.struct_size == sizeof(ArkStoryVnAPI));
    ARK_CHECK(api.import_mod_api(ARK_MODES_API_MOD_ID, ARK_MODES_API_NAME,
                                 ARK_MODES_API_VERSION, &exp));
    ARK_CHECK(exp.api_version == 0x00010002u && exp.struct_size == sizeof(ArkModesAPI));
    ARK_CHECK(api.import_mod_api(ARK_GAMEPLAY_API_MOD_ID, ARK_GAMEPLAY_API_NAME,
                                 ARK_GAMEPLAY_API_VERSION, &exp));
    ARK_CHECK(exp.api_version == ARK_GAMEPLAY_API_VERSION && exp.struct_size == sizeof(ArkGameplayAPI));
    ARK_CHECK(api.import_mod_api(ARK_UI_TREE_API_MOD_ID, ARK_UI_TREE_API_NAME, 0x00010003u, &exp));
    ARK_CHECK(exp.api_version == ARK_UI_TREE_API_VERSION && exp.struct_size == sizeof(ArkUiTreeAPI));
    const auto* ui_tree = static_cast<const ArkUiTreeAPI*>(exp.api_table);
    ARK_CHECK(ui_tree && ui_tree->update_layout && ui_tree->get_or_create_field_blob && ui_tree->erase_field_blob &&
              ui_tree->get_handle_text && ui_tree->find_child_recursive_handle);
    ARK_CHECK(api.import_mod_api(ARK_INPUT_PIPELINE_API_MOD_ID, ARK_INPUT_PIPELINE_API_NAME,
                                 ARK_INPUT_PIPELINE_API_VERSION, &exp));
    ARK_CHECK(exp.api_version == 0x00010003u && exp.struct_size == sizeof(ArkInputPipelineAPI));
    ARK_CHECK(api.import_mod_api(ARK_HOST_VFS_API_MOD_ID, ARK_HOST_VFS_API_NAME,
                                 ARK_HOST_VFS_API_VERSION, &exp));
    ARK_CHECK(exp.api_version == 0x00010002u && exp.struct_size == sizeof(ArkHostVfsAPI));
    ARK_CHECK(api.import_mod_api(ARK_PLATFORM_BRIDGE_API_MOD_ID, ARK_PLATFORM_BRIDGE_API_NAME,
                                 ARK_PLATFORM_BRIDGE_API_VERSION, &exp));
    ARK_CHECK(exp.api_version == 0x00010004u && exp.struct_size == sizeof(ArkPlatformBridgeAPI));
    if (auto* lc = host.module_registry().service<LiveCatalogService>()) {
        ARK_CHECK(lc->export_to_mod_bus(host.loader()->mod_bus()));
        ARK_CHECK(api.import_mod_api(ARK_LIVE_CATALOG_API_MOD_ID, ARK_LIVE_CATALOG_API_NAME,
                                     ARK_LIVE_CATALOG_API_VERSION, &exp));
        ARK_CHECK(exp.api_version == 0x00010002u && exp.struct_size == sizeof(ArkLiveCatalogAPI));
    }

    const auto loaded_mods = host.hot_reload()->list_mods();
    const auto manager = std::ranges::find(loaded_mods, "ark.mod_manager", &ModRuntimeState::id);
    ARK_CHECK(manager != loaded_mods.end() && manager->loaded && manager->protected_mod);
    ARK_CHECK(manager->manifest_version == 2u && !manager->incompatible_api);
    ARK_CHECK(!fs::exists(tmp / "mods" / "ark.mod_manager" / "main.lua"));

    host.shutdown();
    fs::remove_all(tmp, ec);
}

void test_c_abi_dogfooding_and_contract_upgrades() {
    using namespace ark::core;
    using namespace ark::runtime;

    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path tmp = fs::temp_directory_path() / ("ark_m8_4_c_abi_dogfood_" + std::to_string(stamp));
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp / "mods", ec);

    MockNodeOps* raw_mock_ops = nullptr;
    RuntimeHostConfig cfg;
    cfg.platform = "host-test";
    cfg.base_files_dir = tmp.generic_string();
    cfg.auto_provision_builtin_manager = false;
    cfg.image = std::make_unique<DummyBinaryImage>();
    cfg.hook_backend = std::make_unique<WritableVTableHookBackend>();
    cfg.logger = std::make_unique<ConsoleLogger>();
    cfg.storage = std::make_unique<TempDirectoryStorage>(tmp);
    cfg.create_node_ops = [&](const IBinaryImage&, ILogger*, const RttiResolver*) {
        auto ops = std::make_unique<MockNodeOps>();
        raw_mock_ops = ops.get();
        return ops;
    };
    // Load ONLY standalone `ark.modes` (explicitly NO `ark.replay` yet, so the test below loads `ark_replay_ext` manually!).
    {
        core::ModManifest modes_mf;
        modes_mf.manifest_version = 3;
        modes_mf.id = "ark.modes";
        modes_mf.name = "Ark Modes & Modifiers Extension";
        modes_mf.version = {1, 0, 0};
        modes_mf.loader_api = "^1.2.0";
        modes_mf.loader_api_range = core::SemVerRange::parse("^1.2.0");
        modes_mf.abi_min = "2.0";
        modes_mf.abi_min_packed = ARK_API_MAKE_VERSION(2u, 0u);
        modes_mf.entry_script = "libark_modes_ext.so";
        modes_mf.capabilities = static_cast<uint32_t>(ARK_CAP_HUD_OVERLAY | ARK_CAP_CUSTOM_CHART | ARK_CAP_SONG_SELECT);
        modes_mf.provided_capabilities = {"composable_modifiers", "custom_courses"};
        cfg.first_party_extensions.push_back(std::move(modes_mf));
    }
    cfg.open_first_party_extension = make_test_first_party_dso_opener();

    RuntimeHost host;
    const auto summary = host.start(std::move(cfg));
    ARK_CHECK(summary.error.empty() && host.is_started());
    ARK_CHECK(host.module_registry().find("replay") == nullptr);
    ARK_CHECK(host.module_registry().find("modes") == nullptr);

    ArkLoader& loader = *host.loader();
    const ArkHostAPI& api = loader.host_api();
    ARK_CHECK(api.api_version == ARK_API_VERSION_PACKED && api.api_version >= ARK_API_MAKE_VERSION(2u, 0u));
    ARK_CHECK(api.struct_size == sizeof(ArkHostAPI));

    const auto* caps_api = ark::sdk::import_api<ArkCapabilitiesAPI>(&api);
    const auto* vfs_api = ark::sdk::import_api<ArkHostVfsAPI>(&api);
    const auto* hook_api = ark::sdk::import_api<ArkHostHookAPI>(&api);
    const auto* lc_api = ark::sdk::import_api<ArkHostLifecycleAPI>(&api);
    ARK_CHECK(caps_api && vfs_api && hook_api && lc_api);

    // =========================================================================
    // 1. Unforgeable ArkModContext* security & anti-spoofing negative checks
    // =========================================================================
    struct FakeModContext {
        uint64_t forged_magic = 0x41524B4354583037ull;
        char padding[128]{};
    } forged{};
    const auto* fake_ctx = reinterpret_cast<const ArkModContext*>(&forged);

    ARK_CHECK(api.get_mod_id(nullptr) == nullptr);
    ARK_CHECK(api.get_mod_id(fake_ctx) == nullptr);
    ARK_CHECK(caps_api->get_legacy_capability_mask(fake_ctx) == ARK_CAP_NONE);
    ARK_CHECK(!caps_api->has_mod_capability_id(fake_ctx, ARK_CAP_ID_NATIVE_HOOK));
    ARK_CHECK(api.get_mod_data_dir(fake_ctx) == nullptr);
    ARK_CHECK(!vfs_api->mount_file(fake_ctx, 1, "a.png", "b.png"));
    ARK_CHECK(hook_api->get_host_image_base(fake_ctx) == 0);
    ARK_CHECK(!api.export_mod_api(fake_ctx, "replay", 0x00010000u, &api, sizeof(api)));
    ARK_CHECK(!api.publish_binary_event(fake_ctx, "evil.topic", 0x12345678u, nullptr, 0));
    ARK_CHECK(lc_api->subscribe_scene_enter(fake_ctx, [](const ArkSceneEventInfo*, void*) {}, nullptr) == 0);
    ARK_CHECK(api.subscribe_binary_event(fake_ctx, "ark.gameplay.frame",
                                         [](const ArkModBinaryEvent*, void*) {}, nullptr) == 0);

    // Third-party native mod cannot claim reserved "ark" id
    {
        ModManifest bad_ark;
        bad_ark.id = "ark";
        bad_ark.version = {1, 0, 0};
        std::string err;
        const auto dummy_init = +[](const ArkModContext*, const ArkHostAPI*, const ArkModMetadata**) -> bool {
            return true;
        };
        const auto dummy_sd = +[]() {};
        ARK_CHECK(!loader.initialize_native_mod(bad_ark, dummy_init, dummy_sd, err));
    }

    // Unprivileged mod context cannot call privileged hooks/VFS, cannot hijack "ark:*",
    // and cannot cancel another mod's subscriptions.
    const ArkModContext* unpriv_ctx = loader.issue_test_mod_context("evil.spoof", ARK_CAP_NONE);
    const ArkModContext* peer_ctx = loader.issue_test_mod_context("good.peer", ARK_CAP_VFS_OVERLAY);
    ARK_CHECK(unpriv_ctx != nullptr && peer_ctx != nullptr);
    ARK_CHECK(std::string(api.get_mod_id(unpriv_ctx)) == "evil.spoof");
    ARK_CHECK(hook_api->get_host_image_base(unpriv_ctx) == 0);
    ARK_CHECK(!vfs_api->mount_file(unpriv_ctx, 0, "songs/x.aff", (tmp / "x.aff").generic_string().c_str()));

    static const struct DummyTable { uint32_t v; uint32_t s; } kDummyTbl{0x00010000u, sizeof(DummyTable)};
    ARK_CHECK(api.export_mod_api(unpriv_ctx, "replay", 0x00010000u, &kDummyTbl, sizeof(kDummyTbl)));
    ArkModApiExport probe_exp{};
    // Must export under ("evil.spoof", "replay"), NEVER ("ark", "replay")!
    ARK_CHECK(!api.import_mod_api("ark", "replay", 0, &probe_exp));
    ARK_CHECK(api.import_mod_api("evil.spoof", "replay", 0x00010000u, &probe_exp));
    ARK_CHECK(std::string(probe_exp.owner_mod_id) == "evil.spoof");

    int peer_bin_hits = 0;
    const uint64_t peer_bin_sub = api.subscribe_binary_event(
        peer_ctx, "m84.test.ping",
        [](const ArkModBinaryEvent* ev, void* ud) {
            if (ev && ev->type_tag == 0x50494E47u && ev->struct_size == sizeof(int32_t)) {
                *static_cast<int*>(ud) += *static_cast<const int32_t*>(ev->payload_data);
            }
        },
        &peer_bin_hits);
    ARK_CHECK(peer_bin_sub != 0);
    // Foreign mod attempting to unsubscribe peer's handle must be ignored!
    api.unsubscribe_binary_event(unpriv_ctx, peer_bin_sub);
    const int32_t ping_val = 7;
    ARK_CHECK(api.publish_binary_event(unpriv_ctx, "m84.test.ping", 0x50494E47u, &ping_val, sizeof(ping_val)));
    ARK_CHECK(peer_bin_hits == 7);

    // Revoking unpriv_ctx immediately unexports its API and fails closed on reuse
    loader.revoke_mod_context(unpriv_ctx);
    ARK_CHECK(!api.import_mod_api("evil.spoof", "replay", 0, &probe_exp));
    ARK_CHECK(api.get_mod_id(unpriv_ctx) == nullptr);
    ARK_CHECK(!api.publish_binary_event(unpriv_ctx, "m84.test.ping", 0x50494E47u, &ping_val, sizeof(ping_val)));

    // =========================================================================
    // 2. Generation-checked ArkSceneHandle lifecycle (zero raw void* scene_ptr)
    // =========================================================================
    ArkSceneHandle entered_h = ARK_INVALID_SCENE_HANDLE;
    ArkSceneHandle exited_h = ARK_INVALID_SCENE_HANDLE;
    uint64_t entered_root = 0;
    struct SceneTrace {
        ArkSceneHandle* entered;
        ArkSceneHandle* exited;
        uint64_t* root;
    } strace{&entered_h, &exited_h, &entered_root};

    const uint64_t se_sub = lc_api->subscribe_scene_enter(
        peer_ctx,
        [](const ArkSceneEventInfo* ev, void* ud) {
            if (!ev || !ud) return;
            auto* t = static_cast<SceneTrace*>(ud);
            *t->entered = ev->scene_handle;
            *t->root = ev->root_node_handle;
        },
        &strace);
    const uint64_t sx_sub = lc_api->subscribe_scene_exit(
        peer_ctx,
        [](const ArkSceneEventInfo* ev, void* ud) {
            if (!ev || !ud) return;
            *static_cast<SceneTrace*>(ud)->exited = ev->scene_handle;
        },
        &strace);
    ARK_CHECK(se_sub != 0 && sx_sub != 0);

    void* const fake_scene_ptr = reinterpret_cast<void*>(0x10000);
    auto& bus = host.module_registry().events();
    bus.publish(SceneEnterEvent{RuntimeSceneEvent{"GameScene", fake_scene_ptr, 777u, false}});
    const ArkSceneHandle h1 = host.c_abi_event_projection().last_entered_scene_handle();
    ARK_CHECK(h1 != ARK_INVALID_SCENE_HANDLE && entered_h == h1 && entered_root == 777u);
    ARK_CHECK(lc_api->is_scene_handle_valid(h1));

    bus.publish(SceneExitEvent{RuntimeSceneEvent{"GameScene", fake_scene_ptr, 777u, false}});
    ARK_CHECK(exited_h == h1);
    ARK_CHECK(!lc_api->is_scene_handle_valid(h1));

    // Re-entering at the exact same address MUST produce a fresh generation handle != h1!
    bus.publish(SceneEnterEvent{RuntimeSceneEvent{"GameScene", fake_scene_ptr, 778u, false}});
    const ArkSceneHandle h2 = host.c_abi_event_projection().last_entered_scene_handle();
    ARK_CHECK(h2 != ARK_INVALID_SCENE_HANDLE && h2 != h1);
    ARK_CHECK(lc_api->is_scene_handle_valid(h2));
    ARK_CHECK(!lc_api->is_scene_handle_valid(h1));
    bus.publish(SceneExitEvent{RuntimeSceneEvent{"GameScene", fake_scene_ptr, 778u, false}});
    ARK_CHECK(!lc_api->is_scene_handle_valid(h2));

    // =========================================================================
    // 3. Dynamic load & full end-to-end dogfooding of standalone `ark_ext_replay`
    // =========================================================================
#ifdef ARK_EXT_REPLAY_PLUGIN_PATH
    ScopedDynamicLibrary replay_dso;
    std::string dso_err;
    ARK_CHECK(replay_dso.open(ARK_EXT_REPLAY_PLUGIN_PATH, &dso_err));

    auto min_ver_fn = replay_dso.symbol<ArkModApiVersionFn>("ark_mod_min_api_version");
    auto init_fn = replay_dso.symbol<ArkModInitFn>("ark_mod_init");
    auto shutdown_fn = replay_dso.symbol<ArkModShutdownFn>("ark_mod_shutdown");
    ARK_CHECK(min_ver_fn != nullptr && init_fn != nullptr && shutdown_fn != nullptr);
    ARK_CHECK(min_ver_fn() == ARK_API_MAKE_VERSION(2u, 0u));

    // Before loading standalone plugin, ("ark", "replay") does NOT exist on ModBus.
    ArkModApiExport replay_exp{};
    ARK_CHECK(!api.import_mod_api(ARK_REPLAY_API_MOD_ID, ARK_REPLAY_API_NAME,
                                  ARK_REPLAY_API_VERSION, &replay_exp));

    ModManifest replay_mf;
    replay_mf.id = "ark.replay";
    replay_mf.name = "Ark Replay & Ghost Extension";
    replay_mf.version = {1, 0, 0};
    replay_mf.capabilities =
        static_cast<uint32_t>(ARK_CAP_HUD_OVERLAY | ARK_CAP_TIMELINE_CONTROL | ARK_CAP_SONG_SELECT);
    std::string ext_err;
    ARK_CHECK(loader.initialize_first_party_extension(replay_mf, init_fn, shutdown_fn, ext_err));

    // Standalone plugin exported ("ark", "replay") onto ModBus!
    ARK_CHECK(api.import_mod_api(ARK_REPLAY_API_MOD_ID, ARK_REPLAY_API_NAME,
                                 ARK_REPLAY_API_VERSION, &replay_exp));
    ARK_CHECK(replay_exp.api_table != nullptr && replay_exp.struct_size == sizeof(ArkReplayAPI));
    const auto* replay_api = static_cast<const ArkReplayAPI*>(replay_exp.api_table);
    ARK_CHECK(replay_api->is_ready && replay_api->is_ready());

    // Offline mode permits playback while the clean recording remains eligible for PB.
    host.module_registry().notify_sandbox_changed(ARK_SANDBOX_OFFLINE);
    loader.set_sandbox_mode(ARK_SANDBOX_OFFLINE);

    ArkModApiExport modes_exp{};
    ARK_CHECK(api.import_mod_api(ARK_MODES_API_MOD_ID, ARK_MODES_API_NAME,
                                 ARK_MODES_API_VERSION, &modes_exp));
    const auto* modes_api = static_cast<const ArkModesAPI*>(modes_exp.api_table);
    ARK_CHECK(modes_api && !modes_api->is_modifier_enabled("ark:mirror"));

    // Attach a mock GameScene root handle on CocosBridge for Ghost HUD overlay verification
    auto* cocos = host.module_registry().service<CocosBridge>();
    auto* isolator = host.module_registry().service<OnlineSyncIsolator>();
    auto* input_pipe = host.module_registry().service<AdvancedInputService>();
    ARK_CHECK(cocos != nullptr && isolator != nullptr && input_pipe != nullptr && raw_mock_ops != nullptr);

    void* const mock_game_scene = reinterpret_cast<void*>(0x20000);
    const ArkNodeHandle game_root = cocos->register_scene_root(mock_game_scene, "GameScene");
    ARK_CHECK(game_root != kInvalidNodeHandle && cocos->is_valid(game_root));

    // Run #1: Auto-record via zero-JSON binary hot-path events
    replay_api->set_auto_record(true);
    replay_api->set_auto_pb_ghost(true);
    replay_api->set_ghost_hud_enabled(true);
    ARK_CHECK(replay_api->is_auto_record_enabled());

    host.module_registry().events().publish(ChartReadyEvent{
        RuntimeChartEvent{mock_game_scene, game_root, "dogfood_song", 2, 99}});
    ARK_CHECK(replay_api->is_recording());

    // Touch samples + judgements + frame ticks flow purely through binary ModBus events
    host.module_registry().events().publish(TouchSampleEvent{ARK_TRACK_TOUCH_BEGIN, 1, 320.0f, 180.0f});
    host.module_registry().events().publish(TouchSampleEvent{ARK_TRACK_TOUCH_END, 1, 320.0f, 180.0f});

    // Publish binary note_judged + frame events with concrete live snapshots
    auto publish_judged = [&](int32_t t_ms, int32_t score, int32_t combo, int32_t mp, int32_t p) {
        ArkGameplayNoteJudgedEvent nev{};
        nev.note.judge_type = 0;
        nev.note.note_kind = 1;
        nev.note.note_time_ms = t_ms;
        nev.note.hit_time_ms = t_ms;
        nev.note.delta_ms = -2;
        nev.note.lane = 2.0f;
        nev.note.mean_delta_ms = -2.0;
        nev.note.unstable_rate = 18.5;
        nev.snapshot.active = 1;
        nev.snapshot.time_ms = t_ms;
        nev.snapshot.score = score;
        nev.snapshot.combo = combo;
        nev.snapshot.hp = 92.0f;
        nev.snapshot.max_pure = mp;
        nev.snapshot.pure = p;
        (void)loader.mod_bus().publish_binary("ark", ARK_GAMEPLAY_TOPIC_NOTE_JUDGED,
                                              ARK_GAMEPLAY_TAG_NOTE_JUDGED, &nev, sizeof(nev));
    };
    publish_judged(1000, 4950000, 100, 95, 5);
    publish_judged(2000, 9920000, 200, 192, 8);

    LiveGameplayState final_st{};
    final_st.active = true;
    final_st.finished = true;
    final_st.time_ms = 2500;
    final_st.score = 9920000;
    final_st.combo = 200;
    final_st.hp = 92.0f;
    final_st.max_pure = 192;
    final_st.pure = 8;
    GameplayTelemetry final_tel{};
    final_tel.mean_delta_ms = -2.0;
    final_tel.unstable_rate = 18.5;
    {
        const RuntimeSceneEvent sc{"GameScene", mock_game_scene, game_root, true};
        const RuntimeGameExitEvent ge{sc, &final_st, &final_tel, nullptr, {}, 2};
        host.module_registry().events().publish(GameplayExitEvent{&ge});
    }
    ARK_CHECK(!replay_api->is_recording());

    // PB index updated and persisted to disk under mod_data/ark.replay/!
    char pb_id[128]{};
    ARK_CHECK(replay_api->get_pb_replay_id("dogfood_song", 2, pb_id, sizeof(pb_id)));
    ARK_CHECK(pb_id[0] != '\0');

    // Verify ARKREP01 v1 binary archive magic + IEEE 802.3 CRC32 + Lua `ark.replay.get` roundtrip!
    const fs::path rep_file = tmp / "mod_data" / "ark.replay" / (std::string(pb_id) + ".arkrep");
    ARK_CHECK(fs::is_regular_file(rep_file));
    {
        std::ifstream in(rep_file, std::ios::binary);
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        ARK_CHECK(bytes.size() > 16);
        ARK_CHECK(std::memcmp(bytes.data(), "ARKREP01", 8) == 0);
        const uint32_t stored_crc =
            static_cast<uint32_t>(bytes[8]) |
            (static_cast<uint32_t>(bytes[9]) << 8) |
            (static_cast<uint32_t>(bytes[10]) << 16) |
            (static_cast<uint32_t>(bytes[11]) << 24);
        ARK_CHECK(core::crc32_compute(bytes.data() + 12, bytes.size() - 12) == stored_crc);

        std::string lua_err;
        const std::string lua_check =
            std::string("local d = assert(ark.replay.get('") + pb_id + "'))\n"
            "assert(d.summary.song_id == 'dogfood_song')\n"
            "assert(d.summary.difficulty == 2)\n"
            "assert(d.summary.total_score == 9920000)\n"
            "assert(d.summary.chart_revision == 99)\n"
            "assert(#d.summary.active_modifiers == 0 and not d.summary.not_saved)\n"
            "assert(d.touch_count == 2 and d.judge_count == 2 and d.checkpoint_count == 2)\n";
        ARK_CHECK(host.lua_host()->execute_script("mod.m84_verify", 0, lua_check, &lua_err));
    }

    // Run #2: Auto-PB Ghost pace comparison + ArkUiTreeAPI v1.1 HUD overlay + binary ghost_pace event!
    int ghost_bin_events = 0;
    int32_t last_bin_score_delta = 0;
    struct GhostCap {
        int* count;
        int32_t* delta;
    } gcap{&ghost_bin_events, &last_bin_score_delta};
    const uint64_t gp_bin_sub = api.subscribe_binary_event(
        peer_ctx, ARK_REPLAY_TOPIC_GHOST_PACE,
        [](const ArkModBinaryEvent* ev, void* ud) {
            if (!ev || !ud || ev->type_tag != ARK_REPLAY_TAG_GHOST_PACE ||
                ev->struct_size < sizeof(ArkGhostPaceSnapshot)) return;
            const auto* p = static_cast<const ArkGhostPaceSnapshot*>(ev->payload_data);
            auto* c = static_cast<GhostCap*>(ud);
            ++(*c->count);
            *c->delta = p->score_delta;
        },
        &gcap);
    ARK_CHECK(gp_bin_sub != 0);

    const size_t nodes_before = raw_mock_ops->owned_nodes.size();
    host.module_registry().events().publish(ChartReadyEvent{
        RuntimeChartEvent{mock_game_scene, game_root, "dogfood_song", 2, 99}});

    // Emit frame at t=2000ms with live score 9800000 (120000 behind PB 9920000)
    LiveGameplayState behind_st{};
    behind_st.active = true;
    behind_st.time_ms = 2000;
    behind_st.score = 9800000;
    behind_st.combo = 180;
    behind_st.hp = 80.0f;
    behind_st.max_pure = 175;
    behind_st.pure = 5;
    host.module_registry().events().publish(GameplayFrameEvent{&behind_st});

    ArkGhostPaceSnapshot pace{};
    ARK_CHECK(replay_api->get_ghost_pace(&pace));
    ARK_CHECK(pace.active && pace.ghost_score == 9920000 && pace.live_score == 9800000);
    ARK_CHECK(pace.score_delta == -120000 && pace.pace_sign == -1);
    ARK_CHECK(ghost_bin_events >= 1 && last_bin_score_delta == -120000);
    // Ghost HUD created via ArkUiTreeAPI v1.1 handle-based overlay API!
    ARK_CHECK(raw_mock_ops->owned_nodes.size() >= nodes_before + 2);
    bool found_ghost_label = false;
    for (size_t i = nodes_before; i < raw_mock_ops->owned_nodes.size(); ++i) {
        if (raw_mock_ops->owned_nodes[i]->text.find("-120000") != std::string::npos) {
            found_ghost_label = true;
            break;
        }
    }
    ARK_CHECK(found_ghost_label);

    // Exit gameplay cleanly tears down Ghost HUD and auto-PB ghost
    LiveGameplayState abort_st{};
    abort_st.finished = false;
    {
        const RuntimeSceneEvent sc{"GameScene", mock_game_scene, game_root, true};
        const RuntimeGameExitEvent ge{sc, &abort_st, nullptr, nullptr, {}, 2};
        host.module_registry().events().publish(GameplayExitEvent{&ge});
    }

    // Offline Playback: fail-closed in STANDARD sandbox, succeeds in OFFLINE sandbox,
    // latches NOT SAVED via ArkGameplayAPI v1.1, activates faithful recorded playback via ArkInputPipelineAPI, and seeks!
    loader.set_sandbox_mode(ARK_SANDBOX_STANDARD);
    ARK_CHECK(!replay_api->start_playback("mod.viewer", pb_id, false, true));

    loader.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    isolator->begin_gameplay_session("dogfood_song", mock_game_scene);
    ARK_CHECK(!isolator->is_session_modified());
    ARK_CHECK(!input_pipe->status().autoplay_active);
    ARK_CHECK(!input_pipe->status().replay_playback_active);
    ARK_CHECK(replay_api->start_playback("mod.viewer", pb_id, false, true));
    ARK_CHECK(isolator->is_session_modified());
    ARK_CHECK(isolator->should_force_result_not_saved("dogfood_song"));
    ARK_CHECK(input_pipe->status().replay_playback_active);
    ARK_CHECK(!input_pipe->status().autoplay_active);

    ARK_CHECK(replay_api->seek_playback(1500));
    ArkReplayPlaybackSnapshot pb_snap{};
    ARK_CHECK(replay_api->get_playback_snapshot(&pb_snap));
    ARK_CHECK(pb_snap.active && pb_snap.free_camera && pb_snap.time_ms == 1500);
    ARK_CHECK(pb_snap.expected_score == 4950000 && pb_snap.judge_cursor == 1);

    replay_api->stop_playback();
    ARK_CHECK(!input_pipe->status().replay_playback_active);
    ARK_CHECK(!input_pipe->status().autoplay_active);

    // Unloading standalone native extensions cleanly removes ("ark", "replay") & ("ark", "modes")
    // while preserving all kernel ("ark", "gameplay"/"ui_tree") APIs!
    loader.shutdown_native_mods();
    ARK_CHECK(!api.import_mod_api(ARK_REPLAY_API_MOD_ID, ARK_REPLAY_API_NAME, 0, &replay_exp));
    ARK_CHECK(!api.import_mod_api(ARK_MODES_API_MOD_ID, ARK_MODES_API_NAME, 0, &modes_exp));
    ArkModApiExport gp_still{};
    ARK_CHECK(api.import_mod_api(ARK_GAMEPLAY_API_MOD_ID, ARK_GAMEPLAY_API_NAME,
                                 ARK_GAMEPLAY_API_VERSION, &gp_still));
    ArkModApiExport ui_still{};
    ARK_CHECK(api.import_mod_api(ARK_UI_TREE_API_MOD_ID, ARK_UI_TREE_API_NAME,
                                 ARK_UI_TREE_API_VERSION, &ui_still));
    replay_dso.close();
#endif

    loader.revoke_mod_context(peer_ctx);
    host.shutdown();
    fs::remove_all(tmp, ec);
}

void test_lua_api_stability_tiers_and_manifest_gating() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    // 1. SemVerRange::targets_pre_1_0 & ModManifest::allows_experimental_apis
    {
        ModManifest m_v2_stable{};
        m_v2_stable.manifest_version = 2;
        m_v2_stable.id = "test.v2_stable";
        m_v2_stable.version = {1, 0, 0};
        m_v2_stable.loader_api = "^1.0.0";
        m_v2_stable.loader_api_range = SemVerRange::parse("^1.0.0");
        ARK_CHECK(!m_v2_stable.allows_experimental_apis());

        ModManifest m_v2_optin = m_v2_stable;
        m_v2_optin.id = "test.v2_optin";
        m_v2_optin.experimental_apis = true;
        ARK_CHECK(m_v2_optin.allows_experimental_apis());

        // ModResolver succeeds for opt-in mod on v1.0.0 and emits an ADR-003 warning
        const auto plan = ModResolver::resolve({m_v2_stable, m_v2_optin}, SemVer{1, 0, 0});
        ARK_CHECK(plan.ok());
        ARK_CHECK(plan.warnings.size() == 1);
        ARK_CHECK(plan.warnings[0].find("test.v2_optin") != std::string::npos);

        // Pre-1.0 loader_api range explicitly targets 0.x
        ModManifest m_v2_pre1{};
        m_v2_pre1.manifest_version = 2;
        m_v2_pre1.loader_api_range = SemVerRange::parse("^0.7.0");
        ARK_CHECK(m_v2_pre1.loader_api_range->targets_pre_1_0());
        ARK_CHECK(m_v2_pre1.allows_experimental_apis());

        // Legacy Manifest v1 preserves compatibility
        ModManifest m_v1{};
        m_v1.manifest_version = 1;
        ARK_CHECK(m_v1.allows_experimental_apis());
    }

    // 2. ModScanner parses `experimental_apis` bool and rejects non-bool in Manifest v2
    {
        std::string scan_err;
        const auto bad = ModScanner::parse_manifest_json(
            R"({"manifest_version":2,"id":"bad.exp","version":"1.0.0","loader_api":"^1.0.0","experimental_apis":"yes"})",
            "/tmp/bad", &scan_err);
        ARK_CHECK(!bad.has_value() && scan_err.find("experimental_apis") != std::string::npos);

        const auto good = ModScanner::parse_manifest_json(
            R"({"manifest_version":2,"id":"good.exp","version":"1.0.0","loader_api":"^1.0.0","experimental_apis":true})",
            "/tmp/good", &scan_err);
        ARK_CHECK(good.has_value() && good->manifest.experimental_apis);
        ARK_CHECK(good->manifest.allows_experimental_apis());
    }

    // 3. Full RuntimeHost end-to-end verification:
    //    - api_metadata([ns], [stability]) exposes & filters stable/experimental/deprecated
    //    - Manifest v2 strict mod WITHOUT experimental_apis is blocked from ark.ipc & ark.ui.csb
    //    - Manifest v2 mod WITH experimental_apis=true succeeds on ark.ui.csb & ark.ipc
    //    - Deprecated ark.anim.* executes cleanly and logs warning strictly ONCE per (mod, api)
    const fs::path tmp = fs::temp_directory_path() / "ark_m8_7_stability_tiers_test";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp / "mods", ec);
    fs::create_directories(tmp / "cache", ec);
    fs::create_directories(tmp / "logs", ec);

    class TempStorage final : public IStorageProvider {
    public:
        explicit TempStorage(fs::path root) : root_(std::move(root)) {}
        std::string mods_root_dir() const override { return (root_ / "mods").generic_string(); }
        std::string logs_dir() const override { return (root_ / "logs").generic_string(); }
        std::string cache_dir() const override { return (root_ / "cache").generic_string(); }
        bool file_exists(std::string_view p) const override {
            std::error_code e;
            return fs::is_regular_file(fs::path(p), e);
        }
    private:
        fs::path root_;
    };

    RuntimeHostConfig cfg;
    configure_first_party_extensions(cfg);
    cfg.open_first_party_extension = make_test_first_party_dso_opener();
    cfg.platform = "host-test";
    cfg.base_files_dir = tmp.generic_string();
    cfg.auto_provision_builtin_manager = false;
    cfg.image = std::make_unique<DummyBinaryImage>();
    cfg.hook_backend = std::make_unique<WritableVTableHookBackend>();
    cfg.logger = std::make_unique<ConsoleLogger>();
    cfg.storage = std::make_unique<TempStorage>(tmp);
    cfg.create_node_ops = [](const IBinaryImage&, ILogger*, const RttiResolver*) {
        return std::make_unique<MockNodeOps>();
    };

    RuntimeHost host;
    const auto summary = host.start(std::move(cfg));
    ARK_CHECK(summary.error.empty() && host.is_started());
    auto* lua = host.lua_host();
    ARK_CHECK(lua != nullptr);

    // Register a synthetic Deprecated test API to verify ADR-003 warn-once enforcement
    static const LuaFunctionSpec kDepTestSpecs[] = {
        {"old_fn", +[](lua_State*) -> int { return 0; },
         ARK_CAP_NONE, LuaAccessTier::Standard, LuaThreadAffinity::Any,
         "() -> nil", "1.0", "synthetic deprecated API", false, LuaApiStability::Deprecated},
    };
    lua->register_namespace({"_test_dep", kDepTestSpecs, 1, "1.0", "synthetic deprecated test namespace"});

    std::string err;
    ARK_CHECK(lua->execute_script("mod.meta_probe", 10, R"LUA(
        assert(ark.anim == nil, "legacy ark.anim namespace must be removed in v2.3.0")
        assert(ark.mods == nil, "legacy ark.mods namespace must be removed in v2.3.0")
        assert(ark.mod_settings == nil, "legacy ark.mod_settings namespace must be unified into ark.settings")
        local exp = assert(ark.registry.api_metadata("", "experimental"))
        local dep = assert(ark.registry.api_metadata("", "deprecated"))
        local st  = assert(ark.registry.api_metadata("", "stable"))
        assert(#exp >= 84, "expected >= 84 experimental APIs after cost-graph tightening")
        assert(#dep >= 1, "expected >= 1 deprecated test API")
        assert(#st >= 520, "expected >= 520 stable APIs")
        for _, item in ipairs(exp) do assert(item.stability == "experimental") end
        for _, item in ipairs(dep) do assert(item.stability == "deprecated") end
        local ipc_exp = assert(ark.registry.api_metadata("ipc", "experimental"))
        assert(#ipc_exp >= 10)
        local results_exp = assert(ark.registry.api_metadata("results", "experimental"))
        assert(#results_exp == 5)
        local bad, berr = ark.registry.api_metadata("", "unknown_tier")
        assert(bad == nil and type(berr) == "string")
    )LUA", &err));

    // Strict Manifest v2 mod (experimental_apis = false): blocked from experimental APIs
    lua->set_mod_capabilities("mod.strict_v2", ARK_CAP_LOCAL_IPC | ARK_CAP_HUD_OVERLAY | ARK_CAP_CUSTOM_CHART);
    lua->set_mod_experimental_apis("mod.strict_v2", false);
    ARK_CHECK(lua->execute_script("mod.strict_v2", 10, R"LUA(
        local ok1, err1 = ark.ipc.is_running()
        assert(ok1 == nil and type(err1) == "string" and err1:find("experimental_apis", 1, true))
        local ok2, err2 = ark.ui.csb.recent_loads()
        assert(ok2 == nil and type(err2) == "string" and err2:find("experimental_apis", 1, true))
        local ok3, err3 = ark.results.is_active()
        assert(ok3 == nil and type(err3) == "string" and err3:find("experimental_apis", 1, true))
        local ok4, err4 = ark.ui.tree.reparent(0, 0)
        assert(ok4 == nil and type(err4) == "string" and err4:find("experimental_apis", 1, true))
        local ok5, err5 = ark.gfx.compile_shader("x", "")
        assert(ok5 == nil and type(err5) == "string" and err5:find("experimental_apis", 1, true))
        local ok6, err6 = ark.partners.list_custom()
        assert(ok6 == nil and type(err6) == "string" and err6:find("experimental_apis", 1, true))
        -- Stable APIs remain 100% accessible
        assert(type(ark.live_art.is_ready()) == "boolean")
        assert(type(ark.gfx.is_ready()) == "boolean")
        assert(type(ark.partners.status()) == "table")
    )LUA", &err));

    // Opt-in Manifest v2 mod (experimental_apis = true): experimental APIs succeed
    lua->set_mod_capabilities("mod.optin_v2", ARK_CAP_LOCAL_IPC | ARK_CAP_HUD_OVERLAY | ARK_CAP_CUSTOM_CHART);
    lua->set_mod_experimental_apis("mod.optin_v2", true);
    ARK_CHECK(lua->execute_script("mod.optin_v2", 10, R"LUA(
        assert(type(ark.ipc.is_running()) == "boolean")
        assert(type(ark.ui.csb.recent_loads()) == "table")
        assert(type(ark.results.is_active()) == "boolean")
        assert(type(ark.partners.list_custom()) == "table")
    )LUA", &err));

    // Deprecated API executes cleanly and emits warning strictly once per (mod, api)
    const size_t warns_before = lua->deprecated_warning_count();
    ARK_CHECK(lua->execute_script("mod.strict_v2", 10, R"LUA(
        assert(ark._test_dep.old_fn() == nil)
        assert(ark._test_dep.old_fn() == nil)
        assert(ark._test_dep.old_fn() == nil)
    )LUA", &err));
    ARK_CHECK(lua->deprecated_warning_count() == warns_before + 1);

    // Unloading the mod clears its one-time warning entry and policy cleanly
    lua->remove_callbacks_for_mod("mod.strict_v2");
    ARK_CHECK(lua->deprecated_warning_count() == warns_before);

    host.shutdown();
    fs::remove_all(tmp, ec);
}

void test_native_lua_bridge_and_standalone_replay_isolation() {
    using namespace ark::core;
    using namespace ark::runtime;

    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path tmp = fs::temp_directory_path() / ("ark_m9_2_bridge_" + std::to_string(stamp));
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);

    RuntimeHostConfig cfg;
    configure_first_party_extensions(cfg);
#ifdef ARK_EXT_REPLAY_PLUGIN_PATH
    cfg.open_first_party_extension = make_test_first_party_dso_opener();
#endif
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
    const auto summary = host.start(std::move(cfg));
    ARK_CHECK(summary.error.empty() && host.is_started());

    auto& loader = *host.loader();
    auto& lua = *host.lua_host();
    const ArkHostAPI& api = loader.host_api();
    ARK_CHECK(api.api_version == ARK_API_VERSION_PACKED);
    const auto* lua_bridge = ark::sdk::import_api<ArkHostLuaBridgeAPI>(&api);
    ARK_CHECK(lua_bridge != nullptr);
    ARK_CHECK(ARK_API_HAS_FIELD(lua_bridge, ArkHostLuaBridgeAPI, unregister_lua_hook_payload));

    // 1. Namespace isolation & squatting defense
    const ArkModContext* third_a = loader.issue_test_mod_context("com.example.alpha", ARK_CAP_NONE, false);
    const ArkModContext* third_b = loader.issue_test_mod_context("com.example.beta", ARK_CAP_NONE, false);
    const ArkModContext* first_party = loader.issue_test_mod_context("ark.demo", ARK_CAP_NONE, true);
    ARK_CHECK(third_a && third_b && first_party);

    BridgeTestState state{lua_bridge, third_a, {}, ARK_INVALID_LUA_CALLBACK_REF, 0};

    ArkNativeLuaFunctionSpec funcs[] = {
        {"echo", fn_echo, &state, ARK_CAP_NONE, ARK_LUA_TIER_STANDARD, ARK_LUA_THREAD_MAIN_GL,
         ARK_LUA_STABILITY_STABLE, "(tbl?) -> string, table?", "1.1", "Echo caller & table", false, {0, 0, 0, 0, 0, 0, 0}},
        {"raise_err", fn_raise_err, &state, ARK_CAP_NONE, ARK_LUA_TIER_STANDARD, ARK_LUA_THREAD_MAIN_GL,
         ARK_LUA_STABILITY_STABLE, "()", "1.1", "Raises Lua error safely", false, {0, 0, 0, 0, 0, 0, 0}},
        {"on_ping", fn_register_cb, &state, ARK_CAP_NONE, ARK_LUA_TIER_STANDARD, ARK_LUA_THREAD_MAIN_GL,
         ARK_LUA_STABILITY_STABLE, "(fn) -> boolean", "1.1", "Retains Lua callback", false, {0, 0, 0, 0, 0, 0, 0}},
        {"need_hud", fn_noop_ok, &state, ARK_CAP_HUD_OVERLAY, ARK_LUA_TIER_STANDARD, ARK_LUA_THREAD_MAIN_GL,
         ARK_LUA_STABILITY_STABLE, "() -> boolean", "1.1", "Capability gated", true, {0, 0, 0, 0, 0, 0, 0}},
        {"offline_only", fn_noop_ok, &state, ARK_CAP_NONE, ARK_LUA_TIER_OFFLINE_ONLY, ARK_LUA_THREAD_MAIN_GL,
         ARK_LUA_STABILITY_STABLE, "() -> boolean", "1.1", "Offline tier gated", false, {0, 0, 0, 0, 0, 0, 0}},
        {"exp_fn", fn_noop_ok, &state, ARK_CAP_NONE, ARK_LUA_TIER_STANDARD, ARK_LUA_THREAD_MAIN_GL,
         ARK_LUA_STABILITY_EXPERIMENTAL, "() -> boolean", "1.1", "Experimental gated (ADR-003)", false, {0, 0, 0, 0, 0, 0, 0}},
        {"dep_fn", fn_noop_ok, &state, ARK_CAP_NONE, ARK_LUA_TIER_STANDARD, ARK_LUA_THREAD_MAIN_GL,
         ARK_LUA_STABILITY_DEPRECATED, "() -> boolean", "1.1", "Deprecated warning (ADR-003)", false, {0, 0, 0, 0, 0, 0, 0}},
    };

    auto try_reg = [&](const ArkModContext* ctx, const char* ns_path) {
        ArkNativeLuaNamespaceSpec ns{ns_path, funcs, std::size(funcs), "1.1", "Test native ns",
                                     ARK_LUA_STABILITY_STABLE, {0, 0, 0, 0}};
        return lua_bridge->register_lua_namespace(ctx, &ns);
    };

    // Third-party mod CANNOT squat top-level, reserved core, or another mod's `ext.*` namespace
    ARK_CHECK(!try_reg(third_a, "replay"));
    ARK_CHECK(!try_reg(third_a, "vfs"));
    ARK_CHECK(!try_reg(third_a, "events"));
    ARK_CHECK(!try_reg(third_a, "demo"));
    ARK_CHECK(!try_reg(third_a, "ext.com.example.beta"));
    // First-party extension ALSO cannot clobber reserved core namespaces or built-in namespaces
    ARK_CHECK(!try_reg(first_party, "vfs"));
    ARK_CHECK(!try_reg(first_party, "events"));
    ARK_CHECK(!try_reg(first_party, "registry"));
    // First-party extension CAN register its own top-level namespace
    ARK_CHECK(try_reg(first_party, "demo"));
    // Third-party mod CAN register its own `ext.<mod_id>` namespace, and peer mod CANNOT clobber it
    ARK_CHECK(try_reg(third_a, "ext.com.example.alpha"));
    ARK_CHECK(!try_reg(third_b, "ext.com.example.alpha"));

    // 2. Configure two Lua mods: one restricted (Manifest v2 ^1.0.0, no caps, no experimental) and one privileged
    lua.set_mod_capabilities("lua.restricted", ARK_CAP_NONE);
    lua.set_mod_experimental_apis("lua.restricted", false);
    lua.set_mod_capabilities("lua.privileged", ARK_CAP_HUD_OVERLAY);
    lua.set_mod_experimental_apis("lua.privileged", true);

    std::string err;
    auto run = [&](std::string_view mod_id, std::string_view script) {
        const bool ok = lua.execute_script(mod_id, 0, script, &err);
        if (!ok) std::cerr << "[" << mod_id << "] " << err << '\n';
        return ok;
    };

    // 3. Unforgeable caller identity, ADR-001 read-only proxy, table roundtrip, lua_set_error, capability/offline/ADR-003 gating
    ARK_CHECK(run("lua.restricted", R"LUA(
        local ns = assert(ark.ext.com.example.alpha)
        -- ADR-001 read-only proxy enforcement
        local ro1 = pcall(function() ns.echo = function() end end)
        assert(not ro1, "native Lua namespace must be read-only")
        local ro2 = pcall(function() rawset(ns, "hijack", 1) end)
        assert(not ro2, "rawset must not bypass native Lua namespace read-only proxy")

        -- Table & multi-value roundtrip + unforgeable caller_mod_id
        local caller, out = ns.echo({ "hello", x = 21 })
        assert(caller == "lua.restricted")
        assert(out.doubled_x == 42 and out.arr_len == 1 and out.ok == true and out.half == 3.5)
        assert(out[1] == "hello")

        -- Controlled lua_set_error caught cleanly by pcall
        local ok_err, msg = pcall(ns.raise_err)
        assert(not ok_err and tostring(msg):find("controlled native bridge error", 1, true))

        -- Capability gate blocks missing ARK_CAP_HUD_OVERLAY
        local r_cap, e_cap = ns.need_hud()
        assert(r_cap == nil and tostring(e_cap):find("missing required capability", 1, true))

        -- Offline tier gate blocks under ARK_SANDBOX_STANDARD
        local r_off, e_off = ns.offline_only()
        assert(r_off == nil and tostring(e_off):find("offline sandbox required", 1, true))

        -- ADR-003 experimental gate blocks without opt-in
        local r_exp, e_exp = ns.exp_fn()
        assert(r_exp == nil and tostring(e_exp):find("experimental API", 1, true))

        -- ADR-003 deprecated warning fires once per (mod, api)
        assert(ns.dep_fn() == true)
        assert(ns.dep_fn() == true)

        -- Capture closure reference to test post-unload stale call safety later
        _G.captured_echo = ns.echo
    )LUA"));
    ARK_CHECK(state.last_caller == "lua.restricted");
    ARK_CHECK(lua.deprecated_warning_count() >= 1);

    // Switch sandbox to OFFLINE and verify privileged mod passes all gates + retained callback invocation
    lua.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    loader.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    ARK_CHECK(run("lua.privileged", R"LUA(
        local ns = assert(ark.ext.com.example.alpha)
        assert(ns.need_hud() == true)
        assert(ns.offline_only() == true)
        assert(ns.exp_fn() == true)

        _G.pings = {}
        assert(ns.on_ping(function(payload)
            table.insert(_G.pings, payload.seq .. ":" .. payload.tag)
            return payload.seq, 2.0 ^ 63
        end))
    )LUA"));
    ARK_CHECK(state.retained_cb != ARK_INVALID_LUA_CALLBACK_REF);

    struct PingArgs {
        const ArkHostLuaBridgeAPI* api;
        int64_t seq;
        const char* tag;
    } ping1{lua_bridge, 7, "v2.0"};
    auto setup = [](ArkLuaCallContext* call, void* ud) {
        const auto* p = static_cast<const PingArgs*>(ud);
        if (!p->tag) {
            p->api->lua_set_error(call, "missing tag");
            return;
        }
        const auto table = p->api->lua_create_table(call, 0, 2);
        const ArkValue seq = mk_int(p->seq);
        const ArkValue tag = mk_str(p->tag);
        p->api->lua_table_set_field(call, table, "seq", &seq);
        p->api->lua_table_set_field(call, table, "tag", &tag);
        const ArkValue value = mk_tbl(table);
        p->api->lua_push_result(call, &value);
    };
    auto check_result = [](ArkLuaCallContext* call, const ArkValue* values, size_t count, void* ud) {
        const auto* expected = static_cast<const PingArgs*>(ud);
        if (count != 2 || values[0].type != ARK_VAL_INT || values[0].int_val != expected->seq ||
            values[1].type != ARK_VAL_NUMBER || values[1].num_val != 0x1p63 || values[1].int_val != 0) {
            expected->api->lua_set_error(call, "invalid ping result");
        }
    };
    auto invoke = [&](PingArgs& input) {
        return lua_bridge->lua_invoke_callback_ex(third_a, state.retained_cb, setup, &input, check_result, &ping1);
    };
    PingArgs missing{lua_bridge, 6, nullptr};
    PingArgs mismatch{lua_bridge, 6, "bad"};
    ARK_CHECK(!invoke(missing));
    ARK_CHECK(!invoke(mismatch));
    ARK_CHECK(invoke(ping1));
    ARK_CHECK(run("lua.privileged",
        "assert(#_G.pings == 2 and _G.pings[1] == '6:bad' and _G.pings[2] == '7:v2.0')"));

    // Unloading the Lua caller mod automatically prunes its retained native callbacks!
    lua.remove_callbacks_for_mod("lua.privileged");
    ARK_CHECK(!lua_bridge->lua_invoke_callback(third_a, state.retained_cb, nullptr, nullptr));

    // Also verify sibling third-party namespace survives peer unload
    ARK_CHECK(try_reg(third_b, "ext.com.example.beta"));

    // 4. Hot unload of native extension invalidates per-mod lazy `ark` cache AND makes stale closures return nil, err safely
    loader.revoke_mod_context(third_a);
    loader.revoke_mod_context(first_party);

    ARK_CHECK(run("lua.restricted", R"LUA(
        assert(ark.demo == nil, "first-party native namespace must disappear on context revoke")
        assert(ark.ext.com.example.alpha == nil, "revoked third-party native namespace must disappear")
        assert(type(ark.ext.com.example.beta) == "table", "sibling third-party namespace must remain intact")
        local r, e = _G.captured_echo()
        assert(r == nil and tostring(e):find("unloaded", 1, true), "stale captured closure must fail safely")
    )LUA"));
    loader.revoke_mod_context(third_b);

    // The standalone extension owns the Lua namespace independently of the runtime module registry.
    ARK_CHECK(host.module_registry().find("replay") == nullptr);
    const auto replay_meta = lua.list_bindings("replay");
    ARK_CHECK(replay_meta.size() == 30);
    ARK_CHECK(host.registry_service()->host_profile().api_version == ARK_API_VERSION_PACKED);

    host.shutdown();
    fs::remove_all(tmp, ec);
}

void test_all_first_party_extensions_externalized() {
    using namespace ark::core;
    using namespace ark::runtime;
    std::cout << "[TEST] Pure-kernel topology & 6 standalone C-ABI v2.0 first-party extensions\n";

    // 1. Topology lock: 0 in-process extensions (all first-party extensions externalized)
    static_assert(manifests::kExtensionModuleCount == 0u);

    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path tmp = fs::temp_directory_path() / ("ark_m9_4_ext_" + std::to_string(stamp));
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);

    MockNodeOps* raw_ops = nullptr;
    RuntimeHostConfig cfg;
    configure_first_party_extensions(cfg);
    cfg.open_first_party_extension = make_test_first_party_dso_opener();
    cfg.platform = "host-test";
    cfg.base_files_dir = tmp.generic_string();
    cfg.auto_provision_builtin_manager = false;
    cfg.image = std::make_unique<DummyBinaryImage>();
    cfg.hook_backend = std::make_unique<WritableVTableHookBackend>();
    cfg.logger = std::make_unique<ConsoleLogger>();
    cfg.storage = std::make_unique<TempDirectoryStorage>(tmp);
    cfg.create_node_ops = [&](const IBinaryImage&, ILogger*, const RttiResolver*) {
        auto ops = std::make_unique<MockNodeOps>();
        raw_ops = ops.get();
        return ops;
    };

    RuntimeHost host;
    const auto summary = host.start(std::move(cfg));
    ARK_CHECK(summary.error.empty() && host.is_started());

    // 2. Zero in-process extension modules inside ModuleRegistry
    auto& reg = host.module_registry();
    ARK_CHECK(reg.module_count() == manifests::kKernelModuleCount);
    ARK_CHECK(reg.find("live_art") == nullptr);
    ARK_CHECK(reg.find("world") == nullptr);
    ARK_CHECK(reg.find("partners") == nullptr);
    ARK_CHECK(reg.find("story") == nullptr);
    ARK_CHECK(reg.find("modes") == nullptr);
    ARK_CHECK(reg.find("replay") == nullptr);

    // 3. C-ABI v2.0 bootstrap + layered ark:lua_bridge & ark:binding contracts present
    auto& loader = *host.loader();
    const ArkHostAPI& api = loader.host_api();
    ARK_CHECK(api.api_version == ARK_API_VERSION_PACKED);
    const auto* lua_bridge = ark::sdk::import_api<ArkHostLuaBridgeAPI>(&api);
    const auto* binding_api = ark::sdk::import_api<ArkHostBindingAPI>(&api);
    ARK_CHECK(lua_bridge != nullptr && binding_api != nullptr);
    ARK_CHECK(ARK_API_HAS_FIELD(lua_bridge, ArkHostLuaBridgeAPI, lua_table_foreach));
    ARK_CHECK(ARK_API_HAS_FIELD(lua_bridge, ArkHostLuaBridgeAPI, lua_invoke_callback_ex));
    ARK_CHECK(ARK_API_HAS_FIELD(lua_bridge, ArkHostLuaBridgeAPI, register_lua_scene_role));
    ARK_CHECK(ARK_API_HAS_FIELD(lua_bridge, ArkHostLuaBridgeAPI, register_lua_hook_payload));
    ARK_CHECK(ARK_API_HAS_FIELD(binding_api, ArkHostBindingAPI, query_symbol));

    // 4. All 5 standalone ModBus native APIs exported by DSOs
    auto& bus = loader.mod_bus();
    ArkModApiExport exp_la{}, exp_pt{}, exp_st{}, exp_md{}, exp_rp{};
    ARK_CHECK(bus.import_native_api(ARK_LIVE_ART_API_MOD_ID, ARK_LIVE_ART_API_NAME, ARK_LIVE_ART_API_VERSION, &exp_la));
    ARK_CHECK(bus.import_native_api(ARK_PARTNER_API_MOD_ID, ARK_PARTNER_API_NAME, ARK_PARTNER_API_VERSION, &exp_pt));
    ARK_CHECK(bus.import_native_api(ARK_STORY_VN_API_MOD_ID, ARK_STORY_VN_API_NAME, ARK_STORY_VN_API_VERSION, &exp_st));
    ARK_CHECK(bus.import_native_api(ARK_MODES_API_MOD_ID, ARK_MODES_API_NAME, ARK_MODES_API_VERSION, &exp_md));
    ARK_CHECK(bus.import_native_api(ARK_REPLAY_API_MOD_ID, ARK_REPLAY_API_NAME, ARK_REPLAY_API_VERSION, &exp_rp));
    ARK_CHECK(exp_la.api_table && exp_pt.api_table && exp_st.api_table && exp_md.api_table && exp_rp.api_table);

    // 5. All 6 extension Lua namespaces registered via Native-to-Lua Bridge (legacy anim removed in v2.3.0)
    auto& lua = *host.lua_host();
    ARK_CHECK(!lua.list_bindings("live_art").empty());
    ARK_CHECK(lua.list_bindings("anim").empty());
    ARK_CHECK(!lua.list_bindings("partners").empty());
    ARK_CHECK(!lua.list_bindings("story").empty());
    ARK_CHECK(!lua.list_bindings("world").empty());
    ARK_CHECK(!lua.list_bindings("modes").empty());
    ARK_CHECK(!lua.list_bindings("replay").empty());

    // Enter offline sandbox across all modules + standalone extensions
    reg.notify_sandbox_changed(ARK_SANDBOX_OFFLINE);
    lua.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    loader.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    lua.set_mod_capabilities(
        "m94.e2e",
        ARK_CAP_STORY_SCRIPT | ARK_CAP_HUD_OVERLAY | ARK_CAP_TIMELINE_CONTROL | ARK_CAP_VFS_OVERLAY);

    // Register a mock VNScene root so live_art + story overlay work on mock nodes
    auto* ui = reg.service<CocosBridge>();
    ARK_CHECK(ui != nullptr && raw_ops != nullptr);
    MockNode* vn_node = raw_ops->alloc_node("VNScene");
    const ArkNodeHandle vn_root = ui->register_scene_root(vn_node, "VNScene");
    reg.events().publish(SceneEnterEvent{RuntimeSceneEvent{"VNScene", vn_node, vn_root, false}});

    std::string err;
    auto run = [&](std::string_view code) {
        const bool ok = lua.execute_script("m94.e2e", 0, code, &err);
        if (!ok) std::cerr << "[m94.e2e] " << err << '\n';
        return ok;
    };

    // 6. C-ABI v1.2 lua_table_foreach (live_art expressions) + cross-DSO story -> live_art + custom Lua VN command (lua_invoke_callback_ex)
    const std::string live_art_script =
        "local parent = " + std::to_string(vn_root) + "\n" +
        R"LUA(
        local h = ark.live_art.spawn(parent, {
            kind = "layered_2d",
            parts = {
                { id = "face", texture = "img/base.png", x = 0, y = 0 }
            },
            expressions = {
                smile = { { part_id = "face", texture = "img/smile.png" } },
                sad = { { part_id = "face", texture = "img/sad.png" } }
            },
            x = 100, y = 200
        })
        assert(h and h ~= 0, "live_art.spawn failed")
        assert(ark.live_art.set_expression(h, "smile"))
        assert(ark.live_art.destroy(h))

        _G.custom_cmd_arg = nil
        assert(ark.story.register_command("ping_m94", function(ctx)
            _G.custom_cmd_arg = ctx.args and ctx.args[1] or ""
        end))
        assert(ark.story.register_route({ id = "r94", title = "R94" }))
        assert(ark.story.register_act({ id = "a94", route_id = "r94", title = "A94" }))
        assert(ark.story.register_entry({
            id = "e94",
            act_id = "a94",
            title = "E94",
            script = "@live_art show hero img/hero.png 0 0 1\n@live_art expr hero happy\n@ping_m94 hello_v12\nHero: Cross-DSO works!\n@live_art destroy hero\n"
        }))
        assert(ark.story.start_entry("e94"))
        -- Advance across command segments (@live_art show -> @live_art expr -> @ping_m94 -> Hero dialogue)
        assert(ark.story.advance())
        assert(ark.story.advance())
        assert(_G.custom_cmd_arg == "hello_v12", "expected custom story command arg")
        assert(ark.story.advance())
        local pb = ark.story.get_playback_state()
        assert(pb and pb.active and pb.speaker == "Hero")
        assert(ark.story.advance())
        ark.story.stop()
    )LUA";
    ARK_CHECK(run(live_art_script));

    // 7. C-ABI v1.2 lua_invoke_callback_ex return-table parsing in ark_partners_ext
    ARK_CHECK(run(R"LUA(
        _G.partner_tick_seen = 0
        assert(ark.partners.register_skill({
            id = "m94.skill",
            name = "M94 Skill",
            initial_hp = 80,
            max_hp = 100,
            on_tick = function(dt, st)
                _G.partner_tick_seen = _G.partner_tick_seen + 1
                return { hp_delta = -5.0, trigger_cutin = true, cutin_caption = "M94!" }
            end
        }))
        assert(ark.partners.set_active_skill("m94.skill"))
    )LUA"));
    reg.events().publish(SceneEnterEvent{RuntimeSceneEvent{"GameScene", nullptr, kInvalidNodeHandle, true}});
    reg.notify_frame_tick(0.25f);
    reg.events().publish(SceneExitEvent{RuntimeSceneEvent{"GameScene", nullptr, kInvalidNodeHandle, true}});
    ARK_CHECK(run("assert(_G.partner_tick_seen == 1)"));

    // 8. Cross-DSO replay -> modes interop (active_modifiers snapshot)
    ARK_CHECK(run(R"LUA(
        assert(ark.modes.set_modifier_enabled("ark:mirror", true, false))
        assert(ark.replay.start_recording("song_m94", 2))
        local meta = assert(ark.replay.stop_recording(true))
        local found_mirror = false
        for _, m in ipairs(meta.active_modifiers or {}) do
            if m == "ark:mirror" then found_mirror = true end
        end
        assert(found_mirror, "expected ark:mirror in replay active_modifiers from cross-DSO ark:modes")
    )LUA"));

    // 9. Clean reverse teardown unexports all 5 ModBus APIs and unregisters all extension namespaces
    host.shutdown();
    ARK_CHECK(!host.is_started());
    fs::remove_all(tmp, ec);
}

void test_layered_host_api_and_extensible_capabilities() {
    using namespace ark::core;
    using namespace ark::runtime;

    // 1. Extensible string capability IDs + 32-bit compatibility projection on ModManifest
    ARK_CHECK(ModManifest::capability_id_for_flag(ARK_CAP_VFS_OVERLAY) == ARK_CAP_ID_VFS_OVERLAY);
    ARK_CHECK(ModManifest::capability_id_for_flag(ARK_CAP_NATIVE_HOOK) == ARK_CAP_ID_NATIVE_HOOK);
    ARK_CHECK(ModManifest::capability_id_for_flag(ARK_CAP_COMMUNITY_SERVER) == ARK_CAP_ID_COMMUNITY_SERVER);
    ARK_CHECK(ModManifest::parse_capability_id_to_flag("vfs_overlay") == ARK_CAP_VFS_OVERLAY);
    ARK_CHECK(ModManifest::parse_capability_id_to_flag(ARK_CAP_ID_VFS_OVERLAY) == ARK_CAP_VFS_OVERLAY);
    ARK_CHECK(ModManifest::is_valid_capability_id(ARK_CAP_ID_LOCAL_IPC));
    ARK_CHECK(!ModManifest::is_valid_capability_id("ark.cap.nonexistent_builtin"));
    ARK_CHECK(ModManifest::is_valid_capability_id("demo_ext.cap.custom_shader"));
    ARK_CHECK(ModManifest::is_valid_capability_id("demo.ext:extra_render"));
    ARK_CHECK(!ModManifest::is_valid_capability_id("ark:forbidden_custom"));
    ARK_CHECK(!ModManifest::is_valid_capability_id("unknown_bare_perm"));
    ARK_CHECK(ModManifest::normalize_capability_id("local_ipc") == ARK_CAP_ID_LOCAL_IPC);
    ARK_CHECK(ModManifest::normalize_capability_id("demo_ext.cap.custom_shader") == "demo_ext.cap.custom_shader");
    ARK_CHECK(ModManifest::is_high_risk_capability_id(ARK_CAP_ID_NATIVE_HOOK));
    ARK_CHECK(!ModManifest::is_high_risk_capability_id(ARK_CAP_ID_VFS_OVERLAY));
    ARK_CHECK(ModManifest::is_offline_sandbox_capability_id(ARK_CAP_ID_CUSTOM_CHART));
    ARK_CHECK(!ModManifest::is_offline_sandbox_capability_id(ARK_CAP_ID_LOCAL_IPC));

    // 2. ModScanner parses Manifest v3 canonical + namespaced capability IDs while failing closed on typos
    {
        std::string err;
        auto parsed = ModScanner::parse_manifest_json(
            R"JSON({
                "manifest_version": 3,
                "id": "demo.layered_caps",
                "name": "Layered Caps Mod",
                "version": "1.0.0",
                "loader_api": "^1.0.0",
                "permissions": ["ark.cap.vfs_overlay", "native_hook", "demo_ext.cap.custom_shader"],
                "capability_ids": ["demo.ext:extra_render", "ark.cap.local_ipc"]
            })JSON",
            "", &err);
        ARK_CHECK(parsed.has_value());
        const auto& m = parsed->manifest;
        ARK_CHECK((m.capabilities & ARK_CAP_VFS_OVERLAY) != 0);
        ARK_CHECK((m.capabilities & ARK_CAP_NATIVE_HOOK) != 0);
        ARK_CHECK((m.capabilities & ARK_CAP_LOCAL_IPC) != 0);
        ARK_CHECK(m.has_capability_id("vfs_overlay"));
        ARK_CHECK(m.has_capability_id(ARK_CAP_ID_NATIVE_HOOK));
        ARK_CHECK(m.has_capability_id("demo_ext.cap.custom_shader"));
        ARK_CHECK(m.has_capability_id("demo.ext:extra_render"));
        ARK_CHECK(!m.has_capability_id("demo_ext.cap.not_granted"));

        std::string bad_err;
        auto bad_builtin = ModScanner::parse_manifest_json(
            R"JSON({"manifest_version":3,"id":"demo.bad","version":"1.0.0","permissions":["ark.cap.bogus"]})JSON",
            "", &bad_err);
        ARK_CHECK(!bad_builtin.has_value());

        auto bad_bare = ModScanner::parse_manifest_json(
            R"JSON({"manifest_version":3,"id":"demo.bad2","version":"1.0.0","permissions":["unknown_perm"]})JSON",
            "", &bad_err);
        ARK_CHECK(!bad_bare.has_value());
    }

    // 3. Boot RuntimeHost -> verify all 4 ADR-004 layered ModBus service tables are exported
    namespace fs = std::filesystem;
    const auto now_ns = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path tmp = fs::temp_directory_path() / ("ark_m107_layered_" + std::to_string(now_ns));
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);

    RuntimeHost host;
    RuntimeHostConfig cfg;
    cfg.platform = "host-test";
    cfg.base_files_dir = tmp.generic_string();
    cfg.auto_provision_builtin_manager = false;
    cfg.image = std::make_unique<DummyBinaryImage>();
    auto* metadata_image = cfg.image.get();
    cfg.hook_backend = std::make_unique<WritableVTableHookBackend>();
    cfg.logger = std::make_unique<ConsoleLogger>();
    cfg.storage = std::make_unique<TempDirectoryStorage>(tmp);
    (void)host.start(std::move(cfg));

    ArkLoader* loader = host.loader();
    ARK_CHECK(loader != nullptr);
    const ArkHostAPI* host_api = &loader->host_api();
    ARK_CHECK(host_api->api_version == ARK_API_VERSION_PACKED);
    ARK_CHECK(host_api->struct_size == sizeof(ArkHostAPI));

    const auto* vfs_api = ark::sdk::import_api<ArkHostVfsAPI>(host_api);
    const auto* lc_api = ark::sdk::import_api<ArkHostLifecycleAPI>(host_api);
    const auto* hook_api = ark::sdk::import_api<ArkHostHookAPI>(host_api);
    const auto* bind_api = ark::sdk::import_api<ArkHostBindingAPI>(host_api);
    const auto* meta_api = ark::sdk::import_api<ArkHostBindingMetaAPI>(host_api);
    const auto* lua_api = ark::sdk::import_api<ArkHostLuaBridgeAPI>(host_api);
    const auto* caps_api = ark::sdk::import_api<ArkCapabilitiesAPI>(host_api);
    ARK_CHECK(vfs_api && vfs_api->struct_size == sizeof(ArkHostVfsAPI));
    ARK_CHECK(lc_api && lc_api->struct_size == sizeof(ArkHostLifecycleAPI));
    ARK_CHECK(hook_api && hook_api->struct_size == sizeof(ArkHostHookAPI));
    ARK_CHECK(bind_api && bind_api->struct_size == sizeof(ArkHostBindingAPI));
    ARK_CHECK(meta_api && ARK_API_HAS_FIELD(meta_api, ArkHostBindingMetaAPI, query_class_metadata));
    ARK_CHECK(ARK_API_HAS_FIELD(hook_api, ArkHostHookAPI, get_aot_bridge_status));
    ArkAotBridgeStatus bridge_status{};
    ARK_CHECK(meta_api->get_aot_bridge_status(&bridge_status));
    ARK_CHECK(bridge_status.kind == ARK_AOT_BRIDGE_NONE && bridge_status.inline_count == 0);
    ARK_CHECK(!hook_api->get_aot_bridge_status(nullptr));
    ArkBindingClassMetadata class_metadata{};
    ARK_CHECK(!meta_api->query_class_metadata(nullptr, "N7cocos2d4NodeE", &class_metadata));
    ARK_CHECK(lua_api && lua_api->struct_size == sizeof(ArkHostLuaBridgeAPI));
    ARK_CHECK(caps_api && caps_api->struct_size == sizeof(ArkCapabilitiesAPI));
    ARK_CHECK(ark_c11_layered_host_abi_smoke_check(vfs_api, lc_api, hook_api, bind_api, lua_api, caps_api) ==
              ARK_CAPABILITIES_API_VERSION);

    // 4. Verify ark:capabilities queries & 32-bit compatibility projection on host-issued context
    const ArkModContext* ctx = loader->issue_test_mod_context(
        "demo.layered_native",
        ARK_CAP_NATIVE_HOOK,
        false,
        {"demo_ext.cap.custom_shader", ARK_CAP_ID_VFS_OVERLAY});
    ARK_CHECK(ctx != nullptr);
    const auto* baseline_profile = loader->profile_source()->baseline_profile();
    ARK_CHECK(baseline_profile && baseline_profile->schema_version == 3);
    auto metadata_profile = std::make_shared<BindingProfile>(*baseline_profile);
    metadata_profile->build_id = metadata_image->build_id();
    metadata_image->set_binding_profile(metadata_profile);
    ARK_CHECK(meta_api->query_class_metadata(ctx, "N7cocos2d4NodeE", &class_metadata));
    ARK_CHECK(class_metadata.vtable_length == baseline_profile->class_vtable_lengths.at("N7cocos2d4NodeE"));
    ARK_CHECK(class_metadata.base_count == 1 && std::string_view(class_metadata.base_rtti_names[0]) == "N7cocos2d3RefE");
    ARK_CHECK(!bind_api->query_class_metadata(ctx, "UserData", &class_metadata));
    ARK_CHECK(!bind_api->query_class_metadata(ctx, "ScorePolicy", &class_metadata));
    ARK_CHECK(caps_api->get_legacy_capability_mask(ctx) == (ARK_CAP_NATIVE_HOOK | ARK_CAP_VFS_OVERLAY));
    ARK_CHECK(caps_api->has_mod_capability_id(ctx, "native_hook"));
    ARK_CHECK(caps_api->has_mod_capability_id(ctx, ARK_CAP_ID_VFS_OVERLAY));
    ARK_CHECK(caps_api->has_mod_capability_id(ctx, "demo_ext.cap.custom_shader"));
    ARK_CHECK(!caps_api->has_mod_capability_id(ctx, "demo_ext.cap.denied"));

    std::vector<std::string> visited_caps;
    const size_t cap_count = caps_api->list_mod_capability_ids(
        ctx,
        [](const char* cap_id, void* ud) -> bool {
            if (cap_id) static_cast<std::vector<std::string>*>(ud)->emplace_back(cap_id);
            return true;
        },
        &visited_caps);
    ARK_CHECK(cap_count == 3u && visited_caps.size() == 3u);
    ARK_CHECK(std::ranges::find(visited_caps, "demo_ext.cap.custom_shader") != visited_caps.end());

    char norm_buf[64]{};
    ARK_CHECK(caps_api->normalize_capability_id("audio_control", norm_buf, sizeof(norm_buf)));
    ARK_CHECK(std::string_view(norm_buf) == ARK_CAP_ID_AUDIO_CONTROL);
    ARK_CHECK(caps_api->capability_id_to_legacy_flag(ARK_CAP_ID_AUDIO_CONTROL) == ARK_CAP_AUDIO_CONTROL);
    ARK_CHECK(std::string_view(caps_api->legacy_flag_to_capability_id(ARK_CAP_AUDIO_CONTROL)) ==
              ARK_CAP_ID_AUDIO_CONTROL);
    ARK_CHECK(caps_api->is_high_risk_capability_id(ARK_CAP_ID_NATIVE_HOOK));
    ARK_CHECK(caps_api->is_offline_sandbox_capability_id(ARK_CAP_ID_ANOMALY_VISUAL));

    // 5. Verify ark:binding & ark:hook layered tables directly (zero ArkHostAPI shims)
    size_t slot = 0;
    ARK_CHECK(bind_api->query_vtable_slot(ctx, "AppDelegateSlots.ApplicationDidFinishLaunching", &slot));
    ARK_CHECK(slot == 2u);
    ARK_CHECK(!bind_api->has_code_patch(ctx, "nonexistent.code_patch"));
    ARK_CHECK(hook_api->is_vtable_hooking_available());
    ARK_CHECK(hook_api->get_rtti_class_count(ctx) == 0u);
    ARK_CHECK(lua_api->register_lua_namespace != nullptr);

    // 6. Verify LuaScriptHost extensible string capability IDs + bitmask projection sync
    LuaScriptHost* lua = host.lua_host();
    ARK_CHECK(lua != nullptr);
    lua->set_mod_capability_ids("demo.lua_caps", {ARK_CAP_ID_LOCAL_IPC, "demo_ext.cap.custom_shader"});
    ARK_CHECK(lua->has_capability("demo.lua_caps", ARK_CAP_LOCAL_IPC));
    ARK_CHECK(lua->has_capability_id("demo.lua_caps", "local_ipc"));
    ARK_CHECK(lua->has_capability_id("demo.lua_caps", ARK_CAP_ID_LOCAL_IPC));
    ARK_CHECK(lua->has_capability_id("demo.lua_caps", "demo_ext.cap.custom_shader"));
    ARK_CHECK(!lua->has_capability_id("demo.lua_caps", "demo_ext.cap.other"));

    loader->revoke_mod_context(ctx);
    host.shutdown();
    fs::remove_all(tmp, ec);
}

void test_c_abi_v2_convergence_and_cpp_sdk() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    // 1. C-ABI v2.2 layout lock & version decoupling (ADR-003 vs ADR-005 / ADR-R4)
    static_assert(ARK_API_VERSION_PACKED == ARK_API_MAKE_VERSION(2u, 2u));
    if constexpr (sizeof(void*) == 8u) {
        static_assert(sizeof(ArkHostAPI) == 152u, "ArkHostAPI v2.0 must be exactly 2 headers + 18 bootstrap methods");
    }
    ARK_CHECK(ModManifest::current_loader_api_version() == (SemVer{1, 2, 0}));
    ARK_CHECK(ModManifest::current_c_abi_version() == 0x00020002u);

    // 2. ModResolver strictly rejects legacy v1.2 abi_min and future v2.3 abi_min while accepting v2.0 through v2.2
    {
        auto make_v3 = [](std::string id, std::string abi_min, uint32_t packed) {
            ModManifest mf{};
            mf.manifest_version = 3;
            mf.id = std::move(id);
            mf.version = {1, 0, 0};
            mf.loader_api = "^1.2.0";
            mf.loader_api_range = SemVerRange::parse("^1.2.0");
            mf.abi_min = std::move(abi_min);
            mf.abi_min_packed = packed;
            mf.entry_script = "libdemo.so";
            return mf;
        };
        auto plan_old = ModResolver::resolve({make_v3("ext.v12", "1.2", ARK_API_MAKE_VERSION(1u, 2u))});
        ARK_CHECK(!plan_old.ok());
        auto plan_ok_v20 = ModResolver::resolve({make_v3("ext.v20", "2.0", ARK_API_MAKE_VERSION(2u, 0u))});
        ARK_CHECK(plan_ok_v20.ok());
        auto plan_ok_v21 = ModResolver::resolve({make_v3("ext.v21", "2.1", ARK_API_MAKE_VERSION(2u, 1u))});
        ARK_CHECK(plan_ok_v21.ok());
        ARK_CHECK(ModResolver::resolve({make_v3("ext.v22", "2.2", ARK_API_MAKE_VERSION(2u, 2u))}).ok());
        auto plan_future = ModResolver::resolve({make_v3("ext.v23", "2.3", ARK_API_MAKE_VERSION(2u, 3u))});
        ARK_CHECK(!plan_future.ok());
    }

    // 3. RuntimeHost + ark::sdk::HostClient + RAII wrapper end-to-end lifecycle
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path tmp = fs::temp_directory_path() / ("ark_m11_4_cpp_sdk_" + std::to_string(stamp));
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp / "mods", ec);

    const fs::path mount_src = tmp / "overlay_sample.txt";
    {
        std::ofstream ofs(mount_src, std::ios::binary);
        ofs << "ark_sdk_cpp_vfs_ok";
    }

    RuntimeHostConfig cfg;
    cfg.platform = "host-test";
    cfg.base_files_dir = tmp.generic_string();
    cfg.auto_provision_builtin_manager = false;
    cfg.image = std::make_unique<DummyBinaryImage>();
    cfg.hook_backend = std::make_unique<WritableVTableHookBackend>();
    cfg.logger = std::make_unique<ConsoleLogger>();
    cfg.storage = std::make_unique<TempDirectoryStorage>(tmp);

    RuntimeHost host;
    const auto summary = host.start(std::move(cfg));
    ARK_CHECK(summary.error.empty() && host.is_started());

    ArkLoader* loader = host.loader();
    ARK_CHECK(loader != nullptr);
    const ArkHostAPI& raw_api = loader->host_api();
    const ArkModContext* ctx = loader->issue_test_mod_context(
        "demo.cpp_sdk",
        ARK_CAP_VFS_OVERLAY | ARK_CAP_NATIVE_HOOK,
        false,
        {"demo.cpp_sdk.cap.custom"});
    ARK_CHECK(ctx != nullptr);

    // HostClient::bind rejects legacy v1.2 header cleanly
    {
        ArkHostAPI fake_v12 = raw_api;
        fake_v12.api_version = ARK_API_MAKE_VERSION(1u, 2u);
        ark::sdk::HostClient rejected;
        ARK_CHECK(!rejected.bind(ctx, &fake_v12));
        ARK_CHECK(!rejected.bound());
    }

    ark::sdk::HostClient sdk;
    ARK_CHECK(sdk.bind(ctx, &raw_api));
    ARK_CHECK(sdk.bound());
    ARK_CHECK(sdk.vfs() && sdk.lifecycle() && sdk.hook() && sdk.binding() && sdk.lua() && sdk.capabilities() &&
              sdk.json() && sdk.shadow_vtable());

    // 3b. C-ABI v2.1 ArkHostJsonAPI (UTF-16 surrogate pairs, exact int64, last-wins keys, depth limit, escaping)
    {
        const ArkHostJsonAPI* japi = sdk.json();
        ARK_CHECK(japi->api_version == ARK_HOST_JSON_API_VERSION && japi->struct_size == sizeof(ArkHostJsonAPI));
        const std::string sample =
            R"({"emoji":"\uD83D\uDE00","max64":9223372036854775807,"min64":-9223372036854775808,)"
            R"("flt":1.5,"dup":1,"dup":2,"arr":[true,false,null]})";
        char err_buf[128]{};
        ArkJsonDoc* doc = japi->parse(sample.data(), sample.size(), err_buf, sizeof(err_buf));
        ARK_CHECK(doc != nullptr);
        const ArkJsonNodeId root = japi->root(doc);
        ARK_CHECK(root != ARK_JSON_INVALID_NODE && japi->node_kind(doc, root) == ARK_JSON_OBJECT);

        ArkStringView emoji_sv{};
        ARK_CHECK(japi->as_string_view(doc, japi->find_key(doc, root, "emoji"), &emoji_sv));
        ARK_CHECK(std::string_view(emoji_sv.data, emoji_sv.length) == "\xF0\x9F\x98\x80");

        int64_t i64 = 0;
        ARK_CHECK(japi->as_i64(doc, japi->find_key(doc, root, "max64"), &i64) && i64 == INT64_MAX);
        ARK_CHECK(japi->as_i64(doc, japi->find_key(doc, root, "min64"), &i64) && i64 == INT64_MIN);
        ARK_CHECK(!japi->as_i64(doc, japi->find_key(doc, root, "flt"), &i64));
        double dval = 0.0;
        ARK_CHECK(japi->as_f64(doc, japi->find_key(doc, root, "flt"), &dval) && dval == 1.5);
        ARK_CHECK(japi->as_i64(doc, japi->find_key(doc, root, "dup"), &i64) && i64 == 2);

        const ArkJsonNodeId arr = japi->find_key(doc, root, "arr");
        ARK_CHECK(japi->node_kind(doc, arr) == ARK_JSON_ARRAY && japi->size(doc, arr) == 3u);
        bool bval = false;
        ARK_CHECK(japi->as_bool(doc, japi->at_index(doc, arr, 0), &bval) && bval);
        ARK_CHECK(japi->as_bool(doc, japi->at_index(doc, arr, 1), &bval) && !bval);
        ARK_CHECK(japi->node_kind(doc, japi->at_index(doc, arr, 2)) == ARK_JSON_NULL);
        ARK_CHECK(japi->at_index(doc, arr, 3) == ARK_JSON_INVALID_NODE);
        japi->destroy(doc);

        // Excess nesting depth rejected cleanly
        std::string deep(300, '[');
        deep.append(300, ']');
        ARK_CHECK(japi->parse(deep.data(), deep.size(), err_buf, sizeof(err_buf)) == nullptr);

        // escape_string handles quotes, backslash, control chars & buffer sizing
        const std::string raw = "a\"b\\c\n\x01";
        size_t need = 0;
        ARK_CHECK(!japi->escape_string(raw.data(), raw.size(), nullptr, 0, &need));
        ARK_CHECK(need > raw.size());
        std::string escaped(need, '\0');
        size_t written = 0;
        ARK_CHECK(japi->escape_string(raw.data(), raw.size(), escaped.data(), escaped.size() + 1, &written));
        ARK_CHECK(escaped.substr(0, written) == R"(a\"b\\c\n\u0001)");
    }

    // 3c. C-ABI v2.1 ArkShadowVTableAPI::canonical_vtable_of
    {
        const ArkShadowVTableAPI* sv = sdk.shadow_vtable();
        ARK_CHECK(sv->api_version == ARK_SHADOW_VTABLE_API_VERSION &&
                  ARK_API_HAS_FIELD(sv, ArkShadowVTableAPI, canonical_vtable_of));
        ARK_CHECK(sv->canonical_vtable_of(nullptr) == 0);
        struct PolyProbe {
            virtual ~PolyProbe() = default;
            virtual int ping() { return 7; }
        } probe{};
        const uintptr_t raw_vt = *reinterpret_cast<const uintptr_t*>(&probe);
        ARK_CHECK(sv->canonical_vtable_of(&probe) == raw_vt);
        void* shadow_vt[2]{reinterpret_cast<void*>(0x10), reinterpret_cast<void*>(0x20)};
        ShadowVTableManager mgr;
        const ShadowVTableManager::Target tgt{reinterpret_cast<void**>(raw_vt), 2, false};
        (void)shadow_vt;
        ARK_CHECK(mgr.track(&probe, tgt));
        ARK_CHECK(sv->canonical_vtable_of(&probe) == raw_vt);
        ARK_CHECK(mgr.detach(&probe));
        ARK_CHECK(sv->canonical_vtable_of(&probe) == raw_vt);
    }
    ARK_CHECK(sdk.mod_id() == "demo.cpp_sdk");
    ARK_CHECK(!sdk.mods_root_dir().empty());
    ARK_CHECK(sdk.sandbox_mode() == ARK_SANDBOX_STANDARD);
    ARK_CHECK(sdk.network_mode() == ARK_NET_MODE_OFFICIAL);
    ARK_CHECK(!sdk.is_safe_mode());
    ARK_CHECK(sdk.has_capability_id(ARK_CAP_ID_VFS_OVERLAY));
    ARK_CHECK(sdk.has_capability_id("demo.cpp_sdk.cap.custom"));
    ARK_CHECK(sdk.has_legacy_capability(ARK_CAP_NATIVE_HOOK));
    sdk.log(ARK_LOG_INFO, "CppSdkTest", "HostClient v2.0 bound");

    // 4. ScopedModApiExport RAII export & automatic unexport
    static const struct DemoSdkTable {
        uint32_t api_version;
        uint32_t struct_size;
        int32_t magic;
    } kDemoTable{0x00010000u, sizeof(DemoSdkTable), 4242};
    {
        auto exp_guard = sdk.export_api("sdk_demo", 0x00010000u, &kDemoTable, sizeof(kDemoTable));
        ARK_CHECK(static_cast<bool>(exp_guard));
        const auto* imported = sdk.import_api<DemoSdkTable>("demo.cpp_sdk", "sdk_demo", 0x00010000u);
        ARK_CHECK(imported != nullptr && imported->magic == 4242);
    }
    ARK_CHECK(sdk.import_api<DemoSdkTable>("demo.cpp_sdk", "sdk_demo", 0x00010000u) == nullptr);

    // 5. SubscriptionBag + Scoped* event handles + decode_binary_event
    struct BinSample {
        int32_t value;
    };
    constexpr uint32_t kBinTag = 0x53444B32u;
    int frame_hits = 0;
    int enter_hits = 0;
    int exit_hits = 0;
    int bin_sum = 0;
    {
        ark::sdk::SubscriptionBag bag;
        bag.add(sdk.on_frame_tick([](float, void* ud) { ++(*static_cast<int*>(ud)); }, &frame_hits));
        bag.add(sdk.on_scene_enter([](const ArkSceneEventInfo*, void* ud) { ++(*static_cast<int*>(ud)); }, &enter_hits));
        bag.add(sdk.on_scene_exit([](const ArkSceneEventInfo*, void* ud) { ++(*static_cast<int*>(ud)); }, &exit_hits));
        bag.add(sdk.on_binary_event(
            "demo.cpp_sdk.bin",
            [](const ArkModBinaryEvent* ev, void* ud) {
                if (const auto* s = ark::sdk::decode_binary_event<BinSample, kBinTag>(ev)) {
                    *static_cast<int*>(ud) += s->value;
                }
            },
            &bin_sum));
        ARK_CHECK(bag.size() == 4u);

        auto& bus = host.module_registry().events();
        bus.publish(FrameTickEvent{0.016f});
        const RuntimeSceneEvent sev{"TitleScene", reinterpret_cast<void*>(0x20000), 11u, false};
        bus.publish(SceneEnterEvent{sev});
        bus.publish(SceneExitEvent{sev});
        const BinSample sample{19};
        ARK_CHECK(raw_api.publish_binary_event(ctx, "demo.cpp_sdk.bin", kBinTag, &sample, sizeof(sample)));
        ARK_CHECK(frame_hits == 1 && enter_hits == 1 && exit_hits == 1 && bin_sum == 19);
    }
    // After SubscriptionBag destruction, all callbacks are unsubscribed cleanly
    {
        auto& bus = host.module_registry().events();
        bus.publish(FrameTickEvent{0.016f});
        const BinSample sample{100};
        ARK_CHECK(raw_api.publish_binary_event(ctx, "demo.cpp_sdk.bin", kBinTag, &sample, sizeof(sample)));
        ARK_CHECK(frame_hits == 1 && bin_sum == 19);
    }

    // 6. ScopedVfsMount RAII mount & unmount
    {
        auto vfs_guard = sdk.mount_vfs_file_scoped("cpp_sdk_sub", 10, "img/sdk_test.txt", mount_src.generic_string().c_str());
        ARK_CHECK(static_cast<bool>(vfs_guard));
        const auto resolved = loader->vfs().resolve("img/sdk_test.txt");
        ARK_CHECK(resolved.has_value() && resolved->host_path == mount_src.generic_string());
    }
    ARK_CHECK(!loader->vfs().resolve("img/sdk_test.txt").has_value());

    // 7. ScopedNativeHook RAII vtable hook & load_next()/next() chain invocation
    {
        using FnType = int (*)(int);
        static auto orig_fn = +[](int x) -> int { return x + 10; };
        static ark::sdk::ScopedNativeHook* active_hook = nullptr;
        static auto detour_fn = +[](int x) -> int {
            auto next = active_hook ? active_hook->next<FnType>() : nullptr;
            return next ? (next(x) * 2) : -1;
        };
        void* vtable_slot = reinterpret_cast<void*>(orig_fn);
        {
            auto hook_guard = sdk.hook_vtable(&vtable_slot, reinterpret_cast<void*>(detour_fn), 5);
            ARK_CHECK(static_cast<bool>(hook_guard));
            active_hook = &hook_guard;
            auto current = reinterpret_cast<FnType>(vtable_slot);
            ARK_CHECK(current(5) == 30);
            active_hook = nullptr;
        }
        ARK_CHECK(reinterpret_cast<FnType>(vtable_slot)(5) == 15);
    }

    // 8. ScopedLuaNamespace + LuaCallView + val::* + ScopedLuaCallback RAII cleanup
    {
        struct SdkLuaState {
            const ark::sdk::HostClient* sdk = nullptr;
            ark::sdk::ScopedLuaCallback cb;
        } lst{&sdk, {}};

        auto fn_make = +[](ArkLuaCallContext* call, const char* /*caller*/,
                           const ArkValue* args, size_t argc, void* ud) -> bool {
            auto* st = static_cast<SdkLuaState*>(ud);
            ark::sdk::LuaCallView view(st->sdk->lua(), call);
            if (argc >= 1 && args[0].type == ARK_VAL_CALLBACK) {
                st->cb = st->sdk->retain_lua_callback(call, args[0].callback_ref);
            }
            const auto tbl = view.create_table(0, 2);
            view.set_field(tbl, "sdk", ark::sdk::val::string("ark_sdk_cpp"));
            view.set_field(tbl, "ver", ark::sdk::val::integer(2));
            return view.push_table(tbl);
        };

        ArkNativeLuaFunctionSpec fns[] = {
            {"hello", fn_make, &lst, ARK_CAP_NONE, ARK_LUA_TIER_STANDARD, ARK_LUA_THREAD_MAIN_GL,
             ARK_LUA_STABILITY_STABLE, "(cb?) -> table", "2.0", "SDK demo", false, {0, 0, 0, 0, 0, 0, 0}},
        };
        ArkNativeLuaNamespaceSpec ns_spec{
            "ext.demo.cpp_sdk", fns, std::size(fns), "2.0", "C++20 SDK demo namespace",
            ARK_LUA_STABILITY_STABLE, {0, 0, 0, 0}};

        {
            auto ns_guard = sdk.register_lua_namespace(ns_spec);
            ARK_CHECK(static_cast<bool>(ns_guard));
            std::string lua_err;
            ARK_CHECK(host.lua_host()->execute_script("lua.cpp_sdk_user", 0, R"LUA(
                _G.sdk_cb_val = 0
                local r = ark.ext.demo.cpp_sdk.hello(function(v) _G.sdk_cb_val = v end)
                assert(r.sdk == "ark_sdk_cpp" and r.ver == 2)
            )LUA", &lua_err));
            ARK_CHECK(static_cast<bool>(lst.cb));
            const ArkHostLuaBridgeAPI* lua_api = sdk.lua();
            ARK_CHECK(lst.cb.invoke(
                [](ArkLuaCallContext* call, void* ud) {
                    ark::sdk::LuaCallView view(static_cast<const ArkHostLuaBridgeAPI*>(ud), call);
                    view.push_int(99);
                },
                const_cast<ArkHostLuaBridgeAPI*>(lua_api)));
            ARK_CHECK(host.lua_host()->execute_script("lua.cpp_sdk_user", 0, "assert(_G.sdk_cb_val == 99)", &lua_err));
            lst.cb.reset();
        }
        std::string lua_err;
        ARK_CHECK(host.lua_host()->execute_script(
            "lua.cpp_sdk_user", 0, "assert(ark.ext == nil or ark.ext.demo == nil or ark.ext.demo.cpp_sdk == nil)", &lua_err));
    }

    loader->revoke_mod_context(ctx);
    host.shutdown();
    fs::remove_all(tmp, ec);
}

ARK_REGISTER_TEST(sdk_contracts, test_lean_core_and_modbus_c_abi);
ARK_REGISTER_TEST(sdk_contracts, test_declarative_bindings_and_module_self_registration);
ARK_REGISTER_TEST(sdk_contracts, test_c_abi_v1_freeze_and_layout_locks);
ARK_REGISTER_TEST(sdk_contracts, test_c_abi_dogfooding_and_contract_upgrades);
ARK_REGISTER_TEST(sdk_contracts, test_lua_api_stability_tiers_and_manifest_gating);
ARK_REGISTER_TEST(sdk_contracts, test_native_lua_bridge_and_standalone_replay_isolation);
ARK_REGISTER_TEST(sdk_contracts, test_all_first_party_extensions_externalized);
ARK_REGISTER_TEST(sdk_contracts, test_layered_host_api_and_extensible_capabilities);
ARK_REGISTER_TEST(sdk_contracts, test_c_abi_v2_convergence_and_cpp_sdk);

} // namespace ark::tests
