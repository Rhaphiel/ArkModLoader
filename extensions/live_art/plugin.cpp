/**
 * Standalone First-Party Live-Art & Multi-Backend Animation Extension (`ark.live_art`).
 *
 * Compiles strictly against `sdk/c_api/` ONLY with zero links to any internal
 * ArkModLoader library. Exports ONLY the three frozen plugin entry symbols:
 * `ark_mod_min_api_version`, `ark_mod_init`, `ark_mod_shutdown`.
 */

#include "live_art_engine.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>

namespace ark_live_art_ext {
namespace {

constexpr float kTwoPi = 6.28318530717958647692f;
constexpr uint32_t kTransformRotation3D = 1u;

constexpr const char* kAlphaVideoSbsFsh = R"GLSL(
#ifdef GL_ES
precision mediump float;
#endif
varying vec4 v_fragmentColor;
varying vec2 v_texCoord;
void main() {
    vec2 rgbUv = vec2(v_texCoord.x * 0.5, v_texCoord.y);
    vec2 aUv   = vec2(0.5 + v_texCoord.x * 0.5, v_texCoord.y);
    vec3 rgb   = texture2D(CC_Texture0, rgbUv).rgb;
    float a    = texture2D(CC_Texture0, aUv).r;
    gl_FragColor = vec4(rgb * v_fragmentColor.rgb, a * v_fragmentColor.a);
}
)GLSL";

constexpr const char* kAlphaVideoTbFsh = R"GLSL(
#ifdef GL_ES
precision mediump float;
#endif
varying vec4 v_fragmentColor;
varying vec2 v_texCoord;
void main() {
    vec2 rgbUv = vec2(v_texCoord.x, v_texCoord.y * 0.5);
    vec2 aUv   = vec2(v_texCoord.x, 0.5 + v_texCoord.y * 0.5);
    vec3 rgb   = texture2D(CC_Texture0, rgbUv).rgb;
    float a    = texture2D(CC_Texture0, aUv).r;
    gl_FragColor = vec4(rgb * v_fragmentColor.rgb, a * v_fragmentColor.a);
}
)GLSL";

using Sprite3DCreateFileFn = void* (*)(const void*);
using AccelOnSensorFn = void (*)(void*, void*, float, float, float, int64_t);
using BgCharInitFn = bool (*)(void*, int32_t, void*, void*);

std::atomic<StandaloneLiveArtExtension*> g_ext{nullptr};
std::unique_ptr<StandaloneLiveArtExtension> g_owned_ext;

// ============================================================================
// C-ABI ModBus Trampolines ("ark:live_art" v1.1)
// ============================================================================

bool capi_is_ready(void) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    return svc && svc->is_ready();
}

void capi_get_tilt(ArkLiveArtTilt* out) {
    if (!out) return;
    auto* svc = g_ext.load(std::memory_order_acquire);
    *out = svc ? svc->current_tilt() : ArkLiveArtTilt{0.0f, 0.0f, 0.0f};
}

void capi_set_synthetic_tilt(float x, float y, float z, bool en) {
    if (auto* svc = g_ext.load(std::memory_order_acquire)) {
        svc->set_synthetic_tilt(x, y, z, en);
    }
}

void* capi_create_sprite_3d(const char* path) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    return (svc && path) ? svc->create_sprite_3d_raw(path) : nullptr;
}

bool capi_register_backend(const char* mod, const ArkLiveArtBackendDriver* drv) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    return svc && mod && drv && svc->register_external_backend(mod, *drv);
}

bool capi_unregister_backend(const char* mod, const char* name) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    return svc && mod && name && svc->unregister_external_backend(mod, name);
}

void capi_unregister_mod(const char* mod) {
    if (auto* svc = g_ext.load(std::memory_order_acquire); svc && mod) {
        (void)svc->unregister_mod(mod);
    }
}

uint64_t capi_spawn_layered(const char* owner_mod_id, uint64_t parent_handle,
                            const ArkLiveArtSimpleSpawnSpec* spec) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    if (!svc || !owner_mod_id || !spec) return 0;
    return svc->spawn_simple_layered(owner_mod_id, parent_handle, *spec);
}

bool capi_destroy_instance(const char* owner_mod_id, uint64_t art_handle) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    return svc && svc->destroy(owner_mod_id ? owner_mod_id : "", art_handle);
}

bool capi_set_expression(uint64_t art_handle, const char* expression_name) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    return svc && expression_name && svc->set_expression(art_handle, expression_name);
}

bool capi_trigger_motion(uint64_t art_handle, const char* motion_name, float intensity) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    return svc && motion_name && svc->trigger_motion(art_handle, motion_name, intensity);
}

const ArkLiveArtAPI kLiveArtApi = {
    ARK_LIVE_ART_API_VERSION,
    static_cast<uint32_t>(sizeof(ArkLiveArtAPI)),
    &capi_is_ready,
    &capi_get_tilt,
    &capi_set_synthetic_tilt,
    &capi_create_sprite_3d,
    &capi_register_backend,
    &capi_unregister_backend,
    &capi_unregister_mod,
    &capi_spawn_layered,
    &capi_destroy_instance,
    &capi_set_expression,
    &capi_trigger_motion,
};

constexpr ArkModMetadata kMetadata{
    "ark.live_art",
    "Ark Live-Art & Multi-Backend Animation Extension",
    "1.0.0",
    ARK_CAP_HUD_OVERLAY | ARK_CAP_NATIVE_HOOK | ARK_CAP_SONG_SELECT,
    0,
};

} // namespace

StandaloneLiveArtExtension* active_extension() noexcept {
    return g_ext.load(std::memory_order_acquire);
}

void StandaloneLiveArtExtension::log(ArkLogLevel level, std::string_view msg) const {
    sdk_.log(level, "LiveArt", msg);
}

bool StandaloneLiveArtExtension::init(const ArkModContext* ctx, const ArkHostAPI* host) {
    if (!sdk_.bind(ctx, host) || !sdk_.lifecycle() || !sdk_.lua()) return false;

    gameplay_ = sdk_.import_api<ArkGameplayAPI>(ARK_GAMEPLAY_API_MOD_ID, ARK_GAMEPLAY_API_NAME,
                                                ARK_GAMEPLAY_API_VERSION);
    ui_tree_ = sdk_.import_api<ArkUiTreeAPI>(ARK_UI_TREE_API_MOD_ID, ARK_UI_TREE_API_NAME,
                                             ARK_UI_TREE_API_VERSION);
    gfx_ = sdk_.import_api<ArkGraphicsMediaAPI>(ARK_GRAPHICS_MEDIA_API_MOD_ID, ARK_GRAPHICS_MEDIA_API_NAME,
                                                ARK_GRAPHICS_MEDIA_API_VERSION);
    services_ = sdk_.import_api<ArkRuntimeServicesAPI>(ARK_RUNTIME_SERVICES_API_MOD_ID,
                                                       ARK_RUNTIME_SERVICES_API_NAME,
                                                       ARK_RUNTIME_SERVICES_API_VERSION);
    platform_ = sdk_.import_api<ArkPlatformBridgeAPI>(ARK_PLATFORM_BRIDGE_API_MOD_ID,
                                                      ARK_PLATFORM_BRIDGE_API_NAME,
                                                      ARK_PLATFORM_BRIDGE_API_VERSION);

    if (sdk_.binding() && sdk_.binding()->query_symbol) {
        ArkVerifiedSymbolInfo sym{};
        if (sdk_.binding()->query_symbol(sdk_.ctx(), "Sprite3D::create()", &sym) && sym.verified) {
            sprite3d_create_addr_ = sym.resolved_addr;
        }
        sym = {};
        if (sdk_.binding()->query_symbol(sdk_.ctx(), "Sprite3D::create(modelPath)", &sym) && sym.verified) {
            sprite3d_create_file_addr_ = sym.resolved_addr;
        }
    }

    bound_ = true;

    const bool safe_mode = sdk_.is_safe_mode();
    const bool has_rtti = sdk_.hook() && sdk_.hook()->get_rtti_class_count &&
                          sdk_.hook()->get_rtti_class_count(sdk_.ctx()) > 0;
    const bool inline_ok = sdk_.hook() && sdk_.hook()->is_inline_hooking_available &&
                           sdk_.hook()->is_inline_hooking_available();
    const bool vt_ok = sdk_.hook() && sdk_.hook()->is_vtable_hooking_available &&
                       sdk_.hook()->is_vtable_hooking_available();
    if (!safe_mode && has_rtti && inline_ok && sdk_.binding() && sdk_.binding()->query_symbol) {
        ArkVerifiedSymbolInfo sym{};
        if (sdk_.binding()->query_symbol(sdk_.ctx(), "Cocos2dxAccelerometer::onSensorChanged", &sym) &&
            sym.verified && sym.has_prologue) {
#if defined(__APPLE__) && defined(__MACH__)
            void* accel_detour = reinterpret_cast<void*>(&StandaloneLiveArtExtension::hook_apple_event_acceleration_ctor);
#else
            void* accel_detour = reinterpret_cast<void*>(&StandaloneLiveArtExtension::hook_accelerometer_on_sensor_changed);
#endif
            gyro_hook_ = sdk_.hook_inline(
                sym.rva, true, sym.expected_prologue,
                accel_detour,
                100);
            if (gyro_hook_) {
                next_accel_fn_.store(gyro_hook_.next_fn_slot(), std::memory_order_release);
                gyro_hook_installed_ = true;
                log(ARK_LOG_INFO, "Installed hardware tilt/gyroscope sensor hook");
            }
        }
    }

    if (!safe_mode && has_rtti && vt_ok && sdk_.hook()->resolve_rtti_class) {
        size_t bg_set_slot = 197;
        if (sdk_.binding() && sdk_.binding()->query_vtable_slot) {
            (void)sdk_.binding()->query_vtable_slot(
                sdk_.ctx(), "PartnerAbilitySeams.BackgroundCharSetCharSlot", &bg_set_slot);
        }
        ArkRttiClassInfo bg_info{};
        if (sdk_.hook()->resolve_rtti_class(sdk_.ctx(), "BackgroundCharacter", &bg_info) &&
            bg_info.vtable_addr != 0 && bg_set_slot < bg_info.vfunc_count) {
            auto** slot_va = reinterpret_cast<void**>(bg_info.vtable_addr + bg_set_slot * sizeof(void*));
            bg_char_hook_ = sdk_.hook_vtable(
                slot_va, reinterpret_cast<void*>(&StandaloneLiveArtExtension::hook_bg_char_init), 20);
            if (bg_char_hook_) {
                next_bg_char_fn_.store(bg_char_hook_.next_fn_slot(), std::memory_order_release);
                bg_char_hook_installed_ = true;
                log(ARK_LOG_INFO, "Installed BackgroundCharacter::initWithCharacter VTable hook");
            }
        }
    }

    if (services_ && services_->registry_add_host_capabilities) {
        std::vector<const char*> caps;
        if (sprite3d_create_file_addr_ != 0) caps.push_back("sprite3d");
        if (gyro_hook_installed_) caps.push_back("live_art_gyro");
        if (!caps.empty()) {
            (void)services_->registry_add_host_capabilities(caps.data(), caps.size());
        }
    }

    api_export_ = sdk_.export_api(ARK_LIVE_ART_API_NAME, ARK_LIVE_ART_API_VERSION,
                                  &kLiveArtApi, static_cast<uint32_t>(sizeof(ArkLiveArtAPI)));

    subs_.add(sdk_.on_scene_init(&StandaloneLiveArtExtension::on_scene_enter_cb, this));
    subs_.add(sdk_.on_scene_enter(&StandaloneLiveArtExtension::on_scene_enter_cb, this));
    subs_.add(sdk_.on_scene_exit(&StandaloneLiveArtExtension::on_scene_exit_cb, this));
    subs_.add(sdk_.on_frame_tick(&StandaloneLiveArtExtension::on_frame_tick_cb, this));
    subs_.add(sdk_.on_binary_event(ARK_EVENT_TOPIC_MOD_UNLOADED,
                                   &StandaloneLiveArtExtension::on_mod_unloaded_cb, this));

    (void)register_live_art_lua_bridge(sdk_.ctx(), sdk_.lua());
    load_persisted_config();
    register_mod_settings();
    log(ARK_LOG_INFO,
        "Bound standalone LiveArtExtension: sprite3d=" + std::string(sprite3d_create_file_addr_ ? "1" : "0"));
    return true;
}

