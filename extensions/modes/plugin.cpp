/**
 * Standalone First-Party Extended Modes Extension (`ark.modes`).
 *
 * Compiles strictly against `sdk/c_api/` ONLY with zero links to any internal
 * ArkModLoader library. Exports ONLY the three frozen plugin entry symbols:
 * `ark_mod_min_api_version`, `ark_mod_init`, `ark_mod_shutdown`.
 */

#include "modes_engine.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <limits>
#include <sstream>
#include <unordered_set>

namespace ark_modes_ext {
namespace {


std::atomic<StandaloneModesExtension*> g_ext{nullptr};
std::unique_ptr<StandaloneModesExtension> g_owned_ext;

void copy_cstr(char* dst, size_t cap, std::string_view src) noexcept {
    if (!dst || cap == 0) return;
    const size_t n = std::min(src.size(), cap - 1);
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

// ============================================================================
// C-ABI ModBus Trampolines ("ark:modes" v1.1)
// ============================================================================

bool capi_is_ready(void) {
    return g_ext.load(std::memory_order_acquire) != nullptr;
}

bool capi_is_course_scene_active(void) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    return svc && svc->is_course_scene_active();
}

bool capi_set_modifier_enabled(const char* modifier_id, bool enabled, bool replace_conflicts) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    if (!svc || !modifier_id || !modifier_id[0]) return false;
    return svc->set_modifier_enabled(modifier_id, enabled, replace_conflicts).ok;
}

bool capi_is_modifier_enabled(const char* modifier_id) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    if (!svc || !modifier_id || !modifier_id[0]) return false;
    return svc->is_modifier_enabled(modifier_id);
}

size_t capi_active_modifier_count(void) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    return svc ? svc->active_modifier_ids().size() : 0;
}

bool capi_has_gameplay_affecting_modifiers(void) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    return svc && svc->has_gameplay_affecting_modifiers();
}

bool capi_set_modifier_config(const char* modifier_id, const char* key, const char* value) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    if (!svc || !modifier_id || !key || !value) return false;
    return svc->set_modifier_config(modifier_id, key, value);
}

bool capi_get_modifier_config(const char* modifier_id, const char* key, char* out_buf, size_t out_cap) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    if (!svc || !modifier_id || !key || !out_buf || out_cap == 0) return false;
    const auto v = svc->get_modifier_config(modifier_id, key);
    if (!v) return false;
    copy_cstr(out_buf, out_cap, *v);
    return true;
}

size_t capi_course_count(void) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    return svc ? svc->list_courses().size() : 0;
}

bool capi_start_course(const char* course_id, uint64_t seed) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    if (!svc || !course_id || !course_id[0]) return false;
    return svc->start_course(course_id, seed, true);
}

bool capi_abort_course(void) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    return svc && svc->abort_course("c_abi_abort");
}

bool capi_get_active_course_run(ArkCourseRunSnapshot* out_snapshot) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    if (!svc || !out_snapshot) return false;
    std::memset(out_snapshot, 0, sizeof(*out_snapshot));
    const auto run = svc->active_course_run();
    if (!run) return false;
    out_snapshot->active = run->active;
    out_snapshot->completed = run->completed;
    out_snapshot->failed = run->failed;
    out_snapshot->run_id = run->run_id;
    out_snapshot->stage_index = run->stage_index;
    out_snapshot->stage_count = static_cast<int32_t>(run->resolved_stages.size());
    out_snapshot->current_hp = run->current_hp;
    out_snapshot->total_score = run->total_score;
    out_snapshot->max_combo = run->max_combo;
    out_snapshot->total_max_pure = run->total_max_pure;
    out_snapshot->total_pure = run->total_pure;
    out_snapshot->total_far = run->total_far;
    out_snapshot->total_lost = run->total_lost;
    copy_cstr(out_snapshot->course_id, sizeof(out_snapshot->course_id), run->course_id);
    if (run->stage_index >= 0 && static_cast<size_t>(run->stage_index) < run->resolved_stages.size()) {
        const auto& st = run->resolved_stages[static_cast<size_t>(run->stage_index)];
        copy_cstr(out_snapshot->current_song_id, sizeof(out_snapshot->current_song_id), st.song_id);
        out_snapshot->current_difficulty = st.difficulty;
    }
    return true;
}

