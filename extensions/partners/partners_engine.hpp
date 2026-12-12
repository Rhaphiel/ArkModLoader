#pragma once

/**
 * Standalone First-Party Custom Partners & Polymorphic CharacterAbility Extension (`ark.partners`).
 *
 * 100% VTable hooks (zero inline patching; W^X safe on Android ARM64, Houdini, and iOS).
 * Exports `ArkPartnerSkillAPI` (`"ark:partners"` v1.0) onto ModBus and registers `ark.partners.*` (15 Lua functions).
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
#include "ark_partner_api.h"
#include "ark_runtime_services_api.h"
#include "ark_ui_tree_api.h"

namespace ark_partners_ext {

constexpr uint64_t kInvalidNodeHandle = 0;

struct PartnerVisualOverride {
    std::string owner_mod_id;
    int32_t official_partner_id = -1;
    std::string standing_art_path;
    std::string awakened_art_path;
    std::string icon_path;
    std::string cutin_image_path;
    std::string cutin_sfx_path;
    std::string display_name;
    std::string flavor_quote;
};

struct CustomPartnerSpec {
    std::string owner_mod_id;
    std::string id;
    std::string name;
    std::string title;
    std::string standing_art_path;
    std::string awakened_art_path;
    std::string icon_path;
    std::string cutin_image_path;
    std::string cutin_sfx_path;
    std::string skill_id;
    std::string skill_description;
    bool awakened = false;
    float frag_stat = 50.0f;
    float step_stat = 50.0f;
    float over_stat = 50.0f;
};

struct SkillRuntimeDecision {
    float hp_delta = 0.0f;
    bool fail_now = false;
    bool trigger_cutin = false;
    std::string cutin_caption;
    std::string cutin_image;
    std::string cutin_sfx;
};

struct CustomSkillSpec {
    std::string owner_mod_id;
    std::string id;
    std::string name;
    std::string description;
    ArkPartnerGaugeKind gauge_kind = ARK_GAUGE_NORMAL;
    float initial_hp = 0.0f;
    float max_hp = 100.0f;
    float clear_threshold = 70.0f;
    bool fail_on_zero = false;
    bool hide_lifebar = false;
    float max_pure_hp_delta = 0.0f;
    float pure_hp_delta = 0.0f;
    float far_hp_delta = 0.0f;
    float lost_hp_delta = 0.0f;
    float drain_hp_per_sec = 0.0f;
    float world_step_multiplier = 1.0f;

    /* Native C-ABI callbacks */
    ArkSkillJudgeFn c_on_judge = nullptr;
    ArkSkillTickFn c_on_tick = nullptr;
    void* c_user_data = nullptr;

    /* Retained Lua callbacks (released on overwrite/unregister/unload/shutdown) */
    ArkLuaCallbackRef lua_on_judge = ARK_INVALID_LUA_CALLBACK_REF;
    ArkLuaCallbackRef lua_on_tick = ARK_INVALID_LUA_CALLBACK_REF;
};

struct PartnerServiceStatus {
    bool background_char_hooked = false;
    bool ability_vtable_hooked = false;
    uint32_t hooked_ability_subclasses = 0;
    uint32_t visual_overrides_count = 0;
    uint32_t custom_partners_count = 0;
    uint32_t custom_skills_count = 0;
    std::string selected_custom_partner;
    std::string active_skill_id;
};

struct PartnerDisplayInfo {
    bool valid = false;
    bool is_custom = false;
    bool stats_enabled = false;
    int32_t official_partner_id = -1;
    std::string owner_mod_id;
    std::string partner_id;
    std::string display_name;
    std::string flavor_quote;
    std::string skill_description;
    float frag_stat = 0.0f;
    float step_stat = 0.0f;
    float over_stat = 0.0f;
};

class StandalonePartnersExtension {
public:
    bool init(const ArkModContext* ctx, const ArkHostAPI* host);
    void shutdown();

    void set_sandbox_mode(ArkSandboxMode mode) noexcept;

    bool register_override(PartnerVisualOverride spec);
    bool unregister_override(std::string_view owner_mod_id, int32_t official_partner_id);
    [[nodiscard]] std::optional<PartnerVisualOverride> get_override(int32_t official_partner_id) const;

    bool register_custom_partner(CustomPartnerSpec spec);
    bool unregister_custom_partner(std::string_view owner_mod_id, std::string_view partner_id);
    bool select_custom_partner(std::string_view partner_id);
    [[nodiscard]] std::string selected_custom_partner_id() const;
    [[nodiscard]] std::optional<CustomPartnerSpec> get_custom_partner(std::string_view partner_id) const;
    [[nodiscard]] std::vector<CustomPartnerSpec> list_custom_partners() const;

    bool register_skill(CustomSkillSpec spec);
    bool unregister_skill(std::string_view owner_mod_id, std::string_view skill_id);
    bool set_active_skill(std::string_view skill_id);
    [[nodiscard]] std::string active_skill_id() const;
    [[nodiscard]] std::optional<CustomSkillSpec> get_skill(std::string_view skill_id) const;
    [[nodiscard]] std::vector<CustomSkillSpec> list_skills() const;
    [[nodiscard]] float active_world_step_multiplier() const;
    [[nodiscard]] std::optional<PartnerDisplayInfo> resolve_display_override(int32_t official_partner_id) const;
    [[nodiscard]] std::optional<PartnerDisplayInfo> resolve_selected_custom_display() const;
    [[nodiscard]] std::optional<PartnerDisplayInfo> resolve_active_display(int32_t official_partner_id = -1) const;
    bool apply_native_display(uint64_t root_handle, int32_t official_partner_id = -1);
    int32_t restore_native_display();

