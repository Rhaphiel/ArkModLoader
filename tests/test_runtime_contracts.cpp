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
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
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
#include "ark/core/trace_marker.hpp"
#include "ark/core/trampoline_slot_pool.hpp"
#include "ark/core/vfs.hpp"
#include "ark_abi_assertions.h"
#include "ark_api.h"
#include "ark_sdk.hpp"
#include "ark_gameplay_api.h"
#include "ark_host_lifecycle_api.h"
#include "ark_host_vfs_api.h"
#include "ark_input_pipeline_api.h"
#include "ark_live_art_api.h"
#include "ark_modes_api.h"
#include "ark_net_api.h"
#include "ark_partner_api.h"
#include "ark_platform_bridge_api.h"
#include "ark_replay_api.h"
#include "ark_runtime_services_api.h"
#include "ark_story_vn_api.h"
#include "ark_ui_tree_api.h"
#include "game/embedded_profile_source.hpp"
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
#include "host/c_abi_event_projection.hpp"
#include "host/generated/ark_events.generated.hpp"
#include "gameplay_service/gameplay_port.hpp"
#include "gameplay_service/gameplay_telemetry.hpp"
#include "gameplay_service/timing_port.hpp"
#include "graphics_service/graphics_media_service.hpp"
#include "history_service/history_service.hpp"
#include "hook_service/hook_arbitration_port.hpp"
#include "host/gameplay_probe.hpp"
#include "host/kernel_modules.hpp"
#include "host/main_thread_dispatcher.hpp"
#include "host/module_manifests.generated.hpp"
#include "host/module_registry.hpp"
#include "host/runtime_host.hpp"
#include "host/runtime_services_port.hpp"
#include "host/scene_events.hpp"
#include "host/script_debug_port.hpp"
#include "host/script_engine.hpp"
#include "host/service_locator.hpp"
#include "host/typed_event_bus.hpp"
#include "host/vfs_cache_port.hpp"
#include "i18n_theme_service/i18n_theme_service.hpp"
#include "input_pipeline/advanced_input_service.hpp"
#include "ipc_service/ipc_bridge_service.hpp"
#include "lifecycle/director_tick_service.hpp"
#include "lua_projection/lua_projection.hpp"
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
#include "ui_service/settings_ui_injector.hpp"
#include "ui_service/touch_router_service.hpp"
#include "ui_service/tween_engine.hpp"
#include "ui_service/ui_bridge_port.hpp"
#include "ui_service/ui_tree_port.hpp"
#include "vfs_service/vfs_hook_service.hpp"

namespace ark::tests {

namespace {

namespace fs = std::filesystem;

struct ProbeService {
    int magic = 801;
};

class CustomProbeModule final : public runtime::IRuntimeModule {
public:
    std::string_view id() const noexcept override { return "custom_probe"; }
    std::vector<std::string_view> depends_on() const override { return {"registry"}; }

    bool on_init(runtime::RuntimeContext& ctx) override {
        probe_ = std::make_unique<ProbeService>();
        ctx.publish->provide_service(probe_.get());
        ctx.publish->set_flag("custom_probe_flag", true);
        return true;
    }

    std::vector<std::string> provided_capabilities() const override {
        return {"custom_probe_cap"};
    }

private:
    std::unique_ptr<ProbeService> probe_;
};

struct DummyPortA {
    int magic = 1337;
};

struct MissingDummyPort {
    int unused = 0;
};

template <typename T>
concept HasLoaderField = requires(const T& x) { x.loader; };
template <typename T>
concept HasRegistryField = requires(const T& x) { x.registry; };
template <typename T>
concept HasServiceGetter = requires(const T& x) { x.template service<int>(); };
template <typename T>
concept HasRequireServiceGetter = requires(const T& x) { x.template require_service<int>(); };

} // namespace

void test_runtime_host_dispatcher_and_community_net() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    // --- 1. ModuleRegistry DAG orchestration ---
    {
        struct EventLog {
            std::vector<std::string> events;
        };

        class TestModule final : public IRuntimeModule {
        public:
            TestModule(std::string id,
                       std::vector<std::string> deps,
                       EventLog* log,
                       bool safe_req = false,
                       bool fail_init = false,
                       bool fail_hook = false,
                       std::vector<std::string> caps = {})
                : id_(std::move(id)),
                  deps_storage_(std::move(deps)),
                  log_(log),
                  safe_req_(safe_req),
                  fail_init_(fail_init),
                  fail_hook_(fail_hook),
                  caps_(std::move(caps)) {}

            std::string_view id() const noexcept override { return id_; }
            std::vector<std::string_view> depends_on() const override {
                std::vector<std::string_view> out;
                out.reserve(deps_storage_.size());
                for (const auto& d : deps_storage_) out.push_back(d);
                return out;
            }
            bool required_in_safe_mode() const noexcept override { return safe_req_; }
            bool on_init(RuntimeContext& ctx) override {
                log_->events.push_back("init:" + id_);
                if (!fail_init_ && ctx.events) {
                    subs_.subscribe<SandboxChangedEvent>(*ctx.events, [this](const SandboxChangedEvent& ev) {
                        log_->events.push_back("sb:" + id_ + ":" + std::to_string(static_cast<int>(ev.mode)));
                    }, event_priority::kSandboxModule);
                    subs_.subscribe<NetworkModeChangedEvent>(*ctx.events, [this](const NetworkModeChangedEvent& ev) {
                        log_->events.push_back("net:" + id_ + ":" + std::to_string(static_cast<int>(ev.mode)));
                    });
                    subs_.subscribe<FrameTickEvent>(*ctx.events, [this](const FrameTickEvent&) {
                        log_->events.push_back("tick:" + id_);
                    }, event_priority::kFrameModule);
                    subs_.subscribe<ModUnloadEvent>(*ctx.events, [this](const ModUnloadEvent& ev) {
                        log_->events.push_back("unload:" + id_ + ":" + std::string(ev.mod_id));
                    }, ctx.mod_unload_priority());
                }
                return !fail_init_;
            }
            bool install_hooks(RuntimeContext&) override {
                log_->events.push_back("hook:" + id_);
                return !fail_hook_;
            }
            void on_gl_ready(RuntimeContext&) override { log_->events.push_back("gl:" + id_); }
            void shutdown() override {
                subs_.clear();
                log_->events.push_back("shutdown:" + id_);
            }
            std::vector<std::string> provided_capabilities() const override { return caps_; }

        private:
            EventSubscriptionScope subs_;
            std::string id_;
            std::vector<std::string> deps_storage_;
            EventLog* log_;
            bool safe_req_;
            bool fail_init_;
            bool fail_hook_;
            std::vector<std::string> caps_;
        };

        // Diamond DAG: leaf D depends on B & C; B & C depend on A (registered out of order)
        EventLog log;
        ModuleRegistry reg;
        std::string err;
        ARK_CHECK(!reg.register_module(nullptr, &err));
        ARK_CHECK(reg.register_module(std::make_unique<TestModule>("D", std::vector<std::string>{"B", "C"}, &log, false, false, false, std::vector<std::string>{"cap_d", "cap_shared"}), &err));
        ARK_CHECK(reg.register_module(std::make_unique<TestModule>("B", std::vector<std::string>{"A"}, &log, true, false, false, std::vector<std::string>{"cap_b"}), &err));
        ARK_CHECK(reg.register_module(std::make_unique<TestModule>("C", std::vector<std::string>{"A"}, &log, false, false, true, std::vector<std::string>{"cap_shared"}), &err));
        ARK_CHECK(reg.register_module(std::make_unique<TestModule>("A", std::vector<std::string>{}, &log, true, false, false, std::vector<std::string>{"cap_a"}), &err));
        ARK_CHECK(!reg.register_module(std::make_unique<TestModule>("A", std::vector<std::string>{}, &log), &err)); // Duplicate rejected

        RuntimeContext ctx{};
        ctx.platform = "host-test";
        const auto st = reg.start(ctx);
        ARK_CHECK(st.ok && st.initialized == 4 && st.hooks_installed == 3 && st.failed_hooks.size() == 1);
        ARK_CHECK(st.failed_hooks[0] == "C");
        ARK_CHECK(st.startup_order.size() == 4 && st.startup_order[0] == "A" &&
                  st.startup_order[1] == "B" && st.startup_order[2] == "C" && st.startup_order[3] == "D");
        ARK_CHECK(reg.find("B") != nullptr && reg.find("missing") == nullptr);
        ARK_CHECK(!reg.register_module(std::make_unique<TestModule>("E", std::vector<std::string>{}, &log), &err));

        const auto caps = reg.collect_capabilities();
        ARK_CHECK(caps.size() == 4); // cap_a, cap_b, cap_shared (deduped), cap_d

        log.events.clear();
        reg.notify_gl_ready(ctx);
        reg.notify_sandbox_changed(ARK_SANDBOX_OFFLINE);
        reg.notify_network_mode_changed(ARK_NET_MODE_COMMUNITY);
        reg.notify_mod_unload("demo.mod");
        reg.shutdown();

        // Forward order for gl/sandbox/net, strict REVERSE order for mod_unload & shutdown!
        ARK_CHECK(log.events.size() == 20);
        ARK_CHECK(log.events[0] == "gl:A" && log.events[3] == "gl:D");
        ARK_CHECK(log.events[4] == "sb:A:1" && log.events[7] == "sb:D:1");
        ARK_CHECK(log.events[8] == "net:A:1" && log.events[11] == "net:D:1");
        ARK_CHECK(log.events[12] == "unload:D:demo.mod" && log.events[15] == "unload:A:demo.mod");
        ARK_CHECK(log.events[16] == "shutdown:D" && log.events[19] == "shutdown:A");

        // Safe Mode skips non-required modules' install_hooks()
        EventLog safe_log;
        ModuleRegistry safe_reg;
        ARK_CHECK(safe_reg.register_module(std::make_unique<TestModule>("core", std::vector<std::string>{}, &safe_log, true)));
        ARK_CHECK(safe_reg.register_module(std::make_unique<TestModule>("extra", std::vector<std::string>{"core"}, &safe_log, false)));
        RuntimeContext safe_ctx{};
        safe_ctx.safe_mode = true;
        const auto sst = safe_reg.start(safe_ctx);
        ARK_CHECK(sst.ok && sst.initialized == 2 && sst.hooks_installed == 1 && sst.skipped_safe_mode == 1);

        // Init failure rolls back already-initialized modules in reverse order
        EventLog rb_log;
        ModuleRegistry rb_reg;
        ARK_CHECK(rb_reg.register_module(std::make_unique<TestModule>("m1", std::vector<std::string>{}, &rb_log)));
        ARK_CHECK(rb_reg.register_module(std::make_unique<TestModule>("m2", std::vector<std::string>{"m1"}, &rb_log)));
        ARK_CHECK(rb_reg.register_module(std::make_unique<TestModule>("m3", std::vector<std::string>{"m2"}, &rb_log, false, true)));
        RuntimeContext rb_ctx{};
        const auto rbst = rb_reg.start(rb_ctx);
        ARK_CHECK(!rbst.ok && !rb_reg.is_started());
        ARK_CHECK(rb_log.events.size() == 5 &&
                  rb_log.events[3] == "shutdown:m2" && rb_log.events[4] == "shutdown:m1");

        // Cycle & missing dependency detection
        EventLog err_log;
        ModuleRegistry cyc_reg;
        ARK_CHECK(cyc_reg.register_module(std::make_unique<TestModule>("x", std::vector<std::string>{"y"}, &err_log)));
        ARK_CHECK(cyc_reg.register_module(std::make_unique<TestModule>("y", std::vector<std::string>{"x"}, &err_log)));
        std::vector<std::string_view> order;
        ARK_CHECK(!cyc_reg.resolve_order(order, &err) && err.find("cycle") != std::string::npos);

        ModuleRegistry miss_reg;
        ARK_CHECK(miss_reg.register_module(std::make_unique<TestModule>("orphan", std::vector<std::string>{"ghost"}, &err_log)));
        ARK_CHECK(!miss_reg.resolve_order(order, &err) && err.find("missing") != std::string::npos);
    }

    // --- 2. MainThreadDispatcher thread-safety, cancellation, re-entrancy & fault isolation ---
    {
        MainThreadDispatcher dispatcher(8);
        std::vector<int> trace;
        const uint64_t t1 = dispatcher.post([&]() {
            trace.push_back(1);
            // Re-entrant post during drain must NOT deadlock
            (void)dispatcher.post([&]() { trace.push_back(99); }, "mod.a");
        }, "mod.a");
        const uint64_t t2 = dispatcher.post([&]() { trace.push_back(2); }, "mod.b");
        const uint64_t t3 = dispatcher.post([&]() { throw std::runtime_error("boom"); }, "mod.a");
        const uint64_t t4 = dispatcher.post([&]() { trace.push_back(4); }, "mod.b");
        const uint64_t t5 = dispatcher.post([&]() { trace.push_back(5); }, "mod.c");
        ARK_CHECK(t1 != 0 && t2 != 0 && t3 != 0 && t4 != 0 && t5 != 0);
        ARK_CHECK(dispatcher.cancel(t5));
        ARK_CHECK(dispatcher.cancel_for_owner("mod.b") == 2); // cancels t2 & t4
        ARK_CHECK(dispatcher.pending_count() == 2);

        // Drain budget = 2 executes t1 (which posts 99) and t3 (throwing, caught)
        ARK_CHECK(dispatcher.drain(2) == 2);
        ARK_CHECK(trace.size() == 1 && trace[0] == 1);
        ARK_CHECK(dispatcher.pending_count() == 1); // re-entrant task 99 pending
        ARK_CHECK(dispatcher.drain(0) == 1);
        ARK_CHECK(trace.size() == 2 && trace[1] == 99);
        const auto st = dispatcher.stats();
        ARK_CHECK(st.executed_total == 3 && st.cancelled_total == 3 && st.exceptions_caught == 1);

        // Bounded queue drop + concurrent multi-thread producers
        MainThreadDispatcher small_q(4);
        ARK_CHECK(small_q.post([]() {}) != 0);
        ARK_CHECK(small_q.post([]() {}) != 0);
        ARK_CHECK(small_q.post([]() {}) != 0);
        ARK_CHECK(small_q.post([]() {}) != 0);
        ARK_CHECK(small_q.post([]() {}) == 0); // full -> dropped
        ARK_CHECK(small_q.stats().dropped_total == 1);
        small_q.clear();
        ARK_CHECK(small_q.pending_count() == 0);

        MainThreadDispatcher mt_q(256);
        std::atomic<int> counter{0};
        std::thread p1([&]() {
            for (int i = 0; i < 40; ++i) (void)mt_q.post([&]() { counter.fetch_add(1); }, "mt.1");
        });
        std::thread p2([&]() {
            for (int i = 0; i < 40; ++i) (void)mt_q.post([&]() { counter.fetch_add(1); }, "mt.2");
        });
        p1.join();
        p2.join();
        ARK_CHECK(mt_q.drain(0) == 80 && counter.load() == 80);

        MainThreadDispatcher reload_queue;
        std::vector<int> reload_trace;
        reload_queue.begin_mod_generation("mod.reload");
        ARK_CHECK(reload_queue.post([&] {
            ARK_CHECK(reload_queue.end_mod_generation("mod.reload") == 2);
            ARK_CHECK(reload_queue.post([&] { reload_trace.push_back(-1); }, "mod.reload") == 0);
            reload_queue.begin_mod_generation("mod.reload");
            ARK_CHECK(reload_queue.post([&] { reload_trace.push_back(2); }, "mod.reload") != 0);
        }, "mod.manager") != 0);
        ARK_CHECK(reload_queue.post([&] { reload_trace.push_back(-2); }, "mod.reload") != 0);
        ARK_CHECK(reload_queue.post([&] { reload_trace.push_back(-3); }, "mod.reload") != 0);
        ARK_CHECK(reload_queue.post([&] { reload_trace.push_back(1); }, "mod.other") != 0);
        ARK_CHECK(reload_queue.drain(0) == 2);
        ARK_CHECK(reload_trace == std::vector<int>({1}));
        ARK_CHECK(reload_queue.drain(0) == 1);
        ARK_CHECK(reload_trace == std::vector<int>({1, 2}));
        ARK_CHECK(reload_queue.stats().cancelled_total == 2);
    }

