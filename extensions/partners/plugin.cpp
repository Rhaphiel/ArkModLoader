/**
 * Standalone First-Party Custom Partners & Polymorphic CharacterAbility Extension (`ark.partners`).
 *
 * Compiles strictly against `sdk/c_api/` ONLY with zero links to any internal
 * ArkModLoader library. Exports ONLY the three frozen plugin entry symbols:
 * `ark_mod_min_api_version`, `ark_mod_init`, `ark_mod_shutdown`.
 */

#include "partners_engine.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <unordered_set>

namespace ark_partners_ext {
namespace {

constexpr size_t kMaxAbilityVtables = 256;
constexpr uint32_t kEaseInCubic = 4u;
constexpr uint32_t kEaseOutCubic = 5u;

using GaugeTypeFn = int32_t (*)(void* self);
using GaugeVisualFn = int32_t (*)(void* self);
using ExtraLostFn = float (*)(void* self, void* a1, void* a2);
using DrainIntervalFn = float (*)(void* self);

struct VtableNextEntry {
    uintptr_t vtable_vaddr = 0;
    void* const* next_slot = nullptr;
};

std::atomic<const ArkShadowVTableAPI*> g_shadow_vtable{nullptr};

uintptr_t resolve_canonical_vtable(const void* self) noexcept {
    if (!self) return 0u;
    if (const auto* sv = g_shadow_vtable.load(std::memory_order_acquire);
        sv && ARK_API_HAS_FIELD(sv, ArkShadowVTableAPI, canonical_vtable_of) && sv->canonical_vtable_of) {
        return sv->canonical_vtable_of(self);
    }
    uintptr_t vt = 0;
    std::memcpy(&vt, self, sizeof(vt));
    return vt;
}

struct VtableNextTable {
    std::array<VtableNextEntry, kMaxAbilityVtables> entries{};
    std::atomic<size_t> count{0};

    void clear() noexcept { count.store(0, std::memory_order_release); }
    [[nodiscard]] bool has_capacity() const noexcept {
        return count.load(std::memory_order_relaxed) < kMaxAbilityVtables;
    }

    void add(uintptr_t vt, void* const* slot) noexcept {
        const size_t idx = count.load(std::memory_order_relaxed);
        if (idx >= kMaxAbilityVtables) return;
        entries[idx] = VtableNextEntry{vt, slot};
        count.store(idx + 1, std::memory_order_release);
    }

    template <typename Fn>
    Fn lookup(void* self) const noexcept {
        const uintptr_t vt = resolve_canonical_vtable(self);
        if (vt == 0) return nullptr;
        const size_t n = count.load(std::memory_order_acquire);
        for (size_t i = 0; i < n; ++i) {
            if (entries[i].vtable_vaddr == vt && entries[i].next_slot) {
                return reinterpret_cast<Fn>(*entries[i].next_slot);
            }
        }
        return nullptr;
    }
};

std::atomic<StandalonePartnersExtension*> g_ext{nullptr};
std::unique_ptr<StandalonePartnersExtension> g_owned_ext;
VtableNextTable g_next_gauge_type;
VtableNextTable g_next_gauge_visual;
VtableNextTable g_next_extra_lost;
VtableNextTable g_next_drain_interval;

int32_t detour_gauge_type(void* self) {
    if (auto* ext = g_ext.load(std::memory_order_acquire)) {
        if (auto ov = ext->query_native_gauge_type()) return *ov;
    }
    if (auto fn = g_next_gauge_type.lookup<GaugeTypeFn>(self)) return fn(self);
    return 0;
}

int32_t detour_gauge_visual(void* self) {
    if (auto* ext = g_ext.load(std::memory_order_acquire)) {
        if (auto ov = ext->query_native_gauge_visual()) return *ov;
    }
    if (auto fn = g_next_gauge_visual.lookup<GaugeVisualFn>(self)) return fn(self);
    return 2;
}

float detour_extra_lost(void* self, void* a1, void* a2) {
    if (auto* ext = g_ext.load(std::memory_order_acquire)) {
        if (auto ov = ext->query_native_extra_lost_damage()) return *ov;
    }
    if (auto fn = g_next_extra_lost.lookup<ExtraLostFn>(self)) return fn(self, a1, a2);
    return 0.0f;
}

float detour_drain_interval(void* self) {
    if (auto* ext = g_ext.load(std::memory_order_acquire)) {
        if (auto ov = ext->query_native_drain_interval_sec()) return *ov;
    }
    if (auto fn = g_next_drain_interval.lookup<DrainIntervalFn>(self)) return fn(self);
    return -1.0f;
}

void copy_str(const std::string& src, char* dst, size_t cap) noexcept {
    if (!dst || cap == 0) return;
    const size_t n = std::min(src.size(), cap - 1);
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

size_t query_slot(const ark::sdk::HostClient& sdk, const char* key, size_t fallback) {
    size_t val = fallback;
    if (sdk.binding() && sdk.binding()->query_vtable_slot &&
        sdk.binding()->query_vtable_slot(sdk.ctx(), key, &val)) {
        return val;
    }
    return fallback;
}

// ============================================================================
// C-ABI ModBus Trampolines ("ark:partners" v1.0)
// ============================================================================

void capi_get_status(ArkPartnerServiceStatus* out) {
    if (!out) return;
    std::memset(out, 0, sizeof(*out));
    auto* svc = g_ext.load(std::memory_order_acquire);
    if (!svc) return;
    const auto st = svc->status();
    out->background_char_hooked = st.background_char_hooked ? 1 : 0;
    out->ability_vtable_hooked = st.ability_vtable_hooked ? 1 : 0;
    out->hooked_ability_subclasses = st.hooked_ability_subclasses;
    out->visual_overrides_count = st.visual_overrides_count;
    out->custom_partners_count = st.custom_partners_count;
    out->custom_skills_count = st.custom_skills_count;
    copy_str(st.selected_custom_partner, out->selected_custom_partner, sizeof(out->selected_custom_partner));
    copy_str(st.active_skill_id, out->active_skill_id, sizeof(out->active_skill_id));
}

int32_t capi_register_override(const char* mod, const ArkPartnerVisualOverride* spec) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    if (!svc || !spec || spec->official_partner_id < 0) return 0;
    PartnerVisualOverride ov;
    ov.owner_mod_id = mod ? mod : "";
    ov.official_partner_id = spec->official_partner_id;
    if (spec->standing_art_path) ov.standing_art_path = spec->standing_art_path;
    if (spec->awakened_art_path) ov.awakened_art_path = spec->awakened_art_path;
    if (spec->icon_path) ov.icon_path = spec->icon_path;
    if (spec->cutin_image_path) ov.cutin_image_path = spec->cutin_image_path;
    if (spec->cutin_sfx_path) ov.cutin_sfx_path = spec->cutin_sfx_path;
    if (spec->display_name) ov.display_name = spec->display_name;
    if (spec->flavor_quote) ov.flavor_quote = spec->flavor_quote;
    return svc->register_override(std::move(ov)) ? 1 : 0;
}

int32_t capi_unregister_override(const char* mod, int32_t partner_id) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    return (svc && svc->unregister_override(mod ? mod : "", partner_id)) ? 1 : 0;
}

int32_t capi_register_custom_partner(const char* mod, const ArkCustomPartnerSpec* spec) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    if (!svc || !spec || !spec->id) return 0;
    CustomPartnerSpec p;
    p.owner_mod_id = mod ? mod : "";
    p.id = spec->id;
    if (spec->name) p.name = spec->name;
    if (spec->title) p.title = spec->title;
    if (spec->standing_art_path) p.standing_art_path = spec->standing_art_path;
    if (spec->awakened_art_path) p.awakened_art_path = spec->awakened_art_path;
    if (spec->icon_path) p.icon_path = spec->icon_path;
    if (spec->cutin_image_path) p.cutin_image_path = spec->cutin_image_path;
    if (spec->cutin_sfx_path) p.cutin_sfx_path = spec->cutin_sfx_path;
    if (spec->skill_id) p.skill_id = spec->skill_id;
    if (spec->skill_description) p.skill_description = spec->skill_description;
    p.awakened = spec->awakened != 0;
    p.frag_stat = spec->frag_stat;
    p.step_stat = spec->step_stat;
    p.over_stat = spec->over_stat;
    return svc->register_custom_partner(std::move(p)) ? 1 : 0;
}

int32_t capi_unregister_custom_partner(const char* mod, const char* pid) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    return (svc && pid && svc->unregister_custom_partner(mod ? mod : "", pid)) ? 1 : 0;
}