void capi_unregister_mod(const char* mod_id) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    if (svc && mod_id && mod_id[0]) svc->unregister_mod(mod_id);
}

void capi_visit_active_modifiers(ArkActiveModifierVisitor visitor, void* user_data) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    if (!svc || !visitor) return;
    for (const auto& id : svc->active_modifier_ids()) {
        visitor(id.c_str(), user_data);
    }
}

const ArkModesAPI kModesApi = {
    ARK_MODES_API_VERSION,
    static_cast<uint32_t>(sizeof(ArkModesAPI)),
    &capi_is_ready,
    &capi_is_course_scene_active,
    &capi_set_modifier_enabled,
    &capi_is_modifier_enabled,
    &capi_active_modifier_count,
    &capi_has_gameplay_affecting_modifiers,
    &capi_set_modifier_config,
    &capi_get_modifier_config,
    &capi_course_count,
    &capi_start_course,
    &capi_abort_course,
    &capi_get_active_course_run,
    &capi_unregister_mod,
    &capi_visit_active_modifiers,
    [](const char* const* ids, size_t count, const ArkReplayModifierConfig* config, size_t config_count) {
        auto* svc = g_ext.load(std::memory_order_acquire);
        return svc && svc->begin_replay_modifiers(ids, count, config, config_count);
    },
    [] {
        if (auto* svc = g_ext.load(std::memory_order_acquire)) svc->end_replay_modifiers();
    },
};

constexpr ArkModMetadata kMetadata{
    "ark.modes",
    "Ark Custom Courses & Composable Modifiers Extension",
    "1.0.0",
    ARK_CAP_HUD_OVERLAY | ARK_CAP_CUSTOM_CHART | ARK_CAP_SONG_SELECT,
    0,
};

} // namespace

bool fail(std::string* out_error, std::string_view msg) {
    if (out_error) *out_error = std::string(msg);
    return false;
}

bool is_safe_id(std::string_view id) noexcept {
    if (id.empty() || id.size() > 120) return false;
    for (unsigned char c : id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.' || c == ':';
        if (!ok) return false;
    }
    return true;
}

