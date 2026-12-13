/**
 * Standalone First-Party Story Mode & Native VN Engine Extension (`ark.story`).
 *
 * Compiles strictly against `sdk/c_api/` ONLY (zero `core/`, `runtime/`, `bindings/`, or `lua.h`).
 * Exports ONLY `ark_mod_min_api_version`, `ark_mod_init`, `ark_mod_shutdown`.
 */

#include "story_engine.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <charconv>
#include <cstring>
#include <filesystem>
#include <limits>
#include <sstream>
#include <utility>

namespace ark_story_ext {
namespace {

std::atomic<StandaloneStoryExtension*> g_ext{nullptr};
std::unique_ptr<StandaloneStoryExtension> g_owned_ext;
ArkStoryVnAPI g_exported_story_api{};

std::string read_fixed_cstr(const char* buf, size_t cap) {
    if (!buf || cap == 0) return {};
    size_t len = 0;
    while (len < cap && buf[len] != '\0') ++len;
    return std::string(buf, len);
}

/* Native ModBus thunks exported as "ark:story_vn" (ArkStoryVnAPI v1.1) */
uint64_t capi_register_vn_interceptor(const char* mod_id,
                                      const char* command_filter,
                                      ArkNativeVnCommandFn cb,
                                      void* user_data) {
    auto* owner = g_ext.load(std::memory_order_acquire);
    if (!owner || !mod_id || !cb) return 0;
    return owner->register_native_vn_command_interceptor_c(
        mod_id, command_filter ? command_filter : "*", cb, user_data);
}

bool capi_unregister_vn_interceptor(uint64_t handle) {
    auto* owner = g_ext.load(std::memory_order_acquire);
    return owner ? owner->unregister_native_vn_command_interceptor(handle) : false;
}

bool capi_register_dialogue_override(const char* mod_id,
                                     const char* match_key,
                                     const char* replacement_utf8) {
    auto* owner = g_ext.load(std::memory_order_acquire);
    if (!owner || !mod_id || !match_key || !replacement_utf8) return false;
    return owner->register_dialogue_override(mod_id, match_key, replacement_utf8);
}

void capi_clear_mod_extensions(const char* mod_id) {
    auto* owner = g_ext.load(std::memory_order_acquire);
    if (owner && mod_id) owner->unregister_mod(mod_id);
}

bool capi_set_var(const char* key, const char* value) {
    auto* owner = g_ext.load(std::memory_order_acquire);
    if (!owner || !key || !value) return false;
    return owner->set_var(key, value);
}

bool capi_get_var(const char* key, char* out_buf, size_t out_cap) {
    auto* owner = g_ext.load(std::memory_order_acquire);
    if (!owner || !key || !out_buf || out_cap == 0) return false;
    const auto val = owner->get_var(key);
    if (!val.has_value()) return false;
    const size_t n = std::min(val->size(), out_cap - 1);
    std::memcpy(out_buf, val->data(), n);
    out_buf[n] = '\0';
    return true;
}

bool capi_set_post_game_return(const char* entry_id, int32_t segment_index) {
    auto* owner = g_ext.load(std::memory_order_acquire);
    if (!owner || !entry_id) return false;
    return owner->set_post_game_return(entry_id, segment_index);
}

void capi_clear_post_game_return(void) {
    if (auto* owner = g_ext.load(std::memory_order_acquire)) {
        owner->clear_post_game_return();
    }
}

bool capi_get_status(ArkStoryVnStatus* out_status) {
    auto* owner = g_ext.load(std::memory_order_acquire);
    if (!owner || !out_status) return false;
    *out_status = owner->native_vn_status();
    return true;
}

bool capi_mount_vn_asset(const char* mod_id, const char* asset_name,
                         const char* host_file_path, int32_t priority) {
    auto* owner = g_ext.load(std::memory_order_acquire);
    if (!owner || !mod_id || !asset_name || !host_file_path) return false;
    return owner->mount_native_vn_asset(mod_id, asset_name, host_file_path, priority);
}

bool capi_mount_vn_script(const char* mod_id, const char* script_name,
                          const char* host_file_path, int32_t priority) {
    auto* owner = g_ext.load(std::memory_order_acquire);
    if (!owner || !mod_id || !script_name || !host_file_path) return false;
    return owner->mount_native_vn_script(mod_id, script_name, host_file_path, priority);
}

bool capi_register_vn_script_override(const char* mod_id, const char* target_script_name,
                                      const char* replacement_vfs_path) {
    auto* owner = g_ext.load(std::memory_order_acquire);
    if (!owner || !mod_id || !target_script_name || !replacement_vfs_path) return false;
    return owner->register_native_vn_script_override(mod_id, target_script_name, replacement_vfs_path);
}

const ArkModMetadata kMetadata = {
    "ark.story",
    "Ark Story Mode & Native VN Extension",
    "1.0.0",
    ARK_CAP_VFS_OVERLAY | ARK_CAP_HUD_OVERLAY | ARK_CAP_STORY_SCRIPT |
        ARK_CAP_AUDIO_CONTROL | ARK_CAP_SONG_SELECT | ARK_CAP_NATIVE_HOOK,
    0,
};

} // namespace

std::string trim_sv(std::string_view sv) {
    size_t b = 0;
    while (b < sv.size() && std::isspace(static_cast<unsigned char>(sv[b]))) ++b;
    size_t e = sv.size();
    while (e > b && std::isspace(static_cast<unsigned char>(sv[e - 1]))) --e;
    return std::string(sv.substr(b, e - b));
}

std::optional<int32_t> parse_story_index(std::string_view text) {
    int32_t value = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    if (result.ec != std::errc{} || result.ptr != text.data() + text.size()) return std::nullopt;
    return value;
}


StandaloneStoryExtension* active_extension() noexcept {
    return g_ext.load(std::memory_order_acquire);
}

void StandaloneStoryExtension::log(ArkLogLevel level, std::string_view msg) const {
    sdk_.log(level, "Story", msg);
}

std::string StandaloneStoryExtension::progress_storage_key(std::string_view entry_id) {
    return "completed." + std::string(entry_id);
}

void* StandaloneStoryExtension::scene_key_for_handle(uint64_t root_handle) const {
    if (root_handle == kInvalidNodeHandle) return nullptr;
    if (ui_tree_ && ui_tree_->raw_node_of) {
        if (void* raw = ui_tree_->raw_node_of(root_handle)) return raw;
    }
    return reinterpret_cast<void*>(static_cast<uintptr_t>(root_handle));
}

const ArkLiveArtAPI* StandaloneStoryExtension::live_art_api() {
    if (live_art_) return live_art_;
    live_art_ = sdk_.import_api<ArkLiveArtAPI>(ARK_LIVE_ART_API_MOD_ID, ARK_LIVE_ART_API_NAME,
                                               ARK_LIVE_ART_API_VERSION);
    return live_art_;
}

std::optional<std::string> StandaloneStoryExtension::storage_get_str(std::string_view bucket,
                                                                     std::string_view key) const {
    if (!services_ || !services_->storage_get_string) return std::nullopt;
    const std::string b(bucket);
    const std::string k(key);
    char stack_buf[512]{};
    size_t len = 0;
    if (!services_->storage_get_string(b.c_str(), k.c_str(), stack_buf, sizeof(stack_buf), &len)) {
        return std::nullopt;
    }
    if (len < sizeof(stack_buf)) {
        return std::string(stack_buf, len);
    }
    std::string out(len + 1, '\0');
    size_t len2 = 0;
    if (!services_->storage_get_string(b.c_str(), k.c_str(), out.data(), out.size(), &len2)) {
        return std::nullopt;
    }
    out.resize(std::min(len2, out.size() - 1));
    return out;
}

bool StandaloneStoryExtension::init(const ArkModContext* ctx, const ArkHostAPI* host) {
    if (!sdk_.bind(ctx, host) || !sdk_.lifecycle() || !sdk_.lua()) return false;

    gameplay_ = sdk_.import_api<ArkGameplayAPI>(ARK_GAMEPLAY_API_MOD_ID, ARK_GAMEPLAY_API_NAME,
                                                ARK_GAMEPLAY_API_VERSION);
    ui_tree_ = sdk_.import_api<ArkUiTreeAPI>(ARK_UI_TREE_API_MOD_ID, ARK_UI_TREE_API_NAME,
                                             ARK_UI_TREE_API_VERSION);
    gfx_ = sdk_.import_api<ArkGraphicsMediaAPI>(ARK_GRAPHICS_MEDIA_API_MOD_ID, ARK_GRAPHICS_MEDIA_API_NAME,
                                                ARK_GRAPHICS_MEDIA_API_VERSION);
    live_art_ = sdk_.import_api<ArkLiveArtAPI>(ARK_LIVE_ART_API_MOD_ID, ARK_LIVE_ART_API_NAME,
                                               ARK_LIVE_ART_API_VERSION);
    services_ = sdk_.import_api<ArkRuntimeServicesAPI>(ARK_RUNTIME_SERVICES_API_MOD_ID,
                                                       ARK_RUNTIME_SERVICES_API_NAME,
                                                       ARK_RUNTIME_SERVICES_API_VERSION);

    const std::string_view cache = sdk_.cache_dir();
    if (!cache.empty()) {
        vn_script_cache_dir_ = std::string(cache) + "/story_vn_scripts";
        std::error_code ec;
        std::filesystem::create_directories(vn_script_cache_dir_, ec);
    }

    if (sdk_.binding() && sdk_.binding()->query_struct_offset) {
        size_t off = 0;
        if (sdk_.binding()->query_struct_offset(sdk_.ctx(), "StorySeams.StoryEntryIdOffset", &off)) {
            story_entry_id_offset_ = off;
        }
        if (sdk_.binding()->query_struct_offset(sdk_.ctx(), "StoryVnCommandSeams.VnSayTextOffset", &off)) {
            vn_say_text_offset_ = off;
        }
        if (sdk_.binding()->query_struct_offset(sdk_.ctx(), "StoryVnCommandSeams.VnPlayGameSongIdOffset", &off)) {
            vn_play_game_song_id_offset_ = off;
        }
    }

    set_vn_shadow_vtable(sdk_.shadow_vtable());
    g_ext.store(this, std::memory_order_release);

    if (sdk_.hook() && sdk_.hook()->get_rtti_class_count && sdk_.hook()->get_rtti_class_count(sdk_.ctx()) > 0) {
        installed_ = install_tier1_vtables();
        const bool safe = sdk_.is_safe_mode();
        if (installed_ && !safe) {
            (void)install_native_vn_commands();
        }
        if (!safe && sdk_.hook()->is_inline_hooking_available && sdk_.hook()->is_inline_hooking_available()) {
            (void)bind_progress_gates();
        }
    }

    if (services_ && services_->registry_add_host_capabilities) {
        std::vector<const char*> dyn_caps;
        if (installed_) dyn_caps.push_back("story");
        if (hooked_vn_cmd_count_ == kVnCommandClassCount) {
            dyn_caps.push_back("story_native_vn_commands");
        }
        if (!dyn_caps.empty()) {
            (void)services_->registry_add_host_capabilities(dyn_caps.data(), dyn_caps.size());
        }
    }

    g_exported_story_api = {};
    g_exported_story_api.api_version = ARK_STORY_VN_API_VERSION;
    g_exported_story_api.struct_size = sizeof(ArkStoryVnAPI);
    g_exported_story_api.register_vn_command_interceptor = &capi_register_vn_interceptor;
    g_exported_story_api.unregister_vn_command_interceptor = &capi_unregister_vn_interceptor;
    g_exported_story_api.register_dialogue_override = &capi_register_dialogue_override;
    g_exported_story_api.clear_mod_story_extensions = &capi_clear_mod_extensions;
    g_exported_story_api.set_var = &capi_set_var;
    g_exported_story_api.get_var = &capi_get_var;
    g_exported_story_api.set_post_game_return_entry = &capi_set_post_game_return;
    g_exported_story_api.clear_post_game_return = &capi_clear_post_game_return;
    g_exported_story_api.get_status = &capi_get_status;
    g_exported_story_api.mount_native_vn_asset = &capi_mount_vn_asset;
    g_exported_story_api.mount_native_vn_script = &capi_mount_vn_script;
    g_exported_story_api.register_vn_script_override = &capi_register_vn_script_override;
    api_export_ = sdk_.export_api(ARK_STORY_VN_API_NAME, ARK_STORY_VN_API_VERSION,
                                  &g_exported_story_api, sizeof(ArkStoryVnAPI));

    subs_.add(sdk_.on_scene_enter(&StandaloneStoryExtension::on_scene_enter_cb, this));
    subs_.add(sdk_.on_scene_exit(&StandaloneStoryExtension::on_scene_exit_cb, this));
    subs_.add(sdk_.on_binary_event(ARK_EVENT_TOPIC_MOD_UNLOADED,
                                   &StandaloneStoryExtension::on_mod_unloaded_cb, this));
    subs_.add(sdk_.on_binary_event(ARK_GAMEPLAY_TOPIC_CHART_READY,
                                   &StandaloneStoryExtension::on_chart_ready_cb, this));
    subs_.add(sdk_.on_binary_event(ARK_GAMEPLAY_TOPIC_EXIT,
                                   &StandaloneStoryExtension::on_gameplay_exit_cb, this));

    if (!register_story_lua_bridge(sdk_.ctx(), sdk_.lua(), this)) {
        shutdown();
        return false;
    }
    return true;
}

void StandaloneStoryExtension::shutdown() {
    clear_browser_custom_overlay();
    clear_native_extensions();
    clear_playback_overlay();
    clear_playback_media();
    uninstall_hooks();

    std::vector<ArkLuaCallbackRef> to_release;
    {
        std::lock_guard lock(mutex_);
        for (const auto& [_, cmd] : commands_) {
            if (cmd.cb_ref != ARK_INVALID_LUA_CALLBACK_REF) to_release.push_back(cmd.cb_ref);
        }
        for (const auto& e : vn_interceptors_) {
            if (e.lua_cb != ARK_INVALID_LUA_CALLBACK_REF) to_release.push_back(e.lua_cb);
        }
        for (const auto& s : seg_subs_) {
            if (s.cb_ref != ARK_INVALID_LUA_CALLBACK_REF) to_release.push_back(s.cb_ref);
        }
        active_browser_ = nullptr;
        browser_root_ = kInvalidNodeHandle;
        active_vn_ = nullptr;
        vn_root_ = kInvalidNodeHandle;
        browser_ = {};
        playback_ = {};
        routes_.clear();
        acts_.clear();
        entries_.clear();
        commands_.clear();
        completed_cache_.clear();
        vn_interceptors_.clear();
        dialogue_overrides_.clear();
        vars_.clear();
        vn_live_art_handles_.clear();
        native_command_scene_ = nullptr;
        native_entry_id_.clear();
        native_cmd_counter_ = 0;
        next_segment_.reset();
        game_return_.reset();
        seg_subs_.clear();
    }

    if (sdk_.bound()) {
        if (sdk_.lua() && sdk_.lua()->lua_release_callback) {
            for (const auto ref : to_release) {
                sdk_.lua()->lua_release_callback(sdk_.ctx(), ref);
            }
        }
        unregister_story_lua_bridge(sdk_.ctx(), sdk_.lua());
    }
    subs_.clear();
    api_export_.reset();

    StandaloneStoryExtension* expected = this;
    g_ext.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
    gameplay_ = nullptr;
    ui_tree_ = nullptr;
    gfx_ = nullptr;
    live_art_ = nullptr;
    services_ = nullptr;
    sdk_.reset();
}

void StandaloneStoryExtension::on_scene_enter_cb(const ArkSceneEventInfo* ev, void* ud) {
    auto* self = static_cast<StandaloneStoryExtension*>(ud);
    if (!self || !ev || !ev->scene_name) return;
    const uint64_t handle = ev->root_node_handle;
    const std::string_view name(ev->scene_name);
    void* scene_key = self->scene_key_for_handle(handle);
    if (!scene_key) return;
    if (name == "SongSelectScene") self->cancel_unfinished_gameplay_return();
    if (name == "NormalGameResultScene") (void)self->on_gameplay_returned(handle);
    if (name == "StorySceneV2") self->attach_browser_scene(scene_key, handle);
    if (name == "VNScene") self->attach_vn_scene(scene_key, handle);
}

void StandaloneStoryExtension::on_scene_exit_cb(const ArkSceneEventInfo* ev, void* ud) {
    auto* self = static_cast<StandaloneStoryExtension*>(ud);
    if (!self || !ev || !ev->scene_name) return;
    const uint64_t handle = ev->root_node_handle;
    const std::string_view name(ev->scene_name);
    if (name == "StorySceneV2") {
        void* key = self->scene_key_for_handle(handle);
        {
            std::lock_guard lock(self->mutex_);
            if (self->browser_root_ == handle) key = self->active_browser_;
        }
        self->detach_browser_scene(key);
    } else if (name == "VNScene") {
        void* key = self->scene_key_for_handle(handle);
        {
            std::lock_guard lock(self->mutex_);
            if (self->vn_root_ == handle) key = self->active_vn_;
        }
        self->detach_vn_scene(key);
    } else if (name == "NormalGameResultScene" || name == "CourseGameResultScene" ||
               name == "WorldGameResultScene") {
        self->detach_results_scene(handle);
    }
}

void StandaloneStoryExtension::on_mod_unloaded_cb(const ArkModBinaryEvent* ev, void* ud) {
    auto* self = static_cast<StandaloneStoryExtension*>(ud);
    if (!self || !ev || !ev->payload_data || ev->type_tag != ARK_EVENT_TAG_MOD_UNLOADED ||
        ev->struct_size < sizeof(ArkModUnloadedEvent)) return;
    const auto* payload = static_cast<const ArkModUnloadedEvent*>(ev->payload_data);
    const std::string mod_id = read_fixed_cstr(payload->mod_id, sizeof(payload->mod_id));
    if (!mod_id.empty()) self->unregister_mod(mod_id);
}

void StandaloneStoryExtension::on_chart_ready_cb(const ArkModBinaryEvent* ev, void* ud) {
    auto* self = static_cast<StandaloneStoryExtension*>(ud);
    if (!self || !ev || !ev->payload_data || ev->type_tag != ARK_GAMEPLAY_TAG_CHART_READY ||
        ev->struct_size < sizeof(ArkGameplayChartReadyEvent)) return;
    const auto* payload = static_cast<const ArkGameplayChartReadyEvent*>(ev->payload_data);
    void* scene_token = payload->root_node_handle != kInvalidNodeHandle
                            ? reinterpret_cast<void*>(static_cast<uintptr_t>(payload->root_node_handle))
                            : reinterpret_cast<void*>(static_cast<uintptr_t>(1));
    const std::string song_id = read_fixed_cstr(payload->song_id, sizeof(payload->song_id));
    self->on_gameplay_enter(scene_token, song_id, payload->difficulty);
}

void StandaloneStoryExtension::on_gameplay_exit_cb(const ArkModBinaryEvent* ev, void* ud) {
    auto* self = static_cast<StandaloneStoryExtension*>(ud);
    if (!self || !ev || !ev->payload_data || ev->type_tag != ARK_GAMEPLAY_TAG_EXIT ||
        ev->struct_size < sizeof(ArkGameplayExitEvent)) return;
    const auto* payload = static_cast<const ArkGameplayExitEvent*>(ev->payload_data);
    if (!payload->has_final_state) return;
    void* scene_token = payload->root_node_handle != kInvalidNodeHandle
                            ? reinterpret_cast<void*>(static_cast<uintptr_t>(payload->root_node_handle))
                            : reinterpret_cast<void*>(static_cast<uintptr_t>(1));
    self->on_gameplay_exit(scene_token, payload->final_state.finished != 0);
}

void StandaloneStoryExtension::attach_browser_scene(void* scene_ptr, uint64_t root_handle) {
    {
        std::lock_guard lock(mutex_);
        active_browser_ = scene_ptr;
        browser_root_ = root_handle;
        browser_.active = (scene_ptr != nullptr);
    }
    if (!scene_ptr) return;
    cancel_unfinished_gameplay_return();
    const auto snap = playback_state();
    if (snap.active) render_playback_overlay(snap);
    else render_browser_custom_overlay();
}

void StandaloneStoryExtension::detach_browser_scene(void* scene_ptr) {
    {
        std::lock_guard lock(mutex_);
        if (scene_ptr && active_browser_ != scene_ptr) return;
        active_browser_ = nullptr;
        browser_root_ = kInvalidNodeHandle;
        browser_.active = false;
    }
    clear_browser_custom_overlay();
    clear_story_graph_overlay();
    if (results_root_ == kInvalidNodeHandle) {
        clear_playback_overlay();
        clear_playback_media();
    }
}

bool StandaloneStoryExtension::is_browser_active() const {
    std::lock_guard lock(mutex_);
    return active_browser_ != nullptr;
}

uint64_t StandaloneStoryExtension::browser_root_handle() const {
    std::lock_guard lock(mutex_);
    return browser_root_;
}

void StandaloneStoryExtension::attach_vn_scene(void* scene_ptr, uint64_t root_handle) {
    std::lock_guard lock(mutex_);
    active_vn_ = scene_ptr;
    vn_root_ = root_handle;
    playback_.native_vn_active = (scene_ptr != nullptr);
    if (native_command_scene_ != scene_ptr) {
        native_command_scene_ = scene_ptr;
        native_cmd_counter_ = 0;
        native_entry_id_.clear();
    }
}

void StandaloneStoryExtension::detach_vn_scene(void* scene_ptr) {
    std::lock_guard lock(mutex_);
    if (scene_ptr && active_vn_ != scene_ptr) return;
    active_vn_ = nullptr;
    vn_root_ = kInvalidNodeHandle;
    playback_.native_vn_active = false;
    if (!scene_ptr || native_command_scene_ == scene_ptr) {
        native_command_scene_ = nullptr;
        native_entry_id_.clear();
    }
}

bool StandaloneStoryExtension::is_vn_active() const {
    std::lock_guard lock(mutex_);
    return active_vn_ != nullptr || playback_.active;
}

uint64_t StandaloneStoryExtension::vn_root_handle() const {
    std::lock_guard lock(mutex_);
    return vn_root_;
}

bool StandaloneStoryExtension::set_var(std::string_view key, std::string_view value) {
    if (key.empty()) return false;
    std::lock_guard lock(mutex_);
    if (services_ && services_->storage_set_string && services_->storage_save) {
        const std::string k(key);
        const std::string v(value);
        const auto previous = storage_get_str(kStoryVarsBucket, key);
        if (!services_->storage_set_string(kStoryVarsBucket, k.c_str(), v.c_str())) return false;
        if (!services_->storage_save(kStoryVarsBucket)) {
            if (previous) {
                (void)services_->storage_set_string(kStoryVarsBucket, k.c_str(), previous->c_str());
            } else if (services_->storage_remove_key) {
                (void)services_->storage_remove_key(kStoryVarsBucket, k.c_str());
            }
            return false;
        }
    }
    vars_[std::string(key)] = std::string(value);
    return true;
}

std::optional<std::string> StandaloneStoryExtension::get_var(std::string_view key) const {
    if (key.empty()) return std::nullopt;
    {
        std::lock_guard lock(mutex_);
        if (auto it = vars_.find(std::string(key)); it != vars_.end()) {
            return it->second;
        }
    }
    return storage_get_str(kStoryVarsBucket, key);
}

std::unordered_map<std::string, std::string> StandaloneStoryExtension::list_vars() const {
    std::unordered_map<std::string, std::string> merged;
    if (services_ && services_->storage_list_entries) {
        auto visitor = [](const char* k, const char* v, void* ud) -> bool {
            auto* m = static_cast<std::unordered_map<std::string, std::string>*>(ud);
            if (k && v) (*m)[k] = v;
            return true;
        };
        (void)services_->storage_list_entries(kStoryVarsBucket, visitor, &merged);
    }
    std::lock_guard lock(mutex_);
    for (const auto& [k, v] : vars_) {
        merged[k] = v;
    }
    return merged;
}

bool StandaloneStoryExtension::eval_condition(std::string_view expr) const {
    const std::string s = trim_sv(expr);
    if (s.empty()) return false;
    if (const size_t eq = s.find("=="); eq != std::string::npos) {
        const std::string lhs = trim_sv(std::string_view(s).substr(0, eq));
        const std::string rhs = trim_sv(std::string_view(s).substr(eq + 2));
        return get_var(lhs).value_or("") == rhs;
    }
    if (const size_t ne = s.find("!="); ne != std::string::npos) {
        const std::string lhs = trim_sv(std::string_view(s).substr(0, ne));
        const std::string rhs = trim_sv(std::string_view(s).substr(ne + 2));
        return get_var(lhs).value_or("") != rhs;
    }
    if (s[0] == '!') {
        const std::string key = trim_sv(std::string_view(s).substr(1));
        const std::string val = get_var(key).value_or("");
        return val.empty() || val == "0" || val == "false";
    }
    const std::string val = get_var(s).value_or("");
    return !val.empty() && val != "0" && val != "false";
}

bool StandaloneStoryExtension::set_post_game_return(std::string_view entry_id, int32_t segment_index) {
    std::lock_guard lock(mutex_);
    const auto entry = entries_.find(std::string(entry_id));
    if (entry == entries_.end() || segment_index < 0 ||
        static_cast<size_t>(segment_index) >= std::max<size_t>(1, entry->second.segments.size())) {
        return false;
    }
    StoryGameReturn route;
    route.entry_id = entry->first;
    route.segment = segment_index;
    game_return_ = std::move(route);
    return true;
}

void StandaloneStoryExtension::clear_post_game_return() {
    std::lock_guard lock(mutex_);
    game_return_.reset();
}

bool StandaloneStoryExtension::launch_story_song(std::string_view song_id, int32_t difficulty, std::string* out_error) {
    {
        std::lock_guard lock(mutex_);
        if (auto& pending = game_return_) {
            pending->song_id = std::string(song_id);
            pending->difficulty = std::clamp(difficulty, 0, 4);
        }
    }
    if (!gameplay_ || (!gameplay_->launch_song_ex && !gameplay_->launch_song)) {
        clear_post_game_return();
        if (out_error) *out_error = "Song launch is unavailable";
        return false;
    }
    const std::string sid(song_id);
    bool launched = false;
    if (gameplay_->launch_song_ex) {
        ArkPlayLaunchOptions opts{};
        opts.game_mode = 0;
        char err_buf[256]{};
        launched = gameplay_->launch_song_ex(sid.c_str(), difficulty, &opts, err_buf, sizeof(err_buf));
        if (!launched && out_error && err_buf[0] != '\0') *out_error = err_buf;
    } else {
        launched = gameplay_->launch_song(sid.c_str(), difficulty, 0);
    }
    if (!launched) {
        clear_post_game_return();
        if (out_error && out_error->empty()) *out_error = "Failed to launch story song";
        return false;
    }
    return true;
}

void StandaloneStoryExtension::on_gameplay_enter(void* scene, std::string_view song_id, int32_t difficulty) {
    std::lock_guard lock(mutex_);
    auto& pending = game_return_;
    if (!pending || !scene || song_id.empty()) return;
    if (!pending->song_id.empty() &&
        (pending->song_id != song_id || pending->difficulty != difficulty)) {
        pending.reset();
        return;
    }
    pending->song_id = std::string(song_id);
    pending->difficulty = difficulty;
    pending->scene = scene;
    pending->finished = false;
}

void StandaloneStoryExtension::on_gameplay_exit(void* scene, bool finished) {
    std::lock_guard lock(mutex_);
    if (auto& pending = game_return_; scene && pending && pending->scene == scene) {
        pending->finished = finished;
    }
}

void StandaloneStoryExtension::cancel_unfinished_gameplay_return() {
    std::lock_guard lock(mutex_);
    auto& pending = game_return_;
    if (pending && pending->scene && !pending->finished) pending.reset();
}

bool StandaloneStoryExtension::on_gameplay_returned(uint64_t results_root) {
    std::optional<StoryGameReturn> route;
    {
        std::lock_guard lock(mutex_);
        auto& pending = game_return_;
        if (!pending || !pending->finished) return false;
        route.swap(pending);
    }

    results_root_ = results_root;
    std::string error;
    if (start_entry_at(route->entry_id, route->segment, &error)) return true;
    results_root_ = kInvalidNodeHandle;
    log(ARK_LOG_WARN, error);
    return false;
}

void StandaloneStoryExtension::detach_results_scene(uint64_t root) {
    if (root == kInvalidNodeHandle || results_root_ != root) return;
    results_root_ = kInvalidNodeHandle;
    clear_playback_overlay();
    clear_playback_media();
    {
        std::lock_guard lock(mutex_);
        playback_.active = false;
        playback_.waiting_choice = false;
        next_segment_.reset();
    }
    render_browser_custom_overlay();
}

void StandaloneStoryExtension::unregister_mod(std::string_view mod_id) {
    if (mod_id.empty()) return;
    bool stopped = false;
    std::vector<ArkLuaCallbackRef> to_release;
    {
        std::lock_guard lock(mutex_);
        auto erase_map = [&](auto& m) {
            for (auto it = m.begin(); it != m.end();) {
                if (it->second.owner_mod_id == mod_id) it = m.erase(it);
                else ++it;
            }
        };
        erase_map(routes_);
        erase_map(acts_);
        erase_map(entries_);
        for (auto it = commands_.begin(); it != commands_.end();) {
            if (it->second.mod_id == mod_id) {
                if (it->second.cb_ref != ARK_INVALID_LUA_CALLBACK_REF) to_release.push_back(it->second.cb_ref);
                it = commands_.erase(it);
            } else {
                ++it;
            }
        }
        for (auto& [_, overrides] : dialogue_overrides_) {
            std::erase_if(overrides, [&](const auto& entry) { return entry.mod_id == mod_id; });
        }
        std::erase_if(dialogue_overrides_, [](const auto& entry) { return entry.second.empty(); });
        for (auto it = vn_interceptors_.begin(); it != vn_interceptors_.end();) {
            if (it->mod_id == mod_id) {
                if (it->lua_cb != ARK_INVALID_LUA_CALLBACK_REF) to_release.push_back(it->lua_cb);
                it = vn_interceptors_.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = seg_subs_.begin(); it != seg_subs_.end();) {
            if (it->mod_id == mod_id) {
                if (it->cb_ref != ARK_INVALID_LUA_CALLBACK_REF) to_release.push_back(it->cb_ref);
                it = seg_subs_.erase(it);
            } else {
                ++it;
            }
        }
        stopped = playback_.active && !entries_.contains(playback_.entry_id);
        if (game_return_ && !entries_.contains(game_return_->entry_id)) {
            game_return_.reset();
        }
    }
    if (sdk_.bound() && sdk_.lua() && sdk_.lua()->lua_release_callback) {
        for (const auto ref : to_release) sdk_.lua()->lua_release_callback(sdk_.ctx(), ref);
    }
    cleanup_native_extensions_for_mod(mod_id);
    if (stopped) stop_playback();
    else render_browser_custom_overlay();
}

} // namespace ark_story_ext

ARK_SDK_PLUGIN_EXPORT uint32_t ark_mod_min_api_version(void) {
    return ARK_API_MAKE_VERSION(2u, 1u);
}

ARK_SDK_PLUGIN_EXPORT bool ark_mod_init(const ArkModContext* ctx,
                                        const ArkHostAPI* host,
                                        const ArkModMetadata** out_meta) {
    if (!ctx || !host || !out_meta) return false;
    *out_meta = &ark_story_ext::kMetadata;
    auto ext = std::make_unique<ark_story_ext::StandaloneStoryExtension>();
    if (!ext->init(ctx, host)) return false;
    ark_story_ext::g_owned_ext = std::move(ext);
    return true;
}

ARK_SDK_PLUGIN_EXPORT void ark_mod_shutdown(void) {
    if (ark_story_ext::g_owned_ext) {
        ark_story_ext::g_owned_ext->shutdown();
        ark_story_ext::g_owned_ext.reset();
    }
}