int32_t capi_select_custom_partner(const char* pid) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    return (svc && svc->select_custom_partner(pid ? pid : "")) ? 1 : 0;
}

int32_t capi_register_skill(const char* mod, const ArkCustomSkillSpec* spec,
                            ArkSkillJudgeFn on_judge, ArkSkillTickFn on_tick, void* ud) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    if (!svc || !spec || !spec->id) return 0;
    CustomSkillSpec sk;
    sk.owner_mod_id = mod ? mod : "";
    sk.id = spec->id;
    if (spec->name) sk.name = spec->name;
    if (spec->description) sk.description = spec->description;
    sk.gauge_kind = static_cast<ArkPartnerGaugeKind>(spec->gauge_kind);
    sk.initial_hp = spec->initial_hp;
    sk.max_hp = spec->max_hp > 0.0f ? spec->max_hp : 100.0f;
    sk.clear_threshold = spec->clear_threshold;
    sk.fail_on_zero = spec->fail_on_zero != 0;
    sk.hide_lifebar = spec->hide_lifebar != 0;
    sk.max_pure_hp_delta = spec->max_pure_hp_delta;
    sk.pure_hp_delta = spec->pure_hp_delta;
    sk.far_hp_delta = spec->far_hp_delta;
    sk.lost_hp_delta = spec->lost_hp_delta;
    sk.drain_hp_per_sec = spec->drain_hp_per_sec;
    sk.world_step_multiplier = spec->world_step_multiplier > 0.0f ? spec->world_step_multiplier : 1.0f;
    sk.c_on_judge = on_judge;
    sk.c_on_tick = on_tick;
    sk.c_user_data = ud;
    return svc->register_skill(std::move(sk)) ? 1 : 0;
}

int32_t capi_unregister_skill(const char* mod, const char* sid) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    return (svc && sid && svc->unregister_skill(mod ? mod : "", sid)) ? 1 : 0;
}

int32_t capi_set_active_skill(const char* sid) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    return (svc && svc->set_active_skill(sid ? sid : "")) ? 1 : 0;
}

int32_t capi_trigger_cutin(const char* img, const char* cap, const char* sfx, float dur) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    return (svc && svc->trigger_cutin(img ? img : "", cap ? cap : "", sfx ? sfx : "", dur)) ? 1 : 0;
}

void capi_unregister_mod(const char* mod) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    if (svc && mod) svc->unregister_mod(mod);
}

void fill_c_display_info(const PartnerDisplayInfo& src, ArkPartnerDisplayInfo* out) noexcept {
    if (!out) return;
    std::memset(out, 0, sizeof(*out));
    out->valid = src.valid ? 1 : 0;
    out->is_custom = src.is_custom ? 1 : 0;
    out->stats_enabled = src.stats_enabled ? 1 : 0;
    out->official_partner_id = src.official_partner_id;
    out->frag_stat = src.stats_enabled ? src.frag_stat : 0.0f;
    out->step_stat = src.stats_enabled ? src.step_stat : 0.0f;
    out->over_stat = src.stats_enabled ? src.over_stat : 0.0f;
    copy_str(src.partner_id, out->partner_id, sizeof(out->partner_id));
    copy_str(src.display_name, out->display_name, sizeof(out->display_name));
    copy_str(src.flavor_quote, out->flavor_quote, sizeof(out->flavor_quote));
    copy_str(src.skill_description, out->skill_description, sizeof(out->skill_description));
}

float capi_get_active_world_step_multiplier(void) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    return svc ? svc->active_world_step_multiplier() : 1.0f;
}

bool capi_get_display_override(int32_t official_partner_id, ArkPartnerDisplayInfo* out_info) {
    if (!out_info) return false;
    std::memset(out_info, 0, sizeof(*out_info));
    auto* svc = g_ext.load(std::memory_order_acquire);
    if (!svc) return false;
    const auto info = svc->resolve_display_override(official_partner_id);
    if (!info || !info->valid) return false;
    fill_c_display_info(*info, out_info);
    return true;
}

bool capi_get_selected_custom_display(ArkPartnerDisplayInfo* out_info) {
    if (!out_info) return false;
    std::memset(out_info, 0, sizeof(*out_info));
    auto* svc = g_ext.load(std::memory_order_acquire);
    if (!svc) return false;
    const auto info = svc->resolve_selected_custom_display();
    if (!info || !info->valid) return false;
    fill_c_display_info(*info, out_info);
    return true;
}

const ArkPartnerSkillAPI kPartnerApi = {
    ARK_PARTNER_API_VERSION,
    static_cast<uint32_t>(sizeof(ArkPartnerSkillAPI)),
    &capi_get_status,
    &capi_register_override,
    &capi_unregister_override,
    &capi_register_custom_partner,
    &capi_unregister_custom_partner,
    &capi_select_custom_partner,
    &capi_register_skill,
    &capi_unregister_skill,
    &capi_set_active_skill,
    &capi_trigger_cutin,
    &capi_unregister_mod,
    &capi_get_active_world_step_multiplier,
    &capi_get_display_override,
    &capi_get_selected_custom_display,
};

constexpr ArkModMetadata kMetadata{
    "ark.partners",
    "Ark Custom Partners & Polymorphic CharacterAbility Extension",
    "1.0.0",
    ARK_CAP_VFS_OVERLAY | ARK_CAP_HUD_OVERLAY | ARK_CAP_AUDIO_CONTROL | ARK_CAP_NATIVE_HOOK,
    0,
};

} // namespace

StandalonePartnersExtension* active_extension() noexcept {
    return g_ext.load(std::memory_order_acquire);
}

void StandalonePartnersExtension::log(ArkLogLevel level, std::string_view msg) const {
    sdk_.log(level, "PartnerSkill", msg);
}

bool StandalonePartnersExtension::init(const ArkModContext* ctx, const ArkHostAPI* host) {
    if (!sdk_.bind(ctx, host) || !sdk_.lifecycle() || !sdk_.lua()) return false;

    gameplay_ = sdk_.import_api<ArkGameplayAPI>(ARK_GAMEPLAY_API_MOD_ID, ARK_GAMEPLAY_API_NAME,
                                                0x00010000u);
    ui_tree_ = sdk_.import_api<ArkUiTreeAPI>(ARK_UI_TREE_API_MOD_ID, ARK_UI_TREE_API_NAME,
                                             0x00010004u);
    services_ = sdk_.import_api<ArkRuntimeServicesAPI>(ARK_RUNTIME_SERVICES_API_MOD_ID,
                                                       ARK_RUNTIME_SERVICES_API_NAME,
                                                       0x00010000u);
    g_shadow_vtable.store(sdk_.shadow_vtable(), std::memory_order_release);

    sandbox_mode_.store(sdk_.sandbox_mode(), std::memory_order_release);

    const bool safe_mode = sdk_.is_safe_mode();
    const bool has_rtti = sdk_.hook() && sdk_.hook()->get_rtti_class_count &&
                          sdk_.hook()->get_rtti_class_count(sdk_.ctx()) > 0;
    const bool vt_ok = sdk_.hook() && sdk_.hook()->is_vtable_hooking_available &&
                       sdk_.hook()->is_vtable_hooking_available();
    if (!safe_mode && has_rtti && vt_ok) {
        install_vtable_hooks();
    }

    if (ability_vtable_hooked_ && services_ && services_->registry_add_host_capabilities) {
        const char* cap = "partner_ability_vtables";
        (void)services_->registry_add_host_capabilities(&cap, 1);
    }

    api_export_ = sdk_.export_api(ARK_PARTNER_API_NAME, ARK_PARTNER_API_VERSION,
                                  &kPartnerApi, static_cast<uint32_t>(sizeof(ArkPartnerSkillAPI)));

    subs_.add(sdk_.on_binary_event(ARK_EVENT_TOPIC_SANDBOX_CHANGED,
                                   &StandalonePartnersExtension::on_sandbox_changed_cb, this));
    subs_.add(sdk_.on_binary_event(ARK_EVENT_TOPIC_MOD_UNLOADED,
                                   &StandalonePartnersExtension::on_mod_unloaded_cb, this));
    subs_.add(sdk_.on_binary_event(ARK_GAMEPLAY_TOPIC_ACTIVE_ENTER,
                                   &StandalonePartnersExtension::on_active_enter_cb, this));
    subs_.add(sdk_.on_binary_event(ARK_GAMEPLAY_TOPIC_ACTIVE_EXIT,
                                   &StandalonePartnersExtension::on_active_exit_cb, this));
    subs_.add(sdk_.on_binary_event(ARK_GAMEPLAY_TOPIC_NOTE_JUDGED,
                                   &StandalonePartnersExtension::on_note_judged_cb, this));
    subs_.add(sdk_.on_frame_tick(&StandalonePartnersExtension::on_frame_tick_cb, this));
    subs_.add(sdk_.on_scene_init(&StandalonePartnersExtension::on_scene_enter_cb, this));
    subs_.add(sdk_.on_scene_enter(&StandalonePartnersExtension::on_scene_enter_cb, this));
    subs_.add(sdk_.on_scene_exit(&StandalonePartnersExtension::on_scene_exit_cb, this));

    (void)register_partners_lua_bridge(sdk_.ctx(), sdk_.lua());
    return true;
}