uint64_t splitmix64(uint64_t& x) noexcept {
    uint64_t z = (x += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

uint64_t hash_fnv1a64(std::string_view s) noexcept {
    uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : s) {
        h ^= static_cast<uint64_t>(c);
        h *= 1099511628211ULL;
    }
    return h;
}

int64_t now_unix_sec() noexcept {
    using namespace std::chrono;
    return duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
}

float parse_finite_float(std::string_view s, float fallback) noexcept {
    if (s.empty()) return fallback;
    std::string tmp(s);
    char* end = nullptr;
    const float v = std::strtof(tmp.c_str(), &end);
    if (end == tmp.c_str() || !std::isfinite(v)) return fallback;
    return v;
}

int32_t parse_i32(std::string_view s, int32_t fallback) noexcept {
    if (s.empty()) return fallback;
    std::string tmp(s);
    char* end = nullptr;
    const long v = std::strtol(tmp.c_str(), &end, 10);
    if (end == tmp.c_str()) return fallback;
    return static_cast<int32_t>(v);
}

std::string setting_id_for_modifier(std::string_view modifier_id) {
    std::string out = "modes.mod.";
    for (char c : modifier_id) {
        out.push_back((c == ':') ? '.' : c);
    }
    return out;
}

/* ---------- AFF Chart Modifier Preprocessor (Mirror / Random / S-Random) ---------- */

StandaloneModesExtension* active_extension() noexcept {
    return g_ext.load(std::memory_order_acquire);
}

// ============================================================================
// Static Helpers
// ============================================================================

std::string StandaloneModesExtension::compute_course_grade(int32_t total_score, int32_t stage_count) {
    const int32_t stages = std::max<int32_t>(1, stage_count);
    const int32_t avg = total_score / stages;
    if (avg >= 9900000) return "EX+";
    if (avg >= 9800000) return "EX";
    if (avg >= 9500000) return "AA";
    if (avg >= 9200000) return "A";
    if (avg >= 8900000) return "B";
    if (avg >= 8600000) return "C";
    return "D";
}

std::string_view StandaloneModesExtension::category_name(ArkModifierCategory cat) noexcept {
    switch (cat) {
        case ARK_MOD_CAT_VISUAL:    return "visual";
        case ARK_MOD_CAT_CHART:     return "chart";
        case ARK_MOD_CAT_TIMING:    return "timing";
        case ARK_MOD_CAT_GAUGE:     return "gauge";
        case ARK_MOD_CAT_ASSIST:    return "assist";
        case ARK_MOD_CAT_CHALLENGE: return "challenge";
    }
    return "challenge";
}

std::optional<ArkModifierCategory> StandaloneModesExtension::parse_category(std::string_view s) noexcept {
    if (s == "visual")    return ARK_MOD_CAT_VISUAL;
    if (s == "chart")     return ARK_MOD_CAT_CHART;
    if (s == "timing")    return ARK_MOD_CAT_TIMING;
    if (s == "gauge")     return ARK_MOD_CAT_GAUGE;
    if (s == "assist")    return ARK_MOD_CAT_ASSIST;
    if (s == "challenge") return ARK_MOD_CAT_CHALLENGE;
    return std::nullopt;
}

std::string_view StandaloneModesExtension::gauge_mode_name(ArkCourseGaugeMode mode) noexcept {
    switch (mode) {
        case ARK_COURSE_GAUGE_NORMAL:    return "normal";
        case ARK_COURSE_GAUGE_HARD:      return "hard";
        case ARK_COURSE_GAUGE_TEMPEST:   return "tempest";
        case ARK_COURSE_GAUGE_FATALIS:   return "fatalis";
        case ARK_COURSE_GAUGE_CARRYOVER: return "carryover";
    }
    return "carryover";
}

std::optional<ArkCourseGaugeMode> StandaloneModesExtension::parse_gauge_mode(std::string_view s) noexcept {
    if (s == "normal")    return ARK_COURSE_GAUGE_NORMAL;
    if (s == "hard")      return ARK_COURSE_GAUGE_HARD;
    if (s == "tempest")   return ARK_COURSE_GAUGE_TEMPEST;
    if (s == "fatalis")   return ARK_COURSE_GAUGE_FATALIS;
    if (s == "carryover") return ARK_COURSE_GAUGE_CARRYOVER;
    return std::nullopt;
}

// ============================================================================
// Init / Shutdown & Event Callbacks
// ============================================================================

bool StandaloneModesExtension::init(const ArkModContext* ctx, const ArkHostAPI* host) {
    if (!sdk_.bind(ctx, host) || !sdk_.lifecycle() || !sdk_.lua()) return false;

    chart_pipeline_ = sdk_.import_api<ArkChartPipelineAPI>(ARK_CHART_PIPELINE_API_MOD_ID,
                                                           ARK_CHART_PIPELINE_API_NAME,
                                                           (1u << 16) | 0u);
    gameplay_ = sdk_.import_api<ArkGameplayAPI>(ARK_GAMEPLAY_API_MOD_ID, ARK_GAMEPLAY_API_NAME,
                                                ARK_GAMEPLAY_API_VERSION);
    input_pipeline_ = sdk_.import_api<ArkInputPipelineAPI>(ARK_INPUT_PIPELINE_API_MOD_ID,
                                                           ARK_INPUT_PIPELINE_API_NAME,
                                                           (1u << 16) | 0u);
    ui_tree_ = sdk_.import_api<ArkUiTreeAPI>(ARK_UI_TREE_API_MOD_ID, ARK_UI_TREE_API_NAME,
                                             ARK_UI_TREE_API_VERSION);
    services_ = sdk_.import_api<ArkRuntimeServicesAPI>(ARK_RUNTIME_SERVICES_API_MOD_ID,
                                                       ARK_RUNTIME_SERVICES_API_NAME,
                                                       (1u << 16) | 3u);
    platform_ = sdk_.import_api<ArkPlatformBridgeAPI>(ARK_PLATFORM_BRIDGE_API_MOD_ID,
                                                      ARK_PLATFORM_BRIDGE_API_NAME,
                                                      ARK_PLATFORM_BRIDGE_API_VERSION);

    sandbox_mode_.store(sdk_.sandbox_mode(), std::memory_order_release);

    seed_builtin_modifiers();
    register_mod_settings();
    restore_builtin_modifiers();
    sync_chart_compile_modifiers();

    if (services_ && services_->hooks_set_default_fallback) {
        (void)services_->hooks_set_default_fallback(kPresentationPoint,
                                                    &StandaloneModesExtension::on_presentation_fallback_cb,
                                                    this);
    }

    api_export_ = sdk_.export_api(ARK_MODES_API_NAME, ARK_MODES_API_VERSION, &kModesApi,
                                  static_cast<uint32_t>(sizeof(ArkModesAPI)));

    subs_.add(sdk_.on_scene_enter(&StandaloneModesExtension::on_scene_enter_cb, this));
    subs_.add(sdk_.on_scene_exit(&StandaloneModesExtension::on_scene_exit_cb, this));
    subs_.add(sdk_.on_binary_event(ARK_EVENT_TOPIC_SANDBOX_CHANGED,
                                   &StandaloneModesExtension::on_sandbox_changed_cb, this));
    subs_.add(sdk_.on_binary_event(ARK_EVENT_TOPIC_MOD_UNLOADED,
                                   &StandaloneModesExtension::on_mod_unloaded_cb, this));
    subs_.add(sdk_.on_binary_event(ARK_GAMEPLAY_TOPIC_CHART_READY,
                                   &StandaloneModesExtension::on_chart_ready_cb, this));
    subs_.add(sdk_.on_binary_event(ARK_GAMEPLAY_TOPIC_SETTLE,
                                   &StandaloneModesExtension::on_settle_cb, this));

    (void)register_modes_lua_bridge(sdk_.ctx(), sdk_.lua(), this);
    return true;
}

void StandaloneModesExtension::shutdown() {
    clear_chart_compile_modifiers();
    clear_builtin_gameplay_modifiers();
    clear_course_overlay();

    // Release retained Lua callbacks cleanly before unregistering namespace.
    std::vector<ArkLuaCallbackRef> to_release;
    {
        std::lock_guard lock(mutex_);
        for (const auto& e : mod_listeners_) to_release.push_back(e.cb_ref);
        for (const auto& e : course_listeners_) to_release.push_back(e.cb_ref);
        mod_listeners_.clear();
        course_listeners_.clear();
    }
    if (sdk_.bound() && sdk_.lua() && sdk_.lua()->lua_release_callback) {
        for (const auto ref : to_release) {
            if (ref != ARK_INVALID_LUA_CALLBACK_REF) sdk_.lua()->lua_release_callback(sdk_.ctx(), ref);
        }
    }

    if (services_ && services_->settings_unregister_callback_owner) {
        services_->settings_unregister_callback_owner(kCallbackOwnerId);
    }
    if (services_ && ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, settings_mod_clear_items) &&
        services_->settings_mod_clear_items) {
        (void)services_->settings_mod_clear_items(kCallbackOwnerId, nullptr, nullptr);
    }
    {
        std::lock_guard lock(mutex_);
        setting_bindings_.clear();
        builtin_setting_bindings_.clear();
    }

    if (sdk_.bound()) {
        unregister_modes_lua_bridge(sdk_.ctx(), sdk_.lua());
    }
    subs_.clear();
    api_export_.reset();
    if (services_ && services_->hooks_set_default_fallback) {
        (void)services_->hooks_set_default_fallback(kPresentationPoint, nullptr, nullptr);
    }

    chart_pipeline_ = nullptr;
    gameplay_ = nullptr;
    input_pipeline_ = nullptr;
    ui_tree_ = nullptr;
    services_ = nullptr;
    platform_ = nullptr;
    sdk_.reset();
}

