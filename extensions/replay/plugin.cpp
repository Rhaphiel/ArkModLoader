/**
 * Standalone First-Party Replay Recorder, Offline Player & Ghost/PB Pace Extension.
 *
 * Architectural invariant:
 *  - Compiles strictly against public C-ABI headers under `sdk/c_api/` ONLY.
 *  - ZERO includes from `core/`, `runtime/`, `bindings/`, or `lua.h`.
 *  - ZERO link dependencies against `ark_fabric`, `ark_loader`, `ark_kernel`, or `ark_runtime`.
 *  - Consumes kernel services exclusively via `ArkHostAPI` v2.0 (host-issued `ArkModContext*`,
 *    generation-checked `ArkSceneHandle`, zero-JSON binary ModBus events, and `ark:lua_bridge`)
 *    and ModBus domain tables (`ark:gameplay`, `ark:input_pipeline`, `ark:ui_tree`, `ark:geometry`,
 *    `ark:modes`).
 *  - Exports `("ark", "replay")` (`ArkReplayAPI` v1.0) onto ModBus, registers full `ark.replay.*`
 *    (27 functions) into Lua via `ark:lua_bridge`, and writes bit-exact `ARKREP01` v1 `.arkrep`
 *    binary archives (with IEEE 802.3 CRC32) & `pb_index.dat`.
 */

#include "replay_engine.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <utility>