void StandaloneLiveArtExtension::load_persisted_config() {
    if (!services_ || !services_->storage_get_bool) return;
    bool val = true;
    if (services_->storage_get_bool("ark.live_art", "gyro_parallax", &val)) {
        gyro_parallax_enabled_.store(val, std::memory_order_release);
    }
}

void StandaloneLiveArtExtension::save_persisted_config() {
    if (!services_ || !services_->storage_set_bool) return;
    (void)services_->storage_set_bool("ark.live_art", "gyro_parallax",
                                      gyro_parallax_enabled_.load(std::memory_order_acquire));
    if (services_->storage_save) {
        (void)services_->storage_save("ark.live_art");
    }
}

void StandaloneLiveArtExtension::register_mod_settings() {
    if (!services_ || !ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, settings_mod_register_category) ||
        !services_->settings_mod_register_category || !services_->settings_mod_register_toggle ||
        !services_->settings_mod_register_action) {
        return;
    }
    services_->settings_mod_register_category("ark.live_art", "live_art", "动态立绘", 10);
    static const char* kToggleOpts[2] = {"关闭", "开启"};

    services_->settings_mod_register_toggle(
        "ark.live_art", "gyro_parallax", "live_art", "陀螺仪视差效果",
        "开启后动态搭档立绘随设备倾斜产生重力/陀螺仪视差反馈。",
        kToggleOpts, 2, gyro_parallax_enabled_.load(std::memory_order_acquire) ? 1 : 0, nullptr,
        [](int32_t opt, void* ud) {
            auto* self = static_cast<StandaloneLiveArtExtension*>(ud);
            if (!self) return;
            self->gyro_parallax_enabled_.store(opt != 0, std::memory_order_release);
            self->save_persisted_config();
        },
        this);

    services_->settings_mod_register_action(
        "ark.live_art", "view_status", "live_art", "动态立绘状态",
        "查看 Sprite3D 支持、陀螺仪钩子及当前活跃动态立绘实例数量。",
        "查看", nullptr,
        [](void* ud) {
            auto* self = static_cast<StandaloneLiveArtExtension*>(ud);
            if (!self || !self->platform_ || !self->platform_->show_alert) return;
            const auto st = self->status();
            const std::string body =
                "Sprite3D 支持: " + std::string(st.sprite3d_ready ? "就绪" : "不可用") + "\n" +
                "陀螺仪钩子: " + std::string(st.gyro_hook_installed ? "已挂载" : "未挂载") + "\n" +
                "视差反馈: " + std::string(self->gyro_parallax_enabled_.load(std::memory_order_acquire) ? "开启" : "关闭") + "\n" +
                "活跃立绘实例: " + std::to_string(st.active_instances) + "\n" +
                "搭档绑定数: " + std::to_string(st.partner_bindings) + "\n" +
                "外部渲染后端: " + std::to_string(st.registered_external_backends);
            self->platform_->show_alert("ark.live_art", "动态立绘状态", body.c_str(), "确定", nullptr, nullptr);
        },
        this);
}

void StandaloneLiveArtExtension::shutdown() {
    if (services_ && ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, settings_mod_clear_items) &&
        services_->settings_mod_clear_items) {
        (void)services_->settings_mod_clear_items("ark.live_art", nullptr, nullptr);
    }
    if (sdk_.bound()) {
        unregister_live_art_lua_bridge(sdk_.ctx(), sdk_.lua());
    }
    subs_.clear();
    gyro_hook_.reset();
    gyro_hook_installed_ = false;
    next_accel_fn_.store(nullptr, std::memory_order_release);
    bg_char_hook_.reset();
    bg_char_hook_installed_ = false;
    next_bg_char_fn_.store(nullptr, std::memory_order_release);
    api_export_.reset();

    std::vector<LiveArtInstance> old;
    {
        std::lock_guard lock(mutex_);
        old = std::move(instances_);
        instances_.clear();
        partner_bindings_.clear();
        active_bg_scenes_.clear();
        bg_char_partner_ids_.clear();
        pending_bg_chars_.clear();
        pending_bg_rebind_ = false;
        external_backends_.clear();
        bound_ = false;
    }
    for (auto& inst : old) destroy_instance_internal(inst);

    gameplay_ = nullptr;
    ui_tree_ = nullptr;
    gfx_ = nullptr;
    services_ = nullptr;
    platform_ = nullptr;
    sdk_.reset();
}

void StandaloneLiveArtExtension::on_scene_enter_cb(const ArkSceneEventInfo* ev, void* ud) {
    auto* self = static_cast<StandaloneLiveArtExtension*>(ud);
    if (!self || !ev || !ev->scene_name) return;
    const int32_t partner_id = (self->gameplay_ && self->gameplay_->get_selected_partner)
        ? self->gameplay_->get_selected_partner()
        : -1;
    self->on_scene_enter(ev->scene_name, ev->root_node_handle, partner_id);
}

void StandaloneLiveArtExtension::on_scene_exit_cb(const ArkSceneEventInfo* ev, void* ud) {
    auto* self = static_cast<StandaloneLiveArtExtension*>(ud);
    if (!self || !ev) return;
    void* raw = (self->ui_tree_ && self->ui_tree_->raw_node_of) ? self->ui_tree_->raw_node_of(ev->root_node_handle) : nullptr;
    if (raw) self->on_scene_exit(raw);
}

void StandaloneLiveArtExtension::on_frame_tick_cb(float dt, void* ud) {
    if (auto* self = static_cast<StandaloneLiveArtExtension*>(ud)) {
        self->tick(dt);
    }
}

void StandaloneLiveArtExtension::on_mod_unloaded_cb(const ArkModBinaryEvent* ev, void* ud) {
    auto* self = static_cast<StandaloneLiveArtExtension*>(ud);
    if (!self || !ev || ev->type_tag != ARK_EVENT_TAG_MOD_UNLOADED ||
        !ev->payload_data || ev->struct_size < sizeof(ArkModUnloadedEvent)) return;
    const auto* payload = static_cast<const ArkModUnloadedEvent*>(ev->payload_data);
    (void)self->unregister_mod(std::string_view(payload->mod_id, strnlen(payload->mod_id, sizeof(payload->mod_id))));
}

LiveArtStatus StandaloneLiveArtExtension::status() const {
    bool video_ready = false;
    bool shader_ready = false;
    if (gfx_ && gfx_->get_capabilities_status) {
        (void)gfx_->get_capabilities_status(&video_ready, &shader_ready);
    }
    std::lock_guard lock(mutex_);
    LiveArtStatus st{};
    st.bound = bound_;
    st.sprite3d_ready = (sprite3d_create_file_addr_ != 0);
    st.gyro_hook_installed = gyro_hook_installed_;
    st.alpha_video_ready = video_ready && shader_ready;
    st.active_instances = instances_.size();
    st.registered_external_backends = external_backends_.size();
    st.partner_bindings = partner_bindings_.size();
    st.tilt = use_synthetic_tilt_ ? synth_tilt_ : smooth_tilt_;
    return st;
}

void StandaloneLiveArtExtension::feed_sensor_accel(float ax, float ay, float az) {
    if (!std::isfinite(ax) || !std::isfinite(ay) || !std::isfinite(az)) return;
    constexpr float kInvG = 1.0f / 9.81f;
    std::lock_guard lock(mutex_);
    raw_tilt_.x = std::clamp(ay * kInvG, -1.0f, 1.0f);
    raw_tilt_.y = std::clamp(-ax * kInvG, -1.0f, 1.0f);
    raw_tilt_.z = std::clamp(az * kInvG, -1.0f, 1.0f);
}

void StandaloneLiveArtExtension::set_synthetic_tilt(float x, float y, float z, bool enabled) {
    std::lock_guard lock(mutex_);
    use_synthetic_tilt_ = enabled;
    synth_tilt_.x = std::isfinite(x) ? std::clamp(x, -1.0f, 1.0f) : 0.0f;
    synth_tilt_.y = std::isfinite(y) ? std::clamp(y, -1.0f, 1.0f) : 0.0f;
    synth_tilt_.z = std::isfinite(z) ? std::clamp(z, -1.0f, 1.0f) : 0.0f;
}

ArkLiveArtTilt StandaloneLiveArtExtension::current_tilt() const {
    std::lock_guard lock(mutex_);
    return use_synthetic_tilt_ ? synth_tilt_ : smooth_tilt_;
}

void* StandaloneLiveArtExtension::create_sprite_3d_raw(std::string_view model_vfs_path) const {
    if (model_vfs_path.empty() || !sprite3d_create_file_addr_ ||
        !services_ || !services_->init_game_std_string || !services_->destroy_game_std_string) {
        return nullptr;
    }
    alignas(8) uint8_t raw_str[24]{};
    if (!services_->init_game_std_string(raw_str, model_vfs_path.data(), model_vfs_path.size())) {
        return nullptr;
    }
    void* res = reinterpret_cast<Sprite3DCreateFileFn>(sprite3d_create_file_addr_)(raw_str);
    (void)services_->destroy_game_std_string(raw_str);
    return res;
}