void StandaloneModesExtension::on_scene_enter_cb(const ArkSceneEventInfo* ev, void* ud) {
    auto* self = static_cast<StandaloneModesExtension*>(ud);
    if (!self || !ev || !ev->scene_name) return;
    const uint64_t handle = ev->root_node_handle;
    const std::string_view name(ev->scene_name);
    if (name == "CourseSelectScene") {
        void* raw = (self->ui_tree_ && self->ui_tree_->raw_node_of) ? self->ui_tree_->raw_node_of(handle) : nullptr;
        if (!raw && handle != kInvalidNodeHandle) {
            raw = reinterpret_cast<void*>(static_cast<uintptr_t>(handle));
        }
        if (raw) self->attach_course_scene(raw, handle);
    }
}

void StandaloneModesExtension::on_scene_exit_cb(const ArkSceneEventInfo* ev, void* ud) {
    auto* self = static_cast<StandaloneModesExtension*>(ud);
    if (!self || !ev || !ev->scene_name) return;
    if (std::string_view(ev->scene_name) != "CourseSelectScene") return;
    const uint64_t handle = ev->root_node_handle;
    void* raw = (self->ui_tree_ && self->ui_tree_->raw_node_of) ? self->ui_tree_->raw_node_of(handle) : nullptr;
    if (!raw && handle != kInvalidNodeHandle) {
        raw = reinterpret_cast<void*>(static_cast<uintptr_t>(handle));
    }
    {
        std::lock_guard lock(self->mutex_);
        if (raw == nullptr && self->active_course_root_ == handle) {
            raw = self->active_course_scene_;
        }
    }
    self->detach_course_scene(raw);
}