namespace ark_replay_ext {
namespace {

namespace fs = std::filesystem;


std::atomic<StandaloneReplayExtension*> g_ext{nullptr};
std::unique_ptr<StandaloneReplayExtension> g_owned_ext;

} // namespace

StandaloneReplayExtension* active_extension() noexcept {
    return g_ext.load(std::memory_order_acquire);
}

bool StandaloneReplayExtension::init(const ArkModContext* ctx, const ArkHostAPI* host) {
    if (!sdk_.bind(ctx, host) || !sdk_.lifecycle()) return false;
    sandbox_mode_.store(sdk_.sandbox_mode(), std::memory_order_release);

    const std::string_view dir = sdk_.data_dir();
    if (!dir.empty()) {
        std::lock_guard lock(mutex_);
        default_replays_dir_ = std::string(dir);
        replays_dir_ = default_replays_dir_;
        std::error_code ec;
        fs::create_directories(replays_dir_, ec);
        load_pb_index_locked();
    }

    if (!refresh_domain_apis()) {
        sdk_.reset();
        return false;
    }

    auto se_sub = sdk_.on_scene_enter(
        [](const ArkSceneEventInfo* ev, void* ud) {
            if (ev && ud) static_cast<StandaloneReplayExtension*>(ud)->on_scene_enter(*ev);
        },
        this);
    auto sx_sub = sdk_.on_scene_exit(
        [](const ArkSceneEventInfo* ev, void* ud) {
            if (ev && ud) static_cast<StandaloneReplayExtension*>(ud)->on_scene_exit(*ev);
        },
        this);

    auto sub_bin = [&](const char* topic, ArkModBinaryEventCallback cb) -> bool {
        auto sub = sdk_.on_binary_event(topic, cb, this);
        if (!sub) return false;
        subs_.add(std::move(sub));
        return true;
    };

    const bool ok_scene = static_cast<bool>(se_sub) && static_cast<bool>(sx_sub);
    subs_.add(std::move(se_sub));
    subs_.add(std::move(sx_sub));

    const bool ok_subs =
        ok_scene &&
        sub_bin(ARK_EVENT_TOPIC_SANDBOX_CHANGED,
                [](const ArkModBinaryEvent* ev, void* ud) {
                    if (const auto* p = ark::sdk::decode_binary_event<ArkSandboxChangedEvent, ARK_EVENT_TAG_SANDBOX_CHANGED>(ev); p && ud) {
                        auto* self = static_cast<StandaloneReplayExtension*>(ud);
                        self->sandbox_mode_.store(p->mode, std::memory_order_release);
                        if (p->mode != ARK_SANDBOX_OFFLINE) self->stop_playback();
                    }
                }) &&
        sub_bin(ARK_EVENT_TOPIC_MOD_UNLOADED,
                [](const ArkModBinaryEvent* ev, void* ud) {
                    if (const auto* p = ark::sdk::decode_binary_event<ArkModUnloadedEvent, ARK_EVENT_TAG_MOD_UNLOADED>(ev); p && ud) {
                        static_cast<StandaloneReplayExtension*>(ud)->unregister_mod(p->mod_id);
                    }
                }) &&
        sub_bin(ARK_GAMEPLAY_TOPIC_CHART_READY,
                [](const ArkModBinaryEvent* ev, void* ud) {
                    if (const auto* p = ark::sdk::decode_binary_event<ArkGameplayChartReadyEvent, ARK_GAMEPLAY_TAG_CHART_READY>(ev); p && ud) {
                        static_cast<StandaloneReplayExtension*>(ud)->on_chart_ready(*p);
                    }
                }) &&
        sub_bin(ARK_GAMEPLAY_TOPIC_FRAME,
                [](const ArkModBinaryEvent* ev, void* ud) {
                    if (const auto* p = ark::sdk::decode_binary_event<ArkGameplayFrameEvent, ARK_GAMEPLAY_TAG_FRAME>(ev); p && ud) {
                        static_cast<StandaloneReplayExtension*>(ud)->on_gameplay_frame(p->snapshot);
                    }
                }) &&
        sub_bin(ARK_GAMEPLAY_TOPIC_NOTE_JUDGED,
                [](const ArkModBinaryEvent* ev, void* ud) {
                    if (const auto* p = ark::sdk::decode_binary_event<ArkGameplayNoteJudgedEvent, ARK_GAMEPLAY_TAG_NOTE_JUDGED>(ev); p && ud) {
                        static_cast<StandaloneReplayExtension*>(ud)->on_note_judged(*p);
                    }
                }) &&
        sub_bin(ARK_GAMEPLAY_TOPIC_TOUCH_SAMPLE,
                [](const ArkModBinaryEvent* ev, void* ud) {
                    if (const auto* p = ark::sdk::decode_binary_event<ArkGameplayTouchSampleEvent, ARK_GAMEPLAY_TAG_TOUCH_SAMPLE>(ev); p && ud) {
                        static_cast<StandaloneReplayExtension*>(ud)->on_touch_sample(*p);
                    }
                }) &&
        sub_bin(ARK_GAMEPLAY_TOPIC_EXIT,
                [](const ArkModBinaryEvent* ev, void* ud) {
                    if (const auto* p = ark::sdk::decode_binary_event<ArkGameplayExitEvent, ARK_GAMEPLAY_TAG_EXIT>(ev); p && ud) {
                        static_cast<StandaloneReplayExtension*>(ud)->on_gameplay_exit(*p);
                    }
                });

    if (!ok_subs) {
        shutdown();
        return false;
    }

    api_export_ = sdk_.export_api(ARK_REPLAY_API_NAME,
                                  ARK_REPLAY_API_VERSION,
                                  &kReplayApiTable,
                                  static_cast<uint32_t>(sizeof(ArkReplayAPI)));
    if (!api_export_) {
        shutdown();
        return false;
    }

    lua_registered_ = register_replay_lua_namespace(sdk_.ctx(), sdk_.lua());
    load_persisted_config();
    register_mod_settings();

    sdk_.log(ARK_LOG_INFO, kMetadata.id,
             lua_registered_
                 ? "Standalone C-ABI replay extension initialized (ArkReplayAPI + ark.replay.*)"
                 : "Standalone C-ABI replay extension initialized (ArkReplayAPI only; no Lua host attached)");
    return true;
}

void StandaloneReplayExtension::shutdown() {
    if (services_ && ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, settings_mod_clear_items) &&
        services_->settings_mod_clear_items) {
        (void)services_->settings_mod_clear_items(kMetadata.id, nullptr, nullptr);
    }
    {
        std::lock_guard lock(mutex_);
        replay_list_bindings_.clear();
        selected_replay_id_.clear();
    }
    stop_playback();
    destroy_ghost_hud();
    destroy_judgement_hud();

    std::vector<ArkLuaCallbackRef> refs_to_release;
    {
        std::lock_guard lock(mutex_);
        for (const auto& e : ghost_listeners_) refs_to_release.push_back(e.cb_ref);
        for (const auto& e : recorded_listeners_) refs_to_release.push_back(e.cb_ref);
        ghost_listeners_.clear();
        recorded_listeners_.clear();
    }