void StandaloneLiveArtExtension::ensure_alpha_video_shaders() {
    if (alpha_shaders_compiled_ || !gfx_ || !gfx_->compile_shader_source) return;
    (void)gfx_->compile_shader_source("ark:alpha_video_sbs", kAlphaVideoSbsFsh);
    (void)gfx_->compile_shader_source("ark:alpha_video_tb", kAlphaVideoTbFsh);
    alpha_shaders_compiled_ = true;
}

void StandaloneLiveArtExtension::destroy_instance_internal(LiveArtInstance& inst) {
    if (inst.external_instance && inst.external_driver.destroy) {
        inst.external_driver.destroy(inst.external_instance, inst.external_driver.user_data);
        inst.external_instance = nullptr;
    }
    if (ui_tree_ && ui_tree_->is_handle_valid && ui_tree_->set_handle_visible) {
        // For mirrored MainMenu partner containers, MainMenuScene::refreshCharacter() may have
        // already destroyed the old static sprite/shadow children while the scene is still alive.
        // Only restore visibility for handles that are STILL live children of mirror_container_handle!
        std::vector<uint64_t> live_container_children;
        bool filter_by_container = false;
        if (inst.mirror_active && ui_tree_->get_handle_children) {
            filter_by_container = true;
            if (inst.mirror_container_handle != kInvalidNodeHandle &&
                ui_tree_->is_handle_valid(inst.mirror_container_handle)) {
                uint64_t buf[32]{};
                const size_t n = ui_tree_->get_handle_children(inst.mirror_container_handle, buf, 32);
                live_container_children.assign(buf, buf + std::min<size_t>(n, 32));
            }
        }
        for (uint64_t ch : inst.hidden_static_children) {
            if (ch == kInvalidNodeHandle || !ui_tree_->is_handle_valid(ch)) continue;
            if (filter_by_container &&
                std::find(live_container_children.begin(), live_container_children.end(), ch) ==
                    live_container_children.end()) {
                continue;
            }
            (void)ui_tree_->set_handle_visible(ch, true);
        }
    }
    inst.hidden_static_children.clear();
    if (ui_tree_ && inst.root != kInvalidNodeHandle &&
        ui_tree_->is_handle_valid && ui_tree_->is_handle_valid(inst.root)) {
        if (ui_tree_->remove_handle_node) (void)ui_tree_->remove_handle_node(inst.root);
    }
    inst.root = kInvalidNodeHandle;
}

uint64_t StandaloneLiveArtExtension::spawn_simple_layered(std::string_view mod_id, uint64_t parent,
                                                          const ArkLiveArtSimpleSpawnSpec& simple) {
    LiveArtSpec spec{};
    spec.backend = LiveArtBackendKind::LayeredRig;
    spec.x = simple.x;
    spec.y = simple.y;
    spec.scale_x = simple.scale_x;
    spec.scale_y = simple.scale_y;
    spec.z_order = simple.z_order;
    if (simple.parts && simple.part_count > 0) {
        spec.parts.reserve(simple.part_count);
        for (size_t i = 0; i < simple.part_count; ++i) {
            LiveArtPartSpec p{};
            if (simple.parts[i].id) p.id = simple.parts[i].id;
            if (simple.parts[i].texture) p.texture = simple.parts[i].texture;
            p.breath_amp_y = simple.parts[i].breath_amp_y;
            spec.parts.push_back(std::move(p));
        }
    }
    if (simple.expressions && simple.expression_count > 0) {
        for (size_t i = 0; i < simple.expression_count; ++i) {
            if (!simple.expressions[i].name || !simple.expressions[i].name[0]) continue;
            LiveArtExpressionOverride ov{};
            if (simple.expressions[i].part_id) ov.part_id = simple.expressions[i].part_id;
            if (simple.expressions[i].texture) ov.texture = simple.expressions[i].texture;
            spec.expressions[simple.expressions[i].name].push_back(std::move(ov));
        }
    }
    return spawn(mod_id, parent, spec);
}

uint64_t StandaloneLiveArtExtension::spawn(std::string_view mod_id, uint64_t parent, const LiveArtSpec& spec) {
    if (!ui_tree_ || parent == kInvalidNodeHandle ||
        !ui_tree_->is_handle_valid || !ui_tree_->is_handle_valid(parent)) {
        return 0;
    }

    const std::string mod_str(mod_id);
    uint64_t root = kInvalidNodeHandle;
    if (ui_tree_->is_ready && ui_tree_->is_ready() && ui_tree_->create_container_handle) {
        root = ui_tree_->create_container_handle(mod_str.c_str(), parent, spec.z_order);
    }
    if (root == kInvalidNodeHandle) {
        if (!spec.parts.empty() && !spec.parts[0].texture.empty() && ui_tree_->create_sprite_handle) {
            root = ui_tree_->create_sprite_handle(mod_str.c_str(), parent, spec.parts[0].texture.c_str(), spec.z_order);
        } else if (!spec.frames.empty() && ui_tree_->create_sprite_handle) {
            root = ui_tree_->create_sprite_handle(mod_str.c_str(), parent, spec.frames[0].c_str(), spec.z_order);
        } else if (ui_tree_->create_draw_node) {
            root = ui_tree_->create_draw_node(mod_str.c_str(), parent, spec.z_order);
        }
    }
    if (root == kInvalidNodeHandle) return 0;

    if (ui_tree_->set_handle_position) (void)ui_tree_->set_handle_position(root, spec.x, spec.y);
    if (ui_tree_->set_handle_scale) (void)ui_tree_->set_handle_scale(root, spec.scale_x, spec.scale_y);
    if (ui_tree_->set_handle_rotation) (void)ui_tree_->set_handle_rotation(root, spec.rotation);

    LiveArtInstance inst{};
    inst.owner_mod_id = mod_str;
    inst.owner_scene = ui_tree_->owner_scene_of ? ui_tree_->owner_scene_of(parent) : nullptr;
    inst.root = root;
    inst.spec = spec;

    if (spec.backend == LiveArtBackendKind::LayeredRig) {
        std::unordered_map<std::string, uint64_t> id_to_handle;
        for (const auto& p : spec.parts) {
            uint64_t part_parent = root;
            if (!p.parent_part.empty()) {
                if (auto it = id_to_handle.find(p.parent_part); it != id_to_handle.end()) {
                    part_parent = it->second;
                }
            }
            uint64_t ph = kInvalidNodeHandle;
            if (p.texture.empty()) {
                if (ui_tree_->create_container_handle) {
                    ph = ui_tree_->create_container_handle(mod_str.c_str(), part_parent, p.z_order);
                }
            } else if (ui_tree_->create_sprite_handle) {
                ph = ui_tree_->create_sprite_handle(mod_str.c_str(), part_parent, p.texture.c_str(), p.z_order);
            }
            if (ph == kInvalidNodeHandle) continue;
            if (ui_tree_->set_handle_position) (void)ui_tree_->set_handle_position(ph, p.x, p.y);
            if (ui_tree_->set_handle_anchor) (void)ui_tree_->set_handle_anchor(ph, p.anchor_x, p.anchor_y);
            if (ui_tree_->set_handle_scale) (void)ui_tree_->set_handle_scale(ph, p.scale_x, p.scale_y);
            if (ui_tree_->set_handle_rotation) (void)ui_tree_->set_handle_rotation(ph, p.rotation);
            if (ui_tree_->set_handle_opacity) (void)ui_tree_->set_handle_opacity(ph, p.opacity);

            LivePartState ps{};
            ps.spec = p;
            ps.handle = ph;
            ps.current_texture = p.texture;
            ps.blink_timer = p.blink_interval_s > 0.1f ? (p.blink_interval_s * 0.5f) : 0.0f;
            if (!p.id.empty()) id_to_handle[p.id] = ph;
            inst.parts.push_back(std::move(ps));
        }
    } else if (spec.backend == LiveArtBackendKind::FrameSequence) {
        if (!spec.frames.empty() && ui_tree_->create_sprite_handle) {
            inst.flipbook_sprite = ui_tree_->create_sprite_handle(mod_str.c_str(), root, spec.frames[0].c_str(), 0);
        }
    } else if (spec.backend == LiveArtBackendKind::Sprite3D) {
        void* raw_root = ui_tree_->raw_node_of ? ui_tree_->raw_node_of(root) : nullptr;
        void* s3d = create_sprite_3d_raw(spec.model_path);
        if (s3d && raw_root && inst.owner_scene && ui_tree_->add_child_raw && ui_tree_->wrap_mod_node) {
            (void)ui_tree_->add_child_raw(raw_root, s3d, 0);
            inst.sprite3d_handle = ui_tree_->wrap_mod_node(mod_str.c_str(), s3d, inst.owner_scene, root);
        }
    } else if (spec.backend == LiveArtBackendKind::AlphaVideo) {
        ensure_alpha_video_shaders();
        if (gfx_ && !spec.model_path.empty() && gfx_->play_video_on_node && gfx_->apply_shader_to_handle) {
            const uint64_t vid = gfx_->play_video_on_node(mod_str.c_str(), root, spec.model_path.c_str(), 0, 0);
            const char* shader_key = spec.alpha_video_top_bottom ? "ark:alpha_video_tb" : "ark:alpha_video_sbs";
            if (vid != kInvalidNodeHandle) {
                (void)gfx_->apply_shader_to_handle(vid, shader_key);
            } else {
                (void)gfx_->apply_shader_to_handle(root, shader_key);
            }
        }
    } else if (spec.backend == LiveArtBackendKind::ExternalPlugin) {
        ExternalBackendEntry drv_entry{};
        bool found = false;
        {
            std::lock_guard lock(mutex_);
            if (auto it = external_backends_.find(spec.external_backend_name); it != external_backends_.end()) {
                drv_entry = it->second;
                found = true;
            }
        }
        if (found && drv_entry.driver.create) {
            void* raw_root = ui_tree_->raw_node_of ? ui_tree_->raw_node_of(root) : nullptr;
            inst.external_instance = drv_entry.driver.create(
                raw_root, spec.model_path.c_str(), spec.config_json.c_str(), drv_entry.driver.user_data);
            inst.external_driver = drv_entry.driver;
        }
    }

    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    inst.handle = h;
    instances_.push_back(std::move(inst));
    return h;
}

bool StandaloneLiveArtExtension::destroy(std::string_view mod_id, uint64_t art_handle) {
    if (art_handle == 0) return false;
    std::optional<LiveArtInstance> removed;
    {
        std::lock_guard lock(mutex_);
        for (auto it = instances_.begin(); it != instances_.end(); ++it) {
            if (it->handle == art_handle && (mod_id.empty() || it->owner_mod_id == mod_id)) {
                removed = std::move(*it);
                instances_.erase(it);
                break;
            }
        }
    }
    if (!removed) return false;
    destroy_instance_internal(*removed);
    return true;
}

