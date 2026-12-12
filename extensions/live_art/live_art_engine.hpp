#pragma once

/**
 * Standalone First-Party Live-Art & Multi-Backend Animation Extension (`ark.live_art`).
 *
 * Exports `ArkLiveArtAPI` (`"ark:live_art"` v1.1) onto ModBus and registers
 * `ark.live_art.*` (stable) + `ark.anim.*` (deprecated alias, ADR-003).
 *
 * Compiles strictly against `sdk/c_api/` ONLY (zero `core/`, `runtime/`, `bindings/`, or `lua.h`).
 */

#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ark_sdk.hpp"
#include "ark_gameplay_api.h"
#include "ark_graphics_media_api.h"
#include "ark_live_art_api.h"
#include "ark_platform_bridge_api.h"
#include "ark_runtime_services_api.h"
#include "ark_ui_tree_api.h"

namespace ark_live_art_ext {

constexpr uint64_t kInvalidNodeHandle = 0;

enum class LiveArtBackendKind : uint8_t {
    LayeredRig = 0,
    FrameSequence = 1,
    Sprite3D = 2,
    AlphaVideo = 3,
    ExternalPlugin = 4,
};

struct LiveArtPartSpec {
    std::string id;
    std::string parent_part;
    std::string texture;
    float x = 0.0f;
    float y = 0.0f;
    float anchor_x = 0.5f;
    float anchor_y = 0.5f;
    float scale_x = 1.0f;
    float scale_y = 1.0f;
    float rotation = 0.0f;
    int32_t z_order = 0;
    uint8_t opacity = 255;

    float breath_amp_y = 0.0f;
    float breath_scale_y = 0.0f;
    float breath_freq_hz = 0.25f;
    float float_amp_x = 0.0f;
    float float_amp_y = 0.0f;
    float float_freq_hz = 0.20f;
    float sway_rot_deg = 0.0f;
    float sway_skew_x = 0.0f;
    float sway_freq_hz = 0.35f;
    float phase = 0.0f;

    float parallax_x = 0.0f;
    float parallax_y = 0.0f;

    std::string blink_texture;
    float blink_interval_s = 0.0f;
    float blink_duration_s = 0.14f;
};

struct LiveArtExpressionOverride {
    std::string part_id;
    std::string texture;
    std::optional<bool> visible;
    std::optional<uint8_t> opacity;
};

struct LiveArtSpec {
    LiveArtBackendKind backend = LiveArtBackendKind::LayeredRig;
    std::string external_backend_name;
    std::string model_path;
    std::string config_json;
    bool alpha_video_top_bottom = false;

    float x = 0.0f;
    float y = 0.0f;
    float scale_x = 1.0f;
    float scale_y = 1.0f;
    float rotation = 0.0f;
    int32_t z_order = 5;
    float parallax_x = 18.0f;
    float parallax_y = 12.0f;
    float speed = 1.0f;
    bool paused = false;

    std::vector<LiveArtPartSpec> parts;
    std::unordered_map<std::string, std::vector<LiveArtExpressionOverride>> expressions;

    std::vector<std::string> frames;
    float fps = 12.0f;
    bool loop = true;
    bool ping_pong = false;

    float spin_y_deg_per_sec = 0.0f;
    float gyro_rot_x_deg = 10.0f;
    float gyro_rot_y_deg = 14.0f;
};

struct LiveArtStatus {
    bool bound = false;
    bool sprite3d_ready = false;
    bool gyro_hook_installed = false;
    bool alpha_video_ready = false;
    size_t active_instances = 0;
    size_t registered_external_backends = 0;
    size_t partner_bindings = 0;
    ArkLiveArtTilt tilt{0.0f, 0.0f, 0.0f};
};

class StandaloneLiveArtExtension {
public:
    bool init(const ArkModContext* ctx, const ArkHostAPI* host);
    void shutdown();

    [[nodiscard]] bool is_ready() const noexcept { return bound_; }
    [[nodiscard]] bool is_sprite3d_ready() const noexcept { return sprite3d_create_file_addr_ != 0; }
    [[nodiscard]] bool is_gyro_hook_installed() const noexcept { return gyro_hook_installed_; }
    [[nodiscard]] LiveArtStatus status() const;