    if (sdk_.bound()) {
        if (sdk_.lua() && sdk_.lua()->lua_release_callback) {
            for (ArkLuaCallbackRef ref : refs_to_release) {
                sdk_.lua()->lua_release_callback(sdk_.ctx(), ref);
            }
        }
        if (lua_registered_) {
            unregister_replay_lua_namespace(sdk_.ctx(), sdk_.lua());
            lua_registered_ = false;
        }
    }
    api_export_.reset();
    subs_.clear();
    gameplay_ = nullptr;
    input_pipeline_ = nullptr;
    ui_tree_ = nullptr;
    geometry_ = nullptr;
    services_ = nullptr;
    platform_ = nullptr;
    sdk_.reset();
}

void StandaloneReplayExtension::set_auto_record(bool en) noexcept {
    auto_record_.store(en, std::memory_order_release);
}

bool StandaloneReplayExtension::is_auto_record_enabled() const noexcept {
    return auto_record_.load(std::memory_order_acquire);
}

bool StandaloneReplayExtension::is_recording() const {
    std::lock_guard lock(mutex_);
    return recording_;
}

std::string StandaloneReplayExtension::replays_dir() const {
    std::lock_guard lock(mutex_);
    return replays_dir_;
}

std::string StandaloneReplayExtension::default_replays_dir() const {
    std::lock_guard lock(mutex_);
    return default_replays_dir_;
}

bool StandaloneReplayExtension::set_replays_dir(std::string_view dir, std::string* out_error) {
    while (!dir.empty() && (dir.front() == ' ' || dir.front() == '\t' || dir.front() == '\r' || dir.front() == '\n')) {
        dir.remove_prefix(1);
    }
    while (!dir.empty() && (dir.back() == ' ' || dir.back() == '\t' || dir.back() == '\r' || dir.back() == '\n')) {
        dir.remove_suffix(1);
    }

    std::string target;
    {
        std::lock_guard lock(mutex_);
        target = dir.empty() ? default_replays_dir_ : std::string(dir);
    }
    if (target.empty()) {
        return fail(out_error, "replay directory path is empty");
    }
    std::error_code ec;
    fs::create_directories(target, ec);
    if (ec || !fs::is_directory(target, ec)) {
        return fail(out_error, "cannot create or access replay directory");
    }

    std::lock_guard lock(mutex_);
    if (replays_dir_ != target) {
        replays_dir_ = std::move(target);
        pending_saves_.clear();
        memory_replays_.clear();
        pb_index_.clear();
        load_pb_index_locked();
    }
    return true;
}

std::vector<std::string> StandaloneReplayExtension::snapshot_active_modifiers() const {
    const auto* modes = sdk_.import_api<ArkModesAPI>(ARK_MODES_API_MOD_ID, ARK_MODES_API_NAME,
                                                     ARK_MODES_API_MODIFIER_VISITOR_VERSION);
    if (!modes) return {};
    std::vector<std::string> out;
    if (ARK_API_HAS_FIELD(modes, ArkModesAPI, visit_active_modifiers) && modes->visit_active_modifiers) {
        modes->visit_active_modifiers(
            [](const char* id, void* ud) {
                if (id && ud) static_cast<std::vector<std::string>*>(ud)->emplace_back(id);
            },
            &out);
    }
    return out;
}

void StandaloneReplayExtension::set_auto_pb_ghost(bool en) noexcept {
    auto_pb_ghost_.store(en, std::memory_order_release);
}

bool StandaloneReplayExtension::is_auto_pb_ghost_enabled() const noexcept {
    return auto_pb_ghost_.load(std::memory_order_acquire);
}

void StandaloneReplayExtension::set_ghost_hud_enabled(bool en) {
    ghost_hud_enabled_.store(en, std::memory_order_release);
    if (!en) destroy_ghost_hud();
}

bool StandaloneReplayExtension::is_ghost_hud_enabled() const noexcept {
    return ghost_hud_enabled_.load(std::memory_order_acquire);
}