uint64_t StandaloneLiveArtExtension::root_node_of(uint64_t art_handle) const {
    std::lock_guard lock(mutex_);
    for (const auto& inst : instances_) {
        if (inst.handle == art_handle) return inst.root;
    }
    return kInvalidNodeHandle;
}

bool StandaloneLiveArtExtension::set_expression(uint64_t art_handle, std::string_view expression_name) {
    struct PartUpdate {
        uint64_t handle = kInvalidNodeHandle;
        std::string texture;
        bool has_visible = false;
        bool visible = true;
        bool has_opacity = false;
        uint8_t opacity = 255;
    };
    bool found = false;
    bool is_external = false;
    void* ext_inst = nullptr;
    ArkLiveArtBackendDriver ext_drv{};
    std::string expr_owned(expression_name);
    std::vector<PartUpdate> updates;

    {
        std::lock_guard lock(mutex_);
        for (auto& inst : instances_) {
            if (inst.handle != art_handle) continue;
            found = true;
            inst.active_expression = expr_owned;

            if (inst.spec.backend == LiveArtBackendKind::ExternalPlugin &&
                inst.external_instance && inst.external_driver.set_expression) {
                is_external = true;
                ext_inst = inst.external_instance;
                ext_drv = inst.external_driver;
                break;
            }

            for (auto& ps : inst.parts) {
                PartUpdate u;
                u.handle = ps.handle;
                if (!ps.spec.texture.empty() && ps.current_texture != ps.spec.texture) {
                    u.texture = ps.spec.texture;
                    ps.current_texture = ps.spec.texture;
                }
                u.has_visible = true;
                u.visible = true;
                u.has_opacity = true;
                u.opacity = ps.spec.opacity;
                updates.push_back(std::move(u));
            }
            auto eit = inst.spec.expressions.find(inst.active_expression);
            if (eit != inst.spec.expressions.end()) {
                for (const auto& ov : eit->second) {
                    for (size_t i = 0; i < inst.parts.size(); ++i) {
                        auto& ps = inst.parts[i];
                        if (ps.spec.id != ov.part_id) continue;
                        if (!ov.texture.empty()) {
                            updates[i].texture = ov.texture;
                            ps.current_texture = ov.texture;
                        }
                        if (ov.visible.has_value()) {
                            updates[i].has_visible = true;
                            updates[i].visible = *ov.visible;
                        }
                        if (ov.opacity.has_value()) {
                            updates[i].has_opacity = true;
                            updates[i].opacity = *ov.opacity;
                        }
                    }
                }
            }
            break;
        }
    }

    if (!found) return false;
    if (is_external) {
        return ext_drv.set_expression(ext_inst, expr_owned.c_str(), ext_drv.user_data);
    }
    if (ui_tree_ && ui_tree_->is_handle_valid) {
        for (const auto& u : updates) {
            if (!ui_tree_->is_handle_valid(u.handle)) continue;
            if (!u.texture.empty() && ui_tree_->set_handle_sprite_texture) {
                (void)ui_tree_->set_handle_sprite_texture(u.handle, u.texture.c_str());
            }
            if (u.has_visible && ui_tree_->set_handle_visible) {
                (void)ui_tree_->set_handle_visible(u.handle, u.visible);
            }
            if (u.has_opacity && ui_tree_->set_handle_opacity) {
                (void)ui_tree_->set_handle_opacity(u.handle, u.opacity);
            }
        }
    }
    return true;
}

bool StandaloneLiveArtExtension::trigger_motion(uint64_t art_handle, std::string_view motion_name, float intensity) {
    bool found = false;
    bool is_external = false;
    void* ext_inst = nullptr;
    ArkLiveArtBackendDriver ext_drv{};
    std::string motion_owned(motion_name);
    float clamped_intensity = 1.0f;

    {
        std::lock_guard lock(mutex_);
        for (auto& inst : instances_) {
            if (inst.handle != art_handle) continue;
            found = true;
            inst.active_motion = motion_owned;
            inst.motion_timer = 0.65f;
            clamped_intensity = std::clamp(std::isfinite(intensity) ? intensity : 1.0f, 0.1f, 3.0f);
            inst.motion_intensity = clamped_intensity;
            if (inst.spec.backend == LiveArtBackendKind::ExternalPlugin &&
                inst.external_instance && inst.external_driver.trigger_motion) {
                is_external = true;
                ext_inst = inst.external_instance;
                ext_drv = inst.external_driver;
            }
            break;
        }
    }
    if (!found) return false;
    if (is_external) {
        return ext_drv.trigger_motion(ext_inst, motion_owned.c_str(), clamped_intensity, ext_drv.user_data);
    }
    return true;
}

bool StandaloneLiveArtExtension::set_paused(uint64_t art_handle, bool paused) {
    std::lock_guard lock(mutex_);
    for (auto& inst : instances_) {
        if (inst.handle == art_handle) {
            inst.spec.paused = paused;
            return true;
        }
    }
    return false;
}

bool StandaloneLiveArtExtension::set_speed(uint64_t art_handle, float speed) {
    if (!std::isfinite(speed) || speed < 0.0f) return false;
    std::lock_guard lock(mutex_);
    for (auto& inst : instances_) {
        if (inst.handle == art_handle) {
            inst.spec.speed = std::clamp(speed, 0.0f, 10.0f);
            return true;
        }
    }
    return false;
}

bool StandaloneLiveArtExtension::set_transform(uint64_t art_handle, float x, float y,
                                               float scale_x, float scale_y, float rotation) {
    std::lock_guard lock(mutex_);
    for (auto& inst : instances_) {
        if (inst.handle != art_handle) continue;
        if (std::isfinite(x)) inst.spec.x = x;
        if (std::isfinite(y)) inst.spec.y = y;
        if (std::isfinite(scale_x)) inst.spec.scale_x = scale_x;
        if (std::isfinite(scale_y)) inst.spec.scale_y = scale_y;
        if (std::isfinite(rotation)) inst.spec.rotation = rotation;
        if (ui_tree_ && ui_tree_->is_handle_valid && ui_tree_->is_handle_valid(inst.root)) {
            if (ui_tree_->set_handle_position) (void)ui_tree_->set_handle_position(inst.root, inst.spec.x, inst.spec.y);
            if (ui_tree_->set_handle_scale) (void)ui_tree_->set_handle_scale(inst.root, inst.spec.scale_x, inst.spec.scale_y);
            if (ui_tree_->set_handle_rotation) (void)ui_tree_->set_handle_rotation(inst.root, inst.spec.rotation);
        }
        return true;
    }
    return false;
}

uint64_t StandaloneLiveArtExtension::bind_background_character(std::string_view mod_id, int32_t partner_id,
                                                               bool hide_static_art, const LiveArtSpec& spec) {
    if (mod_id.empty()) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t id = next_handle_++;
    partner_bindings_.push_back({id, std::string(mod_id), partner_id, hide_static_art, spec});
    for (auto& sc : active_bg_scenes_) {
        sc.attached = false;
    }
    pending_bg_rebind_ = true;
    return id;
}

bool StandaloneLiveArtExtension::unbind_background_character(std::string_view mod_id, uint64_t binding_id) {
    if (binding_id == 0) return false;
    std::vector<LiveArtInstance> removed;
    bool erased = false;
    {
        std::lock_guard lock(mutex_);
        const size_t before = partner_bindings_.size();
        std::erase_if(partner_bindings_, [&](const PartnerArtBinding& b) {
            return b.binding_id == binding_id && (mod_id.empty() || b.owner_mod_id == mod_id);
        });
        erased = partner_bindings_.size() != before;
        if (erased) {
            for (auto it = instances_.begin(); it != instances_.end();) {
                if (it->partner_binding_id == binding_id) {
                    removed.push_back(std::move(*it));
                    it = instances_.erase(it);
                } else {
                    ++it;
                }
            }
            for (auto& sc : active_bg_scenes_) {
                sc.attached = false;
            }
            pending_bg_rebind_ = !partner_bindings_.empty();
        }
    }
    for (auto& inst : removed) destroy_instance_internal(inst);
    return erased;
}

void StandaloneLiveArtExtension::on_bg_char_initialized(void* bg_char, int32_t partner_id) {
    if (!bg_char) return;
    log(ARK_LOG_INFO, "BackgroundCharacter::initWithCharacter observed partner_id=" + std::to_string(partner_id));
    std::lock_guard lock(mutex_);
    if (bg_char_partner_ids_.size() > 128) bg_char_partner_ids_.clear();
    bg_char_partner_ids_[bg_char] = partner_id;
    if (pending_bg_chars_.size() > 32) pending_bg_chars_.clear();
    pending_bg_chars_[bg_char] = 0;
    for (auto& sc : active_bg_scenes_) {
        sc.attached = false;
    }
    pending_bg_rebind_ = true;
}