void StandaloneModesExtension::on_sandbox_changed_cb(const ArkModBinaryEvent* ev, void* ud) {
    auto* self = static_cast<StandaloneModesExtension*>(ud);
    if (!self || !ev || ev->type_tag != ARK_EVENT_TAG_SANDBOX_CHANGED ||
        !ev->payload_data || ev->struct_size < sizeof(ArkSandboxChangedEvent)) return;
    const auto* payload = static_cast<const ArkSandboxChangedEvent*>(ev->payload_data);
    self->set_sandbox_mode(payload->mode);
}

void StandaloneModesExtension::on_mod_unloaded_cb(const ArkModBinaryEvent* ev, void* ud) {
    auto* self = static_cast<StandaloneModesExtension*>(ud);
    if (!self || !ev || ev->type_tag != ARK_EVENT_TAG_MOD_UNLOADED ||
        !ev->payload_data || ev->struct_size < sizeof(ArkModUnloadedEvent)) return;
    const auto* payload = static_cast<const ArkModUnloadedEvent*>(ev->payload_data);
    self->unregister_mod(std::string_view(payload->mod_id, strnlen(payload->mod_id, sizeof(payload->mod_id))));
}

void StandaloneModesExtension::on_chart_ready_cb(const ArkModBinaryEvent* ev, void* ud) {
    auto* self = static_cast<StandaloneModesExtension*>(ud);
    if (!self || !ev || ev->type_tag != ARK_GAMEPLAY_TAG_CHART_READY ||
        !ev->payload_data || ev->struct_size < sizeof(ArkGameplayChartReadyEvent)) return;
    const auto* payload = static_cast<const ArkGameplayChartReadyEvent*>(ev->payload_data);
    self->on_gameplay_enter(payload->root_node_handle,
                            std::string_view(payload->song_id, strnlen(payload->song_id, sizeof(payload->song_id))),
                            payload->difficulty);
}