bool StandaloneReplayExtension::load_ghost(std::string_view owner_mod_id,
                                           std::string_view replay_id,
                                           std::string_view label,
                                           std::string* out_error) {
    auto loaded = load_replay(replay_id, out_error);
    if (!loaded) return false;
    std::lock_guard lock(mutex_);
    ghost_active_ = true;
    ghost_owner_mod_ = std::string(owner_mod_id);
    ghost_label_ = label.empty() ? ("GHOST " + loaded->summary.replay_id) : std::string(label);
    ghost_data_ = std::move(*loaded);
    last_ghost_pace_ = ArkGhostPaceSnapshot{};
    last_ghost_pace_.active = true;
    copy_cstr(last_ghost_pace_.ghost_id, sizeof(last_ghost_pace_.ghost_id), ghost_data_.summary.replay_id);
    copy_cstr(last_ghost_pace_.ghost_label, sizeof(last_ghost_pace_.ghost_label), ghost_label_);
    has_last_emitted_pace_ = false;
    return true;
}

void StandaloneReplayExtension::clear_ghost() {
    {
        std::lock_guard lock(mutex_);
        ghost_active_ = false;
        ghost_owner_mod_.clear();
        ghost_label_.clear();
        ghost_data_ = ReplayData{};
        last_ghost_pace_ = ArkGhostPaceSnapshot{};
        has_last_emitted_pace_ = false;
    }
    destroy_ghost_hud();
}

bool StandaloneReplayExtension::get_ghost_pace(ArkGhostPaceSnapshot* out) const {
    if (!out) return false;
    std::lock_guard lock(mutex_);
    *out = last_ghost_pace_;
    return true;
}

uint64_t StandaloneReplayExtension::add_ghost_update_listener(std::string_view owner_mod_id,
                                                              ArkLuaCallbackRef cb_ref) {
    std::lock_guard lock(mutex_);
    const uint64_t h = next_listener_handle_++;
    ghost_listeners_.push_back(LuaListenerEntry{h, std::string(owner_mod_id), cb_ref});
    return h;
}

bool StandaloneReplayExtension::remove_ghost_update_listener(uint64_t handle) {
    ArkLuaCallbackRef to_release = ARK_INVALID_LUA_CALLBACK_REF;
    {
        std::lock_guard lock(mutex_);
        auto it = std::find_if(ghost_listeners_.begin(), ghost_listeners_.end(),
                               [handle](const LuaListenerEntry& e) { return e.handle == handle; });
        if (it == ghost_listeners_.end()) return false;
        to_release = it->cb_ref;
        ghost_listeners_.erase(it);
    }
    if (to_release != ARK_INVALID_LUA_CALLBACK_REF && sdk_.bound() && sdk_.lua() &&
        sdk_.lua()->lua_release_callback) {
        sdk_.lua()->lua_release_callback(sdk_.ctx(), to_release);
    }
    return true;
}

uint64_t StandaloneReplayExtension::add_replay_recorded_listener(std::string_view owner_mod_id,
                                                                 ArkLuaCallbackRef cb_ref) {
    std::lock_guard lock(mutex_);
    const uint64_t h = next_listener_handle_++;
    recorded_listeners_.push_back(LuaListenerEntry{h, std::string(owner_mod_id), cb_ref});
    return h;
}

bool StandaloneReplayExtension::remove_replay_recorded_listener(uint64_t handle) {
    ArkLuaCallbackRef to_release = ARK_INVALID_LUA_CALLBACK_REF;
    {
        std::lock_guard lock(mutex_);
        auto it = std::find_if(recorded_listeners_.begin(), recorded_listeners_.end(),
                               [handle](const LuaListenerEntry& e) { return e.handle == handle; });
        if (it == recorded_listeners_.end()) return false;
        to_release = it->cb_ref;
        recorded_listeners_.erase(it);
    }
    if (to_release != ARK_INVALID_LUA_CALLBACK_REF && sdk_.bound() && sdk_.lua() &&
        sdk_.lua()->lua_release_callback) {
        sdk_.lua()->lua_release_callback(sdk_.ctx(), to_release);
    }
    return true;
}