bool StandaloneLiveArtExtension::try_attach_bg_char_direct(std::string_view scene_name,
                                                           void* bg_char,
                                                           void* owner_scene,
                                                           int32_t fallback_partner_id,
                                                           bool allow_empty_children) {
    if (!ui_tree_ || !bg_char || !owner_scene || !ui_tree_->wrap_borrowed_node) {
        return false;
    }

    const uint64_t bg_h = ui_tree_->wrap_borrowed_node(bg_char, owner_scene);
    if (bg_h == kInvalidNodeHandle) return false;

    std::vector<uint64_t> existing_children;
    if (ui_tree_->get_handle_children) {
        const size_t n = ui_tree_->get_handle_children(bg_h, nullptr, 0);
        if (n > 0) {
            existing_children.resize(n);
            const size_t got = ui_tree_->get_handle_children(bg_h, existing_children.data(), existing_children.size());
            existing_children.resize(std::min(got, existing_children.size()));
        }
    }

    int32_t partner_id = fallback_partner_id;
    bool have_exact_partner = false;
    std::optional<PartnerArtBinding> matched;
    std::vector<LiveArtInstance> stale_for_bg;
    {
        std::lock_guard lock(mutex_);
        if (auto pit = bg_char_partner_ids_.find(bg_char); pit != bg_char_partner_ids_.end()) {
            partner_id = pit->second;
            have_exact_partner = true;
        }
        if (!allow_empty_children && bg_char_hook_installed_ && !have_exact_partner && existing_children.empty()) {
            return false;
        }
        for (const auto& b : partner_bindings_) {
            if (b.partner_id == partner_id) {
                matched = b;
                break;
            }
        }
        if (!matched) {
            for (const auto& b : partner_bindings_) {
                if (b.partner_id < 0) {
                    matched = b;
                    break;
                }
            }
        }
        for (auto it = instances_.begin(); it != instances_.end();) {
            if (it->bound_bg_char == bg_char && it->partner_binding_id != 0) {
                if (matched && it->partner_binding_id == matched->binding_id &&
                    ui_tree_->is_handle_valid && ui_tree_->is_handle_valid(it->root)) {
                    return true;
                }
                stale_for_bg.push_back(std::move(*it));
                it = instances_.erase(it);
            } else {
                ++it;
            }
        }
    }

    for (auto& old_inst : stale_for_bg) {
        destroy_instance_internal(old_inst);
    }
    if (!matched) return true;

    // Re-query existing children after destroying any previous live-art instance on this bg_char
    existing_children.clear();
    if (ui_tree_->get_handle_children) {
        const size_t n = ui_tree_->get_handle_children(bg_h, nullptr, 0);
        if (n > 0) {
            existing_children.resize(n);
            const size_t got = ui_tree_->get_handle_children(bg_h, existing_children.data(), existing_children.size());
            existing_children.resize(std::min(got, existing_children.size()));
        }
    }

    std::vector<uint64_t> hidden_children;
    if (matched->hide_static_art && ui_tree_->set_handle_visible) {
        for (uint64_t ch : existing_children) {
            if (ch == kInvalidNodeHandle) continue;
            (void)ui_tree_->set_handle_visible(ch, false);
            hidden_children.push_back(ch);
        }
    }

    const uint64_t art_h = spawn(matched->owner_mod_id, bg_h, matched->spec);
    if (art_h == 0) {
        log(ARK_LOG_WARN, "LiveArt spawn failed on BackgroundCharacter in " + std::string(scene_name));
        if (ui_tree_->set_handle_visible) {
            for (uint64_t ch : hidden_children) (void)ui_tree_->set_handle_visible(ch, true);
        }
        return false;
    }

    {
        std::lock_guard lock(mutex_);
        for (auto& inst : instances_) {
            if (inst.handle == art_h) {
                inst.partner_binding_id = matched->binding_id;
                inst.bound_bg_char = bg_char;
                inst.hidden_static_children = std::move(hidden_children);
                break;
            }
        }
    }
    log(ARK_LOG_INFO,
        "Attached LiveArt binding #" + std::to_string(matched->binding_id) +
            " to BackgroundCharacter in " + std::string(scene_name) +
            " (partner_id=" + std::to_string(partner_id) +
            ", exact=" + std::string(have_exact_partner ? "1" : "0") +
            ", hidden_static=" + std::to_string(existing_children.size()) +
            ", art_handle=" + std::to_string(art_h) + ")");
    return true;
}

namespace {

constexpr int32_t kMainMenuPartnerSpriteZ = 2147483647;       // 0x7fffffff (MainMenuScene::m_partnerSprite)
constexpr int32_t kMainMenuPartnerShadowZ = 2147483646;       // 0x7ffffffe (MainMenuScene::m_partnerShadow)
constexpr int32_t kMainMenuLiveArtZ       = 2147483645;       // 0x7ffffffd (same container layer!)

#if defined(__ANDROID__)
bool parse_partner_id_from_char_path(std::string_view path, int32_t& out_id) noexcept {
    if (path.size() < 6 || path.find("char/") == std::string_view::npos) return false;
    const size_t slash = path.rfind('/');
    if (slash == std::string_view::npos || slash + 1 >= path.size()) return false;
    const std::string_view tail = path.substr(slash + 1);
    if (tail.empty() || tail[0] < '0' || tail[0] > '9') return false;
    int32_t val = 0;
    size_t i = 0;
    while (i < tail.size() && tail[i] >= '0' && tail[i] <= '9') {
        val = val * 10 + static_cast<int32_t>(tail[i] - '0');
        if (val > 10000) return false;
        ++i;
    }
    out_id = val;
    return true;
}

bool read_libc_string_view_safe(const uint8_t* str_bytes, std::string& out) noexcept {
    // Android NDK arm64 libc++ std::string (24 bytes):
    // Short: byte[0] bit0 == 0 -> len = byte[0] >> 1 (<=22), data at bytes[1..1+len]
    // Long:  byte[0] bit0 == 1 -> uint64_t cap_flag, uint64_t size, const char* ptr
    const uint8_t tag = str_bytes[0];
    if ((tag & 1u) == 0u) {
        const size_t len = static_cast<size_t>(tag >> 1);
        if (len < 6 || len > 22) return false;
        const char* p = reinterpret_cast<const char*>(str_bytes + 1);
        for (size_t i = 0; i < len; ++i) {
            const unsigned char c = static_cast<unsigned char>(p[i]);
            if (c < 0x20 || c > 0x7E) return false;
        }
        out.assign(p, len);
        return true;
    }
    uint64_t cap = 0;
    uint64_t len = 0;
    const char* ptr = nullptr;
    std::memcpy(&cap, str_bytes + 0, sizeof(cap));
    std::memcpy(&len, str_bytes + 8, sizeof(len));
    std::memcpy(&ptr, str_bytes + 16, sizeof(ptr));
    const auto addr = reinterpret_cast<uintptr_t>(ptr);
    if (len < 6 || len > 128 || cap < len || addr < 0x10000u) return false;
    for (size_t i = 0; i < static_cast<size_t>(len); ++i) {
        const unsigned char c = static_cast<unsigned char>(ptr[i]);
        if (c < 0x20 || c > 0x7E) return false;
    }
    out.assign(ptr, static_cast<size_t>(len));
    return true;
}
#endif

bool detect_main_menu_partner_id(void* raw_scene,
                                 void* raw_main_sp,
                                 void* raw_shadow_sp,
                                 int32_t& out_id) noexcept {
#if defined(__ANDROID__)
    if (!raw_scene || !raw_main_sp || !raw_shadow_sp) return false;
    const auto* base = static_cast<const uint8_t*>(raw_scene);
    // In Arcaea 6.x and 7.x MainMenuScene, {m_partnerSprite, m_partnerShadow, std::string m_texPath}
    // are adjacent fields (at +0x340, +0x348, +0x350). Scan safely by matching the exact pointer pair.
    for (size_t off = 0x2c0; off <= 0x3e0; off += sizeof(void*)) {
        void* p0 = nullptr;
        void* p1 = nullptr;
        std::memcpy(&p0, base + off, sizeof(p0));
        std::memcpy(&p1, base + off + sizeof(void*), sizeof(p1));
        if (p0 == raw_main_sp && p1 == raw_shadow_sp) {
            std::string path;
            if (read_libc_string_view_safe(base + off + 2 * sizeof(void*), path) &&
                parse_partner_id_from_char_path(path, out_id)) {
                return true;
            }
        }
    }
#else
    (void)raw_scene;
    (void)raw_main_sp;
    (void)raw_shadow_sp;
    (void)out_id;
#endif
    return false;
}

} // namespace

bool StandaloneLiveArtExtension::find_main_menu_partner_target(void* raw_scene,
                                                               uint64_t scene_root,
                                                               void*& out_container,
                                                               uint64_t& out_container_h,
                                                               uint64_t& out_main_sprite_h,
                                                               uint64_t& out_shadow_sprite_h,
                                                               int32_t& out_partner_id,
                                                               bool& out_exact_partner) const {
    out_container = nullptr;
    out_container_h = kInvalidNodeHandle;
    out_main_sprite_h = kInvalidNodeHandle;
    out_shadow_sprite_h = kInvalidNodeHandle;
    out_exact_partner = false;

    if (!ui_tree_ || !raw_scene || scene_root == kInvalidNodeHandle ||
        !ui_tree_->get_handle_children || !ui_tree_->raw_node_of || !ui_tree_->inspect_node) {
        return false;
    }

    const size_t n_top = ui_tree_->get_handle_children(scene_root, nullptr, 0);
    if (n_top == 0 || n_top > 64) return false;
    std::vector<uint64_t> top_children(n_top);
    const size_t got_top = ui_tree_->get_handle_children(scene_root, top_children.data(), top_children.size());
    top_children.resize(std::min(got_top, top_children.size()));

    for (uint64_t ch : top_children) {
        if (ch == kInvalidNodeHandle) continue;
        const size_t n_sub = ui_tree_->get_handle_children(ch, nullptr, 0);
        if (n_sub == 0 || n_sub > 16) continue;
        std::vector<uint64_t> sub_children(n_sub);
        const size_t got_sub = ui_tree_->get_handle_children(ch, sub_children.data(), sub_children.size());
        sub_children.resize(std::min(got_sub, sub_children.size()));

        uint64_t main_h = kInvalidNodeHandle;
        uint64_t shadow_h = kInvalidNodeHandle;
        void* raw_main = nullptr;
        void* raw_shadow = nullptr;
        for (uint64_t sub : sub_children) {
            void* raw_sub = ui_tree_->raw_node_of(sub);
            if (!raw_sub) continue;
            ArkUiNodeInfo info{};
            if (!ui_tree_->inspect_node(raw_sub, &info)) continue;
            if (info.local_z == kMainMenuPartnerSpriteZ &&
                std::strstr(info.rtti_class, "Sprite") != nullptr) {
                main_h = sub;
                raw_main = raw_sub;
            } else if (info.local_z == kMainMenuPartnerShadowZ &&
                       std::strstr(info.rtti_class, "Sprite") != nullptr) {
                shadow_h = sub;
                raw_shadow = raw_sub;
            }
        }
        if (main_h != kInvalidNodeHandle && raw_main != nullptr) {
            out_container_h = ch;
            out_container = ui_tree_->raw_node_of(ch);
            out_main_sprite_h = main_h;
            out_shadow_sprite_h = shadow_h;
            int32_t detected_id = -1;
            if (detect_main_menu_partner_id(raw_scene, raw_main, raw_shadow, detected_id)) {
                out_partner_id = detected_id;
                out_exact_partner = true;
            }
            return out_container != nullptr;
        }
    }
    return false;
}