void StandaloneModesExtension::on_settle_cb(const ArkModBinaryEvent* ev, void* ud) {
    auto* self = static_cast<StandaloneModesExtension*>(ud);
    if (!self || !ev || ev->type_tag != ARK_GAMEPLAY_TAG_SETTLE ||
        !ev->payload_data || ev->struct_size < sizeof(ArkGameplaySettleEvent)) return;
    const auto* payload = static_cast<const ArkGameplaySettleEvent*>(ev->payload_data);
    if (!payload->active_game) return;
    if (!payload->has_result) {
        self->on_gameplay_exit(payload->root_node_handle, nullptr);
        return;
    }
    PlayResultInfo r{};
    r.song_id.assign(payload->result_song_id, strnlen(payload->result_song_id, sizeof(payload->result_song_id)));
    r.difficulty = payload->result_difficulty;
    r.score = payload->score;
    r.hp = payload->hp;
    r.combo = payload->max_combo;
    r.max_pure = payload->max_pure;
    r.pure = payload->pure;
    r.far = payload->far;
    r.lost = payload->lost;
    r.cleared = (payload->cleared != 0);
    r.track_lost = (payload->track_lost != 0);
    self->on_gameplay_exit(payload->root_node_handle, &r);
}

void StandaloneModesExtension::on_presentation_fallback_cb(void* ud) {
    if (auto* self = static_cast<StandaloneModesExtension*>(ud)) {
        self->clear_course_overlay();
        (void)self->set_native_course_ui_hidden(false);
    }
}

void StandaloneModesExtension::on_setting_toggled_cb(int32_t opt, void* ud) {
    auto* binding = static_cast<SettingToggleBinding*>(ud);
    if (binding && binding->self) {
        (void)binding->self->set_modifier_enabled(binding->modifier_id, opt != 0, true);
    }
}

void StandaloneModesExtension::set_sandbox_mode(ArkSandboxMode mode) noexcept {
    const auto previous = sandbox_mode_.exchange(mode, std::memory_order_acq_rel);
    if (previous != mode && mode == ARK_SANDBOX_OFFLINE) restore_builtin_modifiers();
    sync_chart_compile_modifiers();
}

ArkSandboxMode StandaloneModesExtension::sandbox_mode() const noexcept {
    return sandbox_mode_.load(std::memory_order_acquire);
}

// ============================================================================
// CourseSelectScene Lifecycle & Presentation
// ============================================================================

uint64_t StandaloneModesExtension::add_modifiers_changed_lua_listener(std::string mod_id, ArkLuaCallbackRef cb_ref) {
    if (cb_ref == ARK_INVALID_LUA_CALLBACK_REF) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t id = next_listener_id_++;
    mod_listeners_.push_back({id, std::move(mod_id), cb_ref});
    return id;
}

bool StandaloneModesExtension::remove_modifiers_changed_lua_listener(uint64_t handle) {
    ArkLuaCallbackRef to_release = ARK_INVALID_LUA_CALLBACK_REF;
    {
        std::lock_guard lock(mutex_);
        for (auto it = mod_listeners_.begin(); it != mod_listeners_.end(); ++it) {
            if (it->id == handle) {
                to_release = it->cb_ref;
                mod_listeners_.erase(it);
                break;
            }
        }
    }
    if (to_release == ARK_INVALID_LUA_CALLBACK_REF) return false;
    if (sdk_.bound() && sdk_.lua() && sdk_.lua()->lua_release_callback) {
        sdk_.lua()->lua_release_callback(sdk_.ctx(), to_release);
    }
    return true;
}

uint64_t StandaloneModesExtension::add_course_event_lua_listener(std::string mod_id, ArkLuaCallbackRef cb_ref) {
    if (cb_ref == ARK_INVALID_LUA_CALLBACK_REF) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t id = next_listener_id_++;
    course_listeners_.push_back({id, std::move(mod_id), cb_ref});
    return id;
}