void StandalonePartnersExtension::install_vtable_hooks() {
    const auto* hk = sdk_.hook();
    if (!sdk_.bound() || !hk || !hk->hook_vtable_slot || !hk->resolve_rtti_class) return;

    const size_t ca_expected = query_slot(sdk_, "PartnerAbilitySeams.CharacterAbilityExpectedSlots", 34);
    const size_t slot_gauge_type = query_slot(sdk_, "PartnerAbilitySeams.AbilityGetGaugeTypeSlot", 11);
    const size_t slot_gauge_visual = query_slot(sdk_, "PartnerAbilitySeams.AbilityGetGaugeVisualSlot", 12);
    const size_t slot_extra_lost = query_slot(sdk_, "PartnerAbilitySeams.AbilityGetExtraLostDamageSlot", 18);
    const size_t slot_drain_int = query_slot(sdk_, "PartnerAbilitySeams.AbilityGetDrainIntervalSlot", 31);

    uint32_t hooked_classes = 0;
    if (hk->find_rtti_classes_with_prefix) {
        struct VisitCtx {
            StandalonePartnersExtension* self;
            size_t ca_expected;
            size_t s_type;
            size_t s_vis;
            size_t s_lost;
            size_t s_drain;
            uint32_t hooked;
        } vctx{this, ca_expected, slot_gauge_type, slot_gauge_visual, slot_extra_lost, slot_drain_int, 0};

        (void)hk->find_rtti_classes_with_prefix(
            sdk_.ctx(), "CharacterAbility",
            [](const char*, const ArkRttiClassInfo* info, void* ud) -> bool {
                auto* c = static_cast<VisitCtx*>(ud);
                if (!info || info->vtable_addr == 0 || info->vfunc_count < c->ca_expected) return true;
                auto hook_slot = [&](size_t idx, void* detour, VtableNextTable& tbl) -> bool {
                    if (idx >= info->vfunc_count || !tbl.has_capacity()) return false;
                    auto** va = reinterpret_cast<void**>(info->vtable_addr + idx * sizeof(void*));
                    auto reg = c->self->sdk_.hook_vtable(va, detour, 10);
                    if (!reg) return false;
                    tbl.add(info->vtable_addr, reg.next_fn_slot());
                    c->self->hooks_.push_back(std::move(reg));
                    return true;
                };
                const bool ok11 = hook_slot(c->s_type, reinterpret_cast<void*>(&detour_gauge_type), g_next_gauge_type);
                const bool ok12 = hook_slot(c->s_vis, reinterpret_cast<void*>(&detour_gauge_visual), g_next_gauge_visual);
                const bool ok18 = hook_slot(c->s_lost, reinterpret_cast<void*>(&detour_extra_lost), g_next_extra_lost);
                const bool ok31 = hook_slot(c->s_drain, reinterpret_cast<void*>(&detour_drain_interval), g_next_drain_interval);
                if (ok11 || ok12 || ok18 || ok31) ++c->hooked;
                return true;
            },
            &vctx);
        hooked_classes = vctx.hooked;
    }

    hooked_ability_subclasses_ = hooked_classes;
    ability_vtable_hooked_ = (hooked_classes > 0);
    log(ARK_LOG_INFO, "Installed standalone PartnerSkill VTable hooks (CharacterAbility classes=" +
                          std::to_string(hooked_classes) + ")");
}

void StandalonePartnersExtension::uninstall_vtable_hooks() {
    hooks_.clear();
    g_next_gauge_type.clear();
    g_next_gauge_visual.clear();
    g_next_extra_lost.clear();
    g_next_drain_interval.clear();
    g_shadow_vtable.store(nullptr, std::memory_order_release);
    ability_vtable_hooked_ = false;
    hooked_ability_subclasses_ = 0;
}

void StandalonePartnersExtension::shutdown() {
    (void)restore_native_display();
    clear_cutin_nodes();
    uninstall_vtable_hooks();

    // Release retained Lua callbacks from skills
    std::vector<CustomSkillSpec> old_skills;
    {
        std::lock_guard lock(mutex_);
        for (auto& [_, sk] : skills_) old_skills.push_back(std::move(sk));
        skills_.clear();
        overrides_.clear();
        custom_partners_.clear();
    }
    for (const auto& sk : old_skills) release_skill_lua_callbacks(sk);

    if (sdk_.bound()) {
        unregister_partners_lua_bridge(sdk_.ctx(), sdk_.lua());
    }
    subs_.clear();
    api_export_.reset();

    gameplay_ = nullptr;
    ui_tree_ = nullptr;
    services_ = nullptr;
    sdk_.reset();
}

void StandalonePartnersExtension::on_sandbox_changed_cb(const ArkModBinaryEvent* ev, void* ud) {
    auto* self = static_cast<StandalonePartnersExtension*>(ud);
    if (!self || !ev || ev->type_tag != ARK_EVENT_TAG_SANDBOX_CHANGED ||
        !ev->payload_data || ev->struct_size < sizeof(ArkSandboxChangedEvent)) return;
    const auto* payload = static_cast<const ArkSandboxChangedEvent*>(ev->payload_data);
    self->set_sandbox_mode(payload->mode);
}

void StandalonePartnersExtension::on_mod_unloaded_cb(const ArkModBinaryEvent* ev, void* ud) {
    auto* self = static_cast<StandalonePartnersExtension*>(ud);
    if (!self || !ev || ev->type_tag != ARK_EVENT_TAG_MOD_UNLOADED ||
        !ev->payload_data || ev->struct_size < sizeof(ArkModUnloadedEvent)) return;
    const auto* payload = static_cast<const ArkModUnloadedEvent*>(ev->payload_data);
    self->unregister_mod(std::string_view(payload->mod_id, strnlen(payload->mod_id, sizeof(payload->mod_id))));
}

void StandalonePartnersExtension::on_active_enter_cb(const ArkModBinaryEvent* ev, void* ud) {
    auto* self = static_cast<StandalonePartnersExtension*>(ud);
    if (!self || !ev || ev->type_tag != ARK_GAMEPLAY_TAG_ACTIVE_ENTER ||
        !ev->payload_data || ev->struct_size < sizeof(ArkGameplayActiveSceneEvent)) return;
    self->on_gameplay_enter();
}

void StandalonePartnersExtension::on_active_exit_cb(const ArkModBinaryEvent* ev, void* ud) {
    auto* self = static_cast<StandalonePartnersExtension*>(ud);
    if (!self || !ev || ev->type_tag != ARK_GAMEPLAY_TAG_ACTIVE_EXIT ||
        !ev->payload_data || ev->struct_size < sizeof(ArkGameplayActiveSceneEvent)) return;
    self->on_gameplay_exit();
}

void StandalonePartnersExtension::on_note_judged_cb(const ArkModBinaryEvent* ev, void* ud) {
    auto* self = static_cast<StandalonePartnersExtension*>(ud);
    if (!self || !ev || ev->type_tag != ARK_GAMEPLAY_TAG_NOTE_JUDGED ||
        !ev->payload_data || ev->struct_size < sizeof(ArkGameplayNoteJudgedEvent)) return;
    self->on_note_judged(*static_cast<const ArkGameplayNoteJudgedEvent*>(ev->payload_data));
}

void StandalonePartnersExtension::on_frame_tick_cb(float dt, void* ud) {
    if (auto* self = static_cast<StandalonePartnersExtension*>(ud)) {
        self->on_frame_tick(dt);
    }
}

namespace {
bool is_partner_display_scene(std::string_view name) noexcept {
    return name == "PartnerSelectDialog" || name == "PartnerSelectExpandedViewLayer" ||
           name == "SongSelectScene";
}

std::string format_partner_stat(float value) {
    if (!std::isfinite(value)) value = 0.0f;
    const float clamped = std::clamp(value, 0.0f, 9999.0f);
    if (std::fabs(clamped - std::round(clamped)) < 1e-3f) {
        return std::to_string(static_cast<int32_t>(std::round(clamped)));
    }
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%.1f", static_cast<double>(clamped));
    return std::string(buf);
}
} // namespace

