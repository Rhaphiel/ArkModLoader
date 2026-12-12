#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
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
#include "host/gameplay_probe.hpp"
#include "host/kernel_modules.hpp"
#include "host/main_thread_dispatcher.hpp"
#include "host/module_registry.hpp"
#include "host/runtime_host.hpp"
#include "host/script_engine.hpp"
#include "host/service_locator.hpp"
#include "host/generated/ark_core_events.generated.hpp"
#include "host/generated/ark_events.generated.hpp"
#include "host/generated/ark_gameplay_events.generated.hpp"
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
#include "ui_service/scene_lifecycle_service.hpp"
#include "ui_service/touch_router_service.hpp"
#include "ui_service/tween_engine.hpp"
#include "vfs_service/vfs_hook_service.hpp"

namespace ark::tests {

namespace {

namespace fs = std::filesystem;

struct PingEvent {
    int value = 0;
};

struct MockTargetService {
    int id = 0;
    int calls = 0;
    int last_arg = 0;
    uintptr_t last_caller = 0;
};

using M85DetourFn = int (*)(int);

struct TestDetourTag {
    using Service = MockTargetService;
    static int invoke(MockTargetService* svc, M85DetourFn next, int x) {
        if (svc) {
            ++svc->calls;
            svc->last_arg = x;
        }
        const int base = next ? next(x) : 0;
        return base + (svc ? svc->id * 100 : 0);
    }
};

struct TestCallerTag {
    using Service = MockTargetService;
    static int invoke(MockTargetService* svc, M85DetourFn next, uintptr_t caller, int x) {
        if (svc) {
            ++svc->calls;
            svc->last_arg = x;
            svc->last_caller = caller;
        }
        return (next ? next(x) : 0) + (svc ? svc->id * 10 : 0);
    }
};

int m85_orig_a(int x) { return x + 1; }
int m85_orig_b(int x) { return x + 2; }

void m85_mock_string_delete(void* p) {
    delete[] static_cast<char*>(p);
}

ark::bindings::GameStdString* m85_mock_string_assign(ark::bindings::GameStdString* dst, const char* data, size_t len) {
    std::memset(dst, 0, sizeof(*dst));
    if (len <= ark::bindings::GameStdString::kMaxShortLen) {
        dst->s.size_shifted = static_cast<uint8_t>(len << 1);
        if (len > 0) std::memcpy(dst->s.chars, data, len);
    } else {
        auto* heap = new char[len + 1];
        std::memcpy(heap, data, len);
        heap[len] = '\0';
        dst->l.cap_flag = (len + 1u) | 1u;
        dst->l.size = len;
        dst->l.ptr = heap;
    }
    return dst;
}

ark::bindings::GameStdString m85_orig_full_path_a(const void*, const ark::bindings::GameStdString* path) {
    ark::bindings::GameStdString out{};
    const std::string s = "origA/" + std::string(path ? path->view() : "");
    m85_mock_string_assign(&out, s.data(), s.size());
    return out;
}

ark::bindings::GameStdString m85_orig_full_path_b(const void*, const ark::bindings::GameStdString* path) {
    ark::bindings::GameStdString out{};
    const std::string s = "origB/" + std::string(path ? path->view() : "");
    m85_mock_string_assign(&out, s.data(), s.size());
    return out;
}

bool m85_orig_exist_false(const void*, const ark::bindings::GameStdString*) { return false; }
void m85_orig_purge(void*) {}

} // namespace

void test_unified_native_hook_registry_and_diagnostics() {
    using namespace ark::bindings;
    using namespace ark::core;
    using namespace ark::runtime;

    DummyBinaryImage img;
    RttiResolver resolver(img);
    WritableVTableHookBackend backend;
    NativeHookRegistry hook_reg(&img, &backend);

    // 1. Multi-owner VTable chaining: outer mod (+50) -> DirectorTickService (0) -> inner mod (-50) -> orig
    static std::vector<std::string> g_m73_order;
    static std::atomic<void* const*> g_m73_outer_next{nullptr};
    static std::atomic<void* const*> g_m73_inner_next{nullptr};
    g_m73_order.clear();

    using MainLoopFn = void (*)(void*);
    auto orig_main_loop = +[](void*) { g_m73_order.push_back("orig"); };
    auto outer_detour = +[](void* d) {
        g_m73_order.push_back("mod.outer");
        if (auto next = load_chained_next<MainLoopFn>(g_m73_outer_next)) next(d);
    };
    auto inner_detour = +[](void* d) {
        g_m73_order.push_back("mod.inner");
        if (auto next = load_chained_next<MainLoopFn>(g_m73_inner_next)) next(d);
    };

    void* dir_vt[DirectorSlots::kExpectedSlotCount]{};
    dir_vt[DirectorSlots::kMainLoop] = reinterpret_cast<void*>(orig_main_loop);

    DirectorTickService dtick(resolver, hook_reg);
    ARK_CHECK(dtick.install_on_vtable(dir_vt, DirectorSlots::kExpectedSlotCount,
                                      [](float) { g_m73_order.push_back("ark:director_tick"); }));

    ArkHookResult outer_res{};
    ARK_CHECK(hook_reg.hook_vtable_slot("mod.outer", &dir_vt[DirectorSlots::kMainLoop],
                                        reinterpret_cast<void*>(outer_detour), 50, &outer_res));
    g_m73_outer_next.store(outer_res.next_fn_slot, std::memory_order_release);

    ArkHookResult inner_res{};
    ARK_CHECK(hook_reg.hook_vtable_slot("mod.inner", &dir_vt[DirectorSlots::kMainLoop],
                                        reinterpret_cast<void*>(inner_detour), -50, &inner_res));
    g_m73_inner_next.store(inner_res.next_fn_slot, std::memory_order_release);

    // Diagnostic snapshot verifies exact chain order & metadata
    const auto diags = hook_reg.list_active_hooks();
    ARK_CHECK(diags.size() == 3);
    ARK_CHECK(diags[0].owner_mod_id == "mod.outer" && diags[0].priority == 50 &&
              diags[0].chain_length == 3 && diags[0].chain_position == 0 &&
              diags[0].kind == ARK_HOOK_VTABLE_SLOT);
    ARK_CHECK(diags[1].owner_mod_id == "ark:director_tick" && diags[1].priority == 0 &&
              diags[1].chain_length == 3 && diags[1].chain_position == 1);
    ARK_CHECK(diags[2].owner_mod_id == "mod.inner" && diags[2].priority == -50 &&
              diags[2].chain_length == 3 && diags[2].chain_position == 2);

    // Invoke via live VTable slot: must traverse all 3 hooks + orig in priority order!
    int dummy_dir = 0;
    reinterpret_cast<MainLoopFn>(dir_vt[DirectorSlots::kMainLoop])(&dummy_dir);
    ARK_CHECK(g_m73_order.size() == 4);
    ARK_CHECK(g_m73_order[0] == "mod.outer");
    ARK_CHECK(g_m73_order[1] == "ark:director_tick");
    ARK_CHECK(g_m73_order[2] == "mod.inner");
    ARK_CHECK(g_m73_order[3] == "orig");

    // Unhook outer mod dynamically -> DirectorTickService -> inner -> orig stays intact!
    ARK_CHECK(hook_reg.unregister_mod("mod.outer") == 1);
    g_m73_order.clear();
    reinterpret_cast<MainLoopFn>(dir_vt[DirectorSlots::kMainLoop])(&dummy_dir);
    ARK_CHECK(g_m73_order.size() == 3);
    ARK_CHECK(g_m73_order[0] == "ark:director_tick");
    ARK_CHECK(g_m73_order[1] == "mod.inner");
    ARK_CHECK(g_m73_order[2] == "orig");

    // Uninstall internal service -> inner mod hook is NOT clobbered and still calls orig!
    dtick.uninstall();
    g_m73_order.clear();
    reinterpret_cast<MainLoopFn>(dir_vt[DirectorSlots::kMainLoop])(&dummy_dir);
    ARK_CHECK(g_m73_order.size() == 2);
    ARK_CHECK(g_m73_order[0] == "mod.inner");
    ARK_CHECK(g_m73_order[1] == "orig");

    // Unhook last mod -> slot restored cleanly to orig_main_loop and registry empty
    ARK_CHECK(hook_reg.unregister_mod("mod.inner") == 1);
    ARK_CHECK(dir_vt[DirectorSlots::kMainLoop] == reinterpret_cast<void*>(orig_main_loop));
    ARK_CHECK(hook_reg.list_active_hooks().empty());

    // 2. GameplayTelemetryService pause/finish guards remain functional when wrapped by a higher-priority mod hook!
    static std::atomic<void* const*> g_m73_pause_next{nullptr};
    static std::atomic<void* const*> g_m73_finish_next{nullptr};
    static int g_m73_orig_finish_calls = 0;
    g_m73_orig_finish_calls = 0;

    using PauseFn = void (*)(void*, bool, bool);
    using FinishFn = void (*)(void*, bool);
    auto orig_update = +[](void*, float) {};
    auto orig_pause = +[](void* scene, bool paused, bool) {
        const uint8_t flag = paused ? 1 : 0;
        std::memcpy(static_cast<uint8_t*>(scene) + GameplaySeams::kGameSceneIsPausedOffset, &flag, 1);
    };
    auto orig_finish = +[](void*, bool) { ++g_m73_orig_finish_calls; };
    auto mod_pause = +[](void* scene, bool paused, bool show_overlay) {
        if (auto next = load_chained_next<PauseFn>(g_m73_pause_next)) next(scene, paused, show_overlay);
    };
    auto mod_finish = +[](void* scene, bool early) {
        if (auto next = load_chained_next<FinishFn>(g_m73_finish_next)) next(scene, early);
    };

    void* gs_vt[GameplaySeams::kGameSceneExpectedSlots]{};
    gs_vt[GameplaySeams::kGameSceneUpdateSlot] = reinterpret_cast<void*>(orig_update);
    gs_vt[GameplaySeams::kGameSceneSetPausedSlot] = reinterpret_cast<void*>(orig_pause);
    gs_vt[GameplaySeams::kGameSceneFinishSlot] = reinterpret_cast<void*>(orig_finish);

    GameplayTelemetryService telem(resolver, hook_reg);
    ARK_CHECK(telem.install_on_vtable(gs_vt, GameplaySeams::kGameSceneExpectedSlots, ARK_SANDBOX_OFFLINE));

    ArkHookResult pause_mod_res{};
    ArkHookResult finish_mod_res{};
    ARK_CHECK(hook_reg.hook_vtable_slot("mod.gameplay_wrap", &gs_vt[GameplaySeams::kGameSceneSetPausedSlot],
                                        reinterpret_cast<void*>(mod_pause), 100, &pause_mod_res));
    ARK_CHECK(hook_reg.hook_vtable_slot("mod.gameplay_wrap", &gs_vt[GameplaySeams::kGameSceneFinishSlot],
                                        reinterpret_cast<void*>(mod_finish), 100, &finish_mod_res));
    g_m73_pause_next.store(pause_mod_res.next_fn_slot, std::memory_order_release);
    g_m73_finish_next.store(finish_mod_res.next_fn_slot, std::memory_order_release);

    // Even though vtable slots now point to mod_pause / mod_finish, request_pause_for_scene &
    // set_finish_suppressed still validate the GameScene vtable and work cleanly!
    std::vector<uint8_t> fake_scene(GameplaySeams::kGameSceneSizeBytes, 0);
    void** vt_ptr = gs_vt;
    std::memcpy(fake_scene.data(), &vt_ptr, sizeof(vt_ptr));

    ARK_CHECK(telem.request_pause_for_scene(fake_scene.data(), true, false));
    ARK_CHECK(telem.set_finish_suppressed(fake_scene.data(), true));
    reinterpret_cast<FinishFn>(gs_vt[GameplaySeams::kGameSceneFinishSlot])(fake_scene.data(), false);
    ARK_CHECK(g_m73_orig_finish_calls == 0); // Suppressed through mod_finish -> hooked_game_scene_finish!

    ARK_CHECK(telem.set_finish_suppressed(fake_scene.data(), false));
    reinterpret_cast<FinishFn>(gs_vt[GameplaySeams::kGameSceneFinishSlot])(fake_scene.data(), false);
    ARK_CHECK(g_m73_orig_finish_calls == 1);

    // Unwind all hooks cleanly
    ARK_CHECK(hook_reg.unregister_mod("mod.gameplay_wrap") == 2);
    telem.uninstall();
    ARK_CHECK(hook_reg.list_active_hooks().empty());
    ARK_CHECK(gs_vt[GameplaySeams::kGameSceneUpdateSlot] == reinterpret_cast<void*>(orig_update));
    ARK_CHECK(gs_vt[GameplaySeams::kGameSceneSetPausedSlot] == reinterpret_cast<void*>(orig_pause));
    ARK_CHECK(gs_vt[GameplaySeams::kGameSceneFinishSlot] == reinterpret_cast<void*>(orig_finish));
}

void test_typed_event_bus_and_wx_trampoline_slots() {
    using namespace ark::bindings;
    using namespace ark::core;
    using namespace ark::runtime;

    // 1. TypedEventBus: priority ordering, re-entrancy safety, RAII scope & clear()
    TypedEventBus bus;
    std::vector<std::string> order;
    TypedEventBus::SubscriptionHandle self_unsub_handle{};

    {
        EventSubscriptionScope scope;
        scope.subscribe<PingEvent>(bus, [&](const PingEvent& ev) {
            order.push_back("low:" + std::to_string(ev.value));
        }, /*priority=*/10);
        scope.subscribe<PingEvent>(bus, [&](const PingEvent& ev) {
            order.push_back("high:" + std::to_string(ev.value));
        }, /*priority=*/100);
        scope.subscribe<PingEvent>(bus, [&](const PingEvent& ev) {
            order.push_back("mid_a:" + std::to_string(ev.value));
            // Re-entrant unsubscribe + re-entrant subscribe during publish must be safe
            if (self_unsub_handle.valid()) {
                bus.unsubscribe(self_unsub_handle);
                self_unsub_handle = {};
            }
            scope.subscribe<PingEvent>(bus, [&](const PingEvent& ev2) {
                order.push_back("late:" + std::to_string(ev2.value));
            }, /*priority=*/50);
        }, /*priority=*/50);

        self_unsub_handle = bus.subscribe<PingEvent>([&](const PingEvent& ev) {
            order.push_back("self_unsub:" + std::to_string(ev.value));
        }, /*priority=*/40);

        ARK_CHECK(bus.subscriber_count<PingEvent>() == 4);
        bus.publish(PingEvent{1});
        // Snapshot order: high(100) -> mid_a(50) -> self_unsub(40, in snapshot) -> low(10)
        // Newly added 'late' runs on the NEXT publish; unsubscribed 'self_unsub' won't run next time.
        ARK_CHECK(order.size() == 4);
        ARK_CHECK(order[0] == "high:1");
        ARK_CHECK(order[1] == "mid_a:1");
        ARK_CHECK(order[3] == "low:1");

        order.clear();
        bus.publish(PingEvent{2});
        ARK_CHECK(order.size() == 4);
        ARK_CHECK(order[0] == "high:2");
        ARK_CHECK(order[1] == "mid_a:2");
        ARK_CHECK(order[2] == "late:2");
        ARK_CHECK(order[3] == "low:2");
    }
    // EventSubscriptionScope destructor unsubscribed every handler cleanly!
    ARK_CHECK(bus.subscriber_count<PingEvent>() == 0);
    order.clear();
    bus.publish(PingEvent{3});
    ARK_CHECK(order.empty());

    // Verify negative priority followed by default 0 priority stays strictly sorted
    {
        EventSubscriptionScope neg_scope;
        std::vector<int> prio_order;
        neg_scope.subscribe<PingEvent>(bus, [&](const PingEvent&) { prio_order.push_back(-10); }, -10);
        neg_scope.subscribe<PingEvent>(bus, [&](const PingEvent&) { prio_order.push_back(0); }, 0);
        neg_scope.subscribe<PingEvent>(bus, [&](const PingEvent&) { prio_order.push_back(5); }, 5);
        bus.publish(PingEvent{4});
        ARK_CHECK((prio_order == std::vector<int>{5, 0, -10}));
    }
    ARK_CHECK(bus.subscriber_count<PingEvent>() == 0);

    // 2. W^X-Safe TrampolineSlotPool: multi-instance concurrent dispatch, exhaustion & recycle
    using Pool4 = TrampolineSlotPool<TestDetourTag, int(int), 4>;
    ARK_CHECK(Pool4::active_count() == 0);

    MockTargetService svc_a{1, 0, 0, 0};
    MockTargetService svc_b{2, 0, 0, 0};
    void* next_a = reinterpret_cast<void*>(&m85_orig_a);
    void* next_b = reinterpret_cast<void*>(&m85_orig_b);

    {
        auto lease_a = Pool4::acquire(&svc_a, &next_a);
        auto lease_b = Pool4::acquire(&svc_b, &next_b);
        ARK_CHECK(lease_a.valid() && lease_b.valid());
        ARK_CHECK(lease_a.fn_ptr() != lease_b.fn_ptr());
        ARK_CHECK(Pool4::active_count() == 2);

        // Dispatch simultaneously to both instances — zero cross-talk!
        ARK_CHECK(lease_a.fn()(5) == 106); // m85_orig_a(5)=6 + 1*100
        ARK_CHECK(lease_b.fn()(7) == 209); // m85_orig_b(7)=9 + 2*100
        ARK_CHECK(svc_a.calls == 1 && svc_a.last_arg == 5);
        ARK_CHECK(svc_b.calls == 1 && svc_b.last_arg == 7);

        // Exhaust capacity=4 cleanly, then release & recycle
        auto lease_c = Pool4::acquire(&svc_a);
        auto lease_d = Pool4::acquire(&svc_b);
        ARK_CHECK(lease_c.valid() && lease_d.valid());
        ARK_CHECK(Pool4::active_count() == 4);
        auto lease_overflow = Pool4::acquire(&svc_a);
        ARK_CHECK(!lease_overflow.valid());

        lease_c.release();
        ARK_CHECK(Pool4::active_count() == 3);
        auto lease_recycled = Pool4::acquire(&svc_a, &next_a);
        ARK_CHECK(lease_recycled.valid());
        ARK_CHECK(lease_recycled.fn()(10) == 111);
    }
    ARK_CHECK(Pool4::active_count() == 0);

    // CallerTrampolineSlotPool sanity check
    using CallerPool = CallerTrampolineSlotPool<TestCallerTag, int(int), 4>;
    {
        auto cl_a = CallerPool::acquire(&svc_a, &next_a);
        auto cl_b = CallerPool::acquire(&svc_b, &next_b);
        ARK_CHECK(cl_a.valid() && cl_b.valid() && cl_a.fn_ptr() != cl_b.fn_ptr());
        ARK_CHECK(cl_a.fn()(3) == 14); // 3+1 + 1*10
        ARK_CHECK(cl_b.fn()(4) == 26); // 4+2 + 2*10
    }
    ARK_CHECK(CallerPool::active_count() == 0);

    // 3. ServiceInstanceSlot<T>::Guard RAII + foreign-clear protection
    {
        ARK_CHECK(ServiceInstanceSlot<MockTargetService>::get() == nullptr);
        ServiceInstanceSlot<MockTargetService>::Guard g1(&svc_a);
        ARK_CHECK(ServiceInstanceSlot<MockTargetService>::get() == &svc_a);
        {
            ServiceInstanceSlot<MockTargetService>::Guard g2(&svc_b);
            ARK_CHECK(ServiceInstanceSlot<MockTargetService>::get() == &svc_b);
            // Resetting g1 must NOT clobber g2's newer binding!
            g1.reset();
            ARK_CHECK(ServiceInstanceSlot<MockTargetService>::get() == &svc_b);
        }
        ARK_CHECK(ServiceInstanceSlot<MockTargetService>::get() == nullptr);
    }

    // 4. Two concurrent VfsHookService instances installed simultaneously on separate FileUtils vtables!
    GameStdStringBridge::bind_assign_fn(&m85_mock_string_assign);
    GameStdStringBridge::bind_delete_fn(&m85_mock_string_delete);
    struct BridgeResetGuard {
        ~BridgeResetGuard() {
            GameStdStringBridge::bind_assign_fn(nullptr);
            GameStdStringBridge::bind_delete_fn(nullptr);
        }
    } bridge_reset;
    void* vtable_a[FileUtilsSlots::kExpectedSlotCount]{};
    vtable_a[FileUtilsSlots::kPurgeCachedEntries]  = reinterpret_cast<void*>(&m85_orig_purge);
    vtable_a[FileUtilsSlots::kFullPathForFilename] = reinterpret_cast<void*>(&m85_orig_full_path_a);
    vtable_a[FileUtilsSlots::kIsFileExistInternal] = reinterpret_cast<void*>(&m85_orig_exist_false);

    void* vtable_b[FileUtilsSlots::kExpectedSlotCount]{};
    vtable_b[FileUtilsSlots::kPurgeCachedEntries]  = reinterpret_cast<void*>(&m85_orig_purge);
    vtable_b[FileUtilsSlots::kFullPathForFilename] = reinterpret_cast<void*>(&m85_orig_full_path_b);
    vtable_b[FileUtilsSlots::kIsFileExistInternal] = reinterpret_cast<void*>(&m85_orig_exist_false);

    MockStorage store_a;
    MockStorage store_b;
    const std::string path_a = "/mods/alpha/img/bg.jpg";
    const std::string path_b = "/mods/beta/img/bg.jpg";
    store_a.existing_files.insert(path_a);
    store_b.existing_files.insert(path_b);

    VirtualFileSystem vfs_a(&store_a);
    VirtualFileSystem vfs_b(&store_b);
    ARK_CHECK(vfs_a.mount_directory("alpha", 100, "", "/mods/alpha"));
    ARK_CHECK(vfs_b.mount_directory("beta", 100, "", "/mods/beta"));

    DummyBinaryImage img_a;
    DummyBinaryImage img_b;
    RttiResolver rtti_a(img_a);
    RttiResolver rtti_b(img_b);
    WritableVTableHookBackend hook_be_a;
    WritableVTableHookBackend hook_be_b;
    NativeHookRegistry hook_reg_a(&img_a, &hook_be_a);
    NativeHookRegistry hook_reg_b(&img_b, &hook_be_b);

    VfsHookService vfs_svc_a(img_a, rtti_a, hook_reg_a, vfs_a);
    VfsHookService vfs_svc_b(img_b, rtti_b, hook_reg_b, vfs_b);

    ARK_CHECK(vfs_svc_a.install_on_vtable(vtable_a, FileUtilsSlots::kExpectedSlotCount));
    ARK_CHECK(vfs_svc_b.install_on_vtable(vtable_b, FileUtilsSlots::kExpectedSlotCount));
    ARK_CHECK(vtable_a[FileUtilsSlots::kFullPathForFilename] != vtable_b[FileUtilsSlots::kFullPathForFilename]);

    using FullPathFn = GameStdString (*)(const void*, const GameStdString*);
    auto call_fp_a = reinterpret_cast<FullPathFn>(vtable_a[FileUtilsSlots::kFullPathForFilename]);
    auto call_fp_b = reinterpret_cast<FullPathFn>(vtable_b[FileUtilsSlots::kFullPathForFilename]);
    int dummy_fu = 0;

    GameStdString req_hit{};
    ARK_CHECK(GameStdStringBridge::init_from_view(&req_hit, "img/bg.jpg"));
    GameStdString req_miss{};
    ARK_CHECK(GameStdStringBridge::init_from_view(&req_miss, "img/other.png"));

    ARK_CHECK(call_fp_a(&dummy_fu, &req_hit).view() == path_a);
    ARK_CHECK(vfs_svc_a.stats().full_path_hits == 1 && vfs_svc_b.stats().full_path_hits == 0);

    ARK_CHECK(call_fp_b(&dummy_fu, &req_hit).view() == path_b);
    ARK_CHECK(vfs_svc_a.stats().full_path_hits == 1 && vfs_svc_b.stats().full_path_hits == 1);

    ARK_CHECK(call_fp_a(&dummy_fu, &req_miss).view() == "origA/img/other.png");
    ARK_CHECK(call_fp_b(&dummy_fu, &req_miss).view() == "origB/img/other.png");

    // Uninstalling instance A must leave instance B completely functional!
    vfs_svc_a.uninstall();
    ARK_CHECK(vtable_a[FileUtilsSlots::kFullPathForFilename] == reinterpret_cast<void*>(&m85_orig_full_path_a));
    ARK_CHECK(call_fp_b(&dummy_fu, &req_hit).view() == path_b);
    ARK_CHECK(vfs_svc_b.stats().full_path_hits == 2);

    vfs_svc_b.uninstall();
    ARK_CHECK(vtable_b[FileUtilsSlots::kFullPathForFilename] == reinterpret_cast<void*>(&m85_orig_full_path_b));
}

void test_unified_idl_events_and_fast_frame_dispatch() {
    using namespace ark::core;
    using namespace ark::runtime;

    // 1. Verify IDL Event Catalog & Lua Event Descriptors
    static_assert(idl::kIdlEventCatalog.size() <= TypedEventBus::kFastSlotCapacity);
    const auto* pre_desc = idl::find_event_descriptor("pre_frame");
    ARK_CHECK(pre_desc && pre_desc->frequency == idl::EventFrequency::FrameHot &&
              pre_desc->thread == idl::EventThreadAffinity::MainGl && pre_desc->cpp_type == "PreFrameEvent");
    const auto* gp_frame_desc = idl::find_event_descriptor("gameplay_frame");
    ARK_CHECK(gp_frame_desc && gp_frame_desc->frequency == idl::EventFrequency::FrameHot &&
              gp_frame_desc->c_struct == "ArkGameplayFrameEvent" &&
              gp_frame_desc->modbus_topic == "ARK_GAMEPLAY_TOPIC_FRAME");
    const auto& frame_lua = idl::lua_event_descriptor(idl::LuaEventSlot::FrameTick);
    ARK_CHECK(frame_lua.is_frame && !frame_lua.returns_veto_bool && frame_lua.arg_count == 2 &&
              frame_lua.phase_name == "lua.on_frame");
    const auto& anom_lua = idl::lua_event_descriptor(idl::LuaEventSlot::AnomalyEvent);
    ARK_CHECK(anom_lua.returns_veto_bool && anom_lua.arg_count == 3 && !anom_lua.is_frame);

    // 2. TypedEventBus COW DispatchTable + FastChannel<T> zero-rebuild hot dispatch & re-entrancy
    {
        TypedEventBus bus;
        auto pre_ch = bus.bind_channel<PreFrameEvent>();
        ARK_CHECK(pre_ch.bound() && pre_ch.subscriber_count() == 0u);
        ARK_CHECK(pre_ch.publish(PreFrameEvent{0.016f}) == 0u);

        std::vector<int> order;
        struct RawListener {
            std::vector<int>* out = nullptr;
            int hits = 0;
            float sum_dt = 0.0f;
            static void on_pre(void* ctx, const PreFrameEvent& ev) {
                auto* self = static_cast<RawListener*>(ctx);
                ++self->hits;
                self->sum_dt += ev.dt;
                if (self->out && self->hits == 1) self->out->push_back(20);
            }
        } raw{&order};

        int lambda_hits = 0;
        const auto h_low = bus.subscribe<PreFrameEvent>(
            [&](const PreFrameEvent&) {
                ++lambda_hits;
                if (lambda_hits == 1) order.push_back(10);
            },
            10);
        const auto h_raw = bus.subscribe_raw<PreFrameEvent>(&RawListener::on_pre, &raw, 20);
        ARK_CHECK(h_low.valid() && h_raw.valid() && pre_ch.subscriber_count() == 2u);

        const void* table_before = bus.dispatch_table_identity<PreFrameEvent>();
        ARK_CHECK(table_before != nullptr);
        for (int i = 0; i < 500; ++i) {
            ARK_CHECK(pre_ch.publish(PreFrameEvent{0.01f}) == 2u);
        }
        // Immutable COW snapshot pointer must remain identical across 500 hot dispatches!
        ARK_CHECK(bus.dispatch_table_identity<PreFrameEvent>() == table_before);
        ARK_CHECK(raw.hits == 500 && lambda_hits == 500);
        ARK_CHECK(order.size() == 2u && order[0] == 20 && order[1] == 10);

        // Re-entrant unsubscribe during FastChannel::publish must not deadlock or corrupt in-flight snapshot
        TypedEventBus::SubscriptionHandle self_h{};
        int reentrant_calls = 0;
        self_h = bus.subscribe<PreFrameEvent>(
            [&](const PreFrameEvent&) {
                ++reentrant_calls;
                ARK_CHECK(bus.unsubscribe(self_h));
            },
            30);
        const void* table_with_self = bus.dispatch_table_identity<PreFrameEvent>();
        ARK_CHECK(table_with_self != table_before);
        ARK_CHECK(pre_ch.publish(PreFrameEvent{0.02f}) == 3u);
        ARK_CHECK(reentrant_calls == 1 && pre_ch.subscriber_count() == 2u);
        ARK_CHECK(pre_ch.publish(PreFrameEvent{0.02f}) == 2u);
        ARK_CHECK(reentrant_calls == 1);

        ARK_CHECK(bus.unsubscribe(h_low) && bus.unsubscribe(h_raw));
        ARK_CHECK(pre_ch.subscriber_count() == 0u);
    }

    // 3. IDL-generated typed ModBus binary event publishers
    {
        ModBus mod_bus;
        int frame_rx = 0;
        int unload_rx = 0;
        int32_t last_score = 0;
        std::string last_unloaded;

        const auto hf = mod_bus.subscribe_binary(
            "test.ext", ARK_GAMEPLAY_TOPIC_FRAME,
            [&](const ArkModBinaryEvent& bin) {
                if (bin.type_tag != ARK_GAMEPLAY_TAG_FRAME ||
                    !bin.payload_data || bin.struct_size != sizeof(ArkGameplayFrameEvent)) return;
                const auto* ev = static_cast<const ArkGameplayFrameEvent*>(bin.payload_data);
                ++frame_rx;
                last_score = ev->snapshot.score;
            });

        const auto hu = mod_bus.subscribe_binary(
            "test.ext", ARK_EVENT_TOPIC_MOD_UNLOADED,
            [&](const ArkModBinaryEvent& bin) {
                if (bin.type_tag != ARK_EVENT_TAG_MOD_UNLOADED ||
                    !bin.payload_data || bin.struct_size != sizeof(ArkModUnloadedEvent)) return;
                const auto* ev = static_cast<const ArkModUnloadedEvent*>(bin.payload_data);
                ++unload_rx;
                last_unloaded = ev->mod_id;
            });

        ArkGameplayFrameEvent fev{};
        fev.snapshot.score = 9998888;
        ARK_CHECK(idl::publish_gameplay_frame(mod_bus, fev));
        ARK_CHECK(frame_rx == 1 && last_score == 9998888);

        ArkModUnloadedEvent uev{};
        constexpr const char kUnloaded[] = "mod.unloaded_test";
        std::memcpy(uev.mod_id, kUnloaded, sizeof(kUnloaded));
        ARK_CHECK(idl::publish_mod_unloaded(mod_bus, uev));
        ARK_CHECK(unload_rx == 1 && last_unloaded == "mod.unloaded_test");

        mod_bus.unsubscribe_binary(hf, "test.ext");
        mod_bus.unsubscribe_binary(hu, "test.ext");
    }

    // 4. Descriptor-driven LuaScriptHost events: on_frame, vetoable on_anomaly & per-mod O(1) deactivation
    {
        LuaScriptHost lua;
        lua_bind::register_root(lua);
        lua_bind::register_events(lua);
        lua_bind::register_anomaly(lua);
        lua.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        lua.set_mod_capabilities("mod.a", ARK_CAP_ANOMALY_VISUAL);
        lua.set_mod_capabilities("mod.b", ARK_CAP_ANOMALY_VISUAL);

        std::string err;
        ARK_CHECK(lua.execute_script("mod.a", 10, R"LUA(
            frames_a = 0
            ark.events.on_frame(function(dt, st) frames_a = frames_a + 1 end)
            ark.anomaly.on_event(function(cls, slot, dt) return false end)
        )LUA", &err));
        ARK_CHECK(lua.execute_script("mod.b", 10, R"LUA(
            frames_b = 0
            ark.events.on_frame(function(dt, st) frames_b = frames_b + 1 end)
            ark.anomaly.on_event(function(cls, slot, dt) return true end)
        )LUA", &err));

        ARK_CHECK(lua.lua_event_subscriber_count(idl::LuaEventSlot::FrameTick) == 2u);
        ARK_CHECK(lua.lua_event_subscriber_count(idl::LuaEventSlot::AnomalyEvent) == 2u);

        lua.dispatch_frame(0.016f);
        ARK_CHECK(!lua.dispatch_anomaly_event("SpecialSceneTest", 1, 0.016f)); // mod.a vetoed

        lua.remove_callbacks_for_mod("mod.a");
        ARK_CHECK(lua.lua_event_subscriber_count(idl::LuaEventSlot::FrameTick) == 1u);
        ARK_CHECK(lua.lua_event_subscriber_count(idl::LuaEventSlot::AnomalyEvent) == 1u);
        ARK_CHECK(lua.dispatch_anomaly_event("SpecialSceneTest", 1, 0.016f)); // only mod.b left -> allowed
        lua.dispatch_frame(0.016f);
        ARK_CHECK(lua.execute_script("mod.b", 10, "assert(frames_b == 2)", &err));
    }
}

ARK_REGISTER_TEST(hook_contracts, test_unified_native_hook_registry_and_diagnostics);
ARK_REGISTER_TEST(hook_contracts, test_typed_event_bus_and_wx_trampoline_slots);
ARK_REGISTER_TEST(hook_contracts, test_unified_idl_events_and_fast_frame_dispatch);

} // namespace ark::tests
