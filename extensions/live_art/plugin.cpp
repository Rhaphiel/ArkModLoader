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