    void feed_sensor_accel(float ax, float ay, float az);
    void set_synthetic_tilt(float x, float y, float z, bool enabled);
    [[nodiscard]] ArkLiveArtTilt current_tilt() const;

    [[nodiscard]] void* create_sprite_3d_raw(std::string_view model_vfs_path) const;

    uint64_t spawn(std::string_view mod_id, uint64_t parent, const LiveArtSpec& spec);
    uint64_t spawn_simple_layered(std::string_view mod_id, uint64_t parent, const ArkLiveArtSimpleSpawnSpec& simple);
    bool destroy(std::string_view mod_id, uint64_t art_handle);
    [[nodiscard]] uint64_t root_node_of(uint64_t art_handle) const;
    bool set_expression(uint64_t art_handle, std::string_view expression_name);
    bool trigger_motion(uint64_t art_handle, std::string_view motion_name, float intensity = 1.0f);
    bool set_paused(uint64_t art_handle, bool paused);
    bool set_speed(uint64_t art_handle, float speed);
    bool set_transform(uint64_t art_handle, float x, float y, float scale_x, float scale_y, float rotation);

    uint64_t bind_background_character(std::string_view mod_id,
                                       int32_t partner_id,
                                       bool hide_static_art,
                                       const LiveArtSpec& spec);
    bool unbind_background_character(std::string_view mod_id, uint64_t binding_id);
    void on_scene_enter(std::string_view scene_name, uint64_t scene_root, int32_t current_partner_id);
    void on_scene_exit(void* scene_ptr);

    bool register_external_backend(std::string_view mod_id, const ArkLiveArtBackendDriver& driver);
    bool unregister_external_backend(std::string_view mod_id, std::string_view backend_name);
    [[nodiscard]] std::vector<std::string> list_external_backends() const;

    void tick(float dt);
    size_t unregister_mod(std::string_view mod_id);

    [[nodiscard]] const ArkHostAPI* host() const noexcept { return sdk_.host(); }
    [[nodiscard]] const ArkHostLuaBridgeAPI* lua_bridge() const noexcept { return sdk_.lua(); }
    [[nodiscard]] const ArkModContext* ctx() const noexcept { return sdk_.ctx(); }

    static void hook_accelerometer_on_sensor_changed(void* env, void* thiz,
                                                     float x, float y, float z, int64_t timestamp);
    static void* hook_apple_event_acceleration_ctor(void* self, const void* acceleration);
    static bool hook_bg_char_init(void* self, int32_t partner_id, void* a2, void* a3);

private:
    struct LivePartState {
        LiveArtPartSpec spec;
        uint64_t handle = kInvalidNodeHandle;
        std::string current_texture;
        bool blinking = false;
        float blink_timer = 0.0f;
    };

    struct ExternalBackendEntry {
        std::string owner_mod_id;
        std::string name;
        ArkLiveArtBackendDriver driver{};
    };

    struct LiveArtInstance {
        uint64_t handle = 0;
        std::string owner_mod_id;
        void* owner_scene = nullptr;
        uint64_t root = kInvalidNodeHandle;
        LiveArtSpec spec;
        float elapsed = 0.0f;
        float motion_timer = 0.0f;
        float motion_intensity = 0.0f;
        std::string active_motion;
        std::string active_expression;
        std::vector<LivePartState> parts;
        uint64_t flipbook_sprite = kInvalidNodeHandle;
        size_t flipbook_frame = 0;
        float flipbook_accum = 0.0f;
        uint64_t sprite3d_handle = kInvalidNodeHandle;
        void* external_instance = nullptr;
        ArkLiveArtBackendDriver external_driver{};
        uint64_t partner_binding_id = 0;
        void* bound_bg_char = nullptr;
        uint64_t mirror_container_handle = kInvalidNodeHandle;
        std::vector<uint64_t> hidden_static_children;
        uint64_t mirror_target_handle = kInvalidNodeHandle;
        void* mirror_target_raw = nullptr;
        float mirror_fit_sx = 1.0f;
        float mirror_fit_sy = 1.0f;
        bool mirror_active = false;
    };

    struct PartnerArtBinding {
        uint64_t binding_id = 0;
        std::string owner_mod_id;
        int32_t partner_id = -1;
        bool hide_static_art = true;
        LiveArtSpec spec;
    };