void StandalonePartnersExtension::on_scene_enter_cb(const ArkSceneEventInfo* ev, void* ud) {
    auto* self = static_cast<StandalonePartnersExtension*>(ud);
    if (!self || !ev || !ev->scene_name || ev->root_node_handle == kInvalidNodeHandle) return;
    if (!is_partner_display_scene(ev->scene_name)) return;
    if (!self->selected_custom_partner_id().empty()) {
        (void)self->apply_native_display(ev->root_node_handle, -1);
    }
}

void StandalonePartnersExtension::on_scene_exit_cb(const ArkSceneEventInfo* ev, void* ud) {
    auto* self = static_cast<StandalonePartnersExtension*>(ud);
    if (!self || !ev || !ev->scene_name) return;
    if (!is_partner_display_scene(ev->scene_name)) return;
    (void)self->restore_native_display();
}

void StandalonePartnersExtension::set_sandbox_mode(ArkSandboxMode mode) noexcept {
    const auto prev = sandbox_mode_.exchange(mode, std::memory_order_acq_rel);
    if (prev == ARK_SANDBOX_OFFLINE && mode != ARK_SANDBOX_OFFLINE) {
        // Leaving Offline sandbox immediately restores any offline-only custom 3D stat display mutations.
        (void)restore_native_display();
    }
}

void StandalonePartnersExtension::refresh_vfs_mounts_for_override(const PartnerVisualOverride& ov) {
    if (!sdk_.bound() || !sdk_.vfs() || !sdk_.vfs()->mount_file_scoped || !sdk_.vfs()->unmount_scoped ||
        ov.official_partner_id < 0) {
        return;
    }
    const std::string owner = "partner_ov:" + ov.owner_mod_id + ":" + std::to_string(ov.official_partner_id);
    sdk_.vfs()->unmount_scoped(sdk_.ctx(), owner.c_str());
    const std::string id_str = std::to_string(ov.official_partner_id);
    if (!ov.standing_art_path.empty()) {
        const std::string p1 = "char/1080/" + id_str + ".png";
        const std::string p2 = "char/" + id_str + ".png";
        (void)sdk_.vfs()->mount_file_scoped(sdk_.ctx(), owner.c_str(), 260, p1.c_str(), ov.standing_art_path.c_str());
        (void)sdk_.vfs()->mount_file_scoped(sdk_.ctx(), owner.c_str(), 260, p2.c_str(), ov.standing_art_path.c_str());
    }
    if (!ov.awakened_art_path.empty()) {
        const std::string p1 = "char/1080/" + id_str + "u.png";
        const std::string p2 = "char/" + id_str + "u.png";
        (void)sdk_.vfs()->mount_file_scoped(sdk_.ctx(), owner.c_str(), 260, p1.c_str(), ov.awakened_art_path.c_str());
        (void)sdk_.vfs()->mount_file_scoped(sdk_.ctx(), owner.c_str(), 260, p2.c_str(), ov.awakened_art_path.c_str());
    }
    if (!ov.icon_path.empty()) {
        const std::string p1 = "char/" + id_str + "_icon.png";
        const std::string p2 = "char/1080/" + id_str + "_icon.png";
        (void)sdk_.vfs()->mount_file_scoped(sdk_.ctx(), owner.c_str(), 260, p1.c_str(), ov.icon_path.c_str());
        (void)sdk_.vfs()->mount_file_scoped(sdk_.ctx(), owner.c_str(), 260, p2.c_str(), ov.icon_path.c_str());
    }
}

bool StandalonePartnersExtension::register_override(PartnerVisualOverride spec) {
    if (spec.official_partner_id < 0) return false;
    std::lock_guard lock(mutex_);
    if (auto prev = overrides_.find(spec.official_partner_id); prev != overrides_.end()) {
        if (prev->second.owner_mod_id != spec.owner_mod_id && sdk_.bound() && sdk_.vfs() && sdk_.vfs()->unmount_scoped) {
            const std::string owner = "partner_ov:" + prev->second.owner_mod_id + ":" + std::to_string(prev->first);
            sdk_.vfs()->unmount_scoped(sdk_.ctx(), owner.c_str());
        }
    }
    refresh_vfs_mounts_for_override(spec);
    overrides_[spec.official_partner_id] = std::move(spec);
    return true;
}

bool StandalonePartnersExtension::unregister_override(std::string_view owner_mod_id, int32_t official_partner_id) {
    {
        std::lock_guard lock(mutex_);
        auto it = overrides_.find(official_partner_id);
        if (it == overrides_.end()) return false;
        if (!owner_mod_id.empty() && it->second.owner_mod_id != owner_mod_id) return false;
        if (sdk_.bound() && sdk_.vfs() && sdk_.vfs()->unmount_scoped) {
            const std::string owner = "partner_ov:" + it->second.owner_mod_id + ":" + std::to_string(official_partner_id);
            sdk_.vfs()->unmount_scoped(sdk_.ctx(), owner.c_str());
        }
        overrides_.erase(it);
    }
    (void)restore_native_display();
    return true;
}

std::optional<PartnerVisualOverride> StandalonePartnersExtension::get_override(int32_t official_partner_id) const {
    std::lock_guard lock(mutex_);
    auto it = overrides_.find(official_partner_id);
    if (it == overrides_.end()) return std::nullopt;
    return it->second;
}

bool StandalonePartnersExtension::register_custom_partner(CustomPartnerSpec spec) {
    if (spec.id.empty()) return false;
    std::lock_guard lock(mutex_);
    custom_partners_[spec.id] = std::move(spec);
    return true;
}

bool StandalonePartnersExtension::unregister_custom_partner(std::string_view owner_mod_id,
                                                            std::string_view partner_id) {
    bool was_selected = false;
    {
        std::lock_guard lock(mutex_);
        auto it = custom_partners_.find(std::string(partner_id));
        if (it == custom_partners_.end()) return false;
        if (!owner_mod_id.empty() && it->second.owner_mod_id != owner_mod_id) return false;
        if (selected_custom_partner_ == partner_id) {
            selected_custom_partner_.clear();
            was_selected = true;
        }
        custom_partners_.erase(it);
    }
    if (was_selected) (void)restore_native_display();
    return true;
}

bool StandalonePartnersExtension::select_custom_partner(std::string_view partner_id) {
    bool cleared = false;
    {
        std::lock_guard lock(mutex_);
        if (partner_id.empty()) {
            selected_custom_partner_.clear();
            cleared = true;
        } else {
            if (custom_partners_.find(std::string(partner_id)) == custom_partners_.end()) return false;
            selected_custom_partner_ = std::string(partner_id);
        }
    }
    if (cleared) (void)restore_native_display();
    return true;
}

std::string StandalonePartnersExtension::selected_custom_partner_id() const {
    std::lock_guard lock(mutex_);
    return selected_custom_partner_;
}

std::optional<CustomPartnerSpec> StandalonePartnersExtension::get_custom_partner(std::string_view partner_id) const {
    std::lock_guard lock(mutex_);
    auto it = custom_partners_.find(std::string(partner_id));
    if (it == custom_partners_.end()) return std::nullopt;
    return it->second;
}

std::vector<CustomPartnerSpec> StandalonePartnersExtension::list_custom_partners() const {
    std::lock_guard lock(mutex_);
    std::vector<CustomPartnerSpec> out;
    out.reserve(custom_partners_.size());
    for (const auto& kv : custom_partners_) out.push_back(kv.second);
    std::sort(out.begin(), out.end(), [](const CustomPartnerSpec& a, const CustomPartnerSpec& b) {
        return a.id < b.id;
    });
    return out;
}

void StandalonePartnersExtension::release_skill_lua_callbacks(const CustomSkillSpec& sk) const {
    if (!sdk_.bound() || !sdk_.lua() || !sdk_.lua()->lua_release_callback) return;
    if (sk.lua_on_judge != ARK_INVALID_LUA_CALLBACK_REF) sdk_.lua()->lua_release_callback(sdk_.ctx(), sk.lua_on_judge);
    if (sk.lua_on_tick != ARK_INVALID_LUA_CALLBACK_REF) sdk_.lua()->lua_release_callback(sdk_.ctx(), sk.lua_on_tick);
}