bool StandaloneModesExtension::remove_course_event_lua_listener(uint64_t handle) {
    ArkLuaCallbackRef to_release = ARK_INVALID_LUA_CALLBACK_REF;
    {
        std::lock_guard lock(mutex_);
        for (auto it = course_listeners_.begin(); it != course_listeners_.end(); ++it) {
            if (it->id == handle) {
                to_release = it->cb_ref;
                course_listeners_.erase(it);
                break;
            }
        }
    }
    if (to_release == ARK_INVALID_LUA_CALLBACK_REF) return false;
    if (sdk_.bound() && sdk_.lua() && sdk_.lua()->lua_release_callback) {
        sdk_.lua()->lua_release_callback(sdk_.ctx(), to_release);
    }
    return true;
}

void StandaloneModesExtension::notify_modifiers_changed(const std::vector<std::string>& active_ids) {
    if (!sdk_.bound() || !sdk_.lua() || !sdk_.lua()->lua_invoke_callback) return;
    std::vector<ArkLuaCallbackRef> refs;
    {
        std::lock_guard lock(mutex_);
        refs.reserve(mod_listeners_.size());
        for (const auto& e : mod_listeners_) refs.push_back(e.cb_ref);
    }
    struct Payload {
        const ArkHostLuaBridgeAPI* lua;
        const std::vector<std::string>* ids;
    } payload{sdk_.lua(), &active_ids};

    for (const auto ref : refs) {
        (void)sdk_.lua()->lua_invoke_callback(
            sdk_.ctx(), ref,
            [](ArkLuaCallContext* call, void* ud) {
                auto* p = static_cast<Payload*>(ud);
                push_string_array_arg(call, p->lua, *p->ids);
            },
            &payload);
    }
}

void StandaloneModesExtension::notify_course_event(std::string_view event_type, const ActiveCourseRun& run) {
    if (!sdk_.bound() || !sdk_.lua() || !sdk_.lua()->lua_invoke_callback) return;
    std::vector<ArkLuaCallbackRef> refs;
    {
        std::lock_guard lock(mutex_);
        refs.reserve(course_listeners_.size());
        for (const auto& e : course_listeners_) refs.push_back(e.cb_ref);
    }
    struct Payload {
        const ArkHostLuaBridgeAPI* lua;
        std::string_view ev_type;
        const ActiveCourseRun* run;
    } payload{sdk_.lua(), event_type, &run};

    for (const auto ref : refs) {
        (void)sdk_.lua()->lua_invoke_callback(
            sdk_.ctx(), ref,
            [](ArkLuaCallContext* call, void* ud) {
                auto* p = static_cast<Payload*>(ud);
                const ArkValue ev = ark::sdk::val::string(p->ev_type);
                (void)p->lua->lua_push_result(call, &ev);
                push_course_run_arg(call, p->lua, *p->run);
            },
            &payload);
    }
}