    struct ActiveBgScene {
        std::string scene_name;
        uint64_t scene_root = kInvalidNodeHandle;
        void* raw_scene = nullptr;
        bool attached = false;
        void* last_main_menu_sprite_raw = nullptr;
        int32_t watch_ticks = 0;
    };

    void ensure_alpha_video_shaders();
    void load_persisted_config();
    void save_persisted_config();
    void register_mod_settings();
    void destroy_instance_internal(LiveArtInstance& inst);
    void log(ArkLogLevel level, std::string_view msg) const;
    void on_bg_char_initialized(void* bg_char, int32_t partner_id);
    bool find_main_menu_partner_target(void* raw_scene,
                                       uint64_t scene_root,
                                       void*& out_container,
                                       uint64_t& out_container_h,
                                       uint64_t& out_main_sprite_h,
                                       uint64_t& out_shadow_sprite_h,
                                       int32_t& out_partner_id,
                                       bool& out_exact_partner) const;
    bool try_attach_main_menu_partner(std::string_view scene_name,
                                      uint64_t scene_root,
                                      void* raw_scene,
                                      int32_t fallback_partner_id);
    bool try_attach_bg_char_direct(std::string_view scene_name,
                                   void* bg_char,
                                   void* owner_scene,
                                   int32_t fallback_partner_id,
                                   bool allow_empty_children);
    bool try_attach_background_character(std::string_view scene_name,
                                         uint64_t scene_root,
                                         void* raw_scene,
                                         int32_t fallback_partner_id,
                                         bool allow_empty_children);
    void process_pending_background_attachments();

    static void on_scene_enter_cb(const ArkSceneEventInfo* ev, void* ud);
    static void on_scene_exit_cb(const ArkSceneEventInfo* ev, void* ud);
    static void on_frame_tick_cb(float dt, void* ud);
    static void on_mod_unloaded_cb(const ArkModBinaryEvent* ev, void* ud);

    ark::sdk::HostClient sdk_;
    ark::sdk::ScopedModApiExport api_export_;
    ark::sdk::SubscriptionBag subs_;
    ark::sdk::ScopedNativeHook gyro_hook_;
    ark::sdk::ScopedNativeHook bg_char_hook_;

    const ArkGameplayAPI* gameplay_ = nullptr;
    const ArkUiTreeAPI* ui_tree_ = nullptr;
    const ArkGraphicsMediaAPI* gfx_ = nullptr;
    const ArkRuntimeServicesAPI* services_ = nullptr;
    const ArkPlatformBridgeAPI* platform_ = nullptr;

    bool bound_ = false;
    bool gyro_hook_installed_ = false;
    bool bg_char_hook_installed_ = false;
    bool alpha_shaders_compiled_ = false;
    std::atomic<bool> gyro_parallax_enabled_{true};
    std::atomic<void* const*> next_accel_fn_{nullptr};
    std::atomic<void* const*> next_bg_char_fn_{nullptr};

    uintptr_t sprite3d_create_addr_ = 0;
    uintptr_t sprite3d_create_file_addr_ = 0;

    mutable std::mutex mutex_;
    ArkLiveArtTilt raw_tilt_{0.0f, 0.0f, 0.0f};
    ArkLiveArtTilt smooth_tilt_{0.0f, 0.0f, 0.0f};
    ArkLiveArtTilt synth_tilt_{0.0f, 0.0f, 0.0f};
    bool use_synthetic_tilt_ = false;

    std::unordered_map<std::string, ExternalBackendEntry> external_backends_;
    std::vector<LiveArtInstance> instances_;
    std::vector<PartnerArtBinding> partner_bindings_;
    std::vector<ActiveBgScene> active_bg_scenes_;
    std::unordered_map<void*, int32_t> bg_char_partner_ids_;
    std::unordered_map<void*, int32_t> pending_bg_chars_;
    bool pending_bg_rebind_ = false;
    uint64_t next_handle_ = 1;
};

StandaloneLiveArtExtension* active_extension() noexcept;
bool register_live_art_lua_bridge(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua);
void unregister_live_art_lua_bridge(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua);

} // namespace ark_live_art_ext