bool StandalonePartnersExtension::register_skill(CustomSkillSpec spec) {
    if (spec.id.empty()) {
        release_skill_lua_callbacks(spec);
        return false;
    }
    if (spec.max_hp <= 0.0f) spec.max_hp = 100.0f;
    if (spec.world_step_multiplier <= 0.0f) spec.world_step_multiplier = 1.0f;
    std::optional<CustomSkillSpec> prev;
    {
        std::lock_guard lock(mutex_);
        if (auto it = skills_.find(spec.id); it != skills_.end()) {
            prev = std::move(it->second);
        }
        skills_[spec.id] = std::move(spec);
    }
    if (prev) release_skill_lua_callbacks(*prev);
    return true;
}

bool StandalonePartnersExtension::unregister_skill(std::string_view owner_mod_id, std::string_view skill_id) {
    std::optional<CustomSkillSpec> removed;
    {
        std::lock_guard lock(mutex_);
        auto it = skills_.find(std::string(skill_id));
        if (it == skills_.end()) return false;
        if (!owner_mod_id.empty() && it->second.owner_mod_id != owner_mod_id) return false;
        if (active_skill_id_ == skill_id) active_skill_id_.clear();
        removed = std::move(it->second);
        skills_.erase(it);
    }
    if (removed) release_skill_lua_callbacks(*removed);
    return true;
}

bool StandalonePartnersExtension::set_active_skill(std::string_view skill_id) {
    std::lock_guard lock(mutex_);
    if (skill_id.empty()) {
        active_skill_id_.clear();
        return true;
    }
    if (skills_.find(std::string(skill_id)) == skills_.end()) return false;
    active_skill_id_ = std::string(skill_id);
    return true;
}

std::string StandalonePartnersExtension::active_skill_id() const {
    std::lock_guard lock(mutex_);
    return active_skill_id_;
}

std::optional<CustomSkillSpec> StandalonePartnersExtension::get_skill(std::string_view skill_id) const {
    std::lock_guard lock(mutex_);
    auto it = skills_.find(std::string(skill_id));
    if (it == skills_.end()) return std::nullopt;
    return it->second;
}

std::vector<CustomSkillSpec> StandalonePartnersExtension::list_skills() const {
    std::lock_guard lock(mutex_);
    std::vector<CustomSkillSpec> out;
    out.reserve(skills_.size());
    for (const auto& kv : skills_) out.push_back(kv.second);
    std::sort(out.begin(), out.end(), [](const CustomSkillSpec& a, const CustomSkillSpec& b) {
        return a.id < b.id;
    });
    return out;
}

std::optional<CustomSkillSpec> StandalonePartnersExtension::resolve_effective_skill_locked() const {
    if (!active_skill_id_.empty()) {
        auto it = skills_.find(active_skill_id_);
        if (it != skills_.end()) return it->second;
    }
    if (!selected_custom_partner_.empty()) {
        auto pit = custom_partners_.find(selected_custom_partner_);
        if (pit != custom_partners_.end() && !pit->second.skill_id.empty()) {
            auto sit = skills_.find(pit->second.skill_id);
            if (sit != skills_.end()) return sit->second;
        }
    }
    return std::nullopt;
}

float StandalonePartnersExtension::active_world_step_multiplier() const {
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) return 1.0f;
    std::lock_guard lock(mutex_);
    if (auto sk = resolve_effective_skill_locked()) {
        if (!std::isfinite(sk->world_step_multiplier) || sk->world_step_multiplier <= 0.0f) return 1.0f;
        return std::clamp(sk->world_step_multiplier, 0.01f, 100.0f);
    }
    return 1.0f;
}

std::optional<PartnerDisplayInfo> StandalonePartnersExtension::resolve_display_override(
    int32_t official_partner_id) const {
    if (official_partner_id < 0) return std::nullopt;
    std::lock_guard lock(mutex_);
    const auto it = overrides_.find(official_partner_id);
    if (it == overrides_.end()) return std::nullopt;
    PartnerDisplayInfo out{};
    out.valid = true;
    out.is_custom = false;
    out.stats_enabled = false; // Compliance: official partner 3D stats are never mutated.
    out.official_partner_id = official_partner_id;
    out.owner_mod_id = it->second.owner_mod_id;
    out.display_name = it->second.display_name;
    out.flavor_quote = it->second.flavor_quote;
    return out;
}

std::optional<PartnerDisplayInfo> StandalonePartnersExtension::resolve_selected_custom_display() const {
    const bool offline = sandbox_mode_.load(std::memory_order_acquire) == ARK_SANDBOX_OFFLINE;
    std::lock_guard lock(mutex_);
    if (selected_custom_partner_.empty()) return std::nullopt;
    const auto it = custom_partners_.find(selected_custom_partner_);
    if (it == custom_partners_.end()) return std::nullopt;
    const auto& p = it->second;
    PartnerDisplayInfo out{};
    out.valid = true;
    out.is_custom = true;
    out.stats_enabled = offline; // Compliance: custom 3D stats are displayed strictly in Offline sandbox.
    out.official_partner_id = -1;
    out.owner_mod_id = p.owner_mod_id;
    out.partner_id = p.id;
    out.display_name = p.name;
    out.flavor_quote = p.title;
    out.skill_description = p.skill_description;
    if (out.skill_description.empty() && !p.skill_id.empty()) {
        if (const auto sit = skills_.find(p.skill_id); sit != skills_.end()) {
            out.skill_description = sit->second.description;
        }
    }
    if (offline) {
        out.frag_stat = p.frag_stat;
        out.step_stat = p.step_stat;
        out.over_stat = p.over_stat;
    }
    return out;
}

std::optional<PartnerDisplayInfo> StandalonePartnersExtension::resolve_active_display(
    int32_t official_partner_id) const {
    if (auto custom = resolve_selected_custom_display()) return custom;
    if (official_partner_id >= 0) return resolve_display_override(official_partner_id);
    return std::nullopt;
}

bool StandalonePartnersExtension::apply_native_display(uint64_t root_handle, int32_t official_partner_id) {
    if (root_handle == kInvalidNodeHandle || !ui_tree_ || !ui_tree_->set_handle_text ||
        !ui_tree_->is_handle_valid || !ui_tree_->is_handle_valid(root_handle)) {
        return false;
    }
    const auto info = resolve_active_display(official_partner_id);
    if (!info || !info->valid) {
        (void)restore_native_display();
        return false;
    }

    const bool has_get_by_id = ARK_API_HAS_FIELD(ui_tree_, ArkUiTreeAPI, get_by_id) && ui_tree_->get_by_id;
    const bool has_find_rec = ARK_API_HAS_FIELD(ui_tree_, ArkUiTreeAPI, find_child_recursive_handle) &&
                              ui_tree_->find_child_recursive_handle;
    const bool has_get_text = ARK_API_HAS_FIELD(ui_tree_, ArkUiTreeAPI, get_handle_text) &&
                              ui_tree_->get_handle_text;

    auto resolve_label = [&](std::initializer_list<const char*> ids,
                             std::initializer_list<const char*> fallback_names) -> uint64_t {
        if (has_get_by_id) {
            for (const char* id : ids) {
                const uint64_t h = ui_tree_->get_by_id(id, root_handle);
                if (h != kInvalidNodeHandle && ui_tree_->is_handle_valid(h)) return h;
            }
        }
        if (has_find_rec) {
            for (const char* nm : fallback_names) {
                const uint64_t h = ui_tree_->find_child_recursive_handle(root_handle, nm, 8);
                if (h != kInvalidNodeHandle && ui_tree_->is_handle_valid(h)) return h;
            }
        }
        return kInvalidNodeHandle;
    };

    std::unordered_set<uint64_t> touched;
    std::vector<std::pair<uint64_t, std::string>> to_restore_stale;
    size_t patched_count = 0;

    auto patch_slot = [&](uint64_t h, const std::string& text) {
        if (h == kInvalidNodeHandle || text.empty()) return;
        std::string snapshot;
        bool need_snapshot = false;
        {
            std::lock_guard lock(display_mutex_);
            need_snapshot = (patched_display_nodes_.find(h) == patched_display_nodes_.end());
        }
        if (need_snapshot && has_get_text) {
            char buf[512]{};
            size_t len = 0;
            if (ui_tree_->get_handle_text(h, buf, sizeof(buf), &len)) {
                snapshot.assign(buf, std::min(len, sizeof(buf) - 1));
            }
        }
        if (ui_tree_->set_handle_text(h, text.c_str())) {
            std::lock_guard lock(display_mutex_);
            if (need_snapshot) {
                patched_display_nodes_.emplace(h, std::move(snapshot));
            }
            touched.insert(h);
            ++patched_count;
        }
    };

    patch_slot(resolve_label({"ark:partner/name", "ark:song-select/partner-name"},
                             {"partner_name", "partnerName", "chara_name", "character_name", "name", "label_name", "txt_name"}),
               info->display_name);
    patch_slot(resolve_label({"ark:partner/quote"},
                             {"flavor_quote", "flavorQuote", "partner_quote", "quote", "title", "subtitle"}),
               info->flavor_quote);
    patch_slot(resolve_label({"ark:partner/skill", "ark:song-select/partner-skill"},
                             {"skill_description", "skillDesc", "skill_desc", "skill", "ability_desc", "ability"}),
               info->skill_description);

    if (info->stats_enabled) {
        patch_slot(resolve_label({"ark:partner/frag"}, {"frag_stat", "fragStat", "stat_frag", "frag", "txt_frag"}),
                   format_partner_stat(info->frag_stat));
        patch_slot(resolve_label({"ark:partner/step"}, {"step_stat", "stepStat", "stat_step", "step", "txt_step"}),
                   format_partner_stat(info->step_stat));
        patch_slot(resolve_label({"ark:partner/over"}, {"over_stat", "overStat", "stat_over", "over", "txt_over"}),
                   format_partner_stat(info->over_stat));
    }

    {
        std::lock_guard lock(display_mutex_);
        for (auto it = patched_display_nodes_.begin(); it != patched_display_nodes_.end();) {
            if (!touched.contains(it->first)) {
                to_restore_stale.emplace_back(it->first, std::move(it->second));
                it = patched_display_nodes_.erase(it);
            } else {
                ++it;
            }
        }
        patched_display_root_ = patched_display_nodes_.empty() ? kInvalidNodeHandle : root_handle;
        patched_display_owner_mod_ = patched_display_nodes_.empty() ? std::string{} : info->owner_mod_id;
    }

    for (const auto& [h, orig] : to_restore_stale) {
        if (ui_tree_->is_handle_valid(h)) {
            (void)ui_tree_->set_handle_text(h, orig.c_str());
        }
    }
    return patched_count > 0;
}