bool StandaloneLiveArtExtension::try_attach_main_menu_partner(std::string_view scene_name,
                                                              uint64_t scene_root,
                                                              void* raw_scene,
                                                              int32_t fallback_partner_id) {
    void* container = nullptr;
    uint64_t container_h = kInvalidNodeHandle;
    uint64_t main_sp_h = kInvalidNodeHandle;
    uint64_t shadow_sp_h = kInvalidNodeHandle;
    int32_t partner_id = fallback_partner_id;
    bool exact_partner = false;

    if (!find_main_menu_partner_target(raw_scene, scene_root, container, container_h,
                                       main_sp_h, shadow_sp_h, partner_id, exact_partner)) {
        return false;
    }

    void* raw_main_sp = ui_tree_->raw_node_of(main_sp_h);
    if (!raw_main_sp) return false;

    ArkUiNodeInfo sp_info{};
    if (!ui_tree_->inspect_node(raw_main_sp, &sp_info)) return false;

    std::optional<PartnerArtBinding> matched;
    std::vector<LiveArtInstance> stale;
    {
        std::lock_guard lock(mutex_);
        for (auto& sc : active_bg_scenes_) {
            if (sc.raw_scene == raw_scene) {
                sc.last_main_menu_sprite_raw = raw_main_sp;
                sc.watch_ticks = 0;
            }
        }
        for (const auto& b : partner_bindings_) {
            if (b.partner_id == partner_id) {
                matched = b;
                break;
            }
        }
        if (!matched) {
            for (const auto& b : partner_bindings_) {
                if (b.partner_id < 0) {
                    matched = b;
                    break;
                }
            }
        }
        for (auto it = instances_.begin(); it != instances_.end();) {
            if (it->bound_bg_char == container && it->partner_binding_id != 0) {
                if (matched && it->partner_binding_id == matched->binding_id &&
                    it->mirror_target_raw == raw_main_sp &&
                    ui_tree_->is_handle_valid && ui_tree_->is_handle_valid(it->root)) {
                    return true;
                }
                stale.push_back(std::move(*it));
                it = instances_.erase(it);
            } else {
                ++it;
            }
        }
    }

    for (auto& old_inst : stale) {
        destroy_instance_internal(old_inst);
    }
    if (!matched) {
        log(ARK_LOG_INFO,
            "MainMenuScene partner_id=" + std::to_string(partner_id) +
                " (exact=" + std::string(exact_partner ? "1" : "0") +
                ") has no matching LiveArt binding; keeping static art");
        return true;
    }

    std::vector<uint64_t> hidden_children;
    if (matched->hide_static_art && ui_tree_->set_handle_visible) {
        (void)ui_tree_->set_handle_visible(main_sp_h, false);
        hidden_children.push_back(main_sp_h);
        if (shadow_sp_h != kInvalidNodeHandle) {
            (void)ui_tree_->set_handle_visible(shadow_sp_h, false);
            hidden_children.push_back(shadow_sp_h);
        }
    }

    LiveArtSpec spawn_spec = matched->spec;
    spawn_spec.z_order = kMainMenuLiveArtZ;
    const uint64_t art_h = spawn(matched->owner_mod_id, container_h, spawn_spec);
    if (art_h == 0) {
        log(ARK_LOG_WARN, "LiveArt spawn failed on MainMenuScene partner container");
        if (ui_tree_->set_handle_visible) {
            for (uint64_t ch : hidden_children) (void)ui_tree_->set_handle_visible(ch, true);
        }
        return false;
    }

    // Match the exact rendered size of MainMenuScene's static partner sprite regardless of
    // Cocos2d-x 1080/ contentScaleFactor differences between char/1080/ and mod textures!
    float fit_sx = 1.0f;
    float fit_sy = 1.0f;
    float body_w = 0.0f;
    float body_h = 0.0f;
    uint64_t art_root_h = kInvalidNodeHandle;
    uint64_t measure_part_h = kInvalidNodeHandle;
    {
        std::lock_guard lock(mutex_);
        for (const auto& inst : instances_) {
            if (inst.handle != art_h) continue;
            art_root_h = inst.root;
            for (const auto& ps : inst.parts) {
                if (ps.spec.id == "body" && ps.handle != kInvalidNodeHandle) {
                    measure_part_h = ps.handle;
                    break;
                }
                if (measure_part_h == kInvalidNodeHandle && !ps.spec.texture.empty() && ps.handle != kInvalidNodeHandle) {
                    measure_part_h = ps.handle;
                }
            }
            break;
        }
    }
    if (measure_part_h != kInvalidNodeHandle) {
        if (void* raw_part = ui_tree_->raw_node_of(measure_part_h)) {
            ArkUiNodeInfo pinfo{};
            if (ui_tree_->inspect_node(raw_part, &pinfo) && pinfo.width > 1.0f && pinfo.height > 1.0f) {
                body_w = pinfo.width;
                body_h = pinfo.height;
                if (sp_info.width > 1.0f && sp_info.height > 1.0f) {
                    const float target_w = sp_info.width * (std::fabs(sp_info.scale_x) > 0.01f ? sp_info.scale_x : 1.0f);
                    const float target_h = sp_info.height * (std::fabs(sp_info.scale_y) > 0.01f ? sp_info.scale_y : 1.0f);
                    fit_sx = std::clamp(target_w / body_w, 0.25f, 4.0f);
                    fit_sy = std::clamp(target_h / body_h, 0.25f, 4.0f);
                }
            }
        }
    }

    const float sp_sx = std::fabs(sp_info.scale_x) > 0.01f ? sp_info.scale_x : 1.0f;
    const float sp_sy = std::fabs(sp_info.scale_y) > 0.01f ? sp_info.scale_y : 1.0f;
    const float cx = sp_info.x + (0.5f - sp_info.anchor_x) * sp_info.width * sp_sx;
    const float cy = sp_info.y + (0.5f - sp_info.anchor_y) * sp_info.height * sp_sy;

    if (art_root_h != kInvalidNodeHandle) {
        if (ui_tree_->set_handle_position) {
            (void)ui_tree_->set_handle_position(art_root_h,
                                                cx + matched->spec.x * fit_sx,
                                                cy + matched->spec.y * fit_sy);
        }
        if (ui_tree_->set_handle_scale) {
            (void)ui_tree_->set_handle_scale(art_root_h,
                                             matched->spec.scale_x * fit_sx,
                                             matched->spec.scale_y * fit_sy);
        }
        if (ui_tree_->set_handle_opacity) {
            (void)ui_tree_->set_handle_opacity(art_root_h, sp_info.opacity);
        }
    }

    {
        std::lock_guard lock(mutex_);
        for (auto& inst : instances_) {
            if (inst.handle == art_h) {
                inst.partner_binding_id = matched->binding_id;
                inst.bound_bg_char = container;
                inst.mirror_container_handle = container_h;
                inst.hidden_static_children = std::move(hidden_children);
                inst.mirror_target_handle = main_sp_h;
                inst.mirror_target_raw = raw_main_sp;
                inst.mirror_fit_sx = fit_sx;
                inst.mirror_fit_sy = fit_sy;
                inst.mirror_active = true;
                break;
            }
        }
    }

    log(ARK_LOG_INFO,
        "Attached LiveArt binding #" + std::to_string(matched->binding_id) +
            " to " + std::string(scene_name) + " partner container" +
            " (partner_id=" + std::to_string(partner_id) +
            ", exact=" + std::string(exact_partner ? "1" : "0") +
            ", fit=" + std::to_string(fit_sx) + "x" + std::to_string(fit_sy) +
            ", center=" + std::to_string(static_cast<int>(cx)) + "," + std::to_string(static_cast<int>(cy)) +
            ", sp=" + std::to_string(static_cast<int>(sp_info.width)) + "x" + std::to_string(static_cast<int>(sp_info.height)) +
            ", body=" + std::to_string(static_cast<int>(body_w)) + "x" + std::to_string(static_cast<int>(body_h)) +
            ", art_handle=" + std::to_string(art_h) + ")");
    return true;
}

bool StandaloneLiveArtExtension::try_attach_background_character(std::string_view scene_name,
                                                                 uint64_t scene_root,
                                                                 void* raw_scene,
                                                                 int32_t fallback_partner_id,
                                                                 bool allow_empty_children) {
    if (!ui_tree_ || !raw_scene || !ui_tree_->find_by_rtti || !ui_tree_->wrap_borrowed_node) {
        return false;
    }
    if (scene_root != kInvalidNodeHandle && ui_tree_->is_handle_valid && !ui_tree_->is_handle_valid(scene_root)) {
        return false;
    }

    void* bg_char = ui_tree_->find_by_rtti(raw_scene, "BackgroundCharacter", 14);
    if (!bg_char && ui_tree_->get_running_scene) {
        if (void* running = ui_tree_->get_running_scene(); running && running != raw_scene) {
            bg_char = ui_tree_->find_by_rtti(running, "BackgroundCharacter", 14);
        }
    }
    if (bg_char) {
        return try_attach_bg_char_direct(scene_name, bg_char, raw_scene, fallback_partner_id, allow_empty_children);
    }

    if (scene_name == "MainMenuScene") {
        return try_attach_main_menu_partner(scene_name, scene_root, raw_scene, fallback_partner_id);
    }
    return false;
}

void StandaloneLiveArtExtension::process_pending_background_attachments() {
    if (!ui_tree_) return;
    std::vector<ActiveBgScene> todo;
    std::vector<ActiveBgScene> watch_main_menus;
    std::vector<void*> direct_chars;
    bool check_running = false;
    bool has_bindings = false;
    {
        std::lock_guard lock(mutex_);
        has_bindings = !partner_bindings_.empty();
        if (!has_bindings) {
            pending_bg_rebind_ = false;
            return;
        }
        for (auto& sc : active_bg_scenes_) {
            if (!sc.attached && pending_bg_rebind_) {
                todo.push_back(sc);
            } else if (sc.attached && sc.scene_name == "MainMenuScene") {
                if (++sc.watch_ticks >= 15) {
                    sc.watch_ticks = 0;
                    watch_main_menus.push_back(sc);
                }
            }
        }
        for (auto it = pending_bg_chars_.begin(); it != pending_bg_chars_.end();) {
            if (it->second >= 90) {
                it = pending_bg_chars_.erase(it);
                continue;
            }
            ++it->second;
            direct_chars.push_back(it->first);
            ++it;
        }
        if (pending_bg_rebind_) {
            pending_bg_rebind_ = false;
            if (todo.empty()) check_running = true;
        }
    }

    const int32_t fallback_partner_id = (gameplay_ && gameplay_->get_selected_partner)
        ? gameplay_->get_selected_partner()
        : 0;

    // 1. Direct BackgroundCharacter pointers observed from hook_bg_char_init (works regardless of scene hierarchy!)
    void* running_scene = ui_tree_->get_running_scene ? ui_tree_->get_running_scene() : nullptr;
    for (void* bg_char : direct_chars) {
        void* owner = nullptr;
        if (ui_tree_->inspect_node) {
            // Walk parent chain up to top-most scene/root ancestor
            void* cur = bg_char;
            ArkUiNodeInfo info{};
            for (int depth = 0; depth < 16 && cur; ++depth) {
                if (!ui_tree_->inspect_node(cur, &info) || !info.parent_ptr) break;
                cur = info.parent_ptr;
            }
            if (cur != bg_char) owner = cur;
        }
        if (!owner) owner = running_scene;
        if (!owner) continue;
        if (try_attach_bg_char_direct("BgCharHook", bg_char, owner, fallback_partner_id, true)) {
            std::lock_guard lock(mutex_);
            pending_bg_chars_.erase(bg_char);
        }
    }

    // 2. Active scene search fallback
    for (const auto& sc : todo) {
        const bool ok = try_attach_background_character(
            sc.scene_name, sc.scene_root, sc.raw_scene, fallback_partner_id, true);
        if (ok) {
            std::lock_guard lock(mutex_);
            for (auto& live : active_bg_scenes_) {
                if (live.raw_scene == sc.raw_scene) live.attached = true;
            }
        }
    }

    // 3. Watch attached MainMenuScene for partner swaps (e.g. Tairitsu -> Hikari in PartnerSelectDialog)
    for (const auto& sc : watch_main_menus) {
        if (!ui_tree_->is_handle_valid || !ui_tree_->is_handle_valid(sc.scene_root)) continue;
        void* container = nullptr;
        uint64_t container_h = kInvalidNodeHandle;
        uint64_t main_sp_h = kInvalidNodeHandle;
        uint64_t shadow_sp_h = kInvalidNodeHandle;
        int32_t partner_id = fallback_partner_id;
        bool exact_partner = false;
        if (find_main_menu_partner_target(sc.raw_scene, sc.scene_root, container, container_h,
                                          main_sp_h, shadow_sp_h, partner_id, exact_partner)) {
            void* raw_sp = ui_tree_->raw_node_of ? ui_tree_->raw_node_of(main_sp_h) : nullptr;
            if (raw_sp && raw_sp != sc.last_main_menu_sprite_raw) {
                (void)try_attach_main_menu_partner(sc.scene_name, sc.scene_root, sc.raw_scene, fallback_partner_id);
            }
        }
    }

    if (check_running && running_scene && ui_tree_->wrap_borrowed_node) {
        const uint64_t rh = ui_tree_->wrap_borrowed_node(running_scene, running_scene);
        if (rh != kInvalidNodeHandle) {
            (void)try_attach_background_character("RunningScene", rh, running_scene, fallback_partner_id, true);
        }
    }
}