void StandaloneReplayExtension::unregister_mod(std::string_view mod_id) {
    if (mod_id.empty()) return;
    bool stop_pb = false;
    bool drop_ghost = false;
    std::vector<ArkLuaCallbackRef> to_release;
    {
        std::lock_guard lock(mutex_);
        if (playback_active_ && playback_owner_mod_ == mod_id) stop_pb = true;
        if (ghost_active_ && ghost_owner_mod_ == mod_id) drop_ghost = true;
        auto prune = [&](std::vector<LuaListenerEntry>& vec) {
            for (auto it = vec.begin(); it != vec.end();) {
                if (it->owner_mod_id == mod_id) {
                    to_release.push_back(it->cb_ref);
                    it = vec.erase(it);
                } else {
                    ++it;
                }
            }
        };
        prune(ghost_listeners_);
        prune(recorded_listeners_);
    }
    if (sdk_.bound() && sdk_.lua() && sdk_.lua()->lua_release_callback) {
        for (ArkLuaCallbackRef ref : to_release) {
            sdk_.lua()->lua_release_callback(sdk_.ctx(), ref);
        }
    }
    if (stop_pb) stop_playback();
    if (drop_ghost) clear_ghost();
}

bool StandaloneReplayExtension::refresh_domain_apis() {
    if (!sdk_.bound()) return false;

    gameplay_ = sdk_.import_api<ArkGameplayAPI>(ARK_GAMEPLAY_API_MOD_ID, ARK_GAMEPLAY_API_NAME,
                                                (1u << 16) | 0u);
    if (!gameplay_) return false;

    input_pipeline_ = sdk_.import_api<ArkInputPipelineAPI>(ARK_INPUT_PIPELINE_API_MOD_ID,
                                                           ARK_INPUT_PIPELINE_API_NAME,
                                                           (1u << 16) | 0u);
    ui_tree_ = sdk_.import_api<ArkUiTreeAPI>(ARK_UI_TREE_API_MOD_ID, ARK_UI_TREE_API_NAME,
                                             ARK_UI_TREE_API_VERSION);
    geometry_ = sdk_.import_api<ArkGeometryAPI>(ARK_GEOMETRY_API_MOD_ID, ARK_GEOMETRY_API_NAME,
                                                ARK_GEOMETRY_API_VERSION);
    services_ = sdk_.import_api<ArkRuntimeServicesAPI>(ARK_RUNTIME_SERVICES_API_MOD_ID,
                                                       ARK_RUNTIME_SERVICES_API_NAME,
                                                       (1u << 16) | 3u);
    platform_ = sdk_.import_api<ArkPlatformBridgeAPI>(ARK_PLATFORM_BRIDGE_API_MOD_ID,
                                                      ARK_PLATFORM_BRIDGE_API_NAME,
                                                      ARK_PLATFORM_BRIDGE_API_VERSION);
    return true;
}

std::optional<ArkGhostPaceSnapshot> StandaloneReplayExtension::compute_and_store_ghost_pace_locked(
    int32_t t_ms, const ArkGameplaySnapshot& live, bool force_emit) {
    const auto cp = sample_checkpoint_at(ghost_data_.checkpoints, t_ms);
    ArkGhostPaceSnapshot p{};
    p.active = true;
    copy_cstr(p.ghost_id, sizeof(p.ghost_id), ghost_data_.summary.replay_id);
    copy_cstr(p.ghost_label, sizeof(p.ghost_label), ghost_label_);
    p.time_ms = t_ms;
    p.live_score = live.score;
    p.ghost_score = cp.score;
    p.score_delta = p.live_score - p.ghost_score;
    p.live_ex_score = compute_ex_score(live.max_pure, live.pure);
    p.ghost_ex_score = cp.ex_score;
    p.ex_delta = p.live_ex_score - p.ghost_ex_score;
    p.live_combo = live.combo;
    p.ghost_combo = cp.combo;
    p.combo_delta = p.live_combo - p.ghost_combo;
    p.ghost_hp = cp.hp;
    p.progress_ratio = (ghost_data_.summary.duration_ms > 0)
        ? std::clamp(static_cast<float>(t_ms) / static_cast<float>(ghost_data_.summary.duration_ms), 0.0f, 1.0f)
        : 0.0f;
    p.pace_sign = (p.score_delta > 0) ? 1 : ((p.score_delta < 0) ? -1 : 0);
    p.ghost_max_pure = cp.max_pure;
    p.ghost_pure = cp.pure;
    p.ghost_far = cp.far;
    p.ghost_lost = cp.lost;
    last_ghost_pace_ = p;
    if (force_emit || !has_last_emitted_pace_ ||
        p.score_delta != last_emitted_score_delta_ ||
        p.ghost_score != last_emitted_ghost_score_) {
        has_last_emitted_pace_ = true;
        last_emitted_score_delta_ = p.score_delta;
        last_emitted_ghost_score_ = p.ghost_score;
        return p;
    }
    return std::nullopt;
}