int32_t StandalonePartnersExtension::restore_native_display() {
    std::unordered_map<uint64_t, std::string> to_restore;
    {
        std::lock_guard lock(display_mutex_);
        to_restore.swap(patched_display_nodes_);
        patched_display_root_ = kInvalidNodeHandle;
        patched_display_owner_mod_.clear();
    }
    int32_t restored = 0;
    if (ui_tree_ && ui_tree_->set_handle_text && ui_tree_->is_handle_valid) {
        for (const auto& [h, orig] : to_restore) {
            if (h != kInvalidNodeHandle && ui_tree_->is_handle_valid(h) &&
                ui_tree_->set_handle_text(h, orig.c_str())) {
                ++restored;
            }
        }
    }
    return restored;
}

std::optional<int32_t> StandalonePartnersExtension::query_native_gauge_type() const {
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) return std::nullopt;
    std::lock_guard lock(mutex_);
    auto sk = resolve_effective_skill_locked();
    if (!sk) return std::nullopt;
    switch (sk->gauge_kind) {
        case ARK_GAUGE_EASY:     return 1;
        case ARK_GAUGE_HARD:
        case ARK_GAUGE_TEMPEST:
        case ARK_GAUGE_FATALIS:
        case ARK_GAUGE_OVERLOAD: return 2;
        default:                 return 0;
    }
}

std::optional<int32_t> StandalonePartnersExtension::query_native_gauge_visual() const {
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) return std::nullopt;
    std::lock_guard lock(mutex_);
    auto sk = resolve_effective_skill_locked();
    if (!sk) return std::nullopt;
    switch (sk->gauge_kind) {
        case ARK_GAUGE_EASY:     return 1;
        case ARK_GAUGE_HARD:
        case ARK_GAUGE_TEMPEST:
        case ARK_GAUGE_FATALIS:
        case ARK_GAUGE_OVERLOAD: return 0;
        default:                 return 2;
    }
}

std::optional<float> StandalonePartnersExtension::query_native_extra_lost_damage() const {
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) return std::nullopt;
    std::lock_guard lock(mutex_);
    auto sk = resolve_effective_skill_locked();
    if (!sk || sk->lost_hp_delta >= 0.0f) return std::nullopt;
    return -sk->lost_hp_delta;
}

std::optional<float> StandalonePartnersExtension::query_native_drain_interval_sec() const {
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) return std::nullopt;
    std::lock_guard lock(mutex_);
    auto sk = resolve_effective_skill_locked();
    if (!sk || sk->drain_hp_per_sec <= 0.0f) return std::nullopt;
    return 1.0f;
}

void StandalonePartnersExtension::on_gameplay_enter() {
    in_gameplay_.store(true, std::memory_order_release);
    std::optional<CustomSkillSpec> sk;
    {
        std::lock_guard lock(mutex_);
        elapsed_sec_ = 0.0f;
        skill_failed_ = false;
        sk = resolve_effective_skill_locked();
        if (sk) {
            live_hp_ = sk->initial_hp;
            live_max_hp_ = sk->max_hp;
        }
    }
    if (!sk) return;
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) return;

    if (gameplay_ && gameplay_->latch_chart_not_saved) {
        const std::string reason = "custom_partner_skill:" + sk->id;
        (void)gameplay_->latch_chart_not_saved(reason.c_str());
    }
    if (gameplay_) {
        if ((sk->initial_hp > 0.0f || sk->fail_on_zero) && gameplay_->set_hp) {
            (void)gameplay_->set_hp(sk->initial_hp);
        }
        if (sk->hide_lifebar && gameplay_->get_hp_bar_handle && ui_tree_ && ui_tree_->set_handle_visible) {
            const uint64_t hp_h = gameplay_->get_hp_bar_handle();
            if (hp_h != kInvalidNodeHandle) (void)ui_tree_->set_handle_visible(hp_h, false);
        }
    }
}

void StandalonePartnersExtension::on_gameplay_exit() {
    in_gameplay_.store(false, std::memory_order_release);
    clear_cutin_nodes();
}

SkillRuntimeDecision StandalonePartnersExtension::invoke_skill_judge(const CustomSkillSpec& sk,
                                                                     const ArkSkillTickState& st) const {
    SkillRuntimeDecision out{};
    if (sk.c_on_judge) {
        ArkSkillDecision cdec{};
        sk.c_on_judge(&st, &cdec, sk.c_user_data);
        out.hp_delta = cdec.hp_delta;
        out.fail_now = cdec.fail_now != 0;
        out.trigger_cutin = cdec.trigger_cutin != 0;
        if (cdec.cutin_caption) out.cutin_caption = cdec.cutin_caption;
        return out;
    }
    if (sk.lua_on_judge != ARK_INVALID_LUA_CALLBACK_REF && sdk_.bound() && sdk_.lua() &&
        sdk_.lua()->lua_invoke_callback_ex) {
        struct Setup {
            const ArkHostLuaBridgeAPI* lua;
            const ArkSkillTickState* st;
        } setup{sdk_.lua(), &st};
        struct Result {
            const ArkHostLuaBridgeAPI* lua;
            SkillRuntimeDecision* dec;
        } res{sdk_.lua(), &out};
        (void)sdk_.lua()->lua_invoke_callback_ex(
            sdk_.ctx(), sk.lua_on_judge,
            [](ArkLuaCallContext* call, void* ud) {
                auto* s = static_cast<Setup*>(ud);
                push_skill_tick_state_arg(call, s->lua, *s->st);
            },
            &setup,
            [](ArkLuaCallContext* call, const ArkValue* results, size_t count, void* ud) {
                auto* r = static_cast<Result*>(ud);
                if (results && count > 0) *r->dec = parse_skill_decision_value(call, r->lua, results[0]);
            },
            &res);
    }
    return out;
}