void StandaloneLiveArtExtension::on_scene_enter(std::string_view scene_name, uint64_t scene_root,
                                                int32_t current_partner_id) {
    if (!ui_tree_ || scene_root == kInvalidNodeHandle) return;
    if (scene_name != "MainMenuScene" && scene_name != "SongSelectScene" &&
        scene_name != "PartnerSelectDialog") {
        return;
    }

    void* raw_scene = ui_tree_->raw_node_of ? ui_tree_->raw_node_of(scene_root) : nullptr;
    if (!raw_scene) return;

    {
        std::lock_guard lock(mutex_);
        bool found = false;
        for (auto& sc : active_bg_scenes_) {
            if (sc.raw_scene == raw_scene) {
                sc.scene_name = std::string(scene_name);
                sc.scene_root = scene_root;
                sc.attached = false;
                found = true;
                break;
            }
        }
        if (!found) {
            active_bg_scenes_.push_back({std::string(scene_name), scene_root, raw_scene, false});
        }
    }

    bool has_bindings = false;
    {
        std::lock_guard lock(mutex_);
        has_bindings = !partner_bindings_.empty();
    }
    if (!has_bindings) return;

    if (try_attach_background_character(scene_name, scene_root, raw_scene, current_partner_id, true)) {
        std::lock_guard lock(mutex_);
        for (auto& sc : active_bg_scenes_) {
            if (sc.raw_scene == raw_scene) sc.attached = true;
        }
    }
}