void StandaloneReplayExtension::publish_ghost_pace(const ArkGhostPaceSnapshot& pace) {
    if (sdk_.bound() && sdk_.host()->publish_binary_event) {
        (void)sdk_.host()->publish_binary_event(sdk_.ctx(), ARK_REPLAY_TOPIC_GHOST_PACE,
                                                ARK_REPLAY_TAG_GHOST_PACE,
                                                &pace, static_cast<uint32_t>(sizeof(pace)));
    }
}

void StandaloneReplayExtension::notify_ghost_listeners(const ArkGhostPaceSnapshot& pace) {
    if (!sdk_.bound() || !sdk_.lua() ||
        !ARK_API_HAS_FIELD(sdk_.lua(), ArkHostLuaBridgeAPI, lua_invoke_callback) ||
        !sdk_.lua()->lua_invoke_callback) {
        return;
    }
    std::vector<ArkLuaCallbackRef> refs;
    {
        std::lock_guard lock(mutex_);
        refs.reserve(ghost_listeners_.size());
        for (const auto& e : ghost_listeners_) refs.push_back(e.cb_ref);
    }
    struct Payload {
        const ArkHostLuaBridgeAPI* lua;
        const ArkGhostPaceSnapshot* pace;
    } payload{sdk_.lua(), &pace};
    for (ArkLuaCallbackRef ref : refs) {
        (void)sdk_.lua()->lua_invoke_callback(
            sdk_.ctx(), ref,
            [](ArkLuaCallContext* call, void* ud) {
                const auto* p = static_cast<const Payload*>(ud);
                push_ghost_pace_arg(call, p->lua, *p->pace);
            },
            &payload);
    }
}

void StandaloneReplayExtension::notify_replay_recorded_listeners(const ReplaySummary& summary) {
    if (!sdk_.bound() || !sdk_.lua() ||
        !ARK_API_HAS_FIELD(sdk_.lua(), ArkHostLuaBridgeAPI, lua_invoke_callback) ||
        !sdk_.lua()->lua_invoke_callback) {
        return;
    }
    std::vector<ArkLuaCallbackRef> refs;
    {
        std::lock_guard lock(mutex_);
        refs.reserve(recorded_listeners_.size());
        for (const auto& e : recorded_listeners_) refs.push_back(e.cb_ref);
    }
    struct Payload {
        const ArkHostLuaBridgeAPI* lua;
        const ReplaySummary* summary;
    } payload{sdk_.lua(), &summary};
    for (ArkLuaCallbackRef ref : refs) {
        (void)sdk_.lua()->lua_invoke_callback(
            sdk_.ctx(), ref,
            [](ArkLuaCallContext* call, void* ud) {
                const auto* p = static_cast<const Payload*>(ud);
                push_replay_summary_arg(call, p->lua, *p->summary);
            },
            &payload);
    }
}