SkillRuntimeDecision StandalonePartnersExtension::invoke_skill_tick(const CustomSkillSpec& sk,
                                                                    float dt,
                                                                    const ArkSkillTickState& st) const {
    SkillRuntimeDecision out{};
    if (sk.c_on_tick) {
        ArkSkillDecision cdec{};
        sk.c_on_tick(dt, &st, &cdec, sk.c_user_data);
        out.hp_delta = cdec.hp_delta;
        out.fail_now = cdec.fail_now != 0;
        out.trigger_cutin = cdec.trigger_cutin != 0;
        if (cdec.cutin_caption) out.cutin_caption = cdec.cutin_caption;
        return out;
    }
    if (sk.lua_on_tick != ARK_INVALID_LUA_CALLBACK_REF && sdk_.bound() && sdk_.lua() &&
        sdk_.lua()->lua_invoke_callback_ex) {
        struct Setup {
            const ArkHostLuaBridgeAPI* lua;
            float dt;
            const ArkSkillTickState* st;
        } setup{sdk_.lua(), dt, &st};
        struct Result {
            const ArkHostLuaBridgeAPI* lua;
            SkillRuntimeDecision* dec;
        } res{sdk_.lua(), &out};
        (void)sdk_.lua()->lua_invoke_callback_ex(
            sdk_.ctx(), sk.lua_on_tick,
            [](ArkLuaCallContext* call, void* ud) {
                auto* s = static_cast<Setup*>(ud);
                const ArkValue dtv = ark::sdk::val::number(s->dt);
                (void)s->lua->lua_push_result(call, &dtv);
                push_skill_tick_state_arg(call, s->lua, *s->st);
            },
            &setup,
            [](ArkLuaCallContext* call, const ArkValue* results, size_t count, void* ud) {
                auto* r = static_cast<Result*>(ud);
                if (results && count > 0) *r->dec = parse_skill_decision_value(call, r->lua, results[0]);
            },
            &res);
    }
    return out;
}

StandalonePartnersExtension::PendingDecisionEffects StandalonePartnersExtension::apply_decision_locked(
    const SkillRuntimeDecision& dec, const CustomPartnerSpec* partner) {
    PendingDecisionEffects out{};
    if (std::abs(dec.hp_delta) > 1e-5f) {
        live_hp_ = std::clamp(live_hp_ + dec.hp_delta, 0.0f, live_max_hp_);
        out.apply_hp = true;
        out.target_hp = live_hp_;
    }
    if (dec.fail_now && !skill_failed_) {
        skill_failed_ = true;
        live_hp_ = 0.0f;
        out.apply_hp = true;
        out.target_hp = 0.0f;
        out.trigger_fail = true;
    }
    if (dec.trigger_cutin) {
        out.trigger_cutin = true;
        out.cutin_image = !dec.cutin_image.empty()
                              ? dec.cutin_image
                              : (partner ? partner->cutin_image_path : std::string{});
        out.cutin_caption = dec.cutin_caption;
        out.cutin_sfx = !dec.cutin_sfx.empty()
                            ? dec.cutin_sfx
                            : (partner ? partner->cutin_sfx_path : std::string{});
    }
    return out;
}

void StandalonePartnersExtension::execute_decision_effects(const PendingDecisionEffects& fx) {
    if (fx.apply_hp && gameplay_ && gameplay_->set_hp) (void)gameplay_->set_hp(fx.target_hp);
    if (fx.trigger_fail && gameplay_ && gameplay_->end_game) (void)gameplay_->end_game(true);
    if (fx.trigger_cutin) (void)trigger_cutin(fx.cutin_image, fx.cutin_caption, fx.cutin_sfx, 1.35f);
}

void StandalonePartnersExtension::on_note_judged(const ArkGameplayNoteJudgedEvent& ev) {
    if (!in_gameplay_.load(std::memory_order_acquire)) return;
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) return;

    ArkGameplaySnapshot live_st{};
    const bool have_live = gameplay_ && gameplay_->get_gameplay_snapshot &&
                           gameplay_->get_gameplay_snapshot(&live_st) && live_st.active;
    const double tel_elapsed_ms = (gameplay_ && gameplay_->get_telemetry_elapsed_ms)
        ? gameplay_->get_telemetry_elapsed_ms()
        : 0.0;

    std::optional<CustomSkillSpec> sk;
    std::optional<CustomPartnerSpec> partner;
    ArkSkillTickState st{};
    {
        std::lock_guard lock(mutex_);
        sk = resolve_effective_skill_locked();
        if (!sk) return;
        if (have_live) live_hp_ = live_st.hp;
        if (!selected_custom_partner_.empty()) {
            auto pit = custom_partners_.find(selected_custom_partner_);
            if (pit != custom_partners_.end()) partner = pit->second;
        }
        st.time_ms = have_live ? live_st.time_ms : static_cast<int32_t>(tel_elapsed_ms);
        st.hp = live_hp_;
        st.max_hp = live_max_hp_;
        st.score = have_live ? live_st.score : ev.snapshot.score;
        st.combo = ev.snapshot.combo;
        st.max_pure = ev.snapshot.max_pure;
        st.pure = ev.snapshot.pure;
        st.far = ev.snapshot.far;
        st.lost = ev.snapshot.lost;
        st.last_judge_type = ev.note.judge_type;
        st.last_early_late = ev.note.early_late;
        st.elapsed_sec = elapsed_sec_;
    }

    SkillRuntimeDecision dec;
    switch (ev.note.judge_type) {
        case 0: dec.hp_delta = sk->max_pure_hp_delta != 0.0f ? sk->max_pure_hp_delta : sk->pure_hp_delta; break;
        case 1: dec.hp_delta = sk->pure_hp_delta; break;
        case 2: dec.hp_delta = sk->far_hp_delta; break;
        case 3: dec.hp_delta = sk->lost_hp_delta; break;
        default: break;
    }
    if (sk->c_on_judge || sk->lua_on_judge != ARK_INVALID_LUA_CALLBACK_REF) {
        auto custom_dec = invoke_skill_judge(*sk, st);
        dec.hp_delta += custom_dec.hp_delta;
        dec.fail_now = dec.fail_now || custom_dec.fail_now;
        if (custom_dec.trigger_cutin) {
            dec.trigger_cutin = true;
            dec.cutin_caption = custom_dec.cutin_caption;
            dec.cutin_image = custom_dec.cutin_image;
            dec.cutin_sfx = custom_dec.cutin_sfx;
        }
    }

    PendingDecisionEffects fx{};
    {
        std::lock_guard lock(mutex_);
        if (sk->fail_on_zero && (live_hp_ + dec.hp_delta) <= 0.0f) dec.fail_now = true;
        fx = apply_decision_locked(dec, partner ? &*partner : nullptr);
    }
    execute_decision_effects(fx);
}

void StandalonePartnersExtension::on_frame_tick(float dt) {
    if (!std::isfinite(dt) || dt <= 0.0f) return;
    bool clear_cutin = false;
    {
        std::lock_guard lock(cutin_mutex_);
        if (cutin_remaining_sec_ > 0.0f) {
            cutin_remaining_sec_ -= dt;
            if (cutin_remaining_sec_ <= 0.0f) clear_cutin = true;
        }
    }
    if (clear_cutin) clear_cutin_nodes();


    if (!in_gameplay_.load(std::memory_order_acquire)) return;
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) return;

    ArkGameplaySnapshot g{};
    const bool have_live = gameplay_ && gameplay_->get_gameplay_snapshot &&
                           gameplay_->get_gameplay_snapshot(&g) && g.active;
    if (have_live && (g.paused || g.finished)) return;

    std::optional<CustomSkillSpec> sk;
    std::optional<CustomPartnerSpec> partner;
    ArkSkillTickState st{};
    {
        std::lock_guard lock(mutex_);
        elapsed_sec_ += dt;
        sk = resolve_effective_skill_locked();
        if (!sk) return;
        if (have_live) live_hp_ = g.hp;
        if (!selected_custom_partner_.empty()) {
            auto pit = custom_partners_.find(selected_custom_partner_);
            if (pit != custom_partners_.end()) partner = pit->second;
        }
        st.hp = live_hp_;
        st.max_hp = live_max_hp_;
        st.elapsed_sec = elapsed_sec_;
        if (have_live) {
            st.time_ms = g.time_ms;
            st.score = g.score;
            st.combo = g.combo;
            st.max_pure = g.max_pure;
            st.pure = g.pure;
            st.far = g.far;
            st.lost = g.lost;
        }
    }

    SkillRuntimeDecision dec;
    if (sk->drain_hp_per_sec > 0.0f) dec.hp_delta -= sk->drain_hp_per_sec * dt;
    if (sk->c_on_tick || sk->lua_on_tick != ARK_INVALID_LUA_CALLBACK_REF) {
        auto cdec = invoke_skill_tick(*sk, dt, st);
        dec.hp_delta += cdec.hp_delta;
        dec.fail_now = dec.fail_now || cdec.fail_now;
        if (cdec.trigger_cutin) {
            dec.trigger_cutin = true;
            dec.cutin_caption = cdec.cutin_caption;
            dec.cutin_image = cdec.cutin_image;
            dec.cutin_sfx = cdec.cutin_sfx;
        }
    }
    if (std::abs(dec.hp_delta) > 1e-6f || dec.fail_now || dec.trigger_cutin) {
        PendingDecisionEffects fx{};
        {
            std::lock_guard lock(mutex_);
            if (sk->fail_on_zero && (live_hp_ + dec.hp_delta) <= 0.0f) dec.fail_now = true;
            fx = apply_decision_locked(dec, partner ? &*partner : nullptr);
        }
        execute_decision_effects(fx);
    }
}