void StandaloneModesExtension::unregister_mod(std::string_view mod_id) {
    if (mod_id.empty()) return;

    bool clear_overlay = false;
    bool abort_active = false;
    bool mods_changed = false;
    std::vector<std::string> active_after;
    std::vector<std::pair<std::string, std::string>> reg_removals;
    std::vector<std::pair<std::string, std::unique_ptr<SettingToggleBinding>>> removed_settings;
    std::vector<ArkLuaCallbackRef> release_refs;
    {
        std::lock_guard lock(mutex_);
        for (auto it = mod_listeners_.begin(); it != mod_listeners_.end();) {
            if (it->owner_mod_id == mod_id) {
                release_refs.push_back(it->cb_ref);
                it = mod_listeners_.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = course_listeners_.begin(); it != course_listeners_.end();) {
            if (it->owner_mod_id == mod_id) {
                release_refs.push_back(it->cb_ref);
                it = course_listeners_.erase(it);
            } else {
                ++it;
            }
        }
        if (presentation_owner_mod_ == mod_id) clear_overlay = true;
        if (active_run_ && active_run_->active && active_run_->owner_mod_id == mod_id) abort_active = true;

        for (auto it = courses_.begin(); it != courses_.end();) {
            if (it->second.owner_mod_id == mod_id) {
                const std::string rid = (it->first.find(':') != std::string::npos)
                    ? it->first
                    : (std::string(mod_id) + ":" + it->first);
                reg_removals.emplace_back("course", rid);
                if (selected_course_id_ == it->first) selected_course_id_.clear();
                it = courses_.erase(it);
            } else {
                ++it;
            }
        }
        if (selected_course_id_.empty() && !courses_.empty()) {
            selected_course_id_ = courses_.begin()->first;
        }

        std::unordered_set<std::string> removed_mods;
        for (auto it = modifiers_.begin(); it != modifiers_.end();) {
            if (!it->second.spec.builtin && it->second.spec.owner_mod_id == mod_id) {
                if (it->second.enabled) mods_changed = true;
                removed_mods.insert(it->first);
                const std::string sid = setting_id_for_modifier(it->first);
                if (auto sit = setting_bindings_.find(sid); sit != setting_bindings_.end()) {
                    removed_settings.emplace_back(sid, std::move(sit->second));
                    setting_bindings_.erase(sit);
                }
                const std::string rid = (it->first.find(':') != std::string::npos)
                    ? it->first
                    : (std::string(mod_id) + ":" + it->first);
                reg_removals.emplace_back("modifier", rid);
                it = modifiers_.erase(it);
            } else {
                ++it;
            }
        }
        if (!removed_mods.empty()) {
            for (auto& [_, st] : modifiers_) {
                if (!st.enabled) continue;
                for (const auto& req : st.spec.requires_ids) {
                    if (removed_mods.contains(req)) {
                        st.enabled = false;
                        mods_changed = true;
                        break;
                    }
                }
            }
        }
        if (mods_changed) {
            for (const auto& [id, st] : modifiers_) {
                if (st.enabled) active_after.push_back(id);
            }
            std::sort(active_after.begin(), active_after.end());
        }
    }

    if (sdk_.bound() && sdk_.lua() && sdk_.lua()->lua_release_callback) {
        for (const auto ref : release_refs) {
            if (ref != ARK_INVALID_LUA_CALLBACK_REF) sdk_.lua()->lua_release_callback(sdk_.ctx(), ref);
        }
    }
    if (services_ && services_->settings_unregister_item) {
        for (const auto& [sid, _] : removed_settings) {
            (void)services_->settings_unregister_item(sid.c_str());
        }
    }
    if (clear_overlay) clear_course_overlay();
    if (abort_active) (void)abort_course("mod_unloaded");
    if (services_ && services_->registry_unregister_descriptor) {
        const std::string owner_str(mod_id);
        for (const auto& [kind, rid] : reg_removals) {
            (void)services_->registry_unregister_descriptor(kind.c_str(), rid.c_str(), owner_str.c_str());
        }
    }
    if (mods_changed) notify_modifiers_changed(active_after);
}

} // namespace ark_modes_ext

ARK_SDK_PLUGIN_EXPORT uint32_t ark_mod_min_api_version(void) {
    return ARK_API_MAKE_VERSION(2u, 0u);
}

ARK_SDK_PLUGIN_EXPORT bool ark_mod_init(const ArkModContext* ctx,
                                        const ArkHostAPI* host,
                                        const ArkModMetadata** out_meta) {
    if (!ctx || !host || !out_meta ||
        !ARK_API_HAS_FIELD(host, ArkHostAPI, import_mod_api) ||
        !host->import_mod_api || !host->export_mod_api) {
        return false;
    }

    auto inst = std::make_unique<ark_modes_ext::StandaloneModesExtension>();
    ark_modes_ext::g_ext.store(inst.get(), std::memory_order_release);
    if (!inst->init(ctx, host)) {
        ark_modes_ext::g_ext.store(nullptr, std::memory_order_release);
        return false;
    }
    ark_modes_ext::g_owned_ext = std::move(inst);
    *out_meta = &ark_modes_ext::kMetadata;
    return true;
}

ARK_SDK_PLUGIN_EXPORT void ark_mod_shutdown(void) {
    auto inst = std::move(ark_modes_ext::g_owned_ext);
    ark_modes_ext::g_ext.store(nullptr, std::memory_order_release);
    if (inst) {
        inst->shutdown();
    }
}