    void on_gameplay_enter();
    void on_gameplay_exit();
    void on_note_judged(const ArkGameplayNoteJudgedEvent& ev);
    void on_frame_tick(float dt);
    bool trigger_cutin(std::string_view image_path,
                       std::string_view caption_utf8,
                       std::string_view sfx_path = {},
                       float duration_sec = 1.35f);

    std::optional<int32_t> query_native_gauge_type() const;
    std::optional<int32_t> query_native_gauge_visual() const;
    std::optional<float> query_native_extra_lost_damage() const;
    std::optional<float> query_native_drain_interval_sec() const;

    void unregister_mod(std::string_view mod_id);
    [[nodiscard]] PartnerServiceStatus status() const;

    [[nodiscard]] const ArkHostAPI* host() const noexcept { return sdk_.host(); }
    [[nodiscard]] const ArkHostLuaBridgeAPI* lua_bridge() const noexcept { return sdk_.lua(); }
    [[nodiscard]] const ArkModContext* ctx() const noexcept { return sdk_.ctx(); }

private:
    struct PendingDecisionEffects {
        bool apply_hp = false;
        float target_hp = 0.0f;
        bool trigger_fail = false;
        bool trigger_cutin = false;
        std::string cutin_image;
        std::string cutin_caption;
        std::string cutin_sfx;
    };

    void install_vtable_hooks();
    void uninstall_vtable_hooks();
    void log(ArkLogLevel level, std::string_view msg) const;
    PendingDecisionEffects apply_decision_locked(const SkillRuntimeDecision& dec, const CustomPartnerSpec* partner);
    void execute_decision_effects(const PendingDecisionEffects& fx);
    void refresh_vfs_mounts_for_override(const PartnerVisualOverride& ov);
    void clear_cutin_nodes();
    std::optional<CustomSkillSpec> resolve_effective_skill_locked() const;
    void release_skill_lua_callbacks(const CustomSkillSpec& sk) const;
    SkillRuntimeDecision invoke_skill_judge(const CustomSkillSpec& sk, const ArkSkillTickState& st) const;
    SkillRuntimeDecision invoke_skill_tick(const CustomSkillSpec& sk, float dt, const ArkSkillTickState& st) const;

    static void on_sandbox_changed_cb(const ArkModBinaryEvent* ev, void* ud);
    static void on_mod_unloaded_cb(const ArkModBinaryEvent* ev, void* ud);
    static void on_active_enter_cb(const ArkModBinaryEvent* ev, void* ud);
    static void on_active_exit_cb(const ArkModBinaryEvent* ev, void* ud);
    static void on_note_judged_cb(const ArkModBinaryEvent* ev, void* ud);
    static void on_frame_tick_cb(float dt, void* ud);
    static void on_scene_enter_cb(const ArkSceneEventInfo* ev, void* ud);
    static void on_scene_exit_cb(const ArkSceneEventInfo* ev, void* ud);

    ark::sdk::HostClient sdk_;
    ark::sdk::ScopedModApiExport api_export_;
    ark::sdk::SubscriptionBag subs_;
    const ArkGameplayAPI* gameplay_ = nullptr;
    const ArkUiTreeAPI* ui_tree_ = nullptr;
    const ArkRuntimeServicesAPI* services_ = nullptr;

    std::vector<ark::sdk::ScopedNativeHook> hooks_;
    bool ability_vtable_hooked_ = false;
    uint32_t hooked_ability_subclasses_ = 0;

    std::atomic<ArkSandboxMode> sandbox_mode_{ARK_SANDBOX_STANDARD};
    std::atomic<bool> in_gameplay_{false};

    mutable std::mutex mutex_;
    std::unordered_map<int32_t, PartnerVisualOverride> overrides_;
    std::unordered_map<std::string, CustomPartnerSpec> custom_partners_;
    std::unordered_map<std::string, CustomSkillSpec> skills_;
    std::string selected_custom_partner_;
    std::string active_skill_id_;

    float live_hp_ = 0.0f;
    float live_max_hp_ = 100.0f;
    float elapsed_sec_ = 0.0f;
    bool skill_failed_ = false;

    mutable std::mutex cutin_mutex_;
    std::vector<uint64_t> cutin_nodes_;
    float cutin_remaining_sec_ = 0.0f;

    mutable std::mutex display_mutex_;
    std::unordered_map<uint64_t, std::string> patched_display_nodes_;
    uint64_t patched_display_root_ = kInvalidNodeHandle;
    std::string patched_display_owner_mod_;
};

StandalonePartnersExtension* active_extension() noexcept;
void push_skill_tick_state_arg(ArkLuaCallContext* call, const ArkHostLuaBridgeAPI* lua, const ArkSkillTickState& st);
SkillRuntimeDecision parse_skill_decision_value(ArkLuaCallContext* call, const ArkHostLuaBridgeAPI* lua, const ArkValue& val);
bool register_partners_lua_bridge(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua);
void unregister_partners_lua_bridge(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua);

} // namespace ark_partners_ext