void StandalonePartnersExtension::clear_cutin_nodes() {
    std::vector<uint64_t> to_remove;
    {
        std::lock_guard lock(cutin_mutex_);
        to_remove.swap(cutin_nodes_);
        cutin_remaining_sec_ = 0.0f;
    }
    if (ui_tree_ && ui_tree_->remove_handle_node) {
        for (uint64_t h : to_remove) (void)ui_tree_->remove_handle_node(h);
    }
}

bool StandalonePartnersExtension::trigger_cutin(std::string_view image_path,
                                                std::string_view caption_utf8,
                                                std::string_view sfx_path,
                                                float duration_sec) {
    if (services_ && services_->audio_play_sfx_file && !sfx_path.empty()) {
        const std::string sfx(sfx_path);
        (void)services_->audio_play_sfx_file(sfx.c_str(), false, 1.0f);
    }
    if (!ui_tree_ || !gameplay_) return false;

    const uint64_t ui_layer = gameplay_->get_ui_layer_handle ? gameplay_->get_ui_layer_handle() : kInvalidNodeHandle;
    const uint64_t scene_h = gameplay_->get_scene_handle ? gameplay_->get_scene_handle() : kInvalidNodeHandle;
    const uint64_t parent = (ui_layer != kInvalidNodeHandle) ? ui_layer : scene_h;
    if (parent == kInvalidNodeHandle) return false;

    clear_cutin_nodes();
    ArkUiVisibleRect vis{0.0f, 0.0f, 1280.0f, 720.0f};
    if (ui_tree_->get_visible_rect) (void)ui_tree_->get_visible_rect(&vis);
    const float cx = vis.origin_x + vis.width * 0.5f;
    const float cy = vis.origin_y + vis.height * 0.52f;
    const float dur = std::clamp(std::isfinite(duration_sec) ? duration_sec : 1.35f, 0.35f, 6.0f);

    std::vector<uint64_t> created;
    if (ui_tree_->create_draw_node && ui_tree_->draw_solid_rect) {
        const uint64_t banner = ui_tree_->create_draw_node("__ark.partner_cutin", parent, 950);
        if (banner != kInvalidNodeHandle) {
            (void)ui_tree_->draw_solid_rect(banner, vis.origin_x, cy - 64.0f, vis.width, 128.0f, 15, 20, 41, 199);
            (void)ui_tree_->draw_solid_rect(banner, vis.origin_x, cy + 60.0f, vis.width, 4.0f, 115, 217, 255, 242);
            (void)ui_tree_->draw_solid_rect(banner, vis.origin_x, cy - 64.0f, vis.width, 4.0f, 115, 217, 255, 242);
            created.push_back(banner);
            if (ui_tree_->fx_fade) (void)ui_tree_->fx_fade(banner, 255, 0, dur, kEaseOutCubic);
        }
    }

    if (!image_path.empty() && ui_tree_->create_sprite_handle && ui_tree_->set_handle_position) {
        const std::string img(image_path);
        const uint64_t spr = ui_tree_->create_sprite_handle("__ark.partner_cutin", parent, img.c_str(), 951);
        if (spr != kInvalidNodeHandle) {
            (void)ui_tree_->set_handle_position(spr, cx - 240.0f, cy);
            created.push_back(spr);
            if (ui_tree_->fx_move) (void)ui_tree_->fx_move(spr, cx - 160.0f, cy, 0.32f, kEaseOutCubic);
        }
    }

    if (!caption_utf8.empty() && ui_tree_->create_label && ui_tree_->set_handle_position) {
        const std::string cap(caption_utf8);
        constexpr float kBaseScale = 1.0f;
        const uint64_t lbl = ui_tree_->create_label("__ark.partner_cutin", parent, cap.c_str(), kBaseScale, 952);
        if (lbl != kInvalidNodeHandle) {
            if (ui_tree_->set_handle_anchor) (void)ui_tree_->set_handle_anchor(lbl, 0.5f, 0.5f);
            const float max_w = std::max(240.0f, vis.width * 0.52f);
            if (ui_tree_->raw_node_of && ui_tree_->inspect_node && ui_tree_->set_handle_scale) {
                if (void* raw = ui_tree_->raw_node_of(lbl)) {
                    ArkUiNodeInfo info{};
                    if (ui_tree_->inspect_node(raw, &info) && info.width > 1.0f) {
                        const float rendered_w = info.width * kBaseScale;
                        if (rendered_w > max_w) {
                            const float s = kBaseScale * (max_w / rendered_w);
                            (void)ui_tree_->set_handle_scale(lbl, s, s);
                        }
                    }
                }
            }
            (void)ui_tree_->set_handle_position(lbl, cx + vis.width * 0.14f, cy);
            created.push_back(lbl);
            if (ui_tree_->fx_fade) (void)ui_tree_->fx_fade(lbl, 255, 0, dur, kEaseInCubic);
        }
    }

    {
        std::lock_guard lock(cutin_mutex_);
        cutin_nodes_ = std::move(created);
        cutin_remaining_sec_ = dur;
    }
    return true;
}

void StandalonePartnersExtension::unregister_mod(std::string_view mod_id) {
    if (mod_id.empty()) return;
    std::vector<CustomSkillSpec> removed_skills;
    bool display_affected = false;
    {
        std::lock_guard lock(mutex_);
        for (auto it = overrides_.begin(); it != overrides_.end();) {
            if (it->second.owner_mod_id == mod_id) {
                if (sdk_.bound() && sdk_.vfs() && sdk_.vfs()->unmount_scoped) {
                    const std::string owner = "partner_ov:" + it->second.owner_mod_id + ":" + std::to_string(it->first);
                    sdk_.vfs()->unmount_scoped(sdk_.ctx(), owner.c_str());
                }
                display_affected = true;
                it = overrides_.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = custom_partners_.begin(); it != custom_partners_.end();) {
            if (it->second.owner_mod_id == mod_id) {
                if (selected_custom_partner_ == it->first) {
                    selected_custom_partner_.clear();
                    display_affected = true;
                }
                it = custom_partners_.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = skills_.begin(); it != skills_.end();) {
            if (it->second.owner_mod_id == mod_id) {
                if (active_skill_id_ == it->first) active_skill_id_.clear();
                removed_skills.push_back(std::move(it->second));
                it = skills_.erase(it);
            } else {
                ++it;
            }
        }
    }
    if (!display_affected) {
        std::lock_guard lock(display_mutex_);
        if (patched_display_owner_mod_ == mod_id) display_affected = true;
    }
    if (display_affected) (void)restore_native_display();
    for (const auto& sk : removed_skills) release_skill_lua_callbacks(sk);
}

PartnerServiceStatus StandalonePartnersExtension::status() const {
    std::lock_guard lock(mutex_);
    PartnerServiceStatus st;
    st.background_char_hooked = false;
    st.ability_vtable_hooked = ability_vtable_hooked_;
    st.hooked_ability_subclasses = hooked_ability_subclasses_;
    st.visual_overrides_count = static_cast<uint32_t>(overrides_.size());
    st.custom_partners_count = static_cast<uint32_t>(custom_partners_.size());
    st.custom_skills_count = static_cast<uint32_t>(skills_.size());
    st.selected_custom_partner = selected_custom_partner_;
    st.active_skill_id = active_skill_id_;
    return st;
}

} // namespace ark_partners_ext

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

    auto inst = std::make_unique<ark_partners_ext::StandalonePartnersExtension>();
    ark_partners_ext::g_ext.store(inst.get(), std::memory_order_release);
    if (!inst->init(ctx, host)) {
        ark_partners_ext::g_ext.store(nullptr, std::memory_order_release);
        return false;
    }
    ark_partners_ext::g_owned_ext = std::move(inst);
    *out_meta = &ark_partners_ext::kMetadata;
    return true;
}

ARK_SDK_PLUGIN_EXPORT void ark_mod_shutdown(void) {
    auto inst = std::move(ark_partners_ext::g_owned_ext);
    ark_partners_ext::g_ext.store(nullptr, std::memory_order_release);
    if (inst) {
        inst->shutdown();
    }
}