const ArkReplayAPI StandaloneReplayExtension::kReplayApiTable{
    ARK_REPLAY_API_VERSION,
    static_cast<uint32_t>(sizeof(ArkReplayAPI)),
    []() -> bool { return g_ext.load(std::memory_order_acquire) != nullptr; },
    [](bool enabled) {
        if (auto* s = g_ext.load(std::memory_order_acquire)) s->set_auto_record(enabled);
    },
    []() -> bool {
        auto* s = g_ext.load(std::memory_order_acquire);
        return s && s->is_auto_record_enabled();
    },
    []() -> bool {
        auto* s = g_ext.load(std::memory_order_acquire);
        return s && s->is_recording();
    },
    [](const char* song_id, int32_t diff) -> bool {
        auto* s = g_ext.load(std::memory_order_acquire);
        return s && song_id && song_id[0] && s->start_recording(song_id, diff, 0, {});
    },
    [](char* out_id, size_t out_cap) -> bool {
        auto* s = g_ext.load(std::memory_order_acquire);
        if (!s) return false;
        const auto sum = s->stop_recording(true);
        if (!sum) return false;
        copy_cstr(out_id, out_cap, sum->replay_id);
        return true;
    },
    [](const char* mod_id, const char* replay_id, bool launch_song, bool free_camera) -> bool {
        auto* s = g_ext.load(std::memory_order_acquire);
        if (!s || !mod_id || !replay_id) return false;
        ReplayPlaybackOptions opts;
        opts.launch_song = launch_song;
        opts.free_camera = free_camera;
        return s->start_playback(mod_id, replay_id, opts);
    },
    []() {
        if (auto* s = g_ext.load(std::memory_order_acquire)) s->stop_playback();
    },
    [](int32_t target_ms) -> bool {
        auto* s = g_ext.load(std::memory_order_acquire);
        return s && s->seek_playback(target_ms);
    },
    [](bool enabled) -> bool {
        auto* s = g_ext.load(std::memory_order_acquire);
        return s && s->set_free_camera(enabled);
    },
    [](ArkReplayPlaybackSnapshot* out) -> bool {
        auto* s = g_ext.load(std::memory_order_acquire);
        return s && s->get_playback_snapshot(out);
    },
    [](bool enabled) {
        if (auto* s = g_ext.load(std::memory_order_acquire)) s->set_auto_pb_ghost(enabled);
    },
    [](bool enabled) {
        if (auto* s = g_ext.load(std::memory_order_acquire)) s->set_ghost_hud_enabled(enabled);
    },
    [](const char* mod_id, const char* replay_id, const char* label) -> bool {
        auto* s = g_ext.load(std::memory_order_acquire);
        return s && mod_id && replay_id && s->load_ghost(mod_id, replay_id, label ? label : "");
    },
    []() {
        if (auto* s = g_ext.load(std::memory_order_acquire)) s->clear_ghost();
    },
    [](ArkGhostPaceSnapshot* out) -> bool {
        auto* s = g_ext.load(std::memory_order_acquire);
        return s && s->get_ghost_pace(out);
    },
    [](const char* song_id, int32_t diff, char* out_id, size_t out_cap) -> bool {
        auto* s = g_ext.load(std::memory_order_acquire);
        return s && song_id && s->get_pb_replay_id(song_id, diff, out_id, out_cap);
    },
    [](const char* mod_id) {
        if (auto* s = g_ext.load(std::memory_order_acquire); s && mod_id) s->unregister_mod(mod_id);
    },
};

} // namespace ark_replay_ext

ARK_SDK_PLUGIN_EXPORT uint32_t ark_mod_min_api_version(void) {
    return ARK_API_MAKE_VERSION(2u, 0u);
}

ARK_SDK_PLUGIN_EXPORT bool ark_mod_init(const ArkModContext* ctx,
                                        const ArkHostAPI* host,
                                        const ArkModMetadata** out_meta) {
    if (!ctx || !host || !out_meta ||
        !ARK_API_HAS_FIELD(host, ArkHostAPI, unsubscribe_binary_event) ||
        !host->import_mod_api || !host->export_mod_api || !host->unexport_mod_api ||
        !host->subscribe_binary_event || !host->unsubscribe_binary_event ||
        !host->publish_binary_event) {
        return false;
    }

    auto inst = std::make_unique<ark_replay_ext::StandaloneReplayExtension>();
    ark_replay_ext::g_ext.store(inst.get(), std::memory_order_release);
    if (!inst->init(ctx, host)) {
        ark_replay_ext::g_ext.store(nullptr, std::memory_order_release);
        return false;
    }
    ark_replay_ext::g_owned_ext = std::move(inst);
    *out_meta = &ark_replay_ext::kMetadata;
    return true;
}

ARK_SDK_PLUGIN_EXPORT void ark_mod_shutdown(void) {
    auto inst = std::move(ark_replay_ext::g_owned_ext);
    ark_replay_ext::g_ext.store(nullptr, std::memory_order_release);
    if (inst) {
        inst->shutdown();
    }
}