void StandaloneLiveArtExtension::on_scene_exit(void* scene_ptr) {
    if (!scene_ptr) return;
    std::vector<LiveArtInstance> dead;
    {
        std::lock_guard lock(mutex_);
        std::erase_if(active_bg_scenes_, [scene_ptr](const ActiveBgScene& sc) {
            return sc.raw_scene == scene_ptr;
        });
        for (auto it = instances_.begin(); it != instances_.end();) {
            if (it->owner_scene == scene_ptr) {
                if (it->bound_bg_char) bg_char_partner_ids_.erase(it->bound_bg_char);
                dead.push_back(std::move(*it));
                it = instances_.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (auto& d : dead) destroy_instance_internal(d);
}

bool StandaloneLiveArtExtension::register_external_backend(std::string_view mod_id,
                                                           const ArkLiveArtBackendDriver& driver) {
    if (mod_id.empty() || !driver.backend_name || !driver.backend_name[0] || !driver.create) {
        return false;
    }
    std::lock_guard lock(mutex_);
    ExternalBackendEntry entry{};
    entry.owner_mod_id = std::string(mod_id);
    entry.name = driver.backend_name;
    entry.driver = driver;
    external_backends_[entry.name] = std::move(entry);
    log(ARK_LOG_INFO, "Registered external live-art backend '" + std::string(driver.backend_name) +
                          "' from mod '" + std::string(mod_id) + "'");
    return true;
}

bool StandaloneLiveArtExtension::unregister_external_backend(std::string_view mod_id,
                                                             std::string_view backend_name) {
    if (backend_name.empty()) return false;
    std::vector<LiveArtInstance> orphaned;
    {
        std::lock_guard lock(mutex_);
        auto it = external_backends_.find(std::string(backend_name));
        if (it == external_backends_.end()) return false;
        if (!mod_id.empty() && it->second.owner_mod_id != mod_id) return false;
        external_backends_.erase(it);
        for (auto iit = instances_.begin(); iit != instances_.end();) {
            if (iit->spec.backend == LiveArtBackendKind::ExternalPlugin &&
                iit->spec.external_backend_name == backend_name) {
                orphaned.push_back(std::move(*iit));
                iit = instances_.erase(iit);
            } else {
                ++iit;
            }
        }
    }
    for (auto& inst : orphaned) destroy_instance_internal(inst);
    return true;
}

std::vector<std::string> StandaloneLiveArtExtension::list_external_backends() const {
    std::lock_guard lock(mutex_);
    std::vector<std::string> out;
    out.reserve(external_backends_.size());
    for (const auto& [name, _] : external_backends_) out.push_back(name);
    std::sort(out.begin(), out.end());
    return out;
}

void StandaloneLiveArtExtension::tick(float dt) {
    process_pending_background_attachments();
    if (!std::isfinite(dt) || dt <= 0.0f) return;
    const float clamped_dt = std::min(dt, 0.1f);

    struct PendingTextureSwap {
        uint64_t handle = kInvalidNodeHandle;
        std::string texture;
    };
    struct PendingExternalUpdate {
        void* instance = nullptr;
        ArkLiveArtBackendDriver driver{};
        float step = 0.0f;
    };
    std::vector<LiveArtInstance> dead_instances;
    std::vector<PendingTextureSwap> tex_swaps;
    std::vector<PendingExternalUpdate> ext_updates;
    ArkLiveArtTilt tilt{};

    {
        std::lock_guard lock(mutex_);
        const float alpha = 1.0f - std::exp(-clamped_dt * 8.0f);
        smooth_tilt_.x += (raw_tilt_.x - smooth_tilt_.x) * alpha;
        smooth_tilt_.y += (raw_tilt_.y - smooth_tilt_.y) * alpha;
        smooth_tilt_.z += (raw_tilt_.z - smooth_tilt_.z) * alpha;
        tilt = use_synthetic_tilt_
            ? synth_tilt_
            : (gyro_parallax_enabled_.load(std::memory_order_acquire) ? smooth_tilt_ : ArkLiveArtTilt{0.0f, 0.0f, 0.0f});

        for (auto it = instances_.begin(); it != instances_.end();) {
            auto& inst = *it;
            if (!ui_tree_ || !ui_tree_->is_handle_valid || !ui_tree_->is_handle_valid(inst.root)) {
                dead_instances.push_back(std::move(inst));
                it = instances_.erase(it);
                continue;
            }
            if (inst.mirror_active) {
                bool target_still_attached = false;
                if (inst.mirror_target_handle != kInvalidNodeHandle &&
                    inst.mirror_container_handle != kInvalidNodeHandle &&
                    ui_tree_->is_handle_valid(inst.mirror_container_handle) &&
                    ui_tree_->get_handle_children) {
                    uint64_t ch_buf[32]{};
                    const size_t nch = ui_tree_->get_handle_children(inst.mirror_container_handle, ch_buf, 32);
                    for (size_t ci = 0; ci < std::min<size_t>(nch, 32); ++ci) {
                        if (ch_buf[ci] == inst.mirror_target_handle) {
                            target_still_attached = true;
                            break;
                        }
                    }
                }
                if (!target_still_attached) {
                    // MainMenuScene::refreshCharacter() removed the old partner sprite — tear down & re-attach!
                    for (auto& sc : active_bg_scenes_) {
                        if (sc.raw_scene == inst.owner_scene) {
                            sc.attached = false;
                            sc.last_main_menu_sprite_raw = nullptr;
                        }
                    }
                    dead_instances.push_back(std::move(inst));
                    it = instances_.erase(it);
                    continue;
                }
            }
            ++it;

            if (inst.spec.paused) continue;
            const float step = clamped_dt * inst.spec.speed;
            inst.elapsed += step;

            float spring_scale = 0.0f;
            float spring_rot = 0.0f;
            if (inst.motion_timer > 0.0f) {
                inst.motion_timer = std::max(0.0f, inst.motion_timer - clamped_dt);
                const float p = 1.0f - (inst.motion_timer / 0.65f);
                const float env = std::exp(-p * 5.0f) * std::sin(p * kTwoPi * 2.2f);
                spring_scale = env * 0.045f * inst.motion_intensity;
                spring_rot = env * 4.5f * inst.motion_intensity;
            }

            float base_px = inst.spec.x;
            float base_py = inst.spec.y;
            float base_sx = inst.spec.scale_x;
            float base_sy = inst.spec.scale_y;
            if (inst.mirror_active && ui_tree_->raw_node_of && ui_tree_->inspect_node) {
                if (void* raw_target = ui_tree_->raw_node_of(inst.mirror_target_handle)) {
                    ArkUiNodeInfo tinfo{};
                    if (ui_tree_->inspect_node(raw_target, &tinfo)) {
                        const float tsx = std::fabs(tinfo.scale_x) > 0.01f ? tinfo.scale_x : 1.0f;
                        const float tsy = std::fabs(tinfo.scale_y) > 0.01f ? tinfo.scale_y : 1.0f;
                        const float cx = tinfo.x + (0.5f - tinfo.anchor_x) * tinfo.width * tsx;
                        const float cy = tinfo.y + (0.5f - tinfo.anchor_y) * tinfo.height * tsy;
                        base_px = cx + inst.spec.x * inst.mirror_fit_sx;
                        base_py = cy + inst.spec.y * inst.mirror_fit_sy;
                        base_sx = inst.spec.scale_x * inst.mirror_fit_sx;
                        base_sy = inst.spec.scale_y * inst.mirror_fit_sy;
                        if (ui_tree_->set_handle_opacity) {
                            (void)ui_tree_->set_handle_opacity(inst.root, tinfo.opacity);
                        }
                    }
                }
            }

            const float root_px = base_px + tilt.x * inst.spec.parallax_x;
            const float root_py = base_py + tilt.y * inst.spec.parallax_y;
            if (ui_tree_->set_handle_position) (void)ui_tree_->set_handle_position(inst.root, root_px, root_py);
            if (ui_tree_->set_handle_scale) {
                (void)ui_tree_->set_handle_scale(inst.root,
                                                 base_sx * (1.0f + spring_scale),
                                                 base_sy * (1.0f - spring_scale * 0.7f));
            }
            if (ui_tree_->set_handle_rotation) {
                (void)ui_tree_->set_handle_rotation(inst.root, inst.spec.rotation + spring_rot);
            }

            if (inst.spec.backend == LiveArtBackendKind::LayeredRig) {
                for (auto& ps : inst.parts) {
                    if (!ui_tree_->is_handle_valid(ps.handle)) continue;
                    const auto& sp = ps.spec;
                    const float breath = std::sin(inst.elapsed * kTwoPi * sp.breath_freq_hz + sp.phase);
                    const float flt_x = std::cos(inst.elapsed * kTwoPi * sp.float_freq_hz + sp.phase);
                    const float flt_y = std::sin(inst.elapsed * kTwoPi * sp.float_freq_hz + sp.phase);
                    const float sway = std::sin(inst.elapsed * kTwoPi * sp.sway_freq_hz + sp.phase);

                    const float px = sp.x + flt_x * sp.float_amp_x + tilt.x * sp.parallax_x;
                    const float py = sp.y + breath * sp.breath_amp_y + flt_y * sp.float_amp_y + tilt.y * sp.parallax_y;
                    const float sy = sp.scale_y * (1.0f + breath * sp.breath_scale_y);
                    const float rot = sp.rotation + sway * sp.sway_rot_deg;

                    if (ui_tree_->set_handle_position) (void)ui_tree_->set_handle_position(ps.handle, px, py);
                    if (ui_tree_->set_handle_scale) (void)ui_tree_->set_handle_scale(ps.handle, sp.scale_x, sy);
                    if (ui_tree_->set_handle_rotation) (void)ui_tree_->set_handle_rotation(ps.handle, rot);
                    if (ui_tree_->set_handle_skew && std::fabs(sp.sway_skew_x) > 0.001f) {
                        (void)ui_tree_->set_handle_skew(ps.handle, sway * sp.sway_skew_x, 0.0f);
                    }

                    if (sp.blink_interval_s > 0.1f && !sp.blink_texture.empty()) {
                        ps.blink_timer += step;
                        if (!ps.blinking && ps.blink_timer >= sp.blink_interval_s) {
                            ps.blinking = true;
                            ps.blink_timer = 0.0f;
                            tex_swaps.push_back({ps.handle, sp.blink_texture});
                        } else if (ps.blinking && ps.blink_timer >= sp.blink_duration_s) {
                            ps.blinking = false;
                            ps.blink_timer = 0.0f;
                            tex_swaps.push_back({ps.handle, ps.current_texture});
                        }
                    }
                }
            } else if (inst.spec.backend == LiveArtBackendKind::FrameSequence) {
                if (inst.spec.frames.size() > 1 && inst.spec.fps > 0.01f &&
                    ui_tree_->is_handle_valid(inst.flipbook_sprite)) {
                    inst.flipbook_accum += step * inst.spec.fps;
                    if (inst.flipbook_accum >= 1.0f) {
                        const size_t adv = static_cast<size_t>(inst.flipbook_accum);
                        inst.flipbook_accum -= static_cast<float>(adv);
                        const size_t n = inst.spec.frames.size();
                        if (inst.spec.ping_pong && n > 2) {
                            const size_t cycle = (n - 1) * 2;
                            const size_t pos = (inst.flipbook_frame + adv) % cycle;
                            inst.flipbook_frame = pos;
                            const size_t idx = (pos < n) ? pos : (cycle - pos);
                            tex_swaps.push_back({inst.flipbook_sprite, inst.spec.frames[idx]});
                        } else {
                            size_t next = inst.flipbook_frame + adv;
                            if (inst.spec.loop) next %= n;
                            else next = std::min(next, n - 1);
                            if (next != inst.flipbook_frame) {
                                inst.flipbook_frame = next;
                                tex_swaps.push_back({inst.flipbook_sprite, inst.spec.frames[next]});
                            }
                        }
                    }
                }
            } else if (inst.spec.backend == LiveArtBackendKind::Sprite3D) {
                if (inst.sprite3d_handle != kInvalidNodeHandle &&
                    ui_tree_->is_handle_valid(inst.sprite3d_handle) &&
                    ui_tree_->set_handle_transform_3d) {
                    (void)ui_tree_->set_handle_transform_3d(
                        inst.sprite3d_handle, kTransformRotation3D,
                        tilt.y * inst.spec.gyro_rot_x_deg,
                        inst.elapsed * inst.spec.spin_y_deg_per_sec + tilt.x * inst.spec.gyro_rot_y_deg,
                        spring_rot);
                }
            } else if (inst.spec.backend == LiveArtBackendKind::ExternalPlugin) {
                if (inst.external_instance && inst.external_driver.update) {
                    ext_updates.push_back({inst.external_instance, inst.external_driver, step});
                }
            }
        }
    }

    for (auto& dead : dead_instances) {
        destroy_instance_internal(dead);
    }
    if (ui_tree_ && ui_tree_->is_handle_valid && ui_tree_->set_handle_sprite_texture) {
        for (const auto& sw : tex_swaps) {
            if (!sw.texture.empty() && ui_tree_->is_handle_valid(sw.handle)) {
                (void)ui_tree_->set_handle_sprite_texture(sw.handle, sw.texture.c_str());
            }
        }
    }
    for (const auto& eu : ext_updates) {
        eu.driver.update(eu.instance, eu.step, &tilt, eu.driver.user_data);
    }
}

size_t StandaloneLiveArtExtension::unregister_mod(std::string_view mod_id) {
    if (mod_id.empty()) return 0;
    std::vector<LiveArtInstance> removed;
    size_t count = 0;
    {
        std::lock_guard lock(mutex_);
        std::vector<std::string> removed_backends;
        for (auto it = external_backends_.begin(); it != external_backends_.end();) {
            if (it->second.owner_mod_id == mod_id) {
                removed_backends.push_back(it->first);
                it = external_backends_.erase(it);
                ++count;
            } else {
                ++it;
            }
        }
        for (auto it = instances_.begin(); it != instances_.end();) {
            const bool uses_dead_backend =
                it->spec.backend == LiveArtBackendKind::ExternalPlugin &&
                std::find(removed_backends.begin(), removed_backends.end(),
                          it->spec.external_backend_name) != removed_backends.end();
            if (it->owner_mod_id == mod_id || uses_dead_backend) {
                removed.push_back(std::move(*it));
                it = instances_.erase(it);
                ++count;
            } else {
                ++it;
            }
        }
        count += std::erase_if(partner_bindings_, [&](const PartnerArtBinding& b) {
            return b.owner_mod_id == mod_id;
        });
    }
    for (auto& inst : removed) destroy_instance_internal(inst);
    return count;
}

bool StandaloneLiveArtExtension::hook_bg_char_init(void* self, int32_t partner_id, void* a2, void* a3) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    void* const* next_slot = svc ? svc->next_bg_char_fn_.load(std::memory_order_acquire) : nullptr;
    void* next_fn = next_slot ? *next_slot : nullptr;
    bool ok = true;
    if (next_fn) {
        ok = reinterpret_cast<BgCharInitFn>(next_fn)(self, partner_id, a2, a3);
    }
    if (ok && svc && self) {
        svc->on_bg_char_initialized(self, partner_id);
    }
    return ok;
}

void StandaloneLiveArtExtension::hook_accelerometer_on_sensor_changed(void* env, void* thiz,
                                                                      float x, float y, float z,
                                                                      int64_t timestamp) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    if (svc) svc->feed_sensor_accel(x, y, z);
    void* const* next_slot = svc ? svc->next_accel_fn_.load(std::memory_order_acquire) : nullptr;
    void* next_fn = next_slot ? *next_slot : nullptr;
    if (next_fn) {
        reinterpret_cast<AccelOnSensorFn>(next_fn)(env, thiz, x, y, z, timestamp);
    }
}

void* StandaloneLiveArtExtension::hook_apple_event_acceleration_ctor(void* self, const void* acceleration) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    if (svc && acceleration) {
        // cocos2d::Acceleration layout on iOS ARM64: vptr(+0x0), Ref fields(+0x8),
        // double x(+0x10), double y(+0x18), double z(+0x20), double timestamp(+0x28) in g units.
        double ax = 0.0, ay = 0.0, az = 0.0;
        const auto* base = static_cast<const uint8_t*>(acceleration);
        std::memcpy(&ax, base + 0x10, sizeof(double));
        std::memcpy(&ay, base + 0x18, sizeof(double));
        std::memcpy(&az, base + 0x20, sizeof(double));
        svc->feed_sensor_accel(static_cast<float>(ax * 9.81),
                               static_cast<float>(ay * 9.81),
                               static_cast<float>(az * 9.81));
    }
    void* const* next_slot = svc ? svc->next_accel_fn_.load(std::memory_order_acquire) : nullptr;
    void* next_fn = next_slot ? *next_slot : nullptr;
    if (next_fn) {
        using AppleAccelCtorFn = void* (*)(void*, const void*);
        return reinterpret_cast<AppleAccelCtorFn>(next_fn)(self, acceleration);
    }
    return self;
}

} // namespace ark_live_art_ext

ARK_SDK_PLUGIN_EXPORT uint32_t ark_mod_min_api_version(void) {
    return ARK_API_MAKE_VERSION(2u, 2u);
}

ARK_SDK_PLUGIN_EXPORT bool ark_mod_init(const ArkModContext* ctx,
                                        const ArkHostAPI* host,
                                        const ArkModMetadata** out_meta) {
    if (!ctx || !host || !out_meta ||
        !ARK_API_HAS_FIELD(host, ArkHostAPI, import_mod_api) ||
        !host->import_mod_api || !host->export_mod_api) {
        return false;
    }

    auto inst = std::make_unique<ark_live_art_ext::StandaloneLiveArtExtension>();
    ark_live_art_ext::g_ext.store(inst.get(), std::memory_order_release);
    if (!inst->init(ctx, host)) {
        ark_live_art_ext::g_ext.store(nullptr, std::memory_order_release);
        return false;
    }
    ark_live_art_ext::g_owned_ext = std::move(inst);
    *out_meta = &ark_live_art_ext::kMetadata;
    return true;
}

ARK_SDK_PLUGIN_EXPORT void ark_mod_shutdown(void) {
    auto inst = std::move(ark_live_art_ext::g_owned_ext);
    ark_live_art_ext::g_ext.store(nullptr, std::memory_order_release);
    if (inst) {
        inst->shutdown();
    }
}