    // --- 3. Network Community Mode + OnlineSyncIsolator + Hook Priority + Lua ark.net.* ---
    {
        // Official URL detection (including uppercase & userinfo)
        ARK_CHECK(NetService::is_official_url("https://auth.lowiro.com/login"));
        ARK_CHECK(NetService::is_official_url("https://AUTH.LOWIRO.COM:443/login"));
        ARK_CHECK(NetService::is_official_url("https://user:pass@arcapi-v3.lowiro.com/steeptennis/40/score/song"));
        ARK_CHECK(NetService::is_official_url("https://lowiro.com/"));
        ARK_CHECK(!NetService::is_official_url("https://community.example.org/api"));
        ARK_CHECK(!NetService::is_official_url("https://lowiro.com.evil.test/api"));
        ARK_CHECK(OnlineSyncIsolator::is_official_server_url("https://arcapi-v3.lowiro.com/steeptennis/40/score/song"));
        ARK_CHECK(!OnlineSyncIsolator::is_official_server_url("https://community.example.org/score/song"));

        // Verify HttpClient::send router hook priority strictly exceeds OnlineSyncIsolator's 1000
        static_assert(NetService::kSendRouterHookPriority > 1000,
                      "NetService HttpClient::send router must run before OnlineSyncIsolator (1000)");

        // Config file community_server + community_policy + network_mode + live worker transport
        const fs::path tmp_cfg = fs::temp_directory_path() / "ark_m7_1_community_net.cfg";
        {
            std::ofstream ofs(tmp_cfg, std::ios::trunc);
            ofs << "# Community server config\n";
            ofs << "community_server arc.community https://community.example.org/api https://auth.community.example.org\n";
            ofs << "community_policy allow_mod_endpoints 1\n";
            ofs << "community_policy allow_custom_song_scores 1\n";
            ofs << "community_policy allow_modified_gameplay_scores 0\n";
            ofs << "community_policy allow_cloud_sync_custom_songs 0\n";
            ofs << "network_mode community\n";
        }
        std::string captured_url;
        NetService net(tmp_cfg.generic_string(),
                       [&](const std::string& url, const NetRequest&) -> NetResponse {
                           captured_url = url;
                           return NetResponse{200, R"({"server":"community"})", ""};
                       });
        std::error_code ec;
        fs::remove(tmp_cfg, ec);

        ARK_CHECK(net.network_mode() == ARK_NET_MODE_COMMUNITY);
        auto prof = net.community_server_profile();
        ARK_CHECK(prof.has_value() && prof->id == "arc.community" &&
                  prof->api_origin == "https://community.example.org/api" &&
                  prof->auth_origin == "https://auth.community.example.org" &&
                  prof->allow_mod_endpoints && prof->allow_custom_song_scores &&
                  !prof->allow_modified_gameplay_scores && !prof->allow_cloud_sync_custom_songs);

        // Managed community routes rewrite official prefixes automatically
        auto rw_api = net.rewrite_url_if_routed("https://arcapi-v3.lowiro.com/steeptennis/40/score/song");
        auto rw_auth = net.rewrite_url_if_routed("https://auth.lowiro.com/login");
        ARK_CHECK(rw_api.has_value() && *rw_api == "https://community.example.org/api/score/song");
        ARK_CHECK(rw_auth.has_value() && *rw_auth == "https://auth.community.example.org/login");

        // Even with ARK_SANDBOX_OFFLINE active, Community Mode allows live transport to `"community"` endpoint!
        net.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        std::string err;
        const uint64_t req_id = net.submit("demo.mod", NetRequest{"community", "GET", "/v1/ping", ""}, err);
        ARK_CHECK(req_id != 0);
        std::optional<NetResponse> resp;
        std::string state;
        for (int tries = 0; tries < 200 && !resp; ++tries) {
            resp = net.take_response("demo.mod", req_id, state);
            if (!resp) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        ARK_CHECK(resp.has_value() && resp->status == 200 &&
                  captured_url == "https://community.example.org/api/v1/ping");

        // Switching to Offline mode removes community routes and enforces mock-only transport
        ARK_CHECK(net.set_network_mode(ARK_NET_MODE_OFFLINE, err));
        ARK_CHECK(!net.rewrite_url_if_routed("https://arcapi-v3.lowiro.com/steeptennis/40/score/song").has_value());
        ARK_CHECK(net.submit("demo.mod", NetRequest{"community", "GET", "/v1/ping", ""}, err) == 0);

        // Wire NetService <-> OnlineSyncIsolator + RegistryService and verify isolation semantics
        OnlineSyncIsolator iso;
        RegistryService registry;
        net.set_network_mode_changed_callback(
            [&](ArkNetworkMode mode, const std::optional<CommunityServerProfile>& cp) {
                CommunityIsolationPolicy pol{};
                if (mode == ARK_NET_MODE_COMMUNITY && cp.has_value()) {
                    pol.active = true;
                    pol.server_id = cp->id;
                    pol.api_origin = cp->api_origin;
                    pol.allow_custom_song_scores = cp->allow_custom_song_scores;
                    pol.allow_modified_gameplay_scores = cp->allow_modified_gameplay_scores;
                    pol.allow_cloud_sync_custom_songs = cp->allow_cloud_sync_custom_songs;
                }
                iso.set_network_mode(mode, pol);
                registry.set_network_mode(mode, (mode == ARK_NET_MODE_COMMUNITY && cp) ? cp->id : std::string{});
            });

        iso.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        ARK_CHECK(iso.register_protected_song("custom_song_1"));

        // Official mode: strict wall blocks custom song, forces NOT SAVED, strips cloud sync
        net.set_sandbox_mode(ARK_SANDBOX_STANDARD);
        ARK_CHECK(net.set_network_mode(ARK_NET_MODE_OFFICIAL, err));
        net.set_sandbox_mode(ARK_SANDBOX_OFFLINE);

        // Offline gameplay isolation must leave ordinary non-official ModNet requests online.
        NetRequest mod_request{};
        mod_request.url = "https://cdn.community.example/offline-sandbox-check";
        const uint64_t mod_request_id = net.submit("demo.mod", std::move(mod_request), err);
        ARK_CHECK(mod_request_id != 0);
        std::optional<NetResponse> mod_response;
        std::string mod_request_state;
        for (int tries = 0; tries < 200 && !mod_response; ++tries) {
            mod_response = net.take_response("demo.mod", mod_request_id, mod_request_state);
            if (!mod_response) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        ARK_CHECK(mod_response.has_value() && mod_response->status == 200 &&
                  captured_url == "https://cdn.community.example/offline-sandbox-check");

        iso.begin_gameplay_session("custom_song_1");
        ARK_CHECK(iso.should_force_result_not_saved("custom_song_1"));
        ARK_CHECK(iso.should_block_online_submit("custom_song_1", 0));
        ARK_CHECK(iso.should_exclude_from_cloud_sync("custom_song_1"));
        ARK_CHECK(iso.should_block_http_score_upload(
            "https://arcapi-v3.lowiro.com/steeptennis/40/score/song", "custom_song_1"));

        // Community mode (allow_custom_song_scores=1, allow_modified_gameplay_scores=0, allow_cloud=0)
        ARK_CHECK(net.set_network_mode(ARK_NET_MODE_COMMUNITY, err));
        ARK_CHECK(iso.network_mode() == ARK_NET_MODE_COMMUNITY && iso.runtime_status().community_mode_active);
        iso.begin_gameplay_session("custom_song_1");
        // Clean custom song allowed on community server!
        ARK_CHECK(!iso.should_force_result_not_saved("custom_song_1"));
        ARK_CHECK(!iso.should_block_online_submit("custom_song_1", 0));
        ARK_CHECK(!iso.should_block_http_score_upload(
            "https://community.example.org/api/score/song", "custom_song_1"));
        // Cloud sync still strips custom song because allow_cloud_sync_custom_songs == false
        ARK_CHECK(iso.should_exclude_from_cloud_sync("custom_song_1"));
        // IRONCLAD WALL: Even in Community Mode, an unrouted *.lowiro.com or spoofed host is ALWAYS blocked!
        ARK_CHECK(iso.should_block_http_score_upload(
            "https://arcapi-v3.lowiro.com/steeptennis/40/score/song", "custom_song_1"));
        ARK_CHECK(iso.should_block_http_score_upload(
            "https://community.example.org.spoof.test/api/score/song", "custom_song_1"));

        // Gameplay mutation still forces NOT SAVED & blocks community submit when allow_modified_gameplay_scores == false
        iso.mark_session_modified("practice_seek");
        ARK_CHECK(iso.should_force_result_not_saved("custom_song_1"));
        ARK_CHECK(iso.should_block_online_submit("custom_song_1", 0));
        ARK_CHECK(iso.should_block_http_score_upload(
            "https://community.example.org/api/score/song", "custom_song_1"));

        // Direct fail-closed rejection if someone passes a *.lowiro.com api_origin to OnlineSyncIsolator
        CommunityIsolationPolicy evil_pol{true, "evil", "https://arcapi-v3.lowiro.com/steeptennis/40", true, true, true};
        iso.set_network_mode(ARK_NET_MODE_COMMUNITY, evil_pol);
        ARK_CHECK(iso.network_mode() == ARK_NET_MODE_OFFICIAL && !iso.runtime_status().community_mode_active);

        // Lua ark.net.* community APIs + ark.registry.host_profile() integration
        ark::tests::TestLuaBindings sb{};
        sb.net = &net;
        sb.registry = &registry;
        ark::tests::TestLuaHost lua(sb);
        lua.set_mod_capabilities("unpriv.mod", ARK_CAP_NONE);
        ARK_CHECK(lua.execute_script("unpriv.mod", 10, R"(
            local ok = ark.net.set_mode("offline")
            assert(not ok)
            local ok2 = ark.net.set_community_profile({ id = "c1", api_origin = "https://c1.example.org" })
            assert(not ok2)
            assert(ark.net.is_official_url("https://auth.lowiro.com/x") == true)
            assert(ark.net.is_official_url("https://c1.example.org/x") == false)
        )", &err));

        lua.set_mod_capabilities("community.mod", ARK_CAP_NET_ROUTE);
        ARK_CHECK(lua.execute_script("community.mod", 20, R"(
            -- Rejects lowiro.com destination
            local bad_ok = ark.net.set_community_profile({
                id = "bad.srv",
                api_origin = "https://arcapi-v3.lowiro.com/steeptennis/40"
            })
            assert(not bad_ok)

            local ok = assert(ark.net.set_community_profile({
                id = "srv.open",
                name = "Open Community",
                api_origin = "https://open.example.org/api",
                auth_origin = "https://auth.open.example.org",
                allow_custom_song_scores = true,
                allow_modified_gameplay_scores = true,
                allow_cloud_sync_custom_songs = true,
                activate = true
            }))
            assert(ok == true)
            assert(ark.net.get_mode() == "community")
            local p = assert(ark.net.get_community_profile())
            assert(p.id == "srv.open" and p.allow_custom_song_scores == true and p.allow_modified_gameplay_scores == true)
            local hp = ark.registry.host_profile()
            assert(hp.network_mode == "community" and hp.community_server_id == "srv.open")
        )", &err));
        ARK_CHECK(!iso.should_exclude_from_cloud_sync("custom_song_1"));
        ARK_CHECK(!iso.should_block_http_score_upload("https://open.example.org/api/score/song", "custom_song_1"));
        // Still blocked for official *.lowiro.com even with all community flags true!
        ARK_CHECK(iso.should_block_http_score_upload(
            "https://arcapi-v3.lowiro.com/steeptennis/40/score/song", "custom_song_1"));

        // Automated play (Autoplay / Replay playback) ALWAYS forces NOT SAVED and blocks submission,
        // even on a community server with allow_modified_gameplay_scores = true!
        iso.begin_gameplay_session("sayonarahatsukoi");
        ARK_CHECK(!iso.should_force_result_not_saved("sayonarahatsukoi"));
        iso.latch_chart_not_saved("input_pipeline_autoplay");
        ARK_CHECK(iso.should_force_result_not_saved("sayonarahatsukoi"));
        ARK_CHECK(iso.should_block_online_submit("sayonarahatsukoi", 0));
        ARK_CHECK(iso.should_block_http_score_upload("https://open.example.org/api/score/song", "sayonarahatsukoi"));

        iso.begin_gameplay_session("sayonarahatsukoi");
        iso.latch_chart_not_saved("replay:playback");
        ARK_CHECK(iso.should_force_result_not_saved("sayonarahatsukoi"));
        ARK_CHECK(iso.should_block_online_submit("sayonarahatsukoi", 0));
        ARK_CHECK(iso.should_block_http_score_upload("https://open.example.org/api/score/song", "sayonarahatsukoi"));

        // Unregistering owning mod reverts network mode cleanly back to Official!
        net.unregister_mod("community.mod");
        ARK_CHECK(net.network_mode() == ARK_NET_MODE_OFFICIAL);
        ARK_CHECK(!net.community_server_profile().has_value());
        ARK_CHECK(iso.network_mode() == ARK_NET_MODE_OFFICIAL);
        ARK_CHECK(registry.host_profile().network_mode == ARK_NET_MODE_OFFICIAL);

        // A locked community profile pins network mode and routes every official host
        // through the community origin, including Lowiro subdomains without a named route.
        CommunityServerProfile forced_profile{};
        forced_profile.id = "test.community_lock";
        forced_profile.api_origin = "https://community.example.org/api";
        forced_profile.auth_origin = "https://auth.community.example.org";
        ARK_CHECK(net.configure_community_server("test.community_lock", forced_profile, true, err, /*lock_mode=*/true));
        ARK_CHECK(net.network_mode() == ARK_NET_MODE_COMMUNITY);
        ARK_CHECK(!net.set_network_mode(ARK_NET_MODE_OFFICIAL, err));
        ARK_CHECK(!net.set_network_mode(ARK_NET_MODE_OFFLINE, err));
        const auto fallback_route = net.rewrite_url_if_routed(
            "https://unlisted.lowiro.com/community-check?token=local");
        ARK_CHECK(fallback_route.has_value() &&
                  *fallback_route == "https://community.example.org/api/community-check?token=local");
        NetRequest official_request{};
        official_request.url = "https://unlisted.lowiro.com/blocked";
        ARK_CHECK(net.submit("demo.mod", std::move(official_request), err) == 0);
        net.unregister_mod("test.community_lock");
        ARK_CHECK(net.network_mode() == ARK_NET_MODE_OFFICIAL);
    }
}

void test_runtime_host_composition_root() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    // 1. Rejects missing HAL dependencies gracefully
    {
        RuntimeHost bad_host;
        RuntimeHostConfig bad_cfg;
        const auto s = bad_host.start(std::move(bad_cfg));
        ARK_CHECK(!s.healthy && !s.error.empty() && !bad_host.is_started());
    }

    // 2. Full platform-neutral RuntimeHost boot on Windows host with MockNodeOps
    const fs::path tmp_root = fs::temp_directory_path() / "ark_m7_2_runtime_host_test";
    std::error_code ec;
    fs::remove_all(tmp_root, ec);
    fs::create_directories(tmp_root, ec);

    {
        bool signal_handler_wired = false;
        bool audio_binder_called = false;
        bool platform_bridge_bound = false;

        RuntimeHostConfig cfg;
        ark::runtime::configure_first_party_extensions(cfg);
        cfg.platform = "host-test";
        cfg.base_files_dir = tmp_root.generic_string();
        cfg.auto_provision_builtin_manager = false;
        cfg.image = std::make_unique<DummyBinaryImage>();
        cfg.hook_backend = std::make_unique<WritableVTableHookBackend>();
        cfg.logger = std::make_unique<ConsoleLogger>();
        cfg.storage = std::make_unique<TempDirectoryStorage>(tmp_root);
        cfg.install_crash_signal_handler = [&](const std::string& p) {
            signal_handler_wired = !p.empty();
        };
        cfg.platform_adapters.set<AudioLibraryBinder>(
            kAudioLibraryBinderKey,
            [&](FmodAudioService&) {
                audio_binder_called = true;
                return false;
            });
        cfg.platform_adapters.set<PlatformBridgeBinder>(
            kPlatformBridgeBinderKey,
            [&](PlatformBridgeService&, const std::string& stage, ILogger*) {
                platform_bridge_bound = !stage.empty();
            });
        cfg.create_node_ops = [](const IBinaryImage&, ILogger*, const RttiResolver*) {
            return std::make_unique<MockNodeOps>();
        };

        RuntimeHost host;
        const auto summary = host.start(std::move(cfg));
        ARK_CHECK(host.is_started());
        ARK_CHECK(RuntimeHost::active_instance() == &host);
        ARK_CHECK(signal_handler_wired && audio_binder_called && platform_bridge_bound);
        ARK_CHECK(summary.modules_initialized == host.module_registry().module_count());
        ARK_CHECK(summary.modules_initialized >= 25);
        ARK_CHECK(host.loader() != nullptr && host.lua_host() != nullptr &&
                  host.hot_reload() != nullptr && host.main_thread() != nullptr &&
                  host.net_service() != nullptr && host.online_isolator() != nullptr &&
                  host.registry_service() != nullptr);

        // Verify topological order invariants (M8.2 acyclic DAG: catalog -> chart_pipeline -> gameplay -> input_pipeline -> modes)
        const auto order = host.module_registry().startup_order();
        auto idx_of = [&](std::string_view id) -> size_t {
            for (size_t i = 0; i < order.size(); ++i) {
                if (order[i] == id) return i;
            }
            return order.size();
        };
        ARK_CHECK(idx_of("isolation") < idx_of("gameplay"));
        ARK_CHECK(idx_of("chart_pipeline") < idx_of("gameplay"));
        ARK_CHECK(idx_of("gameplay") < idx_of("input_pipeline"));
        ARK_CHECK(idx_of("gameplay") < idx_of("song_select"));
        ARK_CHECK(idx_of("catalog") < idx_of("live_catalog"));

        // Verify HostProfile & Lua<->Net<->Isolator<->Registry live wiring inside RuntimeHost!
        const auto hp = host.registry_service()->host_profile();
        ARK_CHECK(hp.platform == "host-test");
        ARK_CHECK(std::find(hp.supported_capabilities.begin(), hp.supported_capabilities.end(),
                            "runtime_host_modules") != hp.supported_capabilities.end());

        std::string err;
        host.lua_host()->set_mod_capabilities("host.community_test", ARK_CAP_NET_ROUTE);
        ARK_CHECK(host.lua_host()->execute_script("host.community_test", 10, R"(
            assert(ark.net.get_mode() == "official")
            assert(ark.net.set_community_profile({
                id = "host.srv",
                api_origin = "https://host-community.example.org/api",
                allow_custom_song_scores = true,
                activate = true
            }))
            assert(ark.net.get_mode() == "community")
            local p = ark.registry.host_profile()
            assert(p.platform == "host-test" and p.network_mode == "community" and p.community_server_id == "host.srv")
        )", &err));
        ARK_CHECK(host.online_isolator()->network_mode() == ARK_NET_MODE_COMMUNITY);
        ARK_CHECK(host.online_isolator()->runtime_status().community_mode_active);

        // MainThreadDispatcher works inside RuntimeHost
        int ran = 0;
        ARK_CHECK(host.main_thread()->post([&]() { ++ran; }, "host.community_test") != 0);
        ARK_CHECK(host.main_thread()->drain() == 1 && ran == 1);

        // Clean shutdown clears active_instance and tears down all modules
        host.shutdown();
        ARK_CHECK(!host.is_started());
        ARK_CHECK(RuntimeHost::active_instance() == nullptr);
        ARK_CHECK(!host.module_registry().is_started());
    }

    fs::remove_all(tmp_root, ec);
}

void test_main_thread_consolidation_and_cycle_breaking() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    // 1. MainThreadDispatcher::post_and_wait() cross-thread execution, timeout cancel & immediate clear wakeup
    {
        MainThreadDispatcher dispatcher;
        bool ran_unbound = false;
        std::string unbound_error;
        const auto unbound_task = [&](std::string*) { ran_unbound = true; return true; };
        ARK_CHECK(!dispatcher.post_and_wait(unbound_task, std::chrono::milliseconds(5), {}, &unbound_error));
        ARK_CHECK(!ran_unbound && unbound_error.find("not been bound") != std::string::npos);
        ARK_CHECK(dispatcher.pending_count() == 0);

        MainThreadDispatcher inline_tests(1, nullptr, MainThreadDispatcher::UnboundThreadPolicy::RunInlineForTests);
        ARK_CHECK(inline_tests.post_and_wait(unbound_task));
        ARK_CHECK(ran_unbound && !inline_tests.has_main_thread());

        dispatcher.bind_current_thread_as_main();
        ARK_CHECK(dispatcher.has_main_thread());
        ARK_CHECK(dispatcher.is_main_thread());

        std::thread::id executed_on{};
        std::atomic<bool> worker_ok{false};
        std::thread worker([&]() {
            ARK_CHECK(!dispatcher.is_main_thread());
            std::string err;
            const bool ok = dispatcher.post_and_wait(
                [&](std::string*) {
                    executed_on = std::this_thread::get_id();
                    return true;
                },
                std::chrono::milliseconds(2000), "mod.sync", &err);
            worker_ok.store(ok, std::memory_order_release);
        });

        for (int i = 0; i < 100 && dispatcher.pending_count() == 0; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        ARK_CHECK(dispatcher.drain() == 1);
        worker.join();
        ARK_CHECK(worker_ok.load(std::memory_order_acquire));
        ARK_CHECK(executed_on == std::this_thread::get_id());

        // Timeout must cancel queued task rather than leaving stale work in queue
        std::atomic<bool> timeout_res{true};
        std::string timeout_err;
        std::thread t_timeout([&]() {
            timeout_res.store(dispatcher.post_and_wait(
                                  [](std::string*) { return true; },
                                  std::chrono::milliseconds(30), "mod.timeout", &timeout_err),
                              std::memory_order_release);
        });
        t_timeout.join();
        ARK_CHECK(!timeout_res.load(std::memory_order_acquire));
        ARK_CHECK(timeout_err.find("Timed out") != std::string::npos);
        ARK_CHECK(dispatcher.pending_count() == 0);

        // clear() must wake blocked post_and_wait immediately (<< 5000ms)
        const auto t0 = std::chrono::steady_clock::now();
        std::atomic<bool> clear_res{true};
        std::string clear_err;
        std::thread t_clear([&]() {
            clear_res.store(dispatcher.post_and_wait(
                                [](std::string*) { return true; },
                                std::chrono::milliseconds(5000), "mod.cleared", &clear_err),
                            std::memory_order_release);
        });
        for (int i = 0; i < 100 && dispatcher.pending_count() == 0; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        dispatcher.clear();
        t_clear.join();
        const auto elapsed_ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        ARK_CHECK(!clear_res.load(std::memory_order_acquire));
        ARK_CHECK(elapsed_ms < 2000);
    }

    // 2. PlatformBridgeService & NetService route async deliveries through ONE shared MainThreadDispatcher
    {
        const fs::path tmp = fs::temp_directory_path() / "ark_m7_4_dispatch_test";
        std::error_code ec;
        fs::remove_all(tmp, ec);
        fs::create_directories(tmp, ec);

        MainThreadDispatcher dispatcher;
        dispatcher.bind_current_thread_as_main();

        PlatformBridgeService pb((tmp / "store").string(), (tmp / "stage").string(), nullptr, &dispatcher);
        std::string dlg_text;
        bool dlg_called = false;
        const uint64_t req1 = pb.show_alert(
            "mod.alpha", "Title", "Body", "OK",
            [&](uint64_t, bool, const std::string& text) {
                dlg_called = true;
                dlg_text = text;
            });
        ARK_CHECK(req1 != 0);
        ARK_CHECK(!dlg_called); // Deferred to MainThreadDispatcher, not run inline!
        ARK_CHECK(dispatcher.pending_count() == 1);

        // Second request owned by mod.beta that gets cancelled on mod unload before drain
        bool beta_called = false;
        const uint64_t req2 = pb.show_alert(
            "mod.beta", "T2", "B2", "OK",
            [&](uint64_t, bool, const std::string&) { beta_called = true; });
        ARK_CHECK(req2 != 0);
        ARK_CHECK(dispatcher.pending_count() == 2);
        ARK_CHECK(dispatcher.cancel_for_owner("mod.beta") == 1);
        pb.unregister_mod("mod.beta");

        // NetService async transport + mock callback delivered strictly via shared MainThreadDispatcher
        const fs::path net_cfg = tmp / "net_endpoints.cfg";
        {
            std::ofstream ofs(net_cfg);
            ofs << "mod.alpha api https://community.example.org/api\n";
        }
        std::atomic<bool> transport_ran{false};
        NetService net(
            net_cfg.string(),
            [&](const std::string& url, const NetRequest&) -> NetResponse {
                transport_ran.store(true, std::memory_order_release);
                return NetResponse{200, "url=" + url, ""};
            },
            &dispatcher);

        std::thread::id net_cb_thread{};
        std::string net_body;
        std::string net_err;
        const uint64_t nid = net.submit(
            "mod.alpha", NetRequest{"api", "GET", "/ping", ""}, net_err,
            [&](uint64_t, const NetResponse& resp) {
                net_cb_thread = std::this_thread::get_id();
                net_body = resp.body;
            });
        ARK_CHECK(nid != 0);

        for (int i = 0; i < 100 && (!transport_ran.load(std::memory_order_acquire) || dispatcher.pending_count() < 2); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        ARK_CHECK(net_body.empty()); // Worker thread never invokes callback off-thread!
        ARK_CHECK(dispatcher.drain() >= 2);
        ARK_CHECK(dlg_called && !dlg_text.empty());
        ARK_CHECK(!beta_called);
        ARK_CHECK(net_cb_thread == std::this_thread::get_id());
        ARK_CHECK(net_body == "url=https://community.example.org/api/ping");

        MainThreadDispatcher busy(1);
        NetService crowded_net(net_cfg.string(), [](const std::string&, const NetRequest&) {
            return NetResponse{202, "queued completion", ""};
        }, &busy);
        bool ran_filler = false;
        ARK_CHECK(busy.post([&] { ran_filler = true; }) != 0);
        unsigned completions = 0;
        ARK_CHECK(crowded_net.submit("mod.alpha", NetRequest{"api", "GET", "/busy", ""}, net_err,
            [&](uint64_t, const NetResponse& resp) {
                ARK_CHECK(busy.is_main_thread());
                ARK_CHECK(resp.status == 202 && resp.body == "queued completion");
                ++completions;
            }) != 0);
        for (int i = 0; i < 200 && busy.pending_count() < 2; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        ARK_CHECK(busy.pending_count() == 2 && completions == 0);
        ARK_CHECK(busy.drain() == 1 && ran_filler && completions == 0);
        ARK_CHECK(busy.drain() == 1 && completions == 1);
        ARK_CHECK(busy.drain() == 0);

        crowded_net.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        ARK_CHECK(crowded_net.set_network_mode(ARK_NET_MODE_OFFLINE, net_err));
        const NetRequest cancel_mock{"api", "GET", "/cancel-busy", ""};
        ARK_CHECK(crowded_net.register_mock("mod.alpha", cancel_mock, NetResponse{200, "mock", ""}, net_err));
        ARK_CHECK(busy.post([] {}) != 0);
        const auto cancel_id = crowded_net.submit("mod.alpha", cancel_mock, net_err,
            [&](uint64_t, const NetResponse&) { ++completions; });
        ARK_CHECK(cancel_id != 0 && busy.pending_count() == 2);
        ARK_CHECK(crowded_net.cancel_request("mod.alpha", cancel_id));
        ARK_CHECK(busy.drain() == 1 && completions == 1);
        ARK_CHECK(busy.pending_count() == 0);

        // Lua ark.net.request(req, cb) also routes through MainThreadDispatcher!
        net.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        ARK_CHECK(net.set_network_mode(ARK_NET_MODE_OFFLINE, net_err));
        ARK_CHECK(net.register_mock("mod.lua_net", NetRequest{"api", "GET", "/hello", ""},
                                    NetResponse{201, "hi_lua", ""}, net_err));
        ark::tests::TestLuaBindings sb;
        sb.net = &net;
        sb.sandbox_mode = ARK_SANDBOX_OFFLINE;
        ark::tests::TestLuaHost lua(std::move(sb));
        lua.set_mod_capabilities("mod.lua_net", ARK_CAP_NET_ROUTE);
        std::string lua_err;
        ARK_CHECK(lua.execute_script("mod.lua_net", 10, R"LUA(
            GOT_STATUS = 0
            GOT_BODY = ""
            local id, err = ark.net.request(
                { endpoint = "api", method = "GET", path = "/hello" },
                function(resp, rid)
                    assert(rid ~= nil and rid > 0)
                    GOT_STATUS = resp.status
                    GOT_BODY = resp.body
                end
            )
            assert(id ~= nil and err == nil)
            assert(GOT_STATUS == 0) -- Must wait for main thread drain
        )LUA", &lua_err));
        ARK_CHECK(dispatcher.drain() == 1);
        ARK_CHECK(lua.execute_script("mod.lua_net", 10, R"LUA(
            assert(GOT_STATUS == 201 and GOT_BODY == "hi_lua")
        )LUA", &lua_err));

        // LiveCatalogService cross-thread call routes via shared MainThreadDispatcher::post_and_wait()
        VirtualFileSystem vfs(nullptr);
        OnlineSyncIsolator iso;
        LiveCatalogService live_cat(&vfs, nullptr, nullptr, &iso, nullptr, &dispatcher);
        std::atomic<bool> cat_done{false};
        std::thread cat_worker([&]() {
            LivePackSpec pspec;
            pspec.owner_mod_id = "mod.alpha";
            pspec.pack_id = "m74_pack";
            pspec.pack_json = R"({"id":"m74_pack","name_localized":{"en":"M74"}})";
            std::string perr;
            (void)live_cat.hot_register_pack(pspec, &perr);
            cat_done.store(true, std::memory_order_release);
        });
        for (int i = 0; i < 100 && dispatcher.pending_count() == 0; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        ARK_CHECK(dispatcher.pending_count() == 1);
        ARK_CHECK(dispatcher.drain() == 1);
        cat_worker.join();
        ARK_CHECK(cat_done.load(std::memory_order_acquire));
        ARK_CHECK(live_cat.list_live_custom_pack_ids().size() == 1);

        // IpcBridgeService binds directly to shared MainThreadDispatcher (no separate drain needed)
        IpcBridgeService ipc(nullptr, &dispatcher);
        std::string ipc_err;
        ARK_CHECK(ipc.start_server(0, "mod.alpha", &ipc_err));
        ARK_CHECK(ipc.bound_port() > 0);
        ARK_CHECK(ipc.stop_server("mod.alpha"));

        fs::remove_all(tmp, ec);
    }

    // 3. GameplayContext <-> IGameplayInputDelegate decoupling (no AdvancedInputService needed!)
    {
        class MockInputDelegate final : public IGameplayInputDelegate {
        public:
            int touch_begins = 0;
            void on_touch_begin(void*, int32_t, float, float) override { ++touch_begins; }
            bool has_dynamic_area(const void*) const override { return true; }
            bool evaluate_dynamic_area_for_note(const void*, int32_t, ArkDynamicAreaBounds& out) const override {
                out = {1, 1, {0, 0}, -100.0f, 100.0f, 0.0f, 300.0f};
                return true;
            }
            std::optional<std::pair<float, float>> arctap_span_for(const void*) const override {
                return std::pair<float, float>{0.0f, 150.0f};
            }
        };

        MockInputDelegate delegate;
        GameplayContext gctx;
        gctx.bind_input_delegate(&delegate);
        ARK_CHECK(IGameplayInputDelegate::authored_arctap_half_width(446.25f, 1.0f) == 302.0f);
        ARK_CHECK(delegate.has_dynamic_area(nullptr));
    }

    // 4. HotReloadManager <-> IScriptEngine decoupling + ModuleRegistry::notify_mod_unload() reverse DAG teardown
    {
        class MockScriptEngine final : public IScriptEngine {
        public:
            int reset_calls = 0;
            std::vector<std::string> executed_mods;
            std::vector<std::string> unloaded_mods;
            ArkSandboxMode last_sandbox = ARK_SANDBOX_STANDARD;

            void set_sandbox_mode(ArkSandboxMode mode) override { last_sandbox = mode; }
            void set_mod_capabilities(std::string_view, uint32_t) override {}
            void reset_vm() override { ++reset_calls; }
            void remove_callbacks_for_mod(std::string_view mod_id) override {
                unloaded_mods.emplace_back(mod_id);
            }
            bool execute_file(std::string_view mod_id, int32_t, std::string_view, std::string*) override {
                executed_mods.emplace_back(mod_id);
                return true;
            }
        };

        class UnloadProbeModule final : public IRuntimeModule {
        public:
            UnloadProbeModule(std::string id, std::vector<std::string_view> deps, std::vector<std::string>* log)
                : id_(std::move(id)), deps_(std::move(deps)), log_(log) {}
            std::string_view id() const noexcept override { return id_; }
            std::vector<std::string_view> depends_on() const override { return deps_; }
            bool on_init(RuntimeContext& ctx) override {
                if (ctx.events) {
                    subs_.subscribe<ModUnloadEvent>(*ctx.events, [this](const ModUnloadEvent& ev) {
                        log_->push_back(id_ + ":" + std::string(ev.mod_id));
                    }, ctx.mod_unload_priority());
                }
                return true;
            }
            void shutdown() override { subs_.clear(); }
        private:
            EventSubscriptionScope subs_;
            std::string id_;
            std::vector<std::string_view> deps_;
            std::vector<std::string>* log_;
        };

        const fs::path tmp = fs::temp_directory_path() / "ark_m7_4_hotreload_decoupled";
        std::error_code ec;
        fs::remove_all(tmp, ec);
        const fs::path mod_dir = tmp / "mods" / "demo.decoupled";
        fs::create_directories(mod_dir, ec);
        std::ofstream(mod_dir / "mod.json")
            << R"({"id":"demo.decoupled","name":"Decoupled","version":"1.0.0","entry_script":"main.lua"})";
        std::ofstream(mod_dir / "main.lua") << "-- stub\n";

        ModuleRegistry reg;
        std::vector<std::string> unload_log;
        ARK_CHECK(reg.register_module(std::make_unique<UnloadProbeModule>("base_svc", std::vector<std::string_view>{}, &unload_log)));
        ARK_CHECK(reg.register_module(std::make_unique<UnloadProbeModule>("top_svc", std::vector<std::string_view>{"base_svc"}, &unload_log)));
        RuntimeContext rctx{};
        ARK_CHECK(reg.start(rctx).ok);

        MainThreadDispatcher dispatcher;
        MockScriptEngine fake_engine;
        bool purged_vfs = false;

        HotReloadConfig hrc;
        hrc.mods_root_dir = (tmp / "mods").generic_string();
        hrc.state_file_path = (tmp / "mods_state.dat").generic_string();
        hrc.module_registry = &reg;
        hrc.main_thread = &dispatcher;
        hrc.script_engine = &fake_engine;
        hrc.purge_vfs_cache = [&]() { purged_vfs = true; };

        HotReloadManager mgr(std::move(hrc));
        const auto init = mgr.load_initial_mods();
        ARK_CHECK(init.loaded == 1);
        ARK_CHECK(fake_engine.reset_calls == 1);
        ARK_CHECK(fake_engine.executed_mods.size() == 1 && fake_engine.executed_mods[0] == "demo.decoupled");
        ARK_CHECK(purged_vfs);

        // Queue a pending main-thread task owned by demo.decoupled, then disable mod -> must cancel & reverse-teardown!
        (void)dispatcher.post([]() {}, "demo.decoupled");
        ARK_CHECK(dispatcher.pending_count() == 1);
        ARK_CHECK(mgr.set_mod_enabled("demo.decoupled", false));
        ARK_CHECK(dispatcher.pending_count() == 0);
        ARK_CHECK(fake_engine.unloaded_mods.size() == 1 && fake_engine.unloaded_mods[0] == "demo.decoupled");
        ARK_CHECK(unload_log.size() == 2);
        ARK_CHECK(unload_log[0] == "top_svc:demo.decoupled");
        ARK_CHECK(unload_log[1] == "base_svc:demo.decoupled");

        fs::remove_all(tmp, ec);
    }
}

void test_independent_kernel_modules_and_unified_locator() {
    using namespace ark::runtime;

    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path tmp = fs::temp_directory_path() / ("ark_m8_1_modules_" + std::to_string(stamp));
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);

    // 1. Unified ServiceLocator shares services & flags across ModuleRegistry and LuaScriptHost
    //    AND adding a custom kernel module requires zero changes to RuntimeHost.
    RuntimeHostConfig cfg;
    configure_first_party_extensions(cfg);
    cfg.register_kernel_modules = [](ModuleRegistry& reg, std::string& err) {
        return register_default_kernel_modules(reg, err) &&
               reg.register_module(std::make_unique<CustomProbeModule>(), &err);
    };
    cfg.platform = "host-test";
    cfg.base_files_dir = tmp.generic_string();
    cfg.auto_provision_builtin_manager = false;
    cfg.image = std::make_unique<DummyBinaryImage>();
    cfg.hook_backend = std::make_unique<NullHookBackend>();
    cfg.logger = std::make_unique<ConsoleLogger>();
    cfg.storage = std::make_unique<TempDirectoryStorage>(tmp);
#ifdef ARK_EXT_REPLAY_PLUGIN_PATH
    cfg.open_first_party_extension = make_test_first_party_dso_opener();
#endif
    cfg.create_node_ops = [](const core::IBinaryImage&, core::ILogger*, const core::RttiResolver*) {
        return std::make_unique<MockNodeOps>();
    };

    RuntimeHost host;
    const auto summary = host.start(std::move(cfg));
    ARK_CHECK(summary.error.empty());
    ARK_CHECK(host.is_started());

    // Default kernel modules + 1 custom_probe (0 in-process extensions)
    ARK_CHECK(host.module_registry().module_count() == manifests::kKernelModuleCount + 1u);
    ARK_CHECK(host.module_registry().find("note_pipeline") != nullptr);
    ARK_CHECK(host.module_registry().find("c_abi_bridge") != nullptr);
    ARK_CHECK(host.module_registry().find("custom_probe") != nullptr);

    // Single ServiceLocator: service published once in on_init() is visible to BOTH RuntimeHost
    // AND LuaScriptHost without duplicate reg.provide_service()!
    auto* probe_from_registry = host.service<ProbeService>();
    auto* probe_from_lua = host.lua_host()->service<ProbeService>();
    ARK_CHECK(probe_from_registry != nullptr);
    ARK_CHECK(probe_from_registry == probe_from_lua);
    ARK_CHECK(probe_from_lua->magic == 801);
    ARK_CHECK(&host.module_registry().services() == &host.lua_host()->services());
    ARK_CHECK(host.lua_host()->flag("custom_probe_flag"));
    ARK_CHECK(!host.lua_host()->flag("nonexistent_flag"));

    // Custom module capability automatically propagated into HostProfile via RegistryModule::on_runtime_ready()
    ARK_CHECK(host.registry_service() != nullptr);
    const auto& caps = host.registry_service()->host_profile().supported_capabilities;
    bool found_probe_cap = false;
    for (const auto& c : caps) {
        if (c == "custom_probe_cap") found_probe_cap = true;
    }
    ARK_CHECK(found_probe_cap);

    // Lua runtime sees all self-registered namespaces & metadata cleanly
    std::string lua_err;
    const bool lua_ok = host.lua_host()->execute_script("test.m8_1", 0, R"LUA(
        local meta = ark.registry.api_metadata()
        assert(type(meta) == "table" and #meta >= 660, "expected >= 660 Lua bindings")
        local hp = ark.registry.host_profile()
        assert(hp.platform == "host-test")
    )LUA", &lua_err);
    if (!lua_ok) std::cerr << lua_err << "\n";
    ARK_CHECK(lua_ok);

    host.shutdown();
    ARK_CHECK(!host.is_started());
    ARK_CHECK(host.service<ProbeService>() == nullptr);
    fs::remove_all(tmp, ec);
}

void test_narrow_service_ports_and_domain_free_host_base() {
    using namespace ark::core;
    using namespace ark::runtime;

    static_assert(std::is_abstract_v<IAudioPort>);
    static_assert(std::is_abstract_v<ICatalogPort>);
    static_assert(std::is_abstract_v<IGameplayLaunchSourcePort>);
    static_assert(std::is_abstract_v<IGameplayPort>);
    static_assert(std::is_abstract_v<IRegistryPort>);
    static_assert(std::is_abstract_v<ISandboxIsolationPort>);
    static_assert(std::is_abstract_v<ISceneDelegateRegistryPort>);
    static_assert(std::is_abstract_v<ISongSelectPort>);
    static_assert(std::is_abstract_v<IUiBridgePort>);
    static_assert(std::is_abstract_v<IVfsCachePort>);

    // 1. Startup required_services() missing-port rejection BEFORE on_init() + atomic reverse rollback
    {
        bool up_init = false;
        bool up_shutdown = false;
        bool down_init = false;

        class UpMod final : public IRuntimeModule {
        public:
            UpMod(bool& init_flag, bool& sd_flag) : init_(init_flag), sd_(sd_flag) {}
            std::string_view id() const noexcept override { return "m93_up"; }
            bool on_init(RuntimeContext&) override {
                init_ = true;
                return true;
            }
            void shutdown() override { sd_ = true; }

        private:
            bool& init_;
            bool& sd_;
        };

        class MissingReqMod final : public IRuntimeModule {
        public:
            explicit MissingReqMod(bool& init_flag) : init_(init_flag) {}
            std::string_view id() const noexcept override { return "m93_down"; }
            std::vector<std::string_view> depends_on() const override { return {"m93_up"}; }
            std::vector<RequiredServiceSpec> required_services() const override {
                return {require_service<MissingDummyPort>("MissingDummyPort")};
            }
            bool on_init(RuntimeContext&) override {
                init_ = true;
                return true;
            }

        private:
            bool& init_;
        };

        ModuleRegistry reg;
        ARK_CHECK(reg.register_module(std::make_unique<UpMod>(up_init, up_shutdown)));
        ARK_CHECK(reg.register_module(std::make_unique<MissingReqMod>(down_init)));
        RuntimeContext ctx{};
        const auto start_res = reg.start(ctx);
        ARK_CHECK(!start_res.ok);
        ARK_CHECK(start_res.error.find("m93_down") != std::string::npos);
        ARK_CHECK(start_res.error.find("MissingDummyPort") != std::string::npos);
        ARK_CHECK(up_init);
        ARK_CHECK(!down_init);
        ARK_CHECK(up_shutdown);
        ARK_CHECK(!reg.is_started());
    }

    // 2. Satisfied required_services() + ServiceLocator::has<T>() / require<T>()
    {
        DummyPortA live_port{};
        int observed_magic = 0;

        class ProviderMod final : public IRuntimeModule {
        public:
            explicit ProviderMod(DummyPortA& p) : port_(p) {}
            std::string_view id() const noexcept override { return "m93_prov"; }
            bool on_init(RuntimeContext& ctx) override {
                ctx.publish->provide_service<DummyPortA>(&port_);
                return true;
            }

        private:
            DummyPortA& port_;
        };

        class ConsumerMod final : public IRuntimeModule {
        public:
            explicit ConsumerMod(int& out) : out_(out) {}
            std::string_view id() const noexcept override { return "m93_cons"; }
            std::vector<std::string_view> depends_on() const override { return {"m93_prov"}; }
            std::vector<RequiredServiceSpec> required_services() const override {
                return {require_service<DummyPortA>("DummyPortA")};
            }
            void bind_dependencies(const ServiceLocator& services, const core::CoreFacetBundle&) override {
                dep_ = &services.require<DummyPortA>();
            }
            bool on_init(RuntimeContext&) override {
                out_ = dep_ ? dep_->magic : 0;
                return true;
            }

        private:
            int& out_;
            DummyPortA* dep_ = nullptr;
        };

        ModuleRegistry reg;
        ARK_CHECK(reg.register_module(std::make_unique<ProviderMod>(live_port)));
        ARK_CHECK(reg.register_module(std::make_unique<ConsumerMod>(observed_magic)));
        RuntimeContext ctx{};
        const auto start_res = reg.start(ctx);
        ARK_CHECK(start_res.ok);
        ARK_CHECK(observed_magic == 1337);
        ARK_CHECK(reg.services().has<DummyPortA>());
        ARK_CHECK(&reg.services().require<DummyPortA>() == &live_port);
        reg.shutdown();
    }

    // 3. ResolvedBindings::verified_layout derived cleanly from profile + build_id
    {
        const BindingProfile baseline_prof{};
        const auto verified = bindings::ResolvedBindings::from_profile(
            &baseline_prof, bindings::kAndroidArm64BaselineBuildId);
        const auto unverified = bindings::ResolvedBindings::from_profile(
            &baseline_prof, "other-unknown-build-id");
        ARK_CHECK(verified && verified->verified_layout);
        ARK_CHECK(unverified && !unverified->verified_layout);
    }

    // 4. Full RuntimeHost with PlatformAdapters + RuntimeHostSummary health/counter + all 10 pure-virtual ports
    const fs::path tmp = fs::temp_directory_path() /
                         ("ark_m9_3_test_" +
                          std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);

    {
        bool audio_adapter_called = false;
        bool platform_adapter_called = false;

        RuntimeHostConfig cfg;
        configure_first_party_extensions(cfg);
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
        cfg.platform_adapters.set<AudioLibraryBinder>(
            kAudioLibraryBinderKey,
            [&](FmodAudioService&) {
                audio_adapter_called = true;
                return false;
            });
        cfg.platform_adapters.set<PlatformBridgeBinder>(
            kPlatformBridgeBinderKey,
            [&](PlatformBridgeService&, const std::string& staging_root, ILogger*) {
                platform_adapter_called = !staging_root.empty();
            });

        RuntimeHost host;
        const auto summary = host.start(std::move(cfg));
        ARK_CHECK(host.is_started());
        ARK_CHECK(!summary.safe_mode);
        ARK_CHECK(audio_adapter_called);
        ARK_CHECK(platform_adapter_called);
        ARK_CHECK(!summary.health("nonexistent_flag"));
        ARK_CHECK(summary.counter("nonexistent_counter") == 0);
        ARK_CHECK(summary.health("fmod") == false);

        const auto& services = host.module_registry().services();
        ARK_CHECK(services.has<IVfsCachePort>());
        ARK_CHECK(services.has<ISandboxIsolationPort>());
        ARK_CHECK(services.has<IRegistryPort>());
        ARK_CHECK(services.has<IAudioPort>());
        ARK_CHECK(services.has<IUiBridgePort>());
        ARK_CHECK(services.has<ISceneDelegateRegistryPort>());
        ARK_CHECK(services.has<ICatalogPort>());
        ARK_CHECK(services.has<IGameplayPort>());
        ARK_CHECK(services.has<IGameplayLaunchSourcePort>());
        ARK_CHECK(services.has<ISongSelectPort>());

        // Exercise narrow port contracts directly
        services.require<IVfsCachePort>().purge_cache();
        ARK_CHECK(services.require<IRegistryPort>().host_profile().api_version == ARK_API_VERSION_PACKED);
        const auto last_song = services.require<IGameplayLaunchSourcePort>().last_launched_song();
        ARK_CHECK(last_song.first.empty());
        auto& scene_delegates = services.require<ISceneDelegateRegistryPort>();
        scene_delegates.register_scene_delegate(
            "M93TestScene",
            [](void*) { return false; },
            [](const RuntimeSceneEvent&) {});
        scene_delegates.unregister_scene_delegate("M93TestScene");

        host.shutdown();
    }

    // 5. Real Safe Mode startup must satisfy all safe-mode modules' required_services() cleanly
    {
        const fs::path safe_tmp = tmp / "safe_mode";
        fs::create_directories(safe_tmp / "cache", ec);
        // Simulate kSafeModeThreshold consecutive incomplete boots so CrashGuard activates safe_mode
        for (uint32_t i = 0; i < CrashGuard::kSafeModeThreshold; ++i) {
            CrashGuard pre_guard((safe_tmp / "cache").generic_string());
            (void)pre_guard.begin_boot();
        }

        RuntimeHostConfig cfg;
        configure_first_party_extensions(cfg);
        cfg.platform = "host-test";
        cfg.base_files_dir = safe_tmp.generic_string();
        cfg.auto_provision_builtin_manager = false;
        cfg.image = std::make_unique<DummyBinaryImage>();
        cfg.hook_backend = std::make_unique<WritableVTableHookBackend>();
        cfg.logger = std::make_unique<ConsoleLogger>();
        cfg.storage = std::make_unique<TempDirectoryStorage>(safe_tmp);
        cfg.create_node_ops = [](const IBinaryImage&, ILogger*, const RttiResolver*) {
            return std::make_unique<MockNodeOps>();
        };

        RuntimeHost host;
        const auto summary = host.start(std::move(cfg));
        ARK_CHECK(host.is_started());
        ARK_CHECK(summary.safe_mode);
        ARK_CHECK(summary.modules_initialized == host.module_registry().module_count());
        ARK_CHECK(summary.modules_hooked < summary.modules_initialized);
        ARK_CHECK(host.module_registry().services().has<IRegistryPort>());
        ARK_CHECK(host.module_registry().services().has<ISceneDelegateRegistryPort>());
        ARK_CHECK(host.module_registry().services().has<ISongSelectPort>());
        ARK_CHECK(host.module_registry().services().has<IGameplayPort>());
        host.shutdown();
    }

    fs::remove_all(tmp, ec);
}

namespace {

class IDummyManifestPort {
public:
    static constexpr std::string_view kPortName = "IDummyManifestPort";
    virtual ~IDummyManifestPort() = default;
    virtual int value() const noexcept = 0;
};

class DummyManifestPortImpl final : public IDummyManifestPort {
public:
    int value() const noexcept override { return 4242; }
};

} // namespace

void test_manifest_declared_port_contracts() {
    using namespace ark::core;
    using namespace ark::runtime;

    // Port interface shape is checked across all declared ports by audit_runtime_ast.py.
    // 1. Pre-init manifest requires_ports enforcement rejects missing port BEFORE on_init() with atomic rollback
    {
        static constexpr std::array<std::string_view, 1> kUpDeps{};
        static constexpr std::array<std::string_view, 1> kDownDeps = {"m10_up"};
        static constexpr std::array<std::string_view, 1> kMissingReqs = {"IMissingManifestPort"};
        static constexpr ModuleManifest kUpManifest{
            "m10_up", ModuleKind::Kernel, {}, false, {}, {}, {}, {}, {}, {}, {}, {}};
        static constexpr ModuleManifest kDownManifest{
            "m10_down", ModuleKind::Kernel, {}, false, kDownDeps, {}, {}, {}, {}, {}, {}, kMissingReqs};
        (void)kUpDeps;

        bool up_init = false;
        bool up_shutdown = false;
        bool down_init = false;

        class UpMod final : public ManifestRuntimeModule {
        public:
            UpMod(bool& init_f, bool& sd_f) : ManifestRuntimeModule(kUpManifest), init_(init_f), sd_(sd_f) {}
            bool on_init(RuntimeContext&) override { init_ = true; return true; }
            void shutdown() override { sd_ = true; }
        private:
            bool& init_;
            bool& sd_;
        };
        class DownMod final : public ManifestRuntimeModule {
        public:
            explicit DownMod(bool& init_f) : ManifestRuntimeModule(kDownManifest), init_(init_f) {}
            bool on_init(RuntimeContext&) override { init_ = true; return true; }
        private:
            bool& init_;
        };

        ModuleRegistry reg;
        ARK_CHECK(reg.register_module(std::make_unique<UpMod>(up_init, up_shutdown)));
        ARK_CHECK(reg.register_module(std::make_unique<DownMod>(down_init)));
        RuntimeContext ctx{};
        const auto res = reg.start(ctx);
        ARK_CHECK(!res.ok);
        ARK_CHECK(res.error.find("m10_down") != std::string::npos);
        ARK_CHECK(res.error.find("IMissingManifestPort") != std::string::npos);
        ARK_CHECK(up_init);
        ARK_CHECK(!down_init);
        ARK_CHECK(up_shutdown);
        ARK_CHECK(!reg.is_started());
    }

    // 2. Post-init manifest provides_ports enforcement rejects module that forgot to publish its declared port
    {
        static constexpr std::array<std::string_view, 1> kDeps = {"m10_base"};
        static constexpr std::array<std::string_view, 1> kProv = {"IUnpublishedManifestPort"};
        static constexpr ModuleManifest kBaseManifest{
            "m10_base", ModuleKind::Kernel, {}, false, {}, {}, {}, {}, {}, {}, {}, {}};
        static constexpr ModuleManifest kForgotManifest{
            "m10_forgot", ModuleKind::Kernel, {}, false, kDeps, {}, {}, {}, {}, {}, kProv, {}};

        bool base_shutdown = false;
        bool forgot_init = false;
        bool forgot_shutdown = false;

        class BaseMod final : public ManifestRuntimeModule {
        public:
            explicit BaseMod(bool& sd) : ManifestRuntimeModule(kBaseManifest), sd_(sd) {}
            void shutdown() override { sd_ = true; }
        private:
            bool& sd_;
        };
        class ForgotMod final : public ManifestRuntimeModule {
        public:
            ForgotMod(bool& in, bool& sd) : ManifestRuntimeModule(kForgotManifest), in_(in), sd_(sd) {}
            bool on_init(RuntimeContext&) override { in_ = true; return true; }
            void shutdown() override { sd_ = true; }
        private:
            bool& in_;
            bool& sd_;
        };

        ModuleRegistry reg;
        ARK_CHECK(reg.register_module(std::make_unique<BaseMod>(base_shutdown)));
        ARK_CHECK(reg.register_module(std::make_unique<ForgotMod>(forgot_init, forgot_shutdown)));
        RuntimeContext ctx{};
        const auto res = reg.start(ctx);
        ARK_CHECK(!res.ok);
        ARK_CHECK(res.error.find("m10_forgot") != std::string::npos);
        ARK_CHECK(res.error.find("IUnpublishedManifestPort") != std::string::npos);
        ARK_CHECK(forgot_init);
        ARK_CHECK(forgot_shutdown);
        ARK_CHECK(base_shutdown);
        ARK_CHECK(!reg.is_started());
    }

    // 3. Satisfied manifest provides_ports -> requires_ports handshake via provide_port<T>()
    {
        static constexpr std::array<std::string_view, 1> kDeps = {"m10_prov"};
        static constexpr std::array<std::string_view, 1> kPorts = {"IDummyManifestPort"};
        static constexpr ModuleManifest kProvManifest{
            "m10_prov", ModuleKind::Kernel, {}, false, {}, {}, {}, {}, {}, {}, kPorts, {}};
        static constexpr ModuleManifest kConsManifest{
            "m10_cons", ModuleKind::Kernel, {}, false, kDeps, {}, {}, {}, {}, {}, {}, kPorts};

        DummyManifestPortImpl impl;
        int observed = 0;

        class ProvMod final : public ManifestRuntimeModule {
        public:
            explicit ProvMod(IDummyManifestPort& p) : ManifestRuntimeModule(kProvManifest), port_(p) {}
            bool on_init(RuntimeContext& ctx) override {
                ctx.publish->provide_port<IDummyManifestPort>(&port_);
                return true;
            }
        private:
            IDummyManifestPort& port_;
        };
        class ConsMod final : public ManifestRuntimeModule {
        public:
            explicit ConsMod(int& out) : ManifestRuntimeModule(kConsManifest), out_(out) {}
            void bind_dependencies(const ServiceLocator& services, const core::CoreFacetBundle&) override {
                dep_ = &services.require<IDummyManifestPort>();
            }
            bool on_init(RuntimeContext&) override {
                out_ = dep_ ? dep_->value() : 0;
                return true;
            }
        private:
            int& out_;
            IDummyManifestPort* dep_ = nullptr;
        };

        ModuleRegistry reg;
        ARK_CHECK(reg.register_module(std::make_unique<ProvMod>(impl)));
        ARK_CHECK(reg.register_module(std::make_unique<ConsMod>(observed)));
        RuntimeContext ctx{};
        const auto res = reg.start(ctx);
        ARK_CHECK(res.ok);
        ARK_CHECK(observed == 4242);
        ARK_CHECK(reg.has_port("IDummyManifestPort"));
        reg.shutdown();
    }

    // 4. Full RuntimeHost startup satisfies every provides_ports and requires_ports across all 27 kernel manifests
    {
        const fs::path tmp = fs::temp_directory_path() /
                             ("ark_m10_1_ports_" +
                              std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::error_code ec;
        fs::remove_all(tmp, ec);
        fs::create_directories(tmp, ec);

        RuntimeHostConfig cfg;
        configure_first_party_extensions(cfg);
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
        ARK_CHECK(host.is_started());
        ARK_CHECK(!summary.safe_mode);

        size_t total_ports = 0;
        for (const ModuleManifest* mf : manifests::kAllManifests) {
            for (const auto port : mf->provides_ports) {
                ARK_CHECK(host.module_registry().has_port(port));
                ++total_ports;
            }
            for (const auto port : mf->requires_ports) {
                ARK_CHECK(host.module_registry().has_port(port));
            }
        }
        ARK_CHECK(total_ports == 27);
        host.shutdown();
        fs::remove_all(tmp, ec);
    }
}

void test_arcaea_bindings_isolation_and_loader_decomposition() {
    using namespace ark::core;
    using namespace ark::bindings;

    // 1. Standalone NativeModContextRegistry: issue, resolve, capability IDs, scoped VFS, revoke
    {
        NativeModContextRegistry reg;
        reg.set_base_files_dir("/tmp/ark_m11_1_base");
        ARK_CHECK(reg.active_count() == 0u);

        auto rec = reg.issue_context("com.example.mod", ARK_CAP_VFS_OVERLAY, false,
                                     {"com.example.cap.custom_feature"}, 10);
        ARK_CHECK(rec != nullptr && rec->token != nullptr);
        ARK_CHECK(reg.active_count() == 1u);
        ARK_CHECK(rec->api_namespace == "com.example.mod");
        ARK_CHECK(rec->data_dir == "/tmp/ark_m11_1_base/mod_data/com.example.mod");
        ARK_CHECK(reg.has_capability_id(rec->token, "ark.cap.vfs_overlay"));
        ARK_CHECK(reg.has_capability_id(rec->token, "com.example.cap.custom_feature"));
        ARK_CHECK(!reg.has_capability_id(rec->token, "ark.cap.native_hook"));

        std::string scoped;
        ARK_CHECK(reg.register_scoped_vfs_owner(rec->token, "overlay_a", scoped));
        ARK_CHECK(scoped == "com.example.mod:overlay_a");
        ARK_CHECK(reg.snapshot_scoped_vfs_owners(rec->token).contains("com.example.mod:overlay_a"));

        std::unordered_set<std::string> revoked_scoped;
        auto revoked = reg.revoke(rec->token, &revoked_scoped);
        ARK_CHECK(revoked != nullptr);
        ARK_CHECK(revoked_scoped.contains("com.example.mod:overlay_a"));
        ARK_CHECK(reg.resolve(rec->token) == nullptr);
        ARK_CHECK(reg.active_count() == 0u);
    }

    // 2. Standalone SceneHandleTable + runtime CAbiEventProjection bound to TypedEventBus
    {
        SceneHandleTable table;
        ark::runtime::TypedEventBus bus;
        ark::runtime::CAbiEventProjection proj;
        proj.bind(bus, &table);

        int enter_count = 0;
        int exit_count = 0;
        float dt_sum = 0.0f;

        auto on_enter = [](const ArkSceneEventInfo*, void* ud) { ++(*static_cast<int*>(ud)); };
        auto on_exit = [](const ArkSceneEventInfo*, void* ud) { ++(*static_cast<int*>(ud)); };
        auto on_frame = [](float dt, void* ud) { *static_cast<float*>(ud) += dt; };

        const uint64_t h_enter = proj.subscribe_scene_enter(1, "mod.a", on_enter, &enter_count);
        const uint64_t h_exit = proj.subscribe_scene_exit(1, "mod.a", on_exit, &exit_count);
        const uint64_t h_frame = proj.subscribe_frame_tick(1, "mod.a", on_frame, &dt_sum);
        ARK_CHECK(h_enter != 0 && h_exit != 0 && h_frame != 0);
        ARK_CHECK(proj.frame_subscriber_count() == 1u);

        int dummy_scene_a = 1;
        int dummy_scene_b = 2;
        bus.publish(ark::runtime::SceneEnterEvent{
            ark::runtime::RuntimeSceneEvent{"SongSelectScene", &dummy_scene_a, 100, false}});
        const ArkSceneHandle first = proj.last_entered_scene_handle();
        ARK_CHECK(first != ARK_INVALID_SCENE_HANDLE);
        ARK_CHECK(table.is_handle_valid(first));
        ARK_CHECK(enter_count == 1);

        bus.publish(ark::runtime::FrameTickEvent{0.25f});
        ARK_CHECK(dt_sum > 0.24f && dt_sum < 0.26f);

        bus.publish(ark::runtime::SceneExitEvent{
            ark::runtime::RuntimeSceneEvent{"SongSelectScene", &dummy_scene_a, 100, false}});
        ARK_CHECK(!table.is_handle_valid(first));
        ARK_CHECK(exit_count == 1);

        bus.publish(ark::runtime::SceneEnterEvent{
            ark::runtime::RuntimeSceneEvent{"MainMenuScene", &dummy_scene_b, 200, false}});
        const ArkSceneHandle reused = proj.last_entered_scene_handle();
        ARK_CHECK(reused != ARK_INVALID_SCENE_HANDLE);
        ARK_CHECK(reused != first);
        ARK_CHECK(!table.is_handle_valid(first));
        ARK_CHECK(table.is_handle_valid(reused));

        proj.remove_subscriptions_for_owner(1);
        ARK_CHECK(proj.frame_subscriber_count() == 0u);
        bus.publish(ark::runtime::FrameTickEvent{1.0f});
        ARK_CHECK(dt_sum > 0.24f && dt_sum < 0.26f);
        proj.unbind();
    }

    // 3. Standalone CodePatchService: synthetic verified profile + multi-mod refcount + mismatch fail-closed
    {
        class PatchTestImage final : public IBinaryImage {
        public:
            PatchTestImage() {
                text_bytes_.fill(0);
                // Put 16-byte prologue with stock word 0x34000088 at offset +4
                const uint32_t words[4] = {0xA9BF7BFDu, 0x34000088u, 0x910003FDu, 0xD65F03C0u};
                std::memcpy(text_bytes_.data() + 0x100u, words, sizeof(words));
                auto prof = std::make_shared<BindingProfile>();
                prof->profile_id = "synthetic-patch-test";
                prof->platform = "android-arm64";
                prof->arch = "arm64-v8a";
                prof->build_id = "00112233445566778899aabbccddeeff";
                prof->source = "external";
                BindingSymbolEntry sym{};
                sym.rva = 0x100u;
                std::memcpy(sym.expected_bytes.data(), words, 16);
                prof->symbols.emplace("Synthetic::gate", sym);
                BindingCodePatchEntry patch{};
                patch.safe_mode_required = true;
                patch.sites.push_back(BindingCodePatchSite{"Synthetic::gate", 4u, 0x34000088u, 0xD503201Fu});
                prof->code_patches.emplace("Synthetic.gate_nop", std::move(patch));
                BindingCodePatchEntry normal_patch{};
                normal_patch.sites.push_back(
                    BindingCodePatchSite{"Synthetic::gate", 4u, 0x34000088u, 0xD503201Fu});
                prof->code_patches.emplace("Synthetic.normal_only", std::move(normal_patch));
                set_binding_profile(std::move(prof));
            }
            std::string image_name() const override { return "synthetic.so"; }
            std::string build_id() const override { return "00112233445566778899aabbccddeeff"; }
            uintptr_t base_address() const override { return 0; }
            bool supports_native_game_abi() const noexcept override { return true; }
            std::optional<SectionView> text_section() const override {
                return SectionView{".text", 0, text_bytes_.data(), text_bytes_.size()};
            }
            std::optional<SectionView> rodata_section() const override { return std::nullopt; }
            std::optional<SectionView> relro_section() const override { return std::nullopt; }
            std::optional<uintptr_t> read_relro_pointer(uintptr_t) const override { return std::nullopt; }
            void* find_exported_symbol(std::string_view) const override { return nullptr; }
            std::array<uint8_t, 512> text_bytes_{};
        };

        class InlineCapableBackend final : public IHookBackend {
        public:
            bool supports_strategy(HookStrategy s) const noexcept override {
                return s == HookStrategy::InlineCode;
            }
            HookHandle hook_vtable_slot(void**, void*) override { return {}; }
            bool unhook(const HookHandle&) override { return true; }
        };

        PatchTestImage img;
        InlineCapableBackend backend;
        ConsoleLogger logger;
        NativeHookRegistry hooks(&img, &backend, &logger);
        hooks.set_inline_hooking_enabled(true);

        CodePatchService patches(&img, &hooks);
        ARK_CHECK(patches.has_patch("Synthetic.gate_nop"));
        ARK_CHECK(patches.has_patch("Synthetic.normal_only"));
        ARK_CHECK(!patches.has_patch("Synthetic.nonexistent"));
        ARK_CHECK(patches.apply_patch("mod.one", "Synthetic.gate_nop"));
        ARK_CHECK(patches.apply_patch("mod.two", "Synthetic.gate_nop"));
        ARK_CHECK(patches.active_patch_count() == 1u);
        ARK_CHECK(patches.restore_patch("mod.one", "Synthetic.gate_nop"));
        ARK_CHECK(patches.active_patch_count() == 1u); // still held by mod.two
        patches.release_for_mod("mod.two");
        ARK_CHECK(patches.active_patch_count() == 0u);

        hooks.set_inline_hooking_enabled(false);
        hooks.set_safe_mode_code_patching_enabled(true);
        ARK_CHECK(patches.has_patch("Synthetic.gate_nop"));
        ARK_CHECK(!patches.has_patch("Synthetic.normal_only"));
        ARK_CHECK(patches.apply_patch("mod.safe", "Synthetic.gate_nop"));
        ARK_CHECK(patches.restore_patch("mod.safe", "Synthetic.gate_nop"));
        hooks.set_safe_mode_code_patching_enabled(false);
        ARK_CHECK(!patches.has_patch("Synthetic.gate_nop"));
    }

    // 4. Core-level BindingProfileLoader::has_verified_profile parity & probe_targets injection on ArkLoader
    {
        ARK_CHECK(BindingProfileLoader::has_verified_profile(nullptr, kAndroidArm64BaselineBuildId));
        ARK_CHECK(has_verified_game_profile(nullptr, kAndroidArm64BaselineBuildId));
        ARK_CHECK(!BindingProfileLoader::has_verified_profile(nullptr, "deadbeef"));

        BindingProfile ext{};
        ext.build_id = "aabbccddeeff0011";
        ext.source = "external";
        ARK_CHECK(BindingProfileLoader::has_verified_profile(&ext, "aabbccddeeff0011"));
        ARK_CHECK(has_verified_game_profile(&ext, "aabbccddeeff0011"));
        ext.source = "unmatched";
        ARK_CHECK(!BindingProfileLoader::has_verified_profile(&ext, "aabbccddeeff0011"));

        ArkLoader loader(
            std::make_unique<DummyBinaryImage>(),
            std::make_unique<WritableVTableHookBackend>(),
            std::make_unique<ConsoleLogger>(),
            std::make_unique<TempDirectoryStorage>(fs::temp_directory_path()));
        bool probe_called = false;
        (void)loader.early_init({}, {}, [&](const IBinaryImage&, const RttiResolver&) {
            probe_called = true;
            CoreTargetProbeResult r{};
            r.special_scene_count = 7;
            r.resolved_p0_targets = 4;
            r.missing_p0_targets = 1;
            r.missing_target_names.push_back("SyntheticMissingTarget");
            return r;
        });
        ARK_CHECK(probe_called);
        ARK_CHECK(loader.diagnostics().special_scene_count == 7u);
        ARK_CHECK(loader.diagnostics().resolved_p0_targets == 4u);
        ARK_CHECK(loader.diagnostics().missing_p0_targets == 1u);
        ARK_CHECK(!loader.diagnostics().healthy);
        ARK_CHECK(loader.host_api().struct_size == sizeof(ArkHostAPI));
        ARK_CHECK(loader.host_hook_api().struct_size == sizeof(ArkHostHookAPI));
        ARK_CHECK(loader.host_binding_api().struct_size == sizeof(ArkHostBindingAPI));
        ARK_CHECK(loader.host_lua_bridge_api().struct_size == sizeof(ArkHostLuaBridgeAPI));
        ARK_CHECK(loader.capabilities_api().struct_size == sizeof(ArkCapabilitiesAPI));
        loader.shutdown();
    }
}

void test_event_transport_backbone_convergence() {
    using namespace ark::core;
    using namespace ark::runtime;

    // 1. FrameTickEvent single-backbone priority ordering: modules (100) -> Lua (0) -> C-ABI (-100)
    //    and SceneEnter/SceneExit validity + C-ABI projection bound to TypedEventBus.
    {
        const fs::path tmp = fs::temp_directory_path() / "ark_m11_2_event_backbone";
        std::error_code ec;
        fs::remove_all(tmp, ec);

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
        const auto summary = host.start(std::move(cfg));
        ARK_CHECK(host.is_started() && summary.error.empty());
        ARK_CHECK(host.loader() && host.loader()->native_event_bridge() == &host.c_abi_event_projection());

        std::vector<std::string> order;
        auto& bus = host.module_registry().events();
        EventSubscriptionScope probe_subs;
        probe_subs.subscribe<PreFrameEvent>(bus, [&](const PreFrameEvent&) { order.push_back("pre_frame"); });
        probe_subs.subscribe<FrameTickEvent>(bus, [&](const FrameTickEvent&) {
            order.push_back("module_tick");
        }, event_priority::kFrameModule);
        probe_subs.subscribe<PostFrameEvent>(bus, [&](const PostFrameEvent&) { order.push_back("post_frame"); });

        std::string err;
        ARK_CHECK(host.lua_host()->execute_script("m11_2.probe", 0, R"LUA(
            _G.m11_2_frames = 0
            _G.m11_2_enters = 0
            _G.m11_2_exits = 0
            ark.events.on_frame(function(dt) _G.m11_2_frames = _G.m11_2_frames + 1 end)
            ark.events.on_scene_enter(function(name, root) _G.m11_2_enters = _G.m11_2_enters + 1 end)
            ark.events.on_scene_exit(function(name, root) _G.m11_2_exits = _G.m11_2_exits + 1 end)
        )LUA", &err));

        const ArkModContext* native_ctx = host.loader()->issue_test_mod_context("m11_2.native", ARK_CAP_NONE);
        ARK_CHECK(native_ctx != nullptr);
        const ArkHostAPI& api = host.loader()->host_api();
        const auto* lc = ark::sdk::import_api<ArkHostLifecycleAPI>(&api);
        ARK_CHECK(lc != nullptr);

        struct NativeProbe {
            std::vector<std::string>* order;
            const ArkHostLifecycleAPI* lc;
            ArkSceneHandle enter_handle = ARK_INVALID_SCENE_HANDLE;
            bool exit_saw_valid_handle = false;
        } nprobe{&order, lc};

        const uint64_t f_sub = lc->subscribe_frame_tick(
            native_ctx,
            [](float, void* ud) {
                static_cast<NativeProbe*>(ud)->order->push_back("cabi_frame");
            },
            &nprobe);
        const uint64_t se_sub = lc->subscribe_scene_enter(
            native_ctx,
            [](const ArkSceneEventInfo* ev, void* ud) {
                auto* p = static_cast<NativeProbe*>(ud);
                p->enter_handle = ev ? ev->scene_handle : ARK_INVALID_SCENE_HANDLE;
                p->order->push_back("cabi_scene_enter");
            },
            &nprobe);
        const uint64_t sx_sub = lc->subscribe_scene_exit(
            native_ctx,
            [](const ArkSceneEventInfo* ev, void* ud) {
                auto* p = static_cast<NativeProbe*>(ud);
                p->exit_saw_valid_handle = ev && p->lc->is_scene_handle_valid(ev->scene_handle);
                p->order->push_back("cabi_scene_exit");
            },
            &nprobe);
        ARK_CHECK(f_sub != 0 && se_sub != 0 && sx_sub != 0);

        // Single FrameTickEvent through TypedEventBus drives module -> Lua -> C-ABI in order!
        bus.publish(PreFrameEvent{0.016f});
        bus.publish(FrameTickEvent{0.016f});
        bus.publish(PostFrameEvent{0.016f});
        ARK_CHECK(order.size() == 4u);
        ARK_CHECK(order[0] == "pre_frame" && order[1] == "module_tick" &&
                  order[2] == "cabi_frame" && order[3] == "post_frame");
        ARK_CHECK(host.lua_host()->execute_script("m11_2.probe", 0, "assert(_G.m11_2_frames == 1)", &err));

        // Scene lifecycle through TypedEventBus drives C-ABI handle creation/retirement AND Lua projection!
        int fake_scene = 42;
        order.clear();
        const RuntimeSceneEvent sev{"SongSelectScene", &fake_scene, 555u, false};
        bus.publish(SceneEnterEvent{sev});
        bus.publish(PostSceneEnterEvent{sev});
        ARK_CHECK(nprobe.enter_handle != ARK_INVALID_SCENE_HANDLE);
        ARK_CHECK(lc->is_scene_handle_valid(nprobe.enter_handle));
        ARK_CHECK(order.size() == 1u && order[0] == "cabi_scene_enter");
        ARK_CHECK(host.lua_host()->execute_script("m11_2.probe", 0, "assert(_G.m11_2_enters == 1)", &err));

        order.clear();
        bus.publish(SceneExitPreEvent{sev});
        bus.publish(SceneExitEvent{sev});
        ARK_CHECK(nprobe.exit_saw_valid_handle);
        ARK_CHECK(!lc->is_scene_handle_valid(nprobe.enter_handle));
        ARK_CHECK(order.size() == 1u && order[0] == "cabi_scene_exit");
        ARK_CHECK(host.lua_host()->execute_script("m11_2.probe", 0, "assert(_G.m11_2_exits == 1)", &err));

        // SandboxChangedEvent propagates to modules, LuaScriptHost, AND ArkLoader in one publish!
        ARK_CHECK(host.loader()->sandbox_mode() == ARK_SANDBOX_STANDARD);
        host.module_registry().notify_sandbox_changed(ARK_SANDBOX_OFFLINE);
        ARK_CHECK(host.loader()->sandbox_mode() == ARK_SANDBOX_OFFLINE);
        ARK_CHECK(host.lua_host()->sandbox_mode() == ARK_SANDBOX_OFFLINE);

        // Revoking native mod context auto-removes subscriptions via INativeEventBridge!
        host.loader()->revoke_mod_context(native_ctx);
        ARK_CHECK(host.c_abi_event_projection().frame_subscriber_count() == 0u);
        ARK_CHECK(host.c_abi_event_projection().scene_enter_subscriber_count() == 0u);
        ARK_CHECK(host.c_abi_event_projection().scene_exit_subscriber_count() == 0u);

        probe_subs.clear();
        host.shutdown();
        fs::remove_all(tmp, ec);
    }

    // 2. Verify IDL event catalog now binds cpp_type for all converged core runtime events
    {
        const auto* ft = idl::find_event_descriptor("frame_tick");
        const auto* sb = idl::find_event_descriptor("sandbox_changed");
        const auto* nm = idl::find_event_descriptor("network_mode_changed");
        const auto* mu = idl::find_event_descriptor("mod_unloaded");
        ARK_CHECK(ft && ft->cpp_type == "FrameTickEvent");
        ARK_CHECK(sb && sb->cpp_type == "SandboxChangedEvent");
        ARK_CHECK(nm && nm->cpp_type == "NetworkModeChangedEvent");
        ARK_CHECK(mu && mu->cpp_type == "ModUnloadEvent");
    }
}

void test_crash_guard_boot_stability_handoff() {
    using namespace ark::core;
    using namespace ark::runtime;

    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path tmp = fs::temp_directory_path() / ("ark_crash_guard_handoff_" + std::to_string(stamp));
    std::error_code ec;
    fs::remove_all(tmp, ec);

    auto make_cfg = [&]() {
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
        return cfg;
    };

    // 1. Normal boot reaching MainMenuScene clears boot_sentinel via mark_boot_stable(),
    //    so even 4 consecutive normal sessions never trip Safe Mode!
    for (int boot = 0; boot < 4; ++boot) {
        RuntimeHost host;
        const auto summary = host.start(make_cfg());
        ARK_CHECK(host.is_started() && summary.error.empty());
        ARK_CHECK(!summary.safe_mode);

        int fake_scene = 1;
        const RuntimeSceneEvent sev{"MainMenuScene", &fake_scene, 100u + static_cast<uint32_t>(boot), false};
        host.module_registry().events().publish(PostSceneEnterEvent{sev});
        host.shutdown();
    }

    // 2. Repeated incomplete boots (never reaching MainMenuScene/SongSelectScene) trip Safe Mode,
    //    and once in Safe Mode, entering MainMenuScene must NOT silently auto-clear Safe Mode.
    for (uint32_t crash = 0; crash < CrashGuard::kSafeModeThreshold; ++crash) {
        RuntimeHost host;
        const auto summary = host.start(make_cfg());
        ARK_CHECK(host.is_started() && summary.error.empty());
        host.shutdown();
    }
    {
        RuntimeHost host;
        const auto summary = host.start(make_cfg());
        ARK_CHECK(host.is_started() && summary.error.empty());
        ARK_CHECK(summary.safe_mode);

        int fake_scene = 2;
        host.module_registry().events().publish(
            PostSceneEnterEvent{RuntimeSceneEvent{"MainMenuScene", &fake_scene, 200u, false}});
        host.module_registry().events().publish(
            PostSceneEnterEvent{RuntimeSceneEvent{"SongSelectScene", &fake_scene, 201u, false}});
        std::string err;
        ARK_CHECK(host.lua_host()->execute_script(
            "ark.mod_manager", 0, "assert(ark.manager.crash_status().safe_mode == true)", &err));
        host.shutdown();
    }
    // Subsequent boot must STILL be in Safe Mode since Safe Mode was never explicitly exited.
    {
        RuntimeHost host;
        const auto summary = host.start(make_cfg());
        ARK_CHECK(host.is_started() && summary.error.empty());
        ARK_CHECK(summary.safe_mode);
        host.shutdown();
    }

    fs::remove_all(tmp, ec);
}

void test_di_convergence_and_multi_instance_isolation() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    // 1. Stack-safe ServiceInstanceSlot<T>::Guard supports LIFO nesting, FIFO out-of-order, and moves
    {
        struct DummySlotTarget {
            int id = 0;
        };
        DummySlotTarget a{1}, b{2}, c{3};
        ARK_CHECK(ServiceInstanceSlot<DummySlotTarget>::get() == nullptr);

        // LIFO nested restoration
        {
            ServiceInstanceSlot<DummySlotTarget>::Guard ga(&a);
            ARK_CHECK(ServiceInstanceSlot<DummySlotTarget>::get() == &a);
            {
                ServiceInstanceSlot<DummySlotTarget>::Guard gb(&b);
                ARK_CHECK(ServiceInstanceSlot<DummySlotTarget>::get() == &b);
                // Move-construct while active keeps slot bound and cleanly restores `a` on destruction
                ServiceInstanceSlot<DummySlotTarget>::Guard gb_moved(std::move(gb));
                ARK_CHECK(!gb.active() && gb_moved.active());
                ARK_CHECK(ServiceInstanceSlot<DummySlotTarget>::get() == &b);
            }
            ARK_CHECK(ServiceInstanceSlot<DummySlotTarget>::get() == &a);
        }
        ARK_CHECK(ServiceInstanceSlot<DummySlotTarget>::get() == nullptr);

        // FIFO out-of-order destruction (middle & head unlinked without dangling pointer restoration)
        {
            ServiceInstanceSlot<DummySlotTarget>::Guard ga(&a);
            ServiceInstanceSlot<DummySlotTarget>::Guard gb(&b);
            ServiceInstanceSlot<DummySlotTarget>::Guard gc(&c);
            ARK_CHECK(ServiceInstanceSlot<DummySlotTarget>::get() == &c);
            gb.reset();
            ARK_CHECK(ServiceInstanceSlot<DummySlotTarget>::get() == &c);
            ga.reset();
            ARK_CHECK(ServiceInstanceSlot<DummySlotTarget>::get() == &c);
            gc.reset();
            ARK_CHECK(ServiceInstanceSlot<DummySlotTarget>::get() == nullptr);
        }
    }

    // 2. Concurrent multi-instance RuntimeHost isolation & automatic C-ABI slot restoration
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path tmp = fs::temp_directory_path() / ("ark_m11_5_multi_host_" + std::to_string(stamp));
    std::error_code ec;
    fs::remove_all(tmp, ec);

    auto make_cfg = [&](const fs::path& sub) {
        fs::create_directories(sub / "mods", ec);
        fs::create_directories(sub / "cache", ec);
        fs::create_directories(sub / "logs", ec);
        RuntimeHostConfig cfg;
        cfg.platform = "host-test";
        cfg.base_files_dir = sub.generic_string();
        cfg.auto_provision_builtin_manager = false;
        cfg.image = std::make_unique<DummyBinaryImage>();
        cfg.hook_backend = std::make_unique<WritableVTableHookBackend>();
        cfg.logger = std::make_unique<ConsoleLogger>();
        cfg.storage = std::make_unique<TempDirectoryStorage>(sub);
        return cfg;
    };

    ARK_CHECK(RuntimeHost::active_instance() == nullptr);
    ARK_CHECK(ArkLoader::active_instance() == nullptr);
    ARK_CHECK(GameplayCAbiBridge::active_instance() == nullptr);

    RuntimeHost host_a;
    const auto sum_a = host_a.start(make_cfg(tmp / "host_a"));
    ARK_CHECK(sum_a.error.empty() && host_a.is_started());
    ARK_CHECK(RuntimeHost::active_instance() == &host_a);
    ARK_CHECK(ArkLoader::active_instance() == host_a.loader());
    ARK_CHECK(GameplayCAbiBridge::active_instance() == host_a.gameplay_c_abi_bridge());

    const auto* rs_a = ark::sdk::import_api<ArkRuntimeServicesAPI>(
        &host_a.loader()->host_api(),
        ARK_RUNTIME_SERVICES_API_MOD_ID,
        ARK_RUNTIME_SERVICES_API_NAME,
        ARK_RUNTIME_SERVICES_API_VERSION);
    ARK_CHECK(rs_a != nullptr && rs_a->storage_set_string && rs_a->storage_get_string);
    ARK_CHECK(rs_a->storage_set_string("m115.iso", "owner", "host_a"));

    // Start nested Host B while Host A remains live
    {
        RuntimeHost host_b;
        const auto sum_b = host_b.start(make_cfg(tmp / "host_b"));
        ARK_CHECK(sum_b.error.empty() && host_b.is_started());
        ARK_CHECK(RuntimeHost::active_instance() == &host_b);
        ARK_CHECK(ArkLoader::active_instance() == host_b.loader());
        ARK_CHECK(GameplayCAbiBridge::active_instance() == host_b.gameplay_c_abi_bridge());

        const auto* rs_b = ark::sdk::import_api<ArkRuntimeServicesAPI>(
            &host_b.loader()->host_api(),
            ARK_RUNTIME_SERVICES_API_MOD_ID,
            ARK_RUNTIME_SERVICES_API_NAME,
            ARK_RUNTIME_SERVICES_API_VERSION);
        ARK_CHECK(rs_b != nullptr);
        ARK_CHECK(rs_b->storage_set_string("m115.iso", "owner", "host_b"));

        char buf[32]{};
        ARK_CHECK(rs_b->storage_get_string("m115.iso", "owner", buf, sizeof(buf), nullptr));
        ARK_CHECK(std::string_view(buf) == "host_b");

        // Host A's internal storage service was completely untouched by Host B
        auto* storage_a = host_a.module_registry().service<IModStoragePort>();
        ARK_CHECK(storage_a != nullptr);
        const auto val_a = storage_a->get_string("m115.iso", "owner");
        ARK_CHECK(val_a.has_value() && *val_a == "host_a");

        host_b.shutdown();
    }

    // After Host B shuts down, ALL active C-ABI slots cleanly restore to Host A!
    ARK_CHECK(RuntimeHost::active_instance() == &host_a);
    ARK_CHECK(ArkLoader::active_instance() == host_a.loader());
    ARK_CHECK(GameplayCAbiBridge::active_instance() == host_a.gameplay_c_abi_bridge());
    {
        char buf[32]{};
        ARK_CHECK(rs_a->storage_get_string("m115.iso", "owner", buf, sizeof(buf), nullptr));
        ARK_CHECK(std::string_view(buf) == "host_a");
    }

    host_a.shutdown();
    ARK_CHECK(RuntimeHost::active_instance() == nullptr);
    ARK_CHECK(ArkLoader::active_instance() == nullptr);
    ARK_CHECK(GameplayCAbiBridge::active_instance() == nullptr);

    // 3. Sequential re-instantiation starts completely clean with zero stale slot contamination
    {
        RuntimeHost host_c;
        const auto sum_c = host_c.start(make_cfg(tmp / "host_c"));
        ARK_CHECK(sum_c.error.empty() && host_c.is_started());
        ARK_CHECK(RuntimeHost::active_instance() == &host_c);
        const auto* rs_c = ark::sdk::import_api<ArkRuntimeServicesAPI>(
            &host_c.loader()->host_api(),
            ARK_RUNTIME_SERVICES_API_MOD_ID,
            ARK_RUNTIME_SERVICES_API_NAME,
            ARK_RUNTIME_SERVICES_API_VERSION);
        ARK_CHECK(rs_c != nullptr);
        char buf[32]{};
        ARK_CHECK(!rs_c->storage_get_string("m115.iso", "owner", buf, sizeof(buf), nullptr));
        host_c.shutdown();
    }
    ARK_CHECK(RuntimeHost::active_instance() == nullptr);
    ARK_CHECK(ArkLoader::active_instance() == nullptr);

    fs::remove_all(tmp, ec);
}

void test_frame_hot_observability_and_atrace_markers() {
    using namespace ark::core;
    using namespace ark::runtime;

    struct RecordingTraceSink final : public ITraceSink {
        bool enabled = true;
        std::vector<std::string> events;
        int depth = 0;
        int max_depth = 0;

        bool is_enabled() const noexcept override { return enabled; }
        void begin_section(const char* name) noexcept override {
            ++depth;
            if (depth > max_depth) max_depth = depth;
            events.emplace_back(std::string("B:") + (name ? name : ""));
        }
        void end_section() noexcept override {
            --depth;
            events.emplace_back("E");
        }
    };

    // 1. Disabled & null sink emit zero trace events; enabled sink pairs nested sections & bounds long labels
    {
        RecordingTraceSink sink;
        sink.enabled = false;
        TraceMarker::ScopedSinkGuard guard(&sink);
        ARK_CHECK(!TraceMarker::is_enabled());
        {
            ScopedTraceSection s1("ark.frame");
            ScopedTraceSection s2("lua.on_frame", "mod.silent");
            ARK_CHECK(!s1.active());
            ARK_CHECK(!s2.active());
        }
        ARK_CHECK(sink.events.empty());

        sink.enabled = true;
        ARK_CHECK(TraceMarker::is_enabled());
        {
            ScopedTraceSection outer("ark.frame");
            ARK_CHECK(outer.active());
            {
                const std::string long_id(200, 'x');
                ScopedTraceSection inner("lua.on_frame", long_id);
                ARK_CHECK(inner.active());
            }
        }
        ARK_CHECK(sink.depth == 0);
        ARK_CHECK(sink.max_depth == 2);
        ARK_CHECK(sink.events.size() == 4u);
        ARK_CHECK(sink.events[0] == "B:ark.frame");
        ARK_CHECK(sink.events[1].starts_with("B:lua.on_frame:xxxx"));
        ARK_CHECK(sink.events[1].size() == 2u + ScopedTraceSection::kMaxLabelBytes - 1u);
        ARK_CHECK(sink.events[2] == "E");
        ARK_CHECK(sink.events[3] == "E");
    }
    ARK_CHECK(TraceMarker::sink() == nullptr);

    // 2. End-to-end RuntimeHost::handle_director_frame emits ATrace markers + per-mod frame metrics + ark.metrics JSON-RPC
    {
        const fs::path tmp = fs::temp_directory_path() /
                             ("ark_m117_obs_" +
                              std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::error_code ec;
        fs::remove_all(tmp, ec);
        fs::create_directories(tmp, ec);

        RuntimeHostConfig cfg;
        configure_first_party_extensions(cfg);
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
        const auto sum = host.start(std::move(cfg));
        ARK_CHECK(sum.error.empty() && host.is_started());

        std::string err;
        ARK_CHECK(host.lua_host()->execute_script(
            "obs.lua_mod", 0,
            "local t = 0\n"
            "ark.events.on_frame(function(dt)\n"
            "  local tmp = {dt, dt * 2}\n"
            "  t = t + tmp[1]\n"
            "end)\n",
            &err));

        int native_calls = 0;
        const uint64_t native_h = host.c_abi_event_projection().subscribe_frame_tick(
            77, "obs.native_mod",
            [](float /*dt*/, void* ud) { ++(*static_cast<int*>(ud)); }, &native_calls);
        ARK_CHECK(native_h != 0);

        RecordingTraceSink trace_sink;
        {
            TraceMarker::ScopedSinkGuard guard(&trace_sink);
            for (int i = 0; i < 5; ++i) {
                host.handle_director_frame(1.0f / 60.0f);
            }
        }
        ARK_CHECK(native_calls == 5);
        ARK_CHECK(trace_sink.depth == 0);

        auto has_event = [&](std::string_view ev) {
            return std::find(trace_sink.events.begin(), trace_sink.events.end(), ev) !=
                   trace_sink.events.end();
        };
        ARK_CHECK(has_event("B:ark.frame"));
        ARK_CHECK(has_event("B:ark.frame.drain"));
        ARK_CHECK(has_event("B:ark.lua.frame"));
        ARK_CHECK(has_event("B:lua.on_frame:obs.lua_mod"));
        ARK_CHECK(has_event("B:ark.cabi.frame"));
        ARK_CHECK(has_event("B:native.on_frame:obs.native_mod"));

        const auto metrics = host.lua_host()->mod_metrics("obs.lua_mod");
        ARK_CHECK(metrics.has_value());
        ARK_CHECK(metrics->frame_callback_count == 5u);
        ARK_CHECK(metrics->callback_count >= 6u); // 1 load + 5 frame ticks
        ARK_CHECK(metrics->total_frame_time_us <= metrics->total_time_us);
        ARK_CHECK(metrics->max_frame_time_us <= metrics->max_call_time_us);
        ARK_CHECK(metrics->last_frame_time_ms >= 0.0);
        ARK_CHECK(metrics->avg_frame_time_ms >= 0.0);
        ARK_CHECK(metrics->total_alloc_bytes > 0u);

        // Verify ark.metrics JSON-RPC exposes total_frame_time_us & max_frame_time_us
        {
            IpcJsonRpcRouter router;
            router.bind_script_host(host.lua_host(), nullptr);
            router.set_session_token("obs-test-token");
            const std::string hs = router.process_request_json(
                1, R"({"jsonrpc":"2.0","id":1,"method":"ark.handshake","params":{"protocol_version":"1.0","token":"obs-test-token"}})");
            ARK_CHECK(hs.find("\"authenticated\":true") != std::string::npos);
            const std::string mjson = router.process_request_json(
                1, R"({"jsonrpc":"2.0","id":2,"method":"ark.metrics","params":{}})");
            ARK_CHECK(mjson.find("\"obs.lua_mod\"") != std::string::npos);
            ARK_CHECK(mjson.find("\"total_frame_time_us\"") != std::string::npos);
            ARK_CHECK(mjson.find("\"max_frame_time_us\"") != std::string::npos);
            ARK_CHECK(mjson.find("\"frame_callback_count\":5") != std::string::npos);
        }

        host.c_abi_event_projection().unsubscribe_frame_tick(77, native_h);
        host.shutdown();
        fs::remove_all(tmp, ec);
    }

    // 3. Frame-hot FastChannel & ModBus binary throughput sanity check (CI-safe generous threshold)
    {
        TypedEventBus bus;
        EventSubscriptionScope subs;
        uint64_t bus_hits = 0;
        subs.subscribe_raw<FrameTickEvent>(
            bus, [](void* ctx, const FrameTickEvent&) { ++(*static_cast<uint64_t*>(ctx)); }, &bus_hits, 0);
        auto ch = bus.bind_channel<FrameTickEvent>();
        constexpr uint64_t kIters = 20000;
        for (uint64_t i = 0; i < kIters; ++i) {
            ch.publish(FrameTickEvent{0.016f});
        }
        ARK_CHECK(bus_hits == kIters);

        ModBus mb;
        uint64_t bin_hits = 0;
        mb.subscribe_binary_c(
            "obs.bin", "ark.obs.tick",
            [](const ArkModBinaryEvent* ev, void* ud) {
                if (ev && ev->struct_size == sizeof(uint64_t)) {
                    ++(*static_cast<uint64_t*>(ud));
                }
            },
            &bin_hits);
        uint64_t seq = 0;
        for (uint64_t i = 0; i < 5000; ++i) {
            ++seq;
            ARK_CHECK(mb.publish_binary("obs.sender", "ark.obs.tick", 1u, &seq, sizeof(seq)) == 1u);
        }
        ARK_CHECK(bin_hits == 5000u);
    }
}

void test_core_fabric_loader_split_and_profile_source_injection() {
    using namespace ark::bindings;
    using namespace ark::core;
    using namespace ark::runtime;

    class SyntheticProfileSource final : public IProfileSource {
    public:
        explicit SyntheticProfileSource(std::string profile_id,
                                        std::string build_id,
                                        size_t synthetic_slot_val) {
            BindingProfile p{};
            p.profile_id = std::move(profile_id);
            p.platform = "host-test";
            p.arch = "x64";
            p.build_id = std::move(build_id);
            p.game_version = "synthetic-1.0";
            p.source = "embedded";
            p.vtable_slots["SyntheticSlots.Demo"] = synthetic_slot_val;
            p.struct_offsets["SyntheticOffsets.Field"] = synthetic_slot_val * 8u;
            profiles_.push_back(std::move(p));
        }

        const std::vector<BindingProfile>& embedded_profiles() const override { return profiles_; }
        const BindingProfile* baseline_profile() const override {
            return profiles_.empty() ? nullptr : &profiles_.front();
        }

    private:
        std::vector<BindingProfile> profiles_;
    };

    // 1. Arcaea embedded profile source lives in ark_arcaea_bindings and serves all embedded profiles.
    const IProfileSource& arcaea_src = arcaea_embedded_profile_source();
    ARK_CHECK(arcaea_src.embedded_profiles().size() >= 3u);
    ARK_CHECK(arcaea_src.baseline_profile() != nullptr);
    ARK_CHECK(arcaea_src.baseline_profile()->build_id == kAndroidArm64BaselineBuildId);

    // 2. Policy-free ark_fabric works with ZERO embedded profiles when default source is shadowed to nullptr,
    //    and still loads external *.profile.json overrides cleanly.
    const fs::path tmp = fs::temp_directory_path() / "ark_core_split_profile_source_test";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp / "profiles", ec);

    {
        BindingProfileLoader::ScopedSourceGuard no_embedded(nullptr);
        ARK_CHECK(BindingProfileLoader::default_source() == nullptr);
        ARK_CHECK(BindingProfileLoader::load_embedded_profiles().empty());
        ARK_CHECK(BindingProfileLoader::baseline_profile() == nullptr);
        ARK_CHECK(!BindingProfileLoader::has_verified_profile(nullptr, kAndroidArm64BaselineBuildId));

        // Explicit source injection bypasses the shadowed nullptr default.
        ARK_CHECK(BindingProfileLoader::baseline_profile(&arcaea_src) == arcaea_src.baseline_profile());
        ARK_CHECK(BindingProfileLoader::has_verified_profile(nullptr, kAndroidArm64BaselineBuildId, &arcaea_src));

        // External override JSON still loads when no embedded source is present.
        BindingProfile ext{};
        ext.profile_id = "host-test-00112233";
        ext.platform = "host-test";
        ext.arch = "x64";
        ext.build_id = "00112233445566778899aabbccddeeff";
        ext.vtable_slots["SyntheticSlots.External"] = 42u;
        {
            std::ofstream ofs(tmp / "profiles" / "host-test-00112233.profile.json", std::ios::binary);
            ofs << ext.to_json(false) << '\n';
        }
        const auto ext_res = BindingProfileLoader::load_for_target(
            "host-test", "x64", "00112233445566778899aabbccddeeff", (tmp / "profiles").generic_string());
        ARK_CHECK(ext_res.exact_build_match);
        ARK_CHECK(ext_res.loaded_from_external);
        ARK_CHECK(ext_res.profile && ext_res.profile->vtable_slot("SyntheticSlots.External", 0) == 42u);

        // Stack-safe FIFO out-of-order teardown & move-while-active on ScopedSourceGuard.
        SyntheticProfileSource src_a("synth-a", "1111222233334444", 11u);
        SyntheticProfileSource src_b("synth-b", "5555666677778888", 22u);
        BindingProfileLoader::ScopedSourceGuard guard_a(&src_a);
        ARK_CHECK(BindingProfileLoader::default_source() == &src_a);
        auto guard_b = std::make_unique<BindingProfileLoader::ScopedSourceGuard>(&src_b);
        ARK_CHECK(BindingProfileLoader::default_source() == &src_b);
        BindingProfileLoader::ScopedSourceGuard moved_a(std::move(guard_a));
        ARK_CHECK(!guard_a.active() && moved_a.active());
        moved_a.reset(); // Out-of-order FIFO teardown: guard_b remains head.
        ARK_CHECK(BindingProfileLoader::default_source() == &src_b);
        guard_b.reset(); // Now restored back to outer `no_embedded` (nullptr).
        ARK_CHECK(BindingProfileLoader::default_source() == nullptr);
    }
    // Outer test_main guard automatically restored after scope exit.
    ARK_CHECK(BindingProfileLoader::default_source() == &arcaea_src);

    // 3. Per-instance IProfileSource injection through RuntimeHostConfig & ArkLoader/HostApiExporter.
    {
        class FixedBuildIdImage final : public IBinaryImage {
        public:
            explicit FixedBuildIdImage(std::string bid) : bid_(std::move(bid)) {}
            std::string image_name() const override { return "synthetic.so"; }
            std::string build_id() const override { return bid_; }
            uintptr_t base_address() const override { return 0; }
            std::optional<SectionView> text_section() const override { return std::nullopt; }
            std::optional<SectionView> rodata_section() const override { return std::nullopt; }
            std::optional<SectionView> relro_section() const override { return std::nullopt; }
            std::optional<uintptr_t> read_relro_pointer(uintptr_t) const override { return std::nullopt; }
            void* find_exported_symbol(std::string_view) const override { return nullptr; }
        private:
            std::string bid_;
        };

        SyntheticProfileSource custom_src("host-test-aabbccdd", "aabbccddeeff00112233445566778899", 77u);
        RuntimeHostConfig cfg;
        cfg.platform = "host-test";
        cfg.arch = "x64";
        cfg.base_files_dir = (tmp / "host_custom").generic_string();
        cfg.auto_provision_builtin_manager = false;
        cfg.image = std::make_unique<FixedBuildIdImage>("aabbccddeeff00112233445566778899");
        cfg.hook_backend = std::make_unique<WritableVTableHookBackend>();
        cfg.logger = std::make_unique<ConsoleLogger>();
        cfg.storage = std::make_unique<TempDirectoryStorage>(tmp / "host_custom");
        cfg.profile_source = &custom_src;
        cfg.create_node_ops = [](const IBinaryImage&, ILogger*, const RttiResolver*) {
            return std::make_unique<MockNodeOps>();
        };

        // Even with default_source shadowed to nullptr, RuntimeHost uses its explicitly injected source.
        BindingProfileLoader::ScopedSourceGuard shadow_default(nullptr);
        RuntimeHost host;
        const auto summary = host.start(std::move(cfg));
        ARK_CHECK(host.is_started() && summary.error.empty());
        ARK_CHECK(summary.binding_profile_id == "host-test-aabbccdd");
        ARK_CHECK(summary.binding_profile_source == "embedded");
        ARK_CHECK(host.loader() != nullptr && host.loader()->profile_source() == &custom_src);

        const ArkModContext* ctx = host.loader()->issue_test_mod_context("test.profile_inject", ARK_CAP_NATIVE_HOOK);
        ARK_CHECK(ctx != nullptr);
        const auto& binding_api = host.loader()->host_binding_api();
        ARK_CHECK(binding_api.has_verified_binding_profile());
        size_t slot = 0;
        size_t offset = 0;
        ARK_CHECK(binding_api.query_vtable_slot(ctx, "SyntheticSlots.Demo", &slot) && slot == 77u);
        ARK_CHECK(binding_api.query_struct_offset(ctx, "SyntheticOffsets.Field", &offset) && offset == 77u * 8u);
        host.loader()->revoke_mod_context(ctx);
        host.shutdown();
    }

    fs::remove_all(tmp, ec);
}

void test_strongly_typed_module_deps_and_narrow_core_facets() {
    using namespace ark::core;
    using namespace ark::runtime;

    // 1. Compile-time contract: RuntimeContext has no god-object loader/registry fields
    //    and IModulePublisher is strictly write-only (no service/require_service read hatches).
    static_assert(!HasLoaderField<RuntimeContext>,
                  "RuntimeContext must not expose raw ArkLoader*");
    static_assert(!HasRegistryField<RuntimeContext>,
                  "RuntimeContext must not expose raw ModuleRegistry*");
    static_assert(requires(const RuntimeContext& c) {
                      c.publish;
                      c.rtti_class_count;
                      c.has_rtti();
                      c.build_id;
                  },
                  "RuntimeContext must expose write-only publish + value diagnostics");
    static_assert(!HasServiceGetter<IModulePublisher>,
                  "IModulePublisher must be write-only");
    static_assert(!HasRequireServiceGetter<IModulePublisher>,
                  "IModulePublisher must be write-only");

    // 2. LoaderCoreFacets adapts ArkLoader into all 6 narrow core facets cleanly.
    const fs::path tmp = fs::temp_directory_path() /
                         ("ark_m12_2_facets_" +
                          std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);

    {
        ArkLoader loader(
            std::make_unique<DummyBinaryImage>(),
            std::make_unique<WritableVTableHookBackend>(),
            std::make_unique<ConsoleLogger>(),
            std::make_unique<TempDirectoryStorage>(tmp));
        LoaderCoreFacets facets(loader);
        const CoreFacetBundle bundle = facets.bundle();
        ARK_CHECK(bundle.hook != nullptr);
        ARK_CHECK(bundle.rtti != nullptr);
        ARK_CHECK(bundle.vfs != nullptr);
        ARK_CHECK(bundle.mod_bus != nullptr);
        ARK_CHECK(bundle.code_patch != nullptr);
        ARK_CHECK(bundle.network_mode != nullptr);

        ARK_CHECK(&bundle.hook->hook_registry() == &loader.hook_registry());
        ARK_CHECK(&bundle.rtti->rtti_resolver() == &loader.resolver());
        ARK_CHECK(bundle.rtti->total_rtti_classes() == loader.diagnostics().total_rtti_classes);
        ARK_CHECK(&bundle.vfs->vfs() == &loader.vfs());
        ARK_CHECK(&bundle.mod_bus->mod_bus() == &loader.mod_bus());

        bundle.network_mode->set_network_mode(ARK_NET_MODE_COMMUNITY);
        ARK_CHECK(loader.network_mode() == ARK_NET_MODE_COMMUNITY);
        ARK_CHECK(bundle.network_mode->network_mode() == ARK_NET_MODE_COMMUNITY);

        // 3. ModuleRegistry binds CoreFacetBundle and refreshes bind_dependencies() across
        //    on_init -> install_hooks -> on_runtime_ready (supporting late optional ports).
        struct LateOptService {
            int tag = 2026;
        };
        int seen_in_init = -1;
        int seen_in_hooks = -1;
        int seen_in_ready = -1;
        bool facet_seen = false;

        class EarlyConsumer final : public IRuntimeModule {
        public:
            EarlyConsumer(int& init_v, int& hooks_v, int& ready_v, bool& facet_v)
                : init_v_(init_v), hooks_v_(hooks_v), ready_v_(ready_v), facet_v_(facet_v) {}
            std::string_view id() const noexcept override { return "m12_2_early"; }
            void bind_dependencies(const ServiceLocator& services, const CoreFacetBundle& f) override {
                late_ = services.get<LateOptService>();
                net_ = f.network_mode;
            }
            bool on_init(RuntimeContext&) override {
                init_v_ = late_ ? late_->tag : 0;
                facet_v_ = (net_ != nullptr && net_->network_mode() == ARK_NET_MODE_COMMUNITY);
                return true;
            }
            bool install_hooks(RuntimeContext&) override {
                hooks_v_ = late_ ? late_->tag : 0;
                return true;
            }
            void on_runtime_ready(RuntimeContext&) override {
                ready_v_ = late_ ? late_->tag : 0;
            }

        private:
            int& init_v_;
            int& hooks_v_;
            int& ready_v_;
            bool& facet_v_;
            LateOptService* late_ = nullptr;
            INetworkModeFacet* net_ = nullptr;
        };

        class LateProvider final : public IRuntimeModule {
        public:
            explicit LateProvider(LateOptService& s) : svc_(s) {}
            std::string_view id() const noexcept override { return "m12_2_late"; }
            std::vector<std::string_view> depends_on() const override { return {"m12_2_early"}; }
            bool on_init(RuntimeContext& ctx) override {
                ctx.publish->provide_service(&svc_);
                return true;
            }

        private:
            LateOptService& svc_;
        };

        LateOptService late_svc{};
        ModuleRegistry reg;
        reg.bind_core_facets(bundle);
        ARK_CHECK(reg.register_module(std::make_unique<EarlyConsumer>(
            seen_in_init, seen_in_hooks, seen_in_ready, facet_seen)));
        ARK_CHECK(reg.register_module(std::make_unique<LateProvider>(late_svc)));

        RuntimeContext ctx{};
        const auto res = reg.start(ctx);
        ARK_CHECK(res.ok);
        ARK_CHECK(facet_seen);
        ARK_CHECK(seen_in_init == 0);
        ARK_CHECK(seen_in_hooks == 2026);
        reg.notify_runtime_ready(ctx);
        ARK_CHECK(seen_in_ready == 2026);
        reg.shutdown();
    }

    // 4. Generated ModuleManifest metadata captures core_facets & optional_ports cleanly.
    const auto* cabi_mf = manifests::find_module_manifest("c_abi_bridge");
    ARK_CHECK(cabi_mf != nullptr);
    ARK_CHECK(std::ranges::find(cabi_mf->core_facets, "mod_bus") != cabi_mf->core_facets.end());
    const auto* gp_mf = manifests::find_module_manifest("gameplay");
    ARK_CHECK(gp_mf != nullptr);
    ARK_CHECK(std::ranges::find(gp_mf->optional_ports, "IAudioPort") != gp_mf->optional_ports.end());
    ARK_CHECK(std::ranges::find(gp_mf->core_facets, "rtti") != gp_mf->core_facets.end());

    fs::remove_all(tmp, ec);
}

void test_lua_projection_layer_and_script_debug_port_isolation() {
    using namespace ark::core;
    using namespace ark::runtime;

    // 1. IScriptDebugPort is pure virtual and implemented by LuaScriptHost.
    static_assert(std::is_abstract_v<IScriptDebugPort>);
    static_assert(std::is_base_of_v<IScriptDebugPort, LuaScriptHost>);

    // 2. IpcJsonRpcRouter operates strictly against IScriptDebugPort with zero Lua VM.
    class StubDebugPort final : public IScriptDebugPort {
    public:
        const std::string& build_id() const noexcept override { return bid_; }
        const std::string& loader_version() const noexcept override { return ver_; }
        size_t vm_memory_bytes() const override { return 4096u; }
        size_t vm_peak_memory_bytes() const override { return 8192u; }
        std::vector<ModResourceMetrics> list_mod_metrics() const override { return {}; }
        ScriptEvalResult eval_repl(std::string_view, std::string_view code, bool) override {
            return ScriptEvalResult{true, "echo:" + std::string(code), "string", {}};
        }
        std::vector<int> set_debug_breakpoints(std::string_view, const std::vector<int>& lines) override {
            return lines;
        }
        void clear_debug_breakpoints(std::string_view) override {}
        void request_debug_step(bool) override {}
        void set_debug_stop_callback(DebugStopCallback cb) override { cb_ = std::move(cb); }
        std::optional<ScriptDebugStopEvent> last_debug_stop() const override { return std::nullopt; }
        void clear_debug_stop() override {}

    private:
        std::string bid_ = "stub-bid-m123";
        std::string ver_ = "0.9-stub";
        DebugStopCallback cb_;
    };

    StubDebugPort stub_dbg;
    IpcJsonRpcRouter router;
    router.set_session_token("tok_m123");
    router.set_developer_mode(true);
    router.authorize_dev_mod_scope("ark.repl");
    router.bind_script_host(&stub_dbg, nullptr);

    const std::string hs = router.process_request_json(
        1u, R"({"jsonrpc":"2.0","id":1,"method":"ark.handshake","params":{"token":"tok_m123"}})");
    ARK_CHECK(hs.find("\"build_id\":\"stub-bid-m123\"") != std::string::npos);
    ARK_CHECK(hs.find("\"loader_version\":\"0.9-stub\"") != std::string::npos);

    const std::string ev = router.process_request_json(
        1u, R"({"jsonrpc":"2.0","id":2,"method":"ark.eval","params":{"code":"1+1"}})");
    ARK_CHECK(ev.find("echo:1+1") != std::string::npos);
    router.bind_script_host(nullptr, nullptr);

    // 3. Full RuntimeHost projects all kernel Lua namespaces & TypedEventBus domain events via ark_lua_projection.
    const fs::path tmp = fs::temp_directory_path() /
                         ("ark_m12_3_lua_proj_" +
                          std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);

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
        const auto summary = host.start(std::move(cfg));
        ARK_CHECK(host.is_started() && summary.error.empty());
        ARK_CHECK(host.module_registry().has_port("IScriptDebugPort"));
        ARK_CHECK(host.module_registry().service<IScriptDebugPort>() == host.lua_host());

        std::string lua_err;
        ARK_CHECK(host.lua_host()->execute_script("test.m12_3", 0, R"LUA(
            _G.__anom_seen = false
            ark.anomaly.on_event(function(cls, slot, dt)
                if cls == "TestAnomaly" and slot == 161 then
                    _G.__anom_seen = true
                    return false
                end
                return true
            end)
        )LUA", &lua_err));

        // Publishing AnomalyCustomDispatchEvent on TypedEventBus projects onto Lua cleanly.
        bool allow_original = true;
        host.module_registry().events().publish(
            AnomalyCustomDispatchEvent{"TestAnomaly", 161u, 0.016f, &allow_original});
        ARK_CHECK(!allow_original);

        host.shutdown();
    }

    fs::remove_all(tmp, ec);
}

void test_phased_boot_and_atrace_observability() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    // 1. Verify all generated manifests carry valid boot_phase (0/1/2) & monotonic dependency ordering
    size_t p0_cnt = 0, p1_cnt = 0, p2_cnt = 0;
    for (const ModuleManifest* m : manifests::kAllManifests) {
        ARK_CHECK(m != nullptr);
        ARK_CHECK(m->boot_phase <= 2u);
        if (m->boot_phase == 0u) ++p0_cnt;
        else if (m->boot_phase == 1u) ++p1_cnt;
        else ++p2_cnt;
        for (const std::string_view dep_id : m->depends_on) {
            const ModuleManifest* dep = manifests::find_module_manifest(dep_id);
            ARK_CHECK(dep != nullptr);
            if (dep) ARK_CHECK(dep->boot_phase <= m->boot_phase);
        }
    }
    ARK_CHECK(p0_cnt > 0 && p1_cnt > 0 && p2_cnt > 0);
    ARK_CHECK(p0_cnt + p1_cnt + p2_cnt == manifests::kAllManifests.size());

    struct RecordingTraceSink final : ITraceSink {
        std::mutex mu;
        std::vector<std::string> begins;
        size_t ends = 0;
        bool is_enabled() const noexcept override { return true; }
        void begin_section(const char* name) noexcept override {
            std::lock_guard lock(mu);
            begins.emplace_back(name ? name : "");
        }
        void end_section() noexcept override {
            std::lock_guard lock(mu);
            ++ends;
        }
        bool has(std::string_view label) {
            std::lock_guard lock(mu);
            return std::find(begins.begin(), begins.end(), label) != begins.end();
        }
    };

    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path tmp = fs::temp_directory_path() / ("ark_test_phased_boot_m12_7_" + std::to_string(stamp));
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);

    // 2. Synchronous phased boot captures complete balanced ATrace hierarchy & timing metrics
    {
        RecordingTraceSink sink;
        TraceMarker::ScopedSinkGuard guard(&sink);

        RuntimeHostConfig cfg;
        cfg.platform = "host-test";
        cfg.base_files_dir = (tmp / "sync").generic_string();
        cfg.auto_provision_builtin_manager = false;
        cfg.image = std::make_unique<DummyBinaryImage>();
        cfg.hook_backend = std::make_unique<WritableVTableHookBackend>();
        cfg.logger = std::make_unique<ConsoleLogger>();
        cfg.storage = std::make_unique<TempDirectoryStorage>(tmp / "sync");
        cfg.create_node_ops = [](const IBinaryImage&, ILogger*, const RttiResolver*) {
            return std::make_unique<MockNodeOps>();
        };

        RuntimeHost host;
        const auto s = host.start(std::move(cfg));
        ARK_CHECK(host.is_started() && s.error.empty());
        ARK_CHECK(!host.module_registry().has_pending_deferred_hooks());
        ARK_CHECK(s.boot_timings.phase0_modules == p0_cnt);
        ARK_CHECK(s.boot_timings.phase1_modules == p1_cnt);
        ARK_CHECK(s.boot_timings.phase2_modules == p2_cnt);
        ARK_CHECK(!s.boot_timings.phase1_deferred_to_gl_ready);
        ARK_CHECK(s.boot_timings.phase1_hooks_completed);
        ARK_CHECK(sink.has("ark.boot"));
        ARK_CHECK(sink.has("ark.boot.early_init"));
        ARK_CHECK(sink.has("ark.boot.binding_coverage"));
        ARK_CHECK(sink.has("ark.boot.module_init"));
        ARK_CHECK(sink.has("ark.boot.phase0_hooks"));
        ARK_CHECK(sink.has("ark.boot.phase1_hooks"));
        ARK_CHECK(sink.has("ark.boot.phase2_hooks"));
        ARK_CHECK(sink.has("ark.boot.script_host"));
        ARK_CHECK(sink.has("ark.boot.runtime_ready"));
        ARK_CHECK(sink.has("ark.boot.extensions"));
        ARK_CHECK(sink.has("ark.boot.initial_mods"));
        ARK_CHECK(sink.begins.size() == sink.ends);
        host.shutdown();
    }

    // 3. Boot-0 installs at start(). Boot-1 and Boot-2 wait for notify_gl_ready().
    {
        RecordingTraceSink sink;
        TraceMarker::ScopedSinkGuard guard(&sink);

        RuntimeHostConfig cfg;
        cfg.platform = "host-test";
        cfg.base_files_dir = (tmp / "deferred").generic_string();
        cfg.auto_provision_builtin_manager = false;
        cfg.defer_phase1_hooks_to_gl_ready = true;
        cfg.image = std::make_unique<DummyBinaryImage>();
        cfg.hook_backend = std::make_unique<WritableVTableHookBackend>();
        cfg.logger = std::make_unique<ConsoleLogger>();
        cfg.storage = std::make_unique<TempDirectoryStorage>(tmp / "deferred");
        cfg.create_node_ops = [](const IBinaryImage&, ILogger*, const RttiResolver*) {
            return std::make_unique<MockNodeOps>();
        };

        RuntimeHost host;
        const auto s = host.start(std::move(cfg));
        ARK_CHECK(host.is_started() && s.error.empty());
        ARK_CHECK(s.boot_timings.phase1_deferred_to_gl_ready);
        ARK_CHECK(!s.boot_timings.phase1_hooks_completed);
        ARK_CHECK(host.module_registry().has_pending_deferred_hooks());
        ARK_CHECK(sink.has("ark.boot.phase0_hooks"));
        ARK_CHECK(!sink.has("ark.boot.phase1_hooks"));
        ARK_CHECK(!sink.has("ark.boot.phase2_hooks"));

        host.notify_gl_ready();
        ARK_CHECK(!host.module_registry().has_pending_deferred_hooks());
        ARK_CHECK(host.summary().boot_timings.phase1_hooks_completed);
        ARK_CHECK(sink.has("ark.boot.gl_ready"));
        ARK_CHECK(sink.has("ark.boot.phase1_hooks"));
        ARK_CHECK(sink.has("ark.boot.phase2_hooks"));

        ARK_CHECK(sink.begins.size() == sink.ends);
        host.shutdown();
    }

    fs::remove_all(tmp, ec);
}

void test_network_sdk_overhaul_and_c_abi_ark_net() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    // 1. RFC 1918 LAN HTTP & dynamic URL validation + *.lowiro.com wall
    ARK_CHECK(NetService::is_valid_base_url("https://community.charts.example/api"));
    ARK_CHECK(NetService::is_valid_base_url("http://127.0.0.1:8080/api"));
    ARK_CHECK(NetService::is_valid_base_url("http://localhost:3000"));
    ARK_CHECK(NetService::is_valid_base_url("http://192.168.1.50:8080/api"));
    ARK_CHECK(NetService::is_valid_base_url("http://10.0.0.8:9000"));
    ARK_CHECK(NetService::is_valid_base_url("http://172.16.4.12:8000"));
    ARK_CHECK(!NetService::is_valid_base_url("http://172.32.0.1:8000"));
    ARK_CHECK(!NetService::is_valid_base_url("http://public.example.com/api"));
    ARK_CHECK(NetService::is_official_url("https://arcapi-v4.lowiro.com/latte/28"));
    ARK_CHECK(NetService::is_official_url("https://auth-v2.lowiro.com"));
    ARK_CHECK(!NetService::is_valid_dynamic_url("https://arcapi-v4.lowiro.com/latte/28"));
    ARK_CHECK(!NetService::is_valid_dynamic_url("https://auth-v2.lowiro.com"));
    ARK_CHECK(NetService::is_valid_dynamic_url("https://cdn.r2.community.example/bundles/abc.bin?sig=1"));
    ARK_CHECK(NetService::is_valid_dynamic_url("http://192.168.10.5:8080/bundle.zip"));
    ARK_CHECK(NetService::is_official_url("https://AUTH.LOWIRO.COM./"));
    ARK_CHECK(OnlineSyncIsolator::is_official_server_url("https://AUTH.LOWIRO.COM./"));
    ARK_CHECK(NetService::is_allowed_redirect("https://cdn.example.org/index", "https://assets.example.org/file"));
    ARK_CHECK(!NetService::is_allowed_redirect("https://cdn.example.org/index", "http://cdn.example.org/file"));
    ARK_CHECK(NetService::is_allowed_redirect("http://192.168.10.5:8080/bundle.zip", "http://192.168.10.6/bundle.zip"));
    ARK_CHECK(!NetService::is_valid_dynamic_url("https://arcapi-v3.lowiro.com/bundle.zip"));

    const fs::path tmp = fs::temp_directory_path() /
                         ("ark_net_overhaul_test_" +
                          std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);

    // 2. 7.3.1c auto-adaptation + custom headers + streaming download + SHA-256 verification + ArkNetAPI C-ABI
    {
        MainThreadDispatcher main_thread;
        ModBus bus;
        std::string captured_auth;
        std::string captured_ver;
        size_t captured_download_limit = 0;
        constexpr size_t kExpectedDownloadLimit = 128u << 20;
        static_assert(NetService::download_limit(0) == kExpectedDownloadLimit);
        static_assert(NetService::download_limit(kExpectedDownloadLimit + 1) == kExpectedDownloadLimit);
        static_assert(NetService::download_limit(1024) == 1024);

        const std::string payload = "ARK_COMMUNITY_BUNDLE_DATA_0123456789";
        const std::string expected_hex = crypto::sha256_hex(payload.data(), payload.size());

        NetTransport transport = [&](const std::string& url, const NetRequest& req) -> NetResponse {
            for (const auto& [k, v] : req.headers) {
                if (k == "Authorization") captured_auth = v;
                if (k == "AppVersion") captured_ver = v;
            }
            NetResponse resp{};
            resp.status = 200;
            resp.final_url = url + "?resolved=1";
            resp.headers.emplace_back("X-Served-By", "community-cdn");
            if (url.ends_with("/oversized.bin")) {
                resp.body = payload;
            } else if (!req.download_path.empty()) {
                captured_download_limit = req.max_body_bytes;
                std::error_code dec;
                fs::create_directories(fs::path(req.download_path).parent_path(), dec);
                std::ofstream ofs(req.download_path, std::ios::binary);
                ofs.write(payload.data(), static_cast<std::streamsize>(payload.size()));
                ofs.close();
                if (req.on_progress) {
                    req.on_progress(payload.size() / 2, static_cast<int64_t>(payload.size()));
                    req.on_progress(payload.size(), static_cast<int64_t>(payload.size()));
                }
                resp.downloaded_path = req.download_path;
                resp.bytes_received = payload.size();
                resp.sha256 = expected_hex;
            } else {
                resp.body = R"({"ok":true})";
                resp.bytes_received = resp.body.size();
            }
            return resp;
        };

        NetService net((tmp / "net.cfg").generic_string(), transport, &main_thread);
        net.set_game_version("7.3.1c");
        net.set_allowed_download_roots({tmp.generic_string()});
        ARK_CHECK(net.export_to_mod_bus(bus));

        // Import C-ABI ArkNetAPI v1.0 directly via ModBus
        ArkModApiExport exp{};
        ARK_CHECK(bus.import_native_api(ARK_NET_API_MOD_ID, ARK_NET_API_NAME, ARK_NET_API_VERSION, &exp));
        const auto* api = static_cast<const ArkNetAPI*>(exp.api_table);
        ARK_CHECK(api != nullptr);
        ARK_CHECK(api->api_version == ARK_NET_API_VERSION);
        ARK_CHECK(api->struct_size == sizeof(ArkNetAPI));
        ARK_CHECK(api->is_official_url("https://arcapi-v4.lowiro.com/latte/28"));
        ARK_CHECK(!api->is_official_url("https://community.charts.example/api"));

        // Configure community server via C-ABI (empty from_* -> auto-adapts to 7.3.1c arcapi-v4 + auth-v2!)
        ArkNetCommunityProfile cp{};
        std::snprintf(cp.id, sizeof(cp.id), "%s", "comm.v4");
        std::snprintf(cp.name, sizeof(cp.name), "%s", "Community 7.3.1c");
        std::snprintf(cp.api_origin, sizeof(cp.api_origin), "%s", "http://192.168.1.50:8080/api");
        std::snprintf(cp.auth_origin, sizeof(cp.auth_origin), "%s", "http://192.168.1.50:8080/auth");
        cp.allow_mod_endpoints = 1;
        cp.allow_custom_song_scores = 1;
        char err_buf[256]{};
        ARK_CHECK(api->configure_community_server("native.comm", &cp, true, err_buf, sizeof(err_buf)));
        ARK_CHECK(api->get_mode() == ARK_NET_MODE_COMMUNITY);

        // Verify 7.3.1c arcapi-v4, future versioned hosts, and auth-v2/auth-v3 URLs automatically
        // rewrite to the community server while stripping rotating `/<codename>/<digits>` API suffixes.
        const auto rw_api = net.rewrite_url_if_routed("https://arcapi-v4.lowiro.com/latte/28/score/song");
        ARK_CHECK(rw_api.has_value() && *rw_api == "http://192.168.1.50:8080/api/score/song");
        const auto rw_api_731c = net.rewrite_url_if_routed(
            "https://arcapi-v4.lowiro.com/concentrateavailable/43/game/info");
        ARK_CHECK(rw_api_731c.has_value() && *rw_api_731c == "http://192.168.1.50:8080/api/game/info");
        const auto rw_api_v5 = net.rewrite_url_if_routed(
            "https://arcapi-v5.lowiro.com/futureprefix/99/serve/download/me/song?url=false");
        ARK_CHECK(rw_api_v5.has_value() &&
                  *rw_api_v5 == "http://192.168.1.50:8080/api/serve/download/me/song?url=false");
        const auto rw_api_bare = net.rewrite_url_if_routed("https://arcapi-v4.lowiro.com/score/song");
        ARK_CHECK(rw_api_bare.has_value() && *rw_api_bare == "http://192.168.1.50:8080/api/score/song");
        // Non-rotating REST business routes must NOT be blindly truncated by `/<seg>/<num>` stripping.
        const auto rw_rest_user = net.rewrite_url_if_routed("https://arcapi-v4.lowiro.com/user/123/profile");
        ARK_CHECK(rw_rest_user.has_value() && *rw_rest_user == "http://192.168.1.50:8080/api/user/123/profile");
        const auto rw_rest_pack = net.rewrite_url_if_routed("https://arcapi-v4.lowiro.com/pack/10");
        ARK_CHECK(rw_rest_pack.has_value() && *rw_rest_pack == "http://192.168.1.50:8080/api/pack/10");
        const auto rw_rest_score = net.rewrite_url_if_routed("https://arcapi-v4.lowiro.com/score/42/detail");
        ARK_CHECK(rw_rest_score.has_value() && *rw_rest_score == "http://192.168.1.50:8080/api/score/42/detail");
        const auto rw_auth = net.rewrite_url_if_routed("https://auth-v2.lowiro.com/oauth/token");
        ARK_CHECK(rw_auth.has_value() && *rw_auth == "http://192.168.1.50:8080/auth/oauth/token");
        const auto rw_auth_v3 = net.rewrite_url_if_routed("https://auth-v3.lowiro.com/auth/login");
        ARK_CHECK(rw_auth_v3.has_value() && *rw_auth_v3 == "http://192.168.1.50:8080/auth/auth/login");

        // BindingProfile Schema v3.1 drives exact official origins & prefix (future 8.x+ without Build-ID hardcodes)
        {
            NetService net_prof((tmp / "net_prof.cfg").generic_string(), transport, &main_thread);
            core::BindingProfile prof8;
            prof8.schema_version = 3;
            prof8.game_version = "8.0.0";
            prof8.network_environment = core::BindingNetworkEnvironment{
                "https://arcapi-v5.lowiro.com",
                "https://auth-v3.lowiro.com",
                "/nextgen/55",
                {"future_8x"},
            };
            net_prof.configure_from_binding_profile(prof8);
            CommunityServerProfile comm8;
            comm8.id = "comm.v8";
            comm8.api_origin = "http://127.0.0.1:8081/api";
            comm8.auth_origin = "http://127.0.0.1:8081/auth";
            std::string perr;
            ARK_CHECK(net_prof.configure_community_server("native.comm8", comm8, true, perr));
            const auto rw8_match = net_prof.rewrite_url_if_routed(
                "https://arcapi-v5.lowiro.com/nextgen/55/score/song");
            ARK_CHECK(rw8_match.has_value() && *rw8_match == "http://127.0.0.1:8081/api/score/song");
            const auto rw8_other = net_prof.rewrite_url_if_routed(
                "https://arcapi-v5.lowiro.com/customword/77/score/song");
            ARK_CHECK(rw8_other.has_value() && *rw8_other == "http://127.0.0.1:8081/api/customword/77/score/song");
            const auto rw8_user = net_prof.rewrite_url_if_routed(
                "https://arcapi-v5.lowiro.com/user/123/profile");
            ARK_CHECK(rw8_user.has_value() && *rw8_user == "http://127.0.0.1:8081/api/user/123/profile");
            const auto rw8_auth = net_prof.rewrite_url_if_routed("https://auth-v3.lowiro.com/oauth/token");
            ARK_CHECK(rw8_auth.has_value() && *rw8_auth == "http://127.0.0.1:8081/auth/oauth/token");

            // set_game_version("8.0.0") without profile metadata must stay on V4/V2, never regress to 6.x
            NetService net_v8((tmp / "net_v8.cfg").generic_string(), transport, &main_thread);
            net_v8.set_game_version("8.0.0");
            ARK_CHECK(net_v8.configure_community_server("native.v8", comm8, true, perr));
            const auto prof_snap = net_v8.community_server_profile();
            ARK_CHECK(prof_snap.has_value() &&
                      prof_snap->from_api_origin == CommunityServerProfile::kDefaultOfficialApiOriginV4 &&
                      prof_snap->from_auth_origin == CommunityServerProfile::kDefaultOfficialAuthOriginV2);
        }

        ArkNetServerInfo sinfo{};
        ARK_CHECK(api->get_server_info(&sinfo));
        ARK_CHECK(sinfo.mode == ARK_NET_MODE_COMMUNITY && sinfo.is_official == 0 && sinfo.has_community_profile == 1);

        // Register custom backend route via C-ABI
        ARK_CHECK(api->register_backend_route(
            "native.comm", "https://cdn-origin.lowiro.com", "https://cdn.community.example", err_buf, sizeof(err_buf)));

        // Submit C-ABI dynamic URL request with custom headers + streaming disk download + progress + SHA-256
        struct CbState {
            std::atomic<bool> done{false};
            int32_t status = 0;
            uint64_t last_rx = 0;
            int progress_calls = 0;
            std::string downloaded;
            std::string sha;
            std::string served_by;
        } state;

        const fs::path dl_path = tmp / "bundle_ok.bin";
        const std::string dl_str = dl_path.generic_string();
        ArkNetHeader hdrs[2] = {
            {"Authorization", "Bearer test-token-123"},
            {"AppVersion", "7.3.1c"},
        };
        ArkNetRequestSpec spec{};
        spec.url = "https://cdn.community.example/packs/pack01.bin";
        spec.method = "GET";
        spec.headers = hdrs;
        spec.header_count = 2;
        spec.follow_redirects = 1;
        spec.max_redirects = 5;
        spec.download_path = dl_str.c_str();
        spec.expected_sha256 = expected_hex.c_str();

        const uint64_t req_id = api->request(
            "native.comm", &spec,
            [](const ArkNetResponseView* r, void* ud) {
                auto* st = static_cast<CbState*>(ud);
                st->status = r->status;
                if (r->downloaded_path) st->downloaded = r->downloaded_path;
                if (r->sha256) st->sha = r->sha256;
                for (uint32_t i = 0; i < r->header_count; ++i) {
                    if (std::string_view(r->headers[i].name) == "X-Served-By") {
                        st->served_by = r->headers[i].value;
                    }
                }
                st->done.store(true);
            },
            [](uint64_t, uint64_t rx, int64_t, void* ud) {
                auto* st = static_cast<CbState*>(ud);
                st->last_rx = rx;
                ++st->progress_calls;
            },
            &state, err_buf, sizeof(err_buf));
        ARK_CHECK(req_id != 0);

        for (int i = 0; i < 200 && !state.done.load(); ++i) {
            main_thread.drain();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        ARK_CHECK(state.done.load());
        ARK_CHECK(state.status == 200);
        ARK_CHECK(captured_auth == "Bearer test-token-123");
        ARK_CHECK(captured_ver == "7.3.1c");
        ARK_CHECK(captured_download_limit == kExpectedDownloadLimit);
        ARK_CHECK(state.served_by == "community-cdn");
        ARK_CHECK(state.downloaded == dl_str);
        ARK_CHECK(state.sha == expected_hex);
        ARK_CHECK(state.progress_calls >= 1 && state.last_rx == payload.size());
        ARK_CHECK(fs::is_regular_file(dl_path, ec));

        const auto oversized_path = tmp / "oversized.bin";
        NetRequest oversized_req{};
        oversized_req.url = "https://cdn.community.example/oversized.bin";
        oversized_req.download_path = oversized_path.generic_string();
        oversized_req.max_body_bytes = payload.size() - 1;
        std::optional<NetResponse> oversized_resp;
        std::string oversized_error;
        ARK_CHECK(net.submit("native.comm", std::move(oversized_req), oversized_error,
                             [&](uint64_t, const NetResponse& response) { oversized_resp = response; }) != 0);
        for (int i = 0; i < 200 && !oversized_resp; ++i) {
            main_thread.drain();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        ARK_CHECK(oversized_resp);
        ARK_CHECK(oversized_resp->error == "HTTP download exceeds size limit");
        ARK_CHECK(oversized_resp->downloaded_path.empty() && !fs::exists(oversized_path));

        // Verify SHA-256 mismatch rejects download fail-closed
        const fs::path bad_dl = tmp / "bundle_bad.bin";
        const std::string bad_dl_str = bad_dl.generic_string();
        std::atomic<bool> bad_done{false};
        std::string bad_err;
        NetRequest bad_req{};
        bad_req.url = "https://cdn.community.example/packs/corrupt.bin";
        bad_req.download_path = bad_dl_str;
        bad_req.expected_sha256 = "0000000000000000000000000000000000000000000000000000000000000000";
        std::string sub_err;
        ARK_CHECK(net.submit(
            "native.comm", bad_req, sub_err,
            [&](uint64_t, const NetResponse& r) {
                bad_err = r.error;
                bad_done.store(true);
            }) != 0);
        for (int i = 0; i < 200 && !bad_done.load(); ++i) {
            main_thread.drain();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        ARK_CHECK(bad_done.load() && bad_err.find("SHA-256") != std::string::npos);

        // Verify Lua ark.net.request / ark.net.download / ark.net.server_info integration
        ark::tests::TestLuaBindings sb{};
        sb.net = &net;
        ark::tests::TestLuaHost lua(sb);
        lua.set_mod_capabilities("lua.comm", ARK_CAP_NET_ROUTE | ARK_CAP_COMMUNITY_SERVER);
        const std::string lua_dl = (tmp / "lua_dl.bin").generic_string();
        std::string lua_err;
        ARK_CHECK(lua.execute_script("lua.comm", 0,
            "local si = ark.net.server_info()\n"
            "assert(si.is_official == false and si.mode == 'community')\n"
            "_G.dl_ok = false\n"
            "local id, err = ark.net.download({\n"
            "  url = 'https://cdn.community.example/lua_bundle.bin',\n"
            "  download_path = '" + lua_dl + "',\n"
            "  headers = { Authorization = 'Bearer lua-tok' }\n"
            "}, function(resp) _G.dl_ok = (resp.status == 200 and resp.bytes_received > 0) end,\n"
            "   function(rx, tot) _G.dl_rx = rx end)\n"
            "assert(id ~= nil, tostring(err))\n",
            &lua_err));
        for (int i = 0; i < 200; ++i) {
            main_thread.drain();
            auto r = lua.eval_repl("lua.comm", "tostring(dl_ok)");
            if (r.ok && r.result == "true") break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        auto dl_res = lua.eval_repl("lua.comm", "tostring(dl_ok) .. ':' .. tostring(dl_rx)");
        ARK_CHECK(dl_res.ok && dl_res.result == ("true:" + std::to_string(payload.size())));

        api->unregister_mod("native.comm");
        net.unexport_from_mod_bus();
    }

    fs::remove_all(tmp, ec);
}

void test_scoped_vfs_dynamic_settings_forms_files_and_lifecycle() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    const fs::path tmp = fs::temp_directory_path() /
                         ("ark_sdk_closure_test_" +
                          std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp / "dir_a", ec);
    fs::create_directories(tmp / "dir_b", ec);
    {
        std::ofstream(tmp / "dir_a" / "song.aff") << "AudioOffset:0\n";
        std::ofstream(tmp / "dir_b" / "song.aff") << "AudioOffset:42\n";
    }

    // 1. Verify all 3 embedded BindingProfiles carry verified StartScene + TextureCache symbols & alloc sizes
    {
        const auto& profiles = BindingProfileLoader::load_embedded_profiles(
            &bindings::arcaea_embedded_profile_source());
        size_t checked = 0;
        for (const auto& p : profiles) {
            if (p.profile_id == "android-arm64-74c3213a" ||
                p.profile_id == "android-arm64-831159a0" ||
                p.profile_id == "android-arm64-bddf7389") {
                ARK_CHECK(p.symbols.count("StartScene::StartScene") == 1u);
                ARK_CHECK(p.symbols.count("cocos2d::TextureCache::removeUnusedTextures") == 1u);
                const size_t alloc_sz = p.struct_offset("CustomSceneFactorySignatures.StartSceneAllocSize", 0u);
                if (p.profile_id == "android-arm64-74c3213a") {
                    ARK_CHECK(alloc_sz == 1024u);
                } else {
                    ARK_CHECK(alloc_sz == 1056u);
                }
                ++checked;
            }
        }
        ARK_CHECK(checked == 3u);
    }

    // 2. Full RuntimeHost verification for VFS v1.1, Settings v1.3 + Submenus, Forms v1.1, Jailed Files & Lifecycle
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
        const auto summary = host.start(std::move(cfg));
        ARK_CHECK(host.is_started() && summary.error.empty());

        ArkLoader& loader = *host.loader();
        auto& bus = loader.mod_bus();
        auto& vfs = loader.vfs();

        // 2a. ArkHostVfsAPI v1.1 scoped directory mount + single directory unmount
        ArkModApiExport vfs_exp{};
        ARK_CHECK(bus.import_native_api(ARK_HOST_VFS_API_MOD_ID, ARK_HOST_VFS_API_NAME, ARK_HOST_VFS_API_VERSION, &vfs_exp));
        const auto* vfs_api = static_cast<const ArkHostVfsAPI*>(vfs_exp.api_table);
        ARK_CHECK(vfs_api && vfs_api->api_version == ARK_HOST_VFS_API_VERSION &&
                  vfs_api->struct_size == sizeof(ArkHostVfsAPI));

        const ArkModContext* ctx_vfs = loader.issue_test_mod_context("mod.vfs_test", ARK_CAP_VFS_OVERLAY);
        ARK_CHECK(ctx_vfs != nullptr);
        ARK_CHECK(vfs_api->mount_directory_scoped(ctx_vfs, "srv_a", 10, "songs/custom_a", (tmp / "dir_a").generic_string().c_str()));
        ARK_CHECK(vfs_api->mount_directory_scoped(ctx_vfs, "srv_b", 10, "songs/custom_b", (tmp / "dir_b").generic_string().c_str()));
        ARK_CHECK(vfs.resolve("songs/custom_a/song.aff").has_value());
        ARK_CHECK(vfs.resolve("songs/custom_b/song.aff").has_value());
        vfs_api->unmount_scoped(ctx_vfs, "srv_a");
        ARK_CHECK(!vfs.resolve("songs/custom_a/song.aff").has_value());
        ARK_CHECK(vfs.resolve("songs/custom_b/song.aff").has_value());
        vfs_api->unmount_mod(ctx_vfs);
        ARK_CHECK(!vfs.resolve("songs/custom_b/song.aff").has_value());

        // Also test direct unmount_directory
        ARK_CHECK(vfs_api->mount_directory(ctx_vfs, 10, "songs/direct", (tmp / "dir_a").generic_string().c_str()));
        ARK_CHECK(vfs.resolve("songs/direct/song.aff").has_value());
        ARK_CHECK(vfs_api->unmount_directory(ctx_vfs, "songs/direct"));
        ARK_CHECK(!vfs.resolve("songs/direct/song.aff").has_value());
        loader.revoke_mod_context(ctx_vfs);

        // 2b. ArkRuntimeServicesAPI v1.3: dynamic settings, TextInput, Submenu, and lifecycle APIs
        ArkModApiExport rs_exp{};
        ARK_CHECK(bus.import_native_api(ARK_RUNTIME_SERVICES_API_MOD_ID, ARK_RUNTIME_SERVICES_API_NAME,
                                        ARK_RUNTIME_SERVICES_API_VERSION, &rs_exp));
        const auto* rs_api = static_cast<const ArkRuntimeServicesAPI*>(rs_exp.api_table);
        ARK_CHECK(rs_api && rs_api->api_version == ARK_RUNTIME_SERVICES_API_VERSION &&
                  rs_api->struct_size == sizeof(ArkRuntimeServicesAPI));

        ARK_CHECK(rs_api->settings_mod_register_category("mod.cfg_demo", "servers", "Servers", 10));
        ARK_CHECK(rs_api->settings_mod_register_text(
            "mod.cfg_demo", "api_url", "servers", "API URL", "Community endpoint",
            "https://default.example", "Enter URL", true, "", nullptr, nullptr));
        ARK_CHECK(rs_api->settings_mod_register_submenu(
            "mod.cfg_demo", "sub_adv", "servers", "Advanced", "Open submenu",
            "adv_page", "Open", "", nullptr, nullptr));
        ARK_CHECK(rs_api->settings_mod_register_slider(
            "mod.cfg_demo", "timeout_s", "servers", "Timeout", "Seconds",
            5.0f, 120.0f, 30.0f, "adv_page", nullptr, nullptr));

        auto* settings = host.module_registry().service<ISettingsPort>();
        ARK_CHECK(settings != nullptr);
        ARK_CHECK(settings->get_mod_text("mod.cfg_demo", "api_url") == std::optional<std::string>("https://default.example"));
        ARK_CHECK(settings->set_mod_text("mod.cfg_demo", "api_url", "https://updated.example"));
        ARK_CHECK(settings->get_mod_text("mod.cfg_demo", "api_url") == std::optional<std::string>("https://updated.example"));
        ARK_CHECK(settings->mod_item_snapshots_in_submenu("mod.cfg_demo", "servers", "").size() == 2u);
        ARK_CHECK(settings->mod_item_snapshots_in_submenu("mod.cfg_demo", "servers", "adv_page").size() == 1u);

        // Persist and reload TextInput values in settings.cfg
        auto* settings_reg = host.module_registry().service<SettingsRegistry>();
        ARK_CHECK(settings_reg != nullptr);
        const std::string cfg_file = (tmp / "settings_text_test.cfg").generic_string();
        ARK_CHECK(settings_reg->save_to_file(cfg_file));
        {
            SettingsRegistry reloaded;
            ARK_CHECK(reloaded.load_from_file(cfg_file));
            SettingItemSpec sp{};
            sp.id = "api_url";
            sp.owner_mod_id = "mod.cfg_demo";
            sp.target = SettingTarget::ModConfig;
            sp.category = "servers";
            sp.title = "API URL";
            sp.type = SettingControlType::TextInput;
            sp.default_text = "https://default.example";
            ARK_CHECK(reloaded.register_mod_item(std::move(sp)));
            ARK_CHECK(reloaded.get_mod_text("mod.cfg_demo", "api_url") == std::optional<std::string>("https://updated.example"));
        }

        // SettingsUiInjector 2-level submenu navigation
        auto* inj = host.module_registry().service<SettingsUiInjector>();
        auto* ui = host.module_registry().service<IUiBridgePort>();
        ARK_CHECK(inj && ui);
        MockNode fake_scene_node{};
        const ArkNodeHandle fake_root = ui->register_scene_root(&fake_scene_node, "SettingsLayerV2");
        ARK_CHECK(inj->open_mod_config("mod.cfg_demo", fake_root, "Cfg Demo"));
        ARK_CHECK(inj->current_submenu().empty());
        ARK_CHECK(inj->open_submenu("adv_page", "Advanced"));
        ARK_CHECK(inj->current_submenu() == "adv_page");
        ARK_CHECK(inj->go_back());
        ARK_CHECK(inj->current_submenu().empty());
        inj->close_modal();

        // Dynamic remove & clear via C-ABI
        ARK_CHECK(rs_api->settings_mod_remove_item("mod.cfg_demo", "timeout_s"));
        ARK_CHECK(rs_api->settings_mod_clear_items("mod.cfg_demo", "servers", "") == 2u);

        // Lifecycle C-ABI v1.3: purge caches works, return_to_start degrades cleanly to false when unbound
        ARK_CHECK(rs_api->lifecycle_purge_caches());
        ARK_CHECK(!rs_api->lifecycle_return_to_start_scene());
        (void)rs_api->catalog_reload();

        // 2c. ArkPlatformBridgeAPI v1.1 multi-field form + Lua ark.platform.show_form + jailed ark.storage files
        ArkModApiExport pb_exp{};
        ARK_CHECK(bus.import_native_api(ARK_PLATFORM_BRIDGE_API_MOD_ID, ARK_PLATFORM_BRIDGE_API_NAME,
                                        ARK_PLATFORM_BRIDGE_API_VERSION, &pb_exp));
        const auto* pb_api = static_cast<const ArkPlatformBridgeAPI*>(pb_exp.api_table);
        ARK_CHECK(pb_api && pb_api->api_version == ARK_PLATFORM_BRIDGE_API_VERSION &&
                  pb_api->struct_size == sizeof(ArkPlatformBridgeAPI));

        auto* pb = host.module_registry().service<PlatformBridgeService>();
        ARK_CHECK(pb != nullptr);
        uint64_t last_form_req_id = 0;
        std::string last_form_fields_json;
        PlatformBridgeService::JniDispatch mock_jni{};
        mock_jni.show_form = [&](uint64_t req_id, const std::string&, const std::string&,
                                 const std::string& fields_json, const std::string&, const std::string&) {
            last_form_req_id = req_id;
            last_form_fields_json = fields_json;
        };
        pb->bind_jni_dispatch(std::move(mock_jni));

        // C-ABI show_form test
        bool capi_form_ok = false;
        std::string capi_form_text;
        ArkFormFieldSpec cfields[2]{
            {"api_url", "API URL", "https://...", "https://api.example", 0, {0, 0, 0}},
            {"cdn_url", "CDN URL", "https://...", "https://cdn.example", 0, {0, 0, 0}},
        };
        std::pair<bool*, std::string*> cb_ud{&capi_form_ok, &capi_form_text};
        const uint64_t cf_id = pb_api->show_form(
            "native.form", "Server Setup", "Enter endpoints", cfields, 2, "Save", "Cancel",
            [](uint64_t, int32_t accepted, const char* text, void* ud) {
                auto* pair = static_cast<std::pair<bool*, std::string*>*>(ud);
                *pair->first = (accepted != 0);
                if (text) *pair->second = text;
            },
            &cb_ud);
        ARK_CHECK(cf_id != 0 && last_form_req_id == cf_id);
        ARK_CHECK(last_form_fields_json.find("api_url") != std::string::npos);
        pb->post_dialog_result(cf_id, true, R"({"api_url":"https://a.test","cdn_url":"https://c.test"})");
        pb->drain_on_main_thread();
        ARK_CHECK(capi_form_ok && capi_form_text.find("https://a.test") != std::string::npos);

        // Lua integration: ark.platform.show_form, ark.storage file jail, ark.mod_settings dynamic ops, ark.scenes lifecycle
        host.lua_host()->set_mod_capabilities(
            "lua.bundle_mod", ARK_CAP_PLATFORM_UI | ARK_CAP_FILE_IMPORT | ARK_CAP_VFS_OVERLAY);
        std::string lua_err;
        ARK_CHECK(host.lua_host()->execute_script("lua.bundle_mod", 0, R"LUA(
            -- Jailed per-mod file management
            local d = ark.storage.data_dir()
            assert(type(d) == "string" and #d > 0)
            local ok, err = ark.storage.write_file("packs/test.txt", "hello-community-bundle")
            assert(ok, tostring(err))
            local content, rerr = ark.storage.read_file("packs/test.txt")
            assert(content == "hello-community-bundle", tostring(rerr))
            local st = ark.storage.dir_stats("packs")
            assert(st and st.file_count == 1 and st.total_bytes == 22)
            local lst = ark.storage.list_files("packs")
            assert(#lst == 1 and lst[1].path == "packs/test.txt")
            -- Path traversal and executable (.so / ELF) MUST be rejected
            local bad1 = ark.storage.write_file("../escape.txt", "nope")
            assert(bad1 == false)
            local bad2 = ark.storage.write_file("evil.so", string.char(127, 69, 76, 70) .. "xxxx")
            assert(bad2 == false)
            -- ark.platform.sha256_file allowed inside mod private data_dir
            local hex, herr = ark.platform.sha256_file(d .. "/packs/test.txt")
            assert(type(hex) == "string" and #hex == 64, tostring(herr))
            assert(ark.storage.delete_file("packs/test.txt") == true)
            assert(ark.storage.clear_dir("") == true)

            -- Multi-field native form via Lua
            _G.form_api = nil
            local fid = ark.platform.show_form({
                title = "Add Server",
                message = "Configure 3 URLs",
                fields = {
                    { key = "api", label = "API", initial = "https://api.example" },
                    { key = "cdn", label = "CDN", initial = "https://cdn.example" },
                    { key = "auth", label = "Auth", initial = "https://auth.example" },
                }
            }, function(accepted, vals)
                if accepted and type(vals) == "table" then
                    _G.form_api = vals.api .. "|" .. vals.cdn .. "|" .. vals.auth
                end
            end)
            assert(type(fid) == "number" and fid > 0)

            -- Dynamic unified settings controls
            assert(ark.settings.add_category("srv", "Servers", 1))
            assert(ark.settings.add_text("info", "srv", "Status", "Connected", "Online"))
            assert(ark.settings.add_text_input("url", "srv", "Endpoint", "URL", "https://a.test"))
            assert(ark.settings.add_submenu("sub", "srv", "Details", "", "sub1"))
            assert(ark.settings.update_item({ id = "info", title = "Status2", text = "Synced" }))
            assert(ark.settings.get_text("url") == "https://a.test")
            assert(ark.settings.set_text("url", "https://b.test"))
            assert(ark.settings.get_text("url") == "https://b.test")
            assert(ark.settings.clear_items("srv") == 3)

            -- Lifecycle Lua APIs
            assert(ark.scenes.purge_caches() == true)
            assert(ark.scenes.return_to_start(true) == false)
        )LUA", &lua_err));

        pb->post_dialog_result(last_form_req_id, true,
                               R"({"api":"https://api.ok","cdn":"https://cdn.ok","auth":"https://auth.ok"})");
        pb->drain_on_main_thread();
        auto f_res = host.lua_host()->eval_repl("lua.bundle_mod", "form_api");
        ARK_CHECK(f_res.ok && f_res.result == "https://api.ok|https://cdn.ok|https://auth.ok");

        host.shutdown();
    }

    fs::remove_all(tmp, ec);
}

template <bool Mounted>
static bool init_safe_mode_vfs_fixture(const ArkModContext* ctx, const ArkHostAPI* host, const ArkModMetadata** out) {
    static const ArkModMetadata meta{"ark.boot_vfs", "Boot VFS", "1.0.0", ARK_CAP_VFS_OVERLAY, 0};
    *out = &meta;
    if constexpr (Mounted) {
        ArkModApiExport vfs_exp{};
        if (!host->import_mod_api(ARK_HOST_VFS_API_MOD_ID, ARK_HOST_VFS_API_NAME,
                                  ARK_HOST_VFS_API_VERSION, &vfs_exp)) {
            return false;
        }
        const auto* vfs = static_cast<const ArkHostVfsAPI*>(vfs_exp.api_table);
        if (!vfs || !vfs->mount_file ||
            !vfs->mount_file(ctx, std::numeric_limits<int32_t>::min(),
                             "audio/bgm_title.ogg", "/external/audio/bgm_title.ogg")) {
            return false;
        }
    }
    return true;
}

void test_first_party_extension_boot_guard_and_safe_mode_lifecycle() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    const fs::path tmp = fs::temp_directory_path() / "ark_test_ext_boot_guard_safe_mode";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp / "mods" / "user.hello", ec);
    fs::create_directories(tmp / "cache", ec);

    {
        std::ofstream(tmp / "mods" / "user.hello" / "mod.json") << R"({
            "manifest_version": 2,
            "id": "user.hello",
            "name": "User Hello",
            "version": "1.0.0",
            "loader_api": "^1.2.0",
            "type": "VIS",
            "sandbox": false,
            "entry_script": "main.lua"
        })";
        std::ofstream(tmp / "mods" / "user.hello" / "main.lua") << "USER_HELLO_LOADED = true\n";
    }

    auto make_ext_manifest = [](std::string id,
                                std::vector<std::string> deps,
                                std::vector<std::string> caps,
                                bool safe_mode_required = false,
                                int32_t priority = 0) {
        ModManifest m{};
        m.manifest_version = 3;
        m.id = std::move(id);
        m.name = m.id;
        m.version = SemVer{1, 0, 0};
        m.loader_api = "^1.2.0";
        m.loader_api_range = SemVerRange::parse(m.loader_api);
        m.abi_min = "2.0";
        m.abi_min_packed = ARK_API_VERSION_PACKED;
        m.entry_script = "libstub.so";
        m.provided_capabilities = std::move(caps);
        m.safe_mode_required = safe_mode_required;
        m.capabilities = (m.id == "ark.boot_vfs") ? ARK_CAP_VFS_OVERLAY : ARK_CAP_NONE;
        m.priority = priority;
        for (const auto& d : deps) {
            m.dependencies.push_back(ModDependency{d, SemVer{0, 0, 0}});
        }
        return m;
    };

    static const ArkModMetadata kModesMeta{"ark.modes", "Modes", "1.0.0", ARK_CAP_NONE, 0};
    static const ArkModMetadata kReplayMeta{"ark.replay", "Replay", "1.0.0", ARK_CAP_NONE, 0};
    static const ArkModMetadata kWorldMeta{"ark.world", "World", "1.0.0", ARK_CAP_NONE, 0};
    static const ArkModMetadata kBootDepMeta{"ark.boot_dep", "Boot Dep", "1.0.0", ARK_CAP_NONE, 0};

    auto stub_min_abi = +[]() -> uint32_t { return ARK_API_VERSION_PACKED; };
    auto stub_shutdown = +[]() {};
    auto init_modes = +[](const ArkModContext*, const ArkHostAPI*, const ArkModMetadata** out) -> bool {
        *out = &kModesMeta;
        return true;
    };
    auto init_replay = +[](const ArkModContext*, const ArkHostAPI*, const ArkModMetadata** out) -> bool {
        *out = &kReplayMeta;
        return true;
    };
    auto init_world = +[](const ArkModContext*, const ArkHostAPI*, const ArkModMetadata** out) -> bool {
        *out = &kWorldMeta;
        return true;
    };
    auto init_boot_dep = +[](const ArkModContext*, const ArkHostAPI*, const ArkModMetadata** out) -> bool {
        *out = &kBootDepMeta;
        return true;
    };

    class SafeModeInlineCapableBackend final : public IHookBackend {
    public:
        bool supports_strategy(HookStrategy s) const noexcept override {
            return s == HookStrategy::VTableSlot || s == HookStrategy::InlineCode;
        }
        ark::core::HookHandle hook_vtable_slot(void** slot, void* detour) override {
            return inner_.hook_vtable_slot(slot, detour);
        }
        ark::core::HookHandle hook_inline(void* target, void*) override {
            ark::core::HookHandle h{};
            h.id = next_inline_id_++;
            h.strategy = HookStrategy::InlineCode;
            h.original_fn = target;
            return h;
        }
        bool unhook(const ark::core::HookHandle& handle) override {
            return handle.strategy == HookStrategy::InlineCode ? true : inner_.unhook(handle);
        }
    private:
        WritableVTableHookBackend inner_;
        uint64_t next_inline_id_ = 9000;
    };

    auto make_host_cfg = [&](std::vector<std::string>& opened_ids,
                             std::string& observed_breadcrumb_during_world_open, bool mounted = false) {
        RuntimeHostConfig cfg;
        cfg.platform = "host-test";
        cfg.base_files_dir = tmp.generic_string();
        cfg.auto_provision_builtin_manager = false;
        cfg.image = std::make_unique<DummyBinaryImage>();
        cfg.hook_backend = std::make_unique<SafeModeInlineCapableBackend>();
        cfg.logger = std::make_unique<ConsoleLogger>();
        cfg.storage = std::make_unique<TempDirectoryStorage>(tmp);
        cfg.create_node_ops = [](const IBinaryImage&, ILogger*, const RttiResolver*) {
            return std::make_unique<MockNodeOps>();
        };
        // Intentionally register ark.replay before ark.modes to exercise topological ordering.
        cfg.first_party_extensions = {
            make_ext_manifest("ark.replay", {"ark.modes"}, {"replay_recorder"}),
            make_ext_manifest("ark.modes", {}, {"composable_modifiers"}),
            make_ext_manifest("ark.world", {}, {"world"}),
            make_ext_manifest("ark.boot_dep", {"ark.boot_vfs"}, {"boot_dep"}, true, -10000),
            make_ext_manifest("ark.boot_vfs", {}, {"boot_vfs"}, true,
                              std::numeric_limits<int32_t>::min()),
        };
        cfg.open_first_party_extension = [&, mounted](const ModManifest& m,
                                             LoadedFirstPartyExtension& out,
                                             std::string& err) -> bool {
            opened_ids.push_back(m.id);
            if (m.id == "ark.world") {
                char report[256]{};
                const size_t n = CrashBreadcrumb::format_crash_report(11, report, sizeof(report));
                observed_breadcrumb_during_world_open.assign(report, n);
                out.min_api_version = stub_min_abi;
                out.init = init_world;
                out.shutdown = stub_shutdown;
                return true;
            }
            if (m.id == "ark.boot_vfs") {
                out.min_api_version = stub_min_abi;
                out.init = mounted ? &init_safe_mode_vfs_fixture<true> : &init_safe_mode_vfs_fixture<false>;
                out.shutdown = stub_shutdown;
                return true;
            }
            if (m.id == "ark.boot_dep") {
                out.min_api_version = stub_min_abi;
                out.init = init_boot_dep;
                out.shutdown = stub_shutdown;
                return true;
            }
            if (m.id == "ark.modes") {
                out.min_api_version = stub_min_abi;
                out.init = init_modes;
                out.shutdown = stub_shutdown;
                return true;
            }
            if (m.id == "ark.replay") {
                out.min_api_version = stub_min_abi;
                out.init = init_replay;
                out.shutdown = stub_shutdown;
                return true;
            }
            err = "Unknown extension";
            return false;
        };
        return cfg;
    };

    // 1. Simulate a prior boot crash attributed to first-party extension "ark.modes".
    {
        CrashGuard cg((tmp / "cache").generic_string());
        (void)cg.begin_boot();
        cg.set_active_loading_mod("ark.modes");
        // Abort without mark_boot_stable(): next boot quarantines "ark.modes" (1 crash -> normal boot).
    }

    // 2. Normal boot with "ark.modes" quarantined:
    //    - Neither "ark.modes" nor dependent "ark.replay" may open their DSOs.
    //    - Unrelated "ark.world" opens with active crash breadcrumb and initializes normally.
    //    - CapabilityGraph & Lua host_profile() report exact reasons for both modes and replay.
    {
        std::vector<std::string> opened;
        std::string world_bc;
        RuntimeHost host;
        const auto summary = host.start(make_host_cfg(opened, world_bc));
        ARK_CHECK(host.is_started() && summary.error.empty());
        ARK_CHECK(!summary.safe_mode);
        ARK_CHECK(opened.size() == 3u);
        ARK_CHECK(opened[0] == "ark.boot_vfs" && opened[1] == "ark.boot_dep");
        ARK_CHECK(opened[2] == "ark.world");
        ARK_CHECK(world_bc.find("mod_id=ark.world") != std::string::npos);
        ARK_CHECK(world_bc.find("phase=boot.load_extension") != std::string::npos);

        const auto* modes_node = summary.capability_graph.find_module("ark.modes");
        const auto* replay_node = summary.capability_graph.find_module("ark.replay");
        const auto* world_node = summary.capability_graph.find_module("ark.world");
        ARK_CHECK(modes_node && modes_node->state == ModuleActivationState::DegradedQuarantined);
        ARK_CHECK(modes_node->reason.find("Quarantined by CrashGuard") != std::string::npos);
        ARK_CHECK(replay_node && replay_node->state == ModuleActivationState::DegradedHookFailed);
        ARK_CHECK(replay_node->reason.find("ark.modes") != std::string::npos);
        ARK_CHECK(replay_node->reason.find("Quarantined by CrashGuard") != std::string::npos);
        ARK_CHECK(world_node && world_node->state == ModuleActivationState::Active);
        ARK_CHECK(summary.capability_graph.has_capability("world"));
        ARK_CHECK(summary.capability_graph.has_capability("boot_vfs"));
        ARK_CHECK(summary.capability_graph.has_capability("boot_dep"));
        ARK_CHECK(!summary.capability_graph.has_capability("composable_modifiers"));
        ARK_CHECK(!summary.capability_graph.has_capability("replay_recorder"));

        std::string err;
        ARK_CHECK(host.lua_host()->execute_script(
            "ark.mod_manager", 0,
            R"LUA(
                local hp = ark.registry.host_profile()
                local mc = hp.module_capabilities
                assert(mc["ark.modes"] and mc["ark.modes"].state == "degraded_quarantined" and not mc["ark.modes"].active)
                assert(mc["ark.modes"].reason:find("Quarantined by CrashGuard", 1, true) ~= nil)
                assert(mc["ark.replay"] and not mc["ark.replay"].active)
                assert(mc["ark.replay"].reason:find("ark.modes", 1, true) ~= nil)
                assert(mc["ark.world"] and mc["ark.world"].active)
            )LUA",
            &err));

        // Do NOT mark boot stable -> trigger another incomplete boot to escalate into Safe Mode next.
        host.shutdown();
    }

    {
        std::vector<std::string> opened;
        std::string world_bc;
        RuntimeHost host;
        const auto summary = host.start(make_host_cfg(opened, world_bc));
        ARK_CHECK(host.is_started() && summary.safe_mode);
        ARK_CHECK(host.loader()->is_native_mod_active("ark.boot_vfs"));
        const auto& hooks = host.loader()->hook_registry();
        ARK_CHECK(!hooks.is_inline_hooking_available());
        ARK_CHECK(!hooks.is_safe_mode_essential_inline_hooking_available());
        host.shutdown();
    }

    // 3. Safe Mode boot with mounted resources ("ark.modes" stays quarantined):
    //    - Only safe-mode-required first-party extensions are opened.
    //    - User mod "user.hello" is not loaded.
    //    - Calling ark.manager.exit_safe_mode() schedules next-boot exit WITHOUT desynchronizing
    //      core ArkLoader::is_safe_mode(), HostAPI::is_safe_mode(), or HotReloadManager::in_safe_mode().
    {
        std::vector<std::string> opened;
        std::string world_bc;
        RuntimeHost host;
        const auto summary = host.start(make_host_cfg(opened, world_bc, true));
        ARK_CHECK(host.is_started() && summary.error.empty());
        ARK_CHECK(summary.safe_mode);
        ARK_CHECK(host.loader()->is_safe_mode());
        ARK_CHECK(host.loader()->host_api().is_safe_mode());
        ARK_CHECK(host.hot_reload()->in_safe_mode());
        ARK_CHECK(!host.loader()->hook_registry().is_inline_hooking_available());
        ARK_CHECK(host.loader()->hook_registry().is_safe_mode_essential_inline_hooking_available());
        ARK_CHECK(opened.size() == 2u);
        ARK_CHECK(opened[0] == "ark.boot_vfs" && opened[1] == "ark.boot_dep");

        for (const char* ext_id : {"ark.modes", "ark.replay", "ark.world"}) {
            const auto* node = summary.capability_graph.find_module(ext_id);
            ARK_CHECK(node && node->state == ModuleActivationState::DegradedSafeMode);
            ARK_CHECK(node->reason.find("Safe Mode") != std::string::npos);
        }
        for (const char* ext_id : {"ark.boot_vfs", "ark.boot_dep"}) {
            const auto* node = summary.capability_graph.find_module(ext_id);
            ARK_CHECK(node && node->state == ModuleActivationState::Active);
        }

        auto eval_before = host.lua_host()->eval_repl("user.hello", "USER_HELLO_LOADED");
        ARK_CHECK(eval_before.ok && eval_before.result == "nil");

        std::string err;
        ARK_CHECK(host.lua_host()->execute_script(
            "ark.mod_manager", 0,
            R"LUA(
                local cs0 = ark.manager.crash_status()
                assert(cs0.safe_mode == true and cs0.safe_mode_exit_scheduled == false)
                local res = ark.manager.exit_safe_mode()
                assert(res.safe_mode == true)
                assert(res.requires_restart == true)
                assert(res.safe_mode_exit_scheduled == true)
                assert(ark.manager.in_safe_mode() == true)
                local cs1 = ark.manager.crash_status()
                assert(cs1.safe_mode == true and cs1.safe_mode_exit_scheduled == true)
                local r2 = ark.manager.reload_all()
                assert(r2.safe_mode == true and r2.safe_mode_exit_scheduled == true)
            )LUA",
            &err));

        // Core, native C-ABI, and HotReloadManager remain 100% consistent in Safe Mode until restart.
        ARK_CHECK(host.loader()->is_safe_mode());
        ARK_CHECK(host.loader()->host_api().is_safe_mode());
        ARK_CHECK(host.hot_reload()->in_safe_mode());
        auto eval_after = host.lua_host()->eval_repl("user.hello", "USER_HELLO_LOADED");
        ARK_CHECK(eval_after.ok && eval_after.result == "nil");
        host.shutdown();
    }

    // 4. Restart after scheduling Safe Mode exit:
    //    - Host boots in normal mode (safe_mode == false), kernel hooks & user.hello & ark.world load.
    //    - Existing quarantine on "ark.modes" is STILL enforced (and "ark.replay" stays degraded).
    {
        std::vector<std::string> opened;
        std::string world_bc;
        RuntimeHost host;
        const auto summary = host.start(make_host_cfg(opened, world_bc));
        ARK_CHECK(host.is_started() && summary.error.empty());
        ARK_CHECK(!summary.safe_mode);
        ARK_CHECK(!host.loader()->is_safe_mode());
        ARK_CHECK(!host.loader()->host_api().is_safe_mode());
        ARK_CHECK(!host.hot_reload()->in_safe_mode());
        ARK_CHECK(opened.size() == 3u);
        ARK_CHECK(opened[0] == "ark.boot_vfs" && opened[1] == "ark.boot_dep");
        ARK_CHECK(opened[2] == "ark.world");

        const auto* timing_node = summary.capability_graph.find_module("timing");
        ARK_CHECK(timing_node && timing_node->state != ModuleActivationState::DegradedSafeMode);
        const auto* modes_node = summary.capability_graph.find_module("ark.modes");
        const auto* replay_node = summary.capability_graph.find_module("ark.replay");
        ARK_CHECK(modes_node && modes_node->state == ModuleActivationState::DegradedQuarantined);
        ARK_CHECK(replay_node && replay_node->state == ModuleActivationState::DegradedHookFailed);

        auto eval_user = host.lua_host()->eval_repl("user.hello", "USER_HELLO_LOADED");
        ARK_CHECK(eval_user.ok && eval_user.result == "true");

        // Clear quarantine for "ark.modes" and mark boot stable -> next boot loads everything.
        std::string err;
        ARK_CHECK(host.lua_host()->execute_script(
            "ark.mod_manager", 0,
            R"LUA(
                assert(ark.manager.clear_quarantine("ark.modes") == true)
                assert(ark.manager.mark_boot_stable() == true)
            )LUA",
            &err));
        host.shutdown();
    }

    // 5. Boot after clearing quarantine: all 5 first-party extensions load cleanly.
    {
        std::vector<std::string> opened;
        std::string world_bc;
        RuntimeHost host;
        const auto summary = host.start(make_host_cfg(opened, world_bc));
        ARK_CHECK(host.is_started() && summary.error.empty());
        ARK_CHECK(!summary.safe_mode);
        ARK_CHECK(opened.size() == 5u);
        ARK_CHECK(summary.capability_graph.has_capability("composable_modifiers"));
        ARK_CHECK(summary.capability_graph.has_capability("replay_recorder"));
        ARK_CHECK(summary.capability_graph.has_capability("world"));
        host.shutdown();
    }

    fs::remove_all(tmp, ec);
}

void test_hybrid_mod_lua_failure_native_teardown_and_fallback() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    const fs::path tmp = fs::temp_directory_path() / "ark_test_hybrid_native_teardown";
    std::error_code ec;
    fs::remove_all(tmp, ec);

    // Part A: Real ArkLoader + CAbiEventProjection + LuaScriptHost + HotReloadManager with revocable native instance.
    {
        const fs::path sub = tmp / "revocable";
        const fs::path mods_dir = sub / "mods";
        const fs::path mod_dir = mods_dir / "demo.hybrid_revoke";
        fs::create_directories(mod_dir, ec);
        std::ofstream(mod_dir / "mod.json") << R"({
            "manifest_version": 2,
            "id": "demo.hybrid_revoke",
            "name": "Hybrid Revoke",
            "version": "1.0.0",
            "loader_api": "^1.2.0",
            "type": "VIS",
            "sandbox": false,
            "native_entry": "libhybrid_revoke.so",
            "entry_script": "main.lua"
        })";
        std::ofstream(mod_dir / "main.lua") << "error('intentional lua startup failure')\n";

        struct RevokeProbe {
            int init_calls = 0;
            int shutdown_calls = 0;
            int bus_events = 0;
            int frame_events = 0;
            const ArkModContext* captured_ctx = nullptr;
            const ArkHostAPI* captured_host = nullptr;
        };
        static RevokeProbe* g_probe = nullptr;
        RevokeProbe probe{};
        g_probe = &probe;

        static const ArkModMetadata kMeta{"demo.hybrid_revoke", "Hybrid Revoke", "1.0.0", ARK_CAP_NONE, 0};
        static const uint32_t kFakeApiTable = 0x12345678u;

        auto init_fn = +[](const ArkModContext* ctx, const ArkHostAPI* host, const ArkModMetadata** out) -> bool {
            g_probe->init_calls++;
            g_probe->captured_ctx = ctx;
            g_probe->captured_host = host;
            *out = &kMeta;
            const bool exported = host->export_mod_api(ctx, "hybrid_api", 0x00010000u, &kFakeApiTable, sizeof(kFakeApiTable));
            const uint64_t bus_sub = host->subscribe_mod_event(
                ctx, "hybrid.ping",
                +[](const char*, const char*, const char*, void*) { g_probe->bus_events++; }, nullptr);
            ArkModApiExport ev_exp{};
            uint64_t frame_sub = 0;
            if (host->import_mod_api("ark", "lifecycle", ARK_HOST_LIFECYCLE_API_VERSION, &ev_exp) && ev_exp.api_table) {
                const auto* ev_api = static_cast<const ArkHostLifecycleAPI*>(ev_exp.api_table);
                frame_sub = ev_api->subscribe_frame_tick(ctx, +[](float, void*) { g_probe->frame_events++; }, nullptr);
            }
            return exported && bus_sub != 0 && frame_sub != 0;
        };
        auto shutdown_fn = +[]() {
            g_probe->shutdown_calls++;
        };

        ArkLoader loader(std::make_unique<DummyBinaryImage>(),
                         std::make_unique<WritableVTableHookBackend>(),
                         std::make_unique<ConsoleLogger>(),
                         std::make_unique<TempDirectoryStorage>(sub));
        (void)loader.early_init();

        TypedEventBus bus;
        CAbiEventProjection c_abi_events;
        c_abi_events.bind(bus, &loader.scene_handles());
        loader.set_native_event_bridge(&c_abi_events);

        CrashGuard cg((sub / "cache").generic_string());
        (void)cg.begin_boot();

        ark::tests::TestLuaBindings sb;
        sb.vfs = &loader.vfs();
        sb.sandbox_mode = ARK_SANDBOX_STANDARD;
        ark::tests::TestLuaHost lua(std::move(sb));

        HotReloadConfig hrc;
        hrc.mods_root_dir = mods_dir.generic_string();
        hrc.state_file_path = (sub / "mods_state.dat").generic_string();
        hrc.vfs = &loader.vfs();
        hrc.crash_guard = &cg;
        hrc.script_engine = &lua;
        hrc.load_native_mod = [&](const ModManifest& m, std::string& err) {
            return loader.initialize_native_mod(m, init_fn, shutdown_fn, err);
        };
        hrc.shutdown_native_mod = [&](std::string_view mod_id) {
            return loader.shutdown_native_mod(mod_id);
        };

        HotReloadManager mgr(std::move(hrc));
        const auto init_res = mgr.load_initial_mods();
        ARK_CHECK(init_res.quarantined == 1u);
        ARK_CHECK(probe.init_calls == 1);
        ARK_CHECK(probe.shutdown_calls == 1);
        ARK_CHECK(!loader.is_native_mod_active("demo.hybrid_revoke"));

        // Revoked context, ModBus export, ModBus subscription, and C-ABI frame subscription MUST all be gone!
        ARK_CHECK(probe.captured_host->get_mod_id(probe.captured_ctx) == nullptr);
        ARK_CHECK(!probe.captured_host->export_mod_api(
            probe.captured_ctx, "after_revoke", 0x00010000u, &kFakeApiTable, sizeof(kFakeApiTable)));
        ArkModApiExport check_exp{};
        ARK_CHECK(!loader.mod_bus().import_native_api("demo.hybrid_revoke", "hybrid_api", 0x00010000u, &check_exp));

        loader.mod_bus().publish("host", "hybrid.ping", "{}");
        bus.publish(FrameTickEvent{0.016f});
        ARK_CHECK(probe.bus_events == 0);
        ARK_CHECK(probe.frame_events == 0);

        // Manager state reflects clean revocation and allows deleting the failed mod directory.
        bool found = false;
        for (const auto& m : mgr.list_mods()) {
            if (m.id == "demo.hybrid_revoke") {
                found = true;
                ARK_CHECK(!m.loaded && !m.native_active && m.quarantined && !m.requires_restart);
                ARK_CHECK(m.last_error.find("intentional lua startup failure") != std::string::npos);
            }
        }
        ARK_CHECK(found);
        std::string del_err;
        ARK_CHECK(mgr.delete_mod("demo.hybrid_revoke", &del_err));
        ARK_CHECK(!fs::exists(mod_dir));

        loader.set_native_event_bridge(nullptr);
        c_abi_events.unbind();
        loader.shutdown();
        g_probe = nullptr;
    }

    // Part B: Fallback when native instance cannot be revoked (shutdown_native_mod absent or returns false):
    //         manager MUST keep native_active & active_native_mods_, require restart, enforce sandbox, and block delete/replace.
    {
        const fs::path sub = tmp / "non_revocable";
        const fs::path mods_dir = sub / "mods";
        const fs::path mod_dir = mods_dir / "demo.hybrid_sticky";
        const fs::path replacement_dir = sub / "replacement";
        fs::create_directories(mod_dir, ec);
        fs::create_directories(replacement_dir, ec);

        std::ofstream(mod_dir / "mod.json") << R"({
            "manifest_version": 2,
            "id": "demo.hybrid_sticky",
            "name": "Hybrid Sticky",
            "version": "1.0.0",
            "loader_api": "^1.2.0",
            "type": "HACK",
            "sandbox": true,
            "native_entry": "libsticky.so",
            "entry_script": "main.lua"
        })";
        std::ofstream(mod_dir / "main.lua") << "error('sticky lua failure')\n";

        std::ofstream(replacement_dir / "mod.json") << R"({
            "manifest_version": 2,
            "id": "demo.hybrid_sticky",
            "name": "Hybrid Sticky",
            "version": "2.0.0",
            "loader_api": "^1.2.0",
            "type": "VIS",
            "sandbox": false,
            "entry_script": "main.lua"
        })";
        std::ofstream(replacement_dir / "main.lua") << "-- replaced\n";

        VirtualFileSystem vfs;
        CrashGuard cg((sub / "cache").generic_string());
        (void)cg.begin_boot();

        ark::tests::TestLuaBindings sb;
        sb.vfs = &vfs;
        sb.sandbox_mode = ARK_SANDBOX_STANDARD;
        ark::tests::TestLuaHost lua(std::move(sb));

        int native_load_count = 0;
        HotReloadConfig hrc;
        hrc.mods_root_dir = mods_dir.generic_string();
        hrc.state_file_path = (sub / "mods_state.dat").generic_string();
        hrc.vfs = &vfs;
        hrc.crash_guard = &cg;
        hrc.script_engine = &lua;
        hrc.load_native_mod = [&](const ModManifest&, std::string&) {
            ++native_load_count;
            return true;
        };
        hrc.shutdown_native_mod = [](std::string_view) { return false; };

        HotReloadManager mgr(std::move(hrc));
        const auto init = mgr.load_initial_mods();
        ARK_CHECK(native_load_count == 1);
        ARK_CHECK(init.effective_sandbox == ARK_SANDBOX_OFFLINE);
        ARK_CHECK(init.quarantined == 1u);

        auto find_sticky = [&]() -> std::optional<ModRuntimeState> {
            for (const auto& m : mgr.list_mods()) {
                if (m.id == "demo.hybrid_sticky") return m;
            }
            return std::nullopt;
        };

        const auto st1 = find_sticky();
        ARK_CHECK(st1 && !st1->loaded && st1->native_active && st1->quarantined && st1->requires_restart);
        ARK_CHECK(st1->last_error.find("restart required") != std::string::npos);

        // Delete & replace MUST be blocked while native part remains active!
        std::string err;
        ARK_CHECK(!mgr.delete_mod("demo.hybrid_sticky", &err));
        ARK_CHECK(err.find("restart") != std::string::npos);
        ARK_CHECK(fs::exists(mod_dir));

        err.clear();
        ARK_CHECK(!mgr.import_mod(replacement_dir.generic_string(), &err));
        ARK_CHECK(err.find("restart") != std::string::npos);

        // Subsequent reload keeps consistent state & offline sandbox protection.
        const auto r2 = mgr.reload_all_mods();
        ARK_CHECK(r2.effective_sandbox == ARK_SANDBOX_OFFLINE);
        const auto st2 = find_sticky();
        ARK_CHECK(st2 && !st2->loaded && st2->native_active && st2->quarantined && st2->requires_restart);
    }

    fs::remove_all(tmp, ec);
}

void test_partial_dependency_resolution_and_host_provided_extensions() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    // 1. Unit-level verification of ModResolver::resolve_partial:
    //    missing dep, version mismatch, inactive host dep, transitive pruning, and partial cycles
    //    must ONLY reject offending/dependent mods while unrelated mods stay ordered and runnable.
    {
        auto mk = [](std::string id, SemVer ver, std::vector<ModDependency> deps = {}) {
            ModManifest m{};
            m.id = std::move(id);
            m.name = m.id;
            m.version = ver;
            m.dependencies = std::move(deps);
            return m;
        };

        const std::vector<ProvidedDependency> provided{
            {"ark.modes", SemVer{1, 2, 0}, true, {}},
            {"ark.story", SemVer{1, 0, 0}, false, "Quarantined by CrashGuard"},
        };
        const std::vector<ModManifest> batch{
            mk("user.unrelated", {1, 0, 0}),
            mk("user.uses_modes", {1, 0, 0}, {{"ark.modes", {1, 0, 0}}}),
            mk("user.modes_too_new", {1, 0, 0}, {{"ark.modes", {2, 0, 0}}}),
            mk("user.uses_story", {1, 0, 0}, {{"ark.story", {1, 0, 0}}}),
            mk("user.missing", {1, 0, 0}, {{"nonexistent.lib", {0, 0, 0}}}),
            mk("user.missing_child", {1, 0, 0}, {{"user.missing", {1, 0, 0}}}),
            mk("user.cyc_a", {1, 0, 0}, {{"user.cyc_b", {1, 0, 0}}}),
            mk("user.cyc_b", {1, 0, 0}, {{"user.cyc_a", {1, 0, 0}}}),
        };

        const auto plan = ModResolver::resolve_partial(batch, provided);
        ARK_CHECK(plan.ordered_mods.size() == 2u);
        ARK_CHECK(plan.ordered_mods[0].id == "user.unrelated");
        ARK_CHECK(plan.ordered_mods[1].id == "user.uses_modes");
        ARK_CHECK(plan.rejected_mods.size() == 6u);

        std::unordered_map<std::string, std::string> rej_map;
        for (const auto& r : plan.rejected_mods) rej_map[r.id] = r.reason;
        ARK_CHECK(rej_map["user.modes_too_new"].find("1.2.0 < required 2.0.0") != std::string::npos);
        ARK_CHECK(rej_map["user.uses_story"].find("Quarantined by CrashGuard") != std::string::npos);
        ARK_CHECK(rej_map["user.missing"].find("Missing required dependency 'nonexistent.lib'") != std::string::npos);
        ARK_CHECK(rej_map["user.missing_child"].find("user.missing") != std::string::npos);
        ARK_CHECK(rej_map["user.cyc_a"].find("cycle") != std::string::npos);
        ARK_CHECK(rej_map["user.cyc_b"].find("cycle") != std::string::npos);
    }

    // 2. Full RuntimeHost end-to-end across cold boot, reload_all_mods, and reload_mod:
    //    one user mod with a missing/version-mismatched dep must NEVER block unrelated user mods,
    //    user mods depending on active first-party extension "ark.modes" must load, and when
    //    "ark.modes" is quarantined all 3 load paths report consistent unavailability reasons.
    const fs::path tmp = fs::temp_directory_path() / "ark_test_partial_deps_host_ext";
    std::error_code ec;
    fs::remove_all(tmp, ec);

    auto write_mod = [&](std::string_view folder, std::string_view manifest_json, std::string_view lua_src) {
        const fs::path dir = tmp / "mods" / std::string(folder);
        fs::create_directories(dir, ec);
        std::ofstream(dir / "mod.json") << manifest_json;
        std::ofstream(dir / "main.lua") << lua_src;
    };

    write_mod("user.unrelated",
              R"({"manifest_version":2,"id":"user.unrelated","name":"Unrelated","version":"1.0.0","loader_api":"^1.2.0","type":"VIS","sandbox":false,"entry_script":"main.lua"})",
              "UNRELATED_RUNS = (UNRELATED_RUNS or 0) + 1\n");
    write_mod("user.uses_modes",
              R"({"manifest_version":2,"id":"user.uses_modes","name":"Uses Modes","version":"1.0.0","loader_api":"^1.2.0","type":"VIS","sandbox":false,"dependencies":{"ark.modes":"1.0.0"},"entry_script":"main.lua"})",
              "USES_MODES_OK = true\n");
    write_mod("user.modes_v2",
              R"({"manifest_version":2,"id":"user.modes_v2","name":"Needs Modes v2","version":"1.0.0","loader_api":"^1.2.0","type":"VIS","sandbox":false,"dependencies":{"ark.modes":"2.0.0"},"entry_script":"main.lua"})",
              "MODES_V2_OK = true\n");
    write_mod("user.missing_dep",
              R"({"manifest_version":2,"id":"user.missing_dep","name":"Broken Dep","version":"1.0.0","loader_api":"^1.2.0","type":"VIS","sandbox":false,"dependencies":{"ghost.lib":"1.0.0"},"entry_script":"main.lua"})",
              "MISSING_DEP_OK = true\n");

    static const ArkModMetadata kModesMeta{"ark.modes", "Modes", "1.0.0", ARK_CAP_NONE, 0};
    auto stub_min_abi = +[]() -> uint32_t { return ARK_API_VERSION_PACKED; };
    auto stub_shutdown = +[]() {};
    auto init_modes = +[](const ArkModContext*, const ArkHostAPI*, const ArkModMetadata** out) -> bool {
        *out = &kModesMeta;
        return true;
    };

    auto make_cfg = [&]() {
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
        ModManifest modes_mf{};
        modes_mf.manifest_version = 3;
        modes_mf.id = "ark.modes";
        modes_mf.name = "Modes";
        modes_mf.version = SemVer{1, 0, 0};
        modes_mf.loader_api = "^1.2.0";
        modes_mf.loader_api_range = SemVerRange::parse(modes_mf.loader_api);
        modes_mf.abi_min = "2.0";
        modes_mf.abi_min_packed = ARK_API_VERSION_PACKED;
        modes_mf.entry_script = "libark_modes_ext.so";
        modes_mf.provided_capabilities = {"composable_modifiers"};
        cfg.first_party_extensions = {modes_mf};
        cfg.open_first_party_extension = [&](const ModManifest&, LoadedFirstPartyExtension& out, std::string&) {
            out.min_api_version = stub_min_abi;
            out.init = init_modes;
            out.shutdown = stub_shutdown;
            return true;
        };
        return cfg;
    };

    auto find_state = [](HotReloadManager* mgr, std::string_view id) -> std::optional<ModRuntimeState> {
        for (const auto& m : mgr->list_mods()) {
            if (m.id == id) return m;
        }
        return std::nullopt;
    };

    // 2a. Boot with active ark.modes v1.0.0: user.unrelated & user.uses_modes MUST load despite
    //     user.missing_dep & user.modes_v2 failing dependency resolution!
    {
        RuntimeHost host;
        const auto s = host.start(make_cfg());
        ARK_CHECK(host.is_started() && s.error.empty());
        ARK_CHECK(s.reload.loaded == 2u);
        ARK_CHECK(s.reload.quarantined == 0u); // Missing deps must NOT quarantine mods!

        auto* mgr = host.hot_reload();
        const auto st_unrel = find_state(mgr, "user.unrelated");
        const auto st_modes = find_state(mgr, "user.uses_modes");
        const auto st_v2 = find_state(mgr, "user.modes_v2");
        const auto st_miss = find_state(mgr, "user.missing_dep");
        ARK_CHECK(st_unrel && st_unrel->loaded);
        ARK_CHECK(st_modes && st_modes->loaded);
        ARK_CHECK(st_v2 && !st_v2->loaded && !st_v2->quarantined &&
                  st_v2->last_error.find("1.0.0 < required 2.0.0") != std::string::npos);
        ARK_CHECK(st_miss && !st_miss->loaded && !st_miss->quarantined &&
                  st_miss->last_error.find("Missing required dependency 'ghost.lib'") != std::string::npos);

        // Full reload keeps user.unrelated & user.uses_modes live and produces identical errors!
        const std::string boot_miss_err = st_miss->last_error;
        const std::string boot_v2_err = st_v2->last_error;
        const auto r_all = mgr->reload_all_mods();
        ARK_CHECK(r_all.loaded == 2u);
        ARK_CHECK(find_state(mgr, "user.missing_dep")->last_error == boot_miss_err);
        ARK_CHECK(find_state(mgr, "user.modes_v2")->last_error == boot_v2_err);

        // Single-mod reload produces IDENTICAL errors for missing/version-mismatched deps and
        // succeeds for user.uses_modes while leaving user.unrelated untouched!
        const auto r_miss = mgr->reload_mod("user.missing_dep");
        ARK_CHECK(!r_miss.ok && r_miss.error == boot_miss_err);
        ARK_CHECK(std::ranges::find(r_miss.unaffected_ids, "user.unrelated") != r_miss.unaffected_ids.end());

        const auto r_v2 = mgr->reload_mod("user.modes_v2");
        ARK_CHECK(!r_v2.ok && r_v2.error == boot_v2_err);

        const auto r_modes = mgr->reload_mod("user.uses_modes");
        ARK_CHECK(r_modes.ok && r_modes.reloaded_ids.size() == 1u && r_modes.reloaded_ids[0] == "user.uses_modes");
        ARK_CHECK(std::ranges::find(r_modes.unaffected_ids, "user.unrelated") != r_modes.unaffected_ids.end());

        // Mark boot stable, then quarantine ark.modes for next boot check.
        std::string err;
        ARK_CHECK(host.lua_host()->execute_script("ark.mod_manager", 0, "assert(ark.manager.mark_boot_stable())", &err));
        host.shutdown();
    }

    // 2b. Quarantine ark.modes -> on next boot, user.uses_modes explains ark.modes is quarantined
    //     consistently across cold boot, reload_all_mods, and reload_mod, while user.unrelated STILL loads!
    {
        CrashGuard cg((tmp / "cache").generic_string());
        (void)cg.begin_boot();
        (void)cg.record_mod_error("ark.modes", "simulated crash", true);
        cg.mark_boot_stable();
    }
    {
        RuntimeHost host;
        const auto s = host.start(make_cfg());
        ARK_CHECK(host.is_started() && s.error.empty());
        ARK_CHECK(s.reload.loaded == 1u);

        auto* mgr = host.hot_reload();
        const auto st_unrel = find_state(mgr, "user.unrelated");
        const auto st_modes = find_state(mgr, "user.uses_modes");
        ARK_CHECK(st_unrel && st_unrel->loaded);
        ARK_CHECK(st_modes && !st_modes->loaded && !st_modes->quarantined);
        ARK_CHECK(st_modes->last_error.find("ark.modes") != std::string::npos);
        ARK_CHECK(st_modes->last_error.find("Quarantined by CrashGuard") != std::string::npos);

        const std::string cold_err = st_modes->last_error;
        const auto r_all = mgr->reload_all_mods();
        ARK_CHECK(r_all.loaded == 1u);
        ARK_CHECK(find_state(mgr, "user.uses_modes")->last_error == cold_err);

        const auto r_one = mgr->reload_mod("user.uses_modes");
        ARK_CHECK(!r_one.ok && r_one.error == cold_err);

        host.shutdown();
    }

    fs::remove_all(tmp, ec);
}

void test_manifest_lua_registrar_table_and_narrow_gameplay_port() {
    using namespace ark::runtime;

    // 1. Manifest-generated Lua projection registration preserves base namespaces first,
    //    registers ONLY active modules present in ModuleRegistry, and preserves declared
    //    multi-registrar ordering per module (e.g. catalog -> charts, aff, unlocks).
    {
        class StubNamedModule final : public IRuntimeModule {
        public:
            explicit StubNamedModule(std::string id) : id_(std::move(id)) {}
            std::string_view id() const noexcept override { return id_; }
        private:
            std::string id_;
        };

        ModuleRegistry partial_reg;
        ARK_CHECK(partial_reg.register_module(std::make_unique<StubNamedModule>("registry")));
        ARK_CHECK(partial_reg.register_module(std::make_unique<StubNamedModule>("catalog")));
        ARK_CHECK(partial_reg.register_module(std::make_unique<StubNamedModule>("vfs")));
        RuntimeContext ctx{};
        ARK_CHECK(partial_reg.start(ctx).ok);

        LuaScriptHost lua(ScriptHostConfig{});
        register_kernel_lua_projections(partial_reg, lua);

        // Extract unique namespace appearance order from registered bindings.
        std::vector<std::string> ns_order;
        for (const auto& b : lua.list_bindings()) {
            if (ns_order.empty() || ns_order.back() != b.namespace_path) {
                if (std::ranges::find(ns_order, b.namespace_path) == ns_order.end()) {
                    ns_order.push_back(b.namespace_path);
                }
            }
        }
        auto ns_pos = [&](std::string_view ns) -> size_t {
            for (size_t i = 0; i < ns_order.size(); ++i) {
                if (ns_order[i] == ns) return i;
            }
            return ns_order.size();
        };

        // Base namespaces registered first before module namespaces.
        ARK_CHECK(ns_pos("") < ns_pos("registry"));
        ARK_CHECK(ns_pos("events") < ns_pos("registry"));
        ARK_CHECK(ns_pos("dispatch") < ns_pos("registry"));
        ARK_CHECK(ns_pos("manager") < ns_pos("registry"));
        ARK_CHECK(ns_pos("json") < ns_pos("registry"));

        // Per-module multi-registrar ordering preserved from module.yaml.
        ARK_CHECK(ns_pos("registry") < ns_pos("hooks"));
        ARK_CHECK(ns_pos("charts") < ns_pos("aff"));
        ARK_CHECK(ns_pos("aff") < ns_pos("unlocks"));
        ARK_CHECK(ns_pos("vfs") < ns_pos("song_assets"));

        // Modules absent from ModuleRegistry did NOT register their Lua namespaces.
        ARK_CHECK(ns_pos("game") == ns_order.size());
        ARK_CHECK(ns_pos("audio") == ns_order.size());
        ARK_CHECK(ns_pos("net") == ns_order.size());
        partial_reg.shutdown();

        // register_kernel_bindings registers the complete kernel registrar table (including game/audio/net).
        LuaScriptHost full_lua(ScriptHostConfig{});
        lua_bind::register_kernel_bindings(full_lua);
        ARK_CHECK(!full_lua.list_bindings("game").empty());
        ARK_CHECK(!full_lua.list_bindings("audio").empty());
        ARK_CHECK(!full_lua.list_bindings("net").empty());
        ARK_CHECK(!full_lua.list_bindings("charts").empty());
        ARK_CHECK(!full_lua.list_bindings("aff").empty());
        ARK_CHECK(!full_lua.list_bindings("unlocks").empty());
        ARK_CHECK(!full_lua.list_bindings("song_select").empty());
        ARK_CHECK(!full_lua.list_bindings("scenes").empty());
    }

    // 2. Narrow IGameplayPort bridge convergence: Lua camera, 3D track mesh, track lanes,
    //    telemetry, seek, scroll, and AFF apply operate purely through IGameplayPort with
    //    ZERO concrete GameplayContext registered in the ServiceLocator.
    {
        class StubGameplayPort final : public IGameplayPort {
        public:
            ArkNodeHandle last_mesh_track = 0;
            std::string last_mesh_mod;
            std::string last_mesh_id;
            size_t last_mesh_verts = 0;
            ArkTrackMesh3DVertex first_mesh_vert{};
            uint64_t unregistered_mesh = 0;
            int32_t last_seek_ms = -1;
            std::string last_aff;
            float last_scroll = 0.0f;
            std::optional<float> last_bpm;
            int32_t last_side = -1;
            std::string last_bg;
            std::string last_title;
            float last_hp = 0.0f;
            float last_add_hp = 0.0f;
            bool last_not_saved = false;
            bool last_end_lost = false;
            int dummy_scene = 1;

            bool is_active() const noexcept override { return true; }
            void* active_scene() const noexcept override { return const_cast<int*>(&dummy_scene); }
            bool is_gameplay_thread() const noexcept override { return true; }
            GameplayChartIdentity chart_identity() const override { return {"port_song", 2}; }
            bool chart_is_mirrored() const override { return true; }
            NoteKind classify_note(const void*) const noexcept override { return NoteKind::Tap; }
            Vec2f win_size() const noexcept override { return {1280.0f, 720.0f}; }
            LiveGameplayState read_state() const override {
                return LiveGameplayState{true, 4321, 92.5f, 9950000, 321, 300, 315, 4, 2, false, false};
            }
            int32_t current_time_ms() const override { return 4321; }
            float current_hp() const override { return 92.5f; }
            ArkNodeHandle scene_handle() const override { return 1001u; }
            ArkNodeHandle background_layer_handle() const override { return 1002u; }
            ArkNodeHandle ui_layer_handle() const override { return 1003u; }
            ArkNodeHandle hp_bar_handle() const override { return 1004u; }
            ArkNodeHandle track_layer_handle() const override { return 9001u; }
            std::optional<ProjectedPoint> project_world_to_screen(float wx, float wy, float) const override {
                return ProjectedPoint{wx * 10.0f + 640.0f, wy * 10.0f + 360.0f, 0.25f, 1.0f, true};
            }
            std::optional<WorldRay> unproject_screen_ray(float, float) const override {
                return WorldRay{{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}};
            }
            uint16_t track_camera_mask() const override { return 2u; }
            uint64_t register_track_lane(ArkNodeHandle track, std::string_view, std::string_view,
                                         const ArkTrackLaneSpec&) override {
                return track == 9001u ? 55u : 0u;
            }
            bool unregister_track_lane(std::string_view, uint64_t lane) override { return lane == 55u; }
            bool set_track_lane_mesh(std::string_view, uint64_t lane,
                                     std::span<const ArkTrackMeshVertex> verts) override {
                return lane == 55u && verts.size() == 3u;
            }
            std::optional<ArkTrackLaneHit> pick_track_lane(float, float) const override {
                return ArkTrackLaneHit{55u, {1.0f, 2.0f, 3.0f}, 0.5f, -10.0f, 12.0f};
            }
            std::optional<std::array<ArkVec3, 4>> track_lane_quad(uint64_t lane) const override {
                if (lane != 55u) return std::nullopt;
                return std::array<ArkVec3, 4>{{{0, 0, 0}, {0, 0, 1}, {1, 0, 1}, {1, 0, 0}}};
            }
            size_t read_track_touches(uint64_t, ArkTrackTouch*, size_t) const override { return 0u; }
            uint64_t register_track_mesh_3d(ArkNodeHandle track, std::string_view mod,
                                            std::string_view id) override {
                last_mesh_track = track;
                last_mesh_mod = std::string(mod);
                last_mesh_id = std::string(id);
                return track == 9001u ? 77u : 0u;
            }
            bool set_track_mesh_3d(std::string_view, uint64_t mesh,
                                   std::span<const ArkTrackMesh3DVertex> verts) override {
                if (mesh != 77u || verts.empty()) return false;
                last_mesh_verts = verts.size();
                first_mesh_vert = verts[0];
                return true;
            }
            bool unregister_track_mesh_3d(std::string_view, uint64_t mesh) override {
                unregistered_mesh = mesh;
                return mesh == 77u;
            }
            uint64_t chart_revision() const noexcept override { return 9u; }
            ChartEditResult apply_chart_aff(std::string_view aff_text, std::optional<int32_t>,
                                            uint64_t, void*) override {
                last_aff = std::string(aff_text);
                return {true, 10u, {}};
            }
            bool seek_to_ms(int32_t target_ms, bool, bool) override {
                last_seek_ms = target_ms;
                return true;
            }
            bool set_hp(float new_hp) override { last_hp = new_hp; return true; }
            bool add_hp(float delta_hp) override { last_add_hp = delta_hp; return true; }
            bool end_game(bool track_lost) override { last_end_lost = track_lost; return true; }
            bool set_no_fail(bool) override { return false; }
            bool is_no_fail() const override { return false; }
            bool quit_to_song_select() override { return false; }
            bool set_judgement_suppressed(bool, bool, bool) override { return false; }
            bool set_not_saved(bool force_not_saved) override { last_not_saved = force_not_saved; return true; }
            bool set_side(int32_t side, std::string_view, std::string_view) override { last_side = side; return true; }
            bool set_background_texture(std::string_view path) override { last_bg = std::string(path); return true; }
            bool set_song_metadata(std::string_view title, std::string_view, std::string_view,
                                   std::string_view) override {
                last_title = std::string(title);
                return true;
            }
            std::optional<std::string> get_hud_text(HudText) const override { return std::nullopt; }
            bool set_hud_text(HudText, std::string_view) override { return false; }
            bool set_hud_jacket(std::string_view) override { return false; }
            std::string hud_jacket_override() const override { return {}; }
            LiveScrollTimingState read_scroll_timing_state() const override {
                return LiveScrollTimingState{true, 4.5f, 1.25f, 180.0f, 225.0f, 180.0f, true, 0, 1.0f, 9u};
            }
            ChartEditResult set_scroll_speed(float scroll_speed, uint64_t, void*) override {
                last_scroll = scroll_speed;
                return {true, 11u, {}};
            }
            ChartEditResult set_bpm_base_override(std::optional<float> bpm_base, uint64_t, void*) override {
                last_bpm = bpm_base;
                return {true, 12u, {}};
            }
            void bind_input_delegate(IGameplayInputDelegate*) noexcept override {}
            void set_sandbox_launcher(SandboxLauncherFn) override {}
            void set_blank_sandbox_state_callback(BlankSandboxStateCallback) override {}
            bool queue_pending_launch_options(SandboxLaunchOptions, std::string*) override { return false; }
            void clear_pending_sandbox() override {}
            bool launch_native_game_scene(void*, int32_t, std::string*, bool) override { return false; }
        };

        StubGameplayPort stub;
        TestLuaBindings bindings;
        bindings.gameplay = nullptr;
        bindings.gameplay_port = &stub;
        bindings.gameplay_camera_available = true;
        bindings.track_lanes_available = true;
        bindings.track_mesh_3d_available = true;
        bindings.sandbox_mode = ARK_SANDBOX_OFFLINE;

        TestLuaHost host(bindings);
        ARK_CHECK(host.service<GameplayContext>() == nullptr);
        ARK_CHECK(host.service<IGameplayPort>() == &stub);

        std::string err;
        ARK_CHECK(host.execute_script("mod.port_probe", ARK_CAP_TIMELINE_CONTROL, R"LUA(
            assert(ark.game.is_active() == true)
            assert(ark.game.get_time_ms() == 4321)
            assert(math.abs(ark.game.get_hp() - 92.5) < 0.01)
            local st = assert(ark.game.get_state())
            assert(st.active == true and st.score == 9950000 and st.combo == 321)

            local sc = assert(ark.game.get_scene())
            assert(sc.root == 1001 and sc.track == 9001 and sc.hud == 1003 and sc.hp_bar == 1004)
            assert(sc.chart.song_id == "port_song" and sc.chart.difficulty == 2 and sc.chart.mirror == true)
            assert(ark.game.get_track_layer() == 9001)
            assert(ark.game.get_chart_revision() == 9)

            -- Camera APIs routed exclusively through IGameplayPort
            assert(ark.game.get_track_camera_mask() == 2)
            local sx, sy, vis, ndc = ark.game.project_world_to_screen(1, 2, 3)
            assert(math.abs(sx - 650) < 0.01 and math.abs(sy - 380) < 0.01 and vis == true and math.abs(ndc - 0.25) < 0.01)

            -- 3D track mesh APIs routed exclusively through IGameplayPort
            local m = ark.game.register_mesh_3d(9001, "ribbon")
            assert(m == 77)
            assert(ark.game.set_mesh_3d(m, {
                {x = 1, y = 2, z = 3, r = 10, g = 20, b = 30, a = 200},
                {x = 4, y = 5, z = 6},
                {x = 7, y = 8, z = 9},
            }) == true)
            assert(ark.game.unregister_mesh_3d(m) == true)

            -- Track lane & timeline/edit APIs routed through IGameplayPort
            local lane = ark.game.register_track_lane(9001, "l0", {origin = {x=0,y=0,z=0}, width=2, min_z=-5, max_z=5})
            assert(lane == 55)
            assert(ark.game.pick_track_lane(100, 200).lane == 55)
            assert(#ark.game.get_track_lane_quad(lane) == 4)
            assert(ark.game.unregister_track_lane(lane) == true)

            assert(ark.game.seek(1234, true, false) == true)
            local ok_aff, rev_aff = ark.game.apply_chart_aff("AudioOffset:0\n-")
            assert(ok_aff == true and rev_aff == 10)
            local spd, fac, raw_bpm, eff_bpm = ark.game.get_scroll_speed()
            assert(math.abs(spd - 4.5) < 0.01 and math.abs(fac - 1.25) < 0.01 and math.abs(raw_bpm - 180) < 0.01 and math.abs(eff_bpm - 225) < 0.01)
            local ok_s, rev_s = ark.game.set_scroll_speed(5.25)
            assert(ok_s == true and rev_s == 11)
            local ok_b, rev_b = ark.game.set_bpm_base(200)
            assert(ok_b == true and rev_b == 12)

            assert(ark.game.set_side(1) == true)
            assert(ark.game.set_background("custom_bg.jpg") == true)
            assert(ark.game.set_metadata("MyTitle", "MyArtist", "FTR", "j.jpg") == true)
            assert(ark.game.set_hp(88.0) == true and ark.game.add_hp(2.5) == true)
            assert(ark.game.set_not_saved(true) == true and ark.game.end_game(true) == true)

            -- FrameTick payload pusher also reads state through IGameplayPort
            _G.frame_combo = 0
            ark.events.on_frame(function(dt, state)
                if dt > 0 and state then _G.frame_combo = state.combo end
            end)
        )LUA", &err));
        if (!err.empty()) std::cerr << err << "\n";

        ARK_CHECK(stub.last_mesh_track == 9001u);
        ARK_CHECK(stub.last_mesh_mod == "mod.port_probe" && stub.last_mesh_id == "ribbon");
        ARK_CHECK(stub.last_mesh_verts == 3u && stub.first_mesh_vert.r == 10u && stub.first_mesh_vert.a == 200u);
        ARK_CHECK(stub.unregistered_mesh == 77u);
        ARK_CHECK(stub.last_seek_ms == 1234);
        ARK_CHECK(stub.last_aff == "AudioOffset:0\n-");
        ARK_CHECK(std::fabs(stub.last_scroll - 5.25f) < 1e-4f);
        ARK_CHECK(stub.last_bpm.has_value() && std::fabs(*stub.last_bpm - 200.0f) < 1e-4f);
        ARK_CHECK(stub.last_side == 1 && stub.last_bg == "custom_bg.jpg" && stub.last_title == "MyTitle");
        ARK_CHECK(std::fabs(stub.last_hp - 88.0f) < 1e-4f && std::fabs(stub.last_add_hp - 2.5f) < 1e-4f);
        ARK_CHECK(stub.last_not_saved && stub.last_end_lost);

        host.dispatch_frame(0.016f);
        ARK_CHECK(host.execute_script("mod.port_probe", ARK_CAP_TIMELINE_CONTROL,
                                      "assert(_G.frame_combo == 321)", &err));

        // Disabling gameplay_camera_available independently still keeps track_mesh_3d working!
        host.set_flag("gameplay_camera_available", false);
        ARK_CHECK(host.execute_script("mod.port_probe", ARK_CAP_TIMELINE_CONTROL, R"LUA(
            assert(ark.game.get_track_camera_mask() == 0)
            local sx, sy, vis = ark.game.project_world_to_screen(1, 2, 3)
            assert(sx == 0 and sy == 0 and vis == false)
            assert(ark.game.register_mesh_3d(9001, "still_ok") == 77)
        )LUA", &err));
    }
}

ARK_REGISTER_TEST(runtime_contracts, test_runtime_host_dispatcher_and_community_net);
ARK_REGISTER_TEST(runtime_contracts, test_runtime_host_composition_root);
ARK_REGISTER_TEST(runtime_contracts, test_main_thread_consolidation_and_cycle_breaking);
ARK_REGISTER_TEST(runtime_contracts, test_independent_kernel_modules_and_unified_locator);
ARK_REGISTER_TEST(runtime_contracts, test_narrow_service_ports_and_domain_free_host_base);
ARK_REGISTER_TEST(runtime_contracts, test_manifest_declared_port_contracts);
ARK_REGISTER_TEST(runtime_contracts, test_arcaea_bindings_isolation_and_loader_decomposition);
ARK_REGISTER_TEST(runtime_contracts, test_event_transport_backbone_convergence);
ARK_REGISTER_TEST(runtime_contracts, test_crash_guard_boot_stability_handoff);
ARK_REGISTER_TEST(runtime_contracts, test_di_convergence_and_multi_instance_isolation);
ARK_REGISTER_TEST(runtime_contracts, test_frame_hot_observability_and_atrace_markers);
ARK_REGISTER_TEST(runtime_contracts, test_core_fabric_loader_split_and_profile_source_injection);
ARK_REGISTER_TEST(runtime_contracts, test_strongly_typed_module_deps_and_narrow_core_facets);
ARK_REGISTER_TEST(runtime_contracts, test_lua_projection_layer_and_script_debug_port_isolation);
ARK_REGISTER_TEST(runtime_contracts, test_phased_boot_and_atrace_observability);
ARK_REGISTER_TEST(runtime_contracts, test_network_sdk_overhaul_and_c_abi_ark_net);
ARK_REGISTER_TEST(runtime_contracts, test_scoped_vfs_dynamic_settings_forms_files_and_lifecycle);
ARK_REGISTER_TEST(runtime_contracts, test_first_party_extension_boot_guard_and_safe_mode_lifecycle);
ARK_REGISTER_TEST(runtime_contracts, test_hybrid_mod_lua_failure_native_teardown_and_fallback);
ARK_REGISTER_TEST(runtime_contracts, test_partial_dependency_resolution_and_host_provided_extensions);
ARK_REGISTER_TEST(runtime_contracts, test_manifest_lua_registrar_table_and_narrow_gameplay_port);

} // namespace ark::tests
