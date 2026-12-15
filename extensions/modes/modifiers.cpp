/**
 * Standalone Extended Modes Extension — Modifier Registry, Conflict Resolution & Settings.
 */

#include "modes_engine.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <sstream>
#include <unordered_set>

namespace ark_modes_ext {

void StandaloneModesExtension::seed_builtin_modifiers() {
    auto add = [&](std::string id,
                   std::string name,
                   std::string desc,
                   ArkModifierCategory cat,
                   std::string conflict_group,
                   std::unordered_map<std::string, std::string> cfg = {}) {
        ModifierState st;
        st.spec.id = std::move(id);
        st.spec.owner_mod_id = "ark";
        st.spec.name = std::move(name);
        st.spec.description = std::move(desc);
        st.spec.category = cat;
        st.spec.affects_gameplay = true;
        st.spec.builtin = true;
        st.spec.conflict_group = std::move(conflict_group);
        st.spec.default_config = cfg;
        st.config = std::move(cfg);
        st.enabled = false;
        modifiers_.insert_or_assign(st.spec.id, std::move(st));
    };

    add("ark:sudden_plus", "Sudden+", "Hides approaching notes near the far lane horizon",
        ARK_MOD_CAT_VISUAL, "visibility", {{"ratio", "0.40"}});
    add("ark:hidden_plus", "Hidden+", "Fades approaching notes before reaching the judgement line",
        ARK_MOD_CAT_VISUAL, "visibility", {{"ratio", "0.35"}});
    add("ark:mirror", "Mirror", "Mirrors ground lanes and sky X coordinates",
        ARK_MOD_CAT_CHART, "lane_layout");
    add("ark:sky_flip", "Sky Flip", "Flips ground notes to sky and inverts arc heights",
        ARK_MOD_CAT_CHART, "");
    add("ark:random_lanes", "Random", "Permutes ground lane columns deterministically per chart",
        ARK_MOD_CAT_CHART, "lane_layout");
    add("ark:s_random", "S-Random", "Randomizes per-note lanes while avoiding jack collisions",
        ARK_MOD_CAT_CHART, "lane_layout");
    add("ark:autoplay", "Autoplay", "Offline deterministic bot play (always latches NOT SAVED)",
        ARK_MOD_CAT_ASSIST, "", {{"target_delta_ms", "0"}});
    add("ark:strict_timing", "Strict Timing", "Tightens Pure/Far/Lost timing windows for accuracy training",
        ARK_MOD_CAT_TIMING, "timing_window", {{"pure_ms", "35"}, {"far_ms", "75"}, {"lost_ms", "100"}});
}

namespace {
struct BuiltinUiItem {
    const char* mod_id;
    const char* item_id;
    const char* title;
    const char* desc;
};
constexpr BuiltinUiItem kItems[] = {
    {"ark:sudden_plus", "builtin_sudden_plus", "Sudden+ 上隐", "隐藏远端下落音符（需离线沙盒，与 Hidden+ 互斥）。"},
    {"ark:hidden_plus", "builtin_hidden_plus", "Hidden+ 下隐", "音符接近判定线前渐隐（需离线沙盒，与 Sudden+ 互斥）。"},
    {"ark:mirror", "builtin_mirror", "Mirror 左右镜像", "左右镜像翻转地面轨道（1↔4, 2↔3）、天空 X 坐标与蓝红蛇色（需离线沙盒）。"},
    {"ark:sky_flip", "builtin_sky_flip", "Sky Flip 天地翻转", "将地面音符翻转为天空音符并上下反转蛇轨高度（需离线沙盒）。"},
    {"ark:random_lanes", "builtin_random_lanes", "Random 随机轨", "按曲目确定性随机重排地面四轨（需离线沙盒）。"},
    {"ark:s_random", "builtin_s_random", "S-Random 逐键随机", "逐音符随机分轨并避免连续纵连冲突（需离线沙盒）。"},
    {"ark:autoplay", "builtin_autoplay", "Autoplay 自动演示", "离线确定性自动游玩，强制锁存 NOT SAVED（需离线沙盒）。"},
    {"ark:strict_timing", "builtin_strict_timing", "Strict Timing 严判", "收紧 Pure/Far/Lost 判定窗口用于准度训练（需离线沙盒）。"},
};
} // namespace

void StandaloneModesExtension::restore_builtin_modifiers() {
    if (!services_ || sandbox_mode() != ARK_SANDBOX_OFFLINE) return;
    {
        // Prevent partial restore of earlier items from overwriting storage/settings for later items.
        const bool was_syncing = syncing_mod_settings_.exchange(true, std::memory_order_acq_rel);
        struct Guard {
            std::atomic<bool>& flag;
            bool prev;
            ~Guard() { flag.store(prev, std::memory_order_release); }
        } guard{syncing_mod_settings_, was_syncing};
        for (const auto& item : kItems) {
            // Stored flags include conflict resolution and "disable all". Older
            // installations may only have the toggle restored from settings.cfg.
            bool enabled = false;
            const bool stored = services_->storage_get_bool &&
                services_->storage_get_bool(kCallbackOwnerId, item.item_id, &enabled);
            if (!stored && ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, settings_mod_get_option) &&
                services_->settings_mod_get_option) {
                int32_t option = 0;
                enabled = services_->settings_mod_get_option(kCallbackOwnerId, item.item_id, &option) && option != 0;
            }
            if (enabled && !is_modifier_enabled(item.mod_id)) {
                (void)set_modifier_enabled(item.mod_id, true, true);
            }
        }
    }
    sync_builtin_toggle_settings();
}

void StandaloneModesExtension::sync_builtin_toggle_settings() {
    if (!services_ ||
        !ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, settings_mod_set_option) ||
        !services_->settings_mod_set_option) {
        return;
    }
    if (syncing_mod_settings_.exchange(true, std::memory_order_acq_rel)) return;
    struct Guard {
        std::atomic<bool>& flag;
        ~Guard() { flag.store(false, std::memory_order_release); }
    } guard{syncing_mod_settings_};
    for (const auto& item : kItems) {
        const int32_t want = is_modifier_enabled(item.mod_id) ? 1 : 0;
        int32_t cur = -1;
        const bool have_cur =
            ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, settings_mod_get_option) &&
            services_->settings_mod_get_option &&
            services_->settings_mod_get_option(kCallbackOwnerId, item.item_id, &cur);
        if (!have_cur || cur != want) {
            (void)services_->settings_mod_set_option(kCallbackOwnerId, item.item_id, want);
        }
    }
}

void StandaloneModesExtension::register_mod_settings() {
    if (!services_ || !ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, settings_mod_register_category) ||
        !services_->settings_mod_register_category || !services_->settings_mod_register_toggle ||
        !services_->settings_mod_register_action) {
        return;
    }
    services_->settings_mod_register_category(kCallbackOwnerId, "modifiers", "内置玩法修改器", 10);

    static const char* kToggleOpts[2] = {"关闭", "开启"};

    builtin_setting_bindings_.clear();
    for (const auto& it : kItems) {
        bool saved = false;
        if (services_->storage_get_bool) {
            (void)services_->storage_get_bool(kCallbackOwnerId, it.item_id, &saved);
        }
        auto binding = std::make_unique<SettingToggleBinding>();
        binding->self = this;
        binding->modifier_id = it.mod_id;
        SettingToggleBinding* raw = binding.get();
        builtin_setting_bindings_.push_back(std::move(binding));

        services_->settings_mod_register_toggle(
            kCallbackOwnerId, it.item_id, "modifiers", it.title, it.desc,
            kToggleOpts, 2, saved ? 1 : 0, nullptr,
            [](int32_t opt, void* ud) {
                auto* b = static_cast<SettingToggleBinding*>(ud);
                if (!b || !b->self) return;
                if (b->self->syncing_mod_settings_.load(std::memory_order_acquire)) return;
                const auto res = b->self->set_modifier_enabled(b->modifier_id, opt != 0, true);
                if (res.ok && b->self->services_ && b->self->services_->storage_set_bool) {
                    for (const auto& item : kItems) {
                        (void)b->self->services_->storage_set_bool(
                            kCallbackOwnerId, item.item_id, b->self->is_modifier_enabled(item.mod_id));
                    }
                    if (b->self->services_->storage_save) {
                        (void)b->self->services_->storage_save(kCallbackOwnerId);
                    }
                }
                if (!res.ok || !res.disabled_conflicts.empty() || !res.disabled_dependents.empty()) {
                    b->self->sync_builtin_toggle_settings();
                }
                if (b->self->platform_ && b->self->platform_->show_toast) {
                    if (!res.ok) {
                        const std::string msg = res.error.empty() ? "切换失败（需先切至离线沙盒）" : res.error;
                        b->self->platform_->show_toast(msg.c_str(), 1);
                    } else if (!res.disabled_conflicts.empty()) {
                        b->self->platform_->show_toast("已启用并自动关闭互斥修改器", 0);
                    }
                }
            },
            raw);
    }

    if (ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, settings_mod_register_slider) &&
        services_->settings_mod_register_slider) {
        float saved_ratio = 0.40f;
        const bool has_stored_ratio = [&]() {
            if (const auto s = storage_get_str(kCallbackOwnerId, "visibility_ratio")) {
                saved_ratio = std::clamp(parse_finite_float(*s, 0.40f), 0.15f, 0.80f);
                (void)set_modifier_config("ark:sudden_plus", "ratio", format_aff_float(saved_ratio));
                (void)set_modifier_config("ark:hidden_plus", "ratio", format_aff_float(saved_ratio));
                return true;
            }
            return false;
        }();
        services_->settings_mod_register_slider(
            kCallbackOwnerId, "visibility_ratio", "modifiers", "遮罩范围比例 (上隐/下隐)",
            "调整 Sudden+（上隐）与 Hidden+（下隐）的轨道遮挡比例（0.15 - 0.80）。",
            0.15f, 0.80f, saved_ratio, nullptr,
            [](float v, void* ud) {
                auto* self = static_cast<StandaloneModesExtension*>(ud);
                if (!self) return;
                const float clamped = std::clamp(v, 0.15f, 0.80f);
                const std::string s = format_aff_float(clamped);
                (void)self->set_modifier_config("ark:sudden_plus", "ratio", s);
                (void)self->set_modifier_config("ark:hidden_plus", "ratio", s);
                if (self->services_ && self->services_->storage_set_string) {
                    (void)self->services_->storage_set_string(kCallbackOwnerId, "visibility_ratio", s.c_str());
                    if (self->services_->storage_save) {
                        (void)self->services_->storage_save(kCallbackOwnerId);
                    }
                }
            },
            this);
        if (!has_stored_ratio &&
            ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, settings_mod_get_float) &&
            services_->settings_mod_get_float) {
            float persisted_ratio = 0.0f;
            if (services_->settings_mod_get_float(kCallbackOwnerId, "visibility_ratio", &persisted_ratio) &&
                std::isfinite(persisted_ratio)) {
                const float clamped = std::clamp(persisted_ratio, 0.15f, 0.80f);
                const std::string s = format_aff_float(clamped);
                (void)set_modifier_config("ark:sudden_plus", "ratio", s);
                (void)set_modifier_config("ark:hidden_plus", "ratio", s);
            }
        }
    }

    services_->settings_mod_register_action(
        kCallbackOwnerId, "view_active_mods", "modifiers", "查看当前生效修改器",
        "显示当前处于启用状态的玩法修改器与沙盒状态。",
        "查看", nullptr,
        [](void* ud) {
            auto* self = static_cast<StandaloneModesExtension*>(ud);
            if (!self || !self->platform_ || !self->platform_->show_alert) return;
            const auto active = self->active_modifier_ids();
            std::ostringstream oss;
            oss << "当前沙盒模式: "
                << (self->sandbox_mode() == ARK_SANDBOX_OFFLINE ? "离线沙盒" : "标准模式") << "\n"
                << "已生效修改器 (" << active.size() << "): ";
            if (active.empty()) {
                oss << "无";
            } else {
                for (size_t i = 0; i < active.size(); ++i) {
                    if (i > 0) oss << ", ";
                    oss << active[i];
                }
            }
            self->platform_->show_alert(kCallbackOwnerId, "修改器状态", oss.str().c_str(), "确定", nullptr, nullptr);
        },
        this);

    services_->settings_mod_register_action(
        kCallbackOwnerId, "reset_all_modifiers", "modifiers", "关闭全部修改器",
        "一键关闭当前所有已启用的内置与扩展玩法修改器。",
        "全部关闭", nullptr,
        [](void* ud) {
            auto* self = static_cast<StandaloneModesExtension*>(ud);
            if (!self) return;
            const auto active = self->active_modifier_ids();
            for (const auto& id : active) {
                (void)self->set_modifier_enabled(id, false, true);
            }
            if (self->services_ && self->services_->storage_set_bool) {
                for (const auto& item : kItems) {
                    (void)self->services_->storage_set_bool(kCallbackOwnerId, item.item_id, false);
                }
                if (self->services_->storage_save) {
                    (void)self->services_->storage_save(kCallbackOwnerId);
                }
            }
            self->sync_builtin_toggle_settings();
            if (self->services_ &&
                ARK_API_HAS_FIELD(self->services_, ArkRuntimeServicesAPI, settings_ui_refresh) &&
                self->services_->settings_ui_refresh) {
                (void)self->services_->settings_ui_refresh();
            }
            if (self->platform_ && self->platform_->show_toast) {
                const std::string msg = "已关闭 " + std::to_string(active.size()) + " 个修改器";
                self->platform_->show_toast(msg.c_str(), 0);
            }
        },
        this);
}

bool StandaloneModesExtension::modifiers_conflict_locked(const ModifierSpec& a, const ModifierSpec& b) const {
    if (a.id == b.id) return false;
    if (!a.conflict_group.empty() && a.conflict_group == b.conflict_group) return true;
    for (const auto& cid : a.conflicts_with) {
        if (cid == b.id) return true;
    }
    for (const auto& cid : b.conflicts_with) {
        if (cid == a.id) return true;
    }
    return false;
}

bool StandaloneModesExtension::register_modifier(ModifierSpec spec, std::string* out_error) {
    if (!is_safe_id(spec.id)) return fail(out_error, "invalid modifier id");
    if (spec.owner_mod_id.empty()) return fail(out_error, "modifier owner_mod_id is required");
    if (!spec.builtin && spec.id.starts_with("ark:")) {
        return fail(out_error, "custom modifier id cannot use reserved 'ark:' namespace");
    }
    if (spec.category != ARK_MOD_CAT_VISUAL) spec.affects_gameplay = true;

    const std::string mid = spec.id;
    const std::string owner = spec.owner_mod_id;
    const std::string mname = spec.name.empty() ? spec.id : spec.name;
    const std::string mdesc = spec.description;
    const bool expose_settings = spec.expose_in_settings;
    const bool affects_gp = spec.affects_gameplay;
    const std::string setting_id = setting_id_for_modifier(mid);

    SettingToggleBinding* binding_ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        if (auto it = modifiers_.find(mid); it != modifiers_.end()) {
            if (it->second.spec.builtin || it->second.spec.owner_mod_id != owner) {
                return fail(out_error, "modifier id already registered");
            }
        }
        ModifierState st;
        st.config = spec.default_config;
        st.spec = std::move(spec);
        st.enabled = false;
        modifiers_.insert_or_assign(mid, std::move(st));
        if (expose_settings) {
            auto binding = std::make_unique<SettingToggleBinding>(SettingToggleBinding{this, mid});
            binding_ptr = binding.get();
            setting_bindings_[setting_id] = std::move(binding);
        }
    }

    if (services_ && services_->registry_register_descriptor) {
        const std::string qid = (mid.find(':') != std::string::npos) ? mid : (owner + ":" + mid);
        const std::string& desc_str = mdesc.empty() ? mname : mdesc;
        ArkRegistryDescriptorSpec desc{};
        desc.base_id = "ark:modifier";
        desc.description = desc_str.c_str();
        desc.access_tier = affects_gp ? kAccessTierOfflineNotSaved : kAccessTierStandard;
        (void)services_->registry_register_descriptor(owner.c_str(), "modifier", qid.c_str(),
                                                      &desc, true, nullptr, 0);
    }

    if (expose_settings && binding_ptr && services_ &&
        services_->settings_register_category && services_->settings_register_toggle) {
        (void)services_->settings_register_category("modifiers", "Modifiers", 130);
        (void)services_->settings_register_toggle(
            kCallbackOwnerId, owner.c_str(), setting_id.c_str(), "modifiers",
            mname.c_str(), mdesc.c_str(), 0,
            &StandaloneModesExtension::on_setting_toggled_cb, binding_ptr);
    }
    return true;
}

bool StandaloneModesExtension::unregister_modifier(std::string_view owner_mod_id, std::string_view modifier_id) {
    bool was_enabled = false;
    std::string reg_id;
    std::string setting_id;
    std::vector<std::string> active_after;
    std::unique_ptr<SettingToggleBinding> removed_binding;
    {
        std::lock_guard lock(mutex_);
        auto it = modifiers_.find(std::string(modifier_id));
        if (it == modifiers_.end() || it->second.spec.builtin) return false;
        if (!owner_mod_id.empty() && it->second.spec.owner_mod_id != owner_mod_id) return false;
        was_enabled = it->second.enabled;
        reg_id = (it->first.find(':') != std::string::npos)
            ? it->first
            : (it->second.spec.owner_mod_id + ":" + it->first);
        setting_id = setting_id_for_modifier(it->first);
        if (auto sit = setting_bindings_.find(setting_id); sit != setting_bindings_.end()) {
            removed_binding = std::move(sit->second);
            setting_bindings_.erase(sit);
        }
        modifiers_.erase(it);

        for (auto& [_, st] : modifiers_) {
            if (!st.enabled) continue;
            for (const auto& req : st.spec.requires_ids) {
                if (req == modifier_id) {
                    st.enabled = false;
                    was_enabled = true;
                    break;
                }
            }
        }
        if (was_enabled) {
            for (const auto& [id, st] : modifiers_) {
                if (st.enabled) active_after.push_back(id);
            }
            std::sort(active_after.begin(), active_after.end());
        }
    }

    if (removed_binding && services_ && services_->settings_unregister_item) {
        (void)services_->settings_unregister_item(setting_id.c_str());
    }
    if (services_ && services_->registry_unregister_descriptor && !reg_id.empty()) {
        const std::string owner_str(owner_mod_id);
        (void)services_->registry_unregister_descriptor("modifier", reg_id.c_str(), owner_str.c_str());
    }
    if (was_enabled) notify_modifiers_changed(active_after);
    return true;
}

std::vector<ModifierState> StandaloneModesExtension::list_modifiers(
    std::optional<ArkModifierCategory> filter) const {
    std::lock_guard lock(mutex_);
    std::vector<ModifierState> out;
    for (const auto& [_, st] : modifiers_) {
        if (filter && st.spec.category != *filter) continue;
        out.push_back(st);
    }
    std::sort(out.begin(), out.end(), [](const ModifierState& a, const ModifierState& b) {
        if (a.spec.priority != b.spec.priority) return a.spec.priority < b.spec.priority;
        return a.spec.id < b.spec.id;
    });
    return out;
}

std::optional<ModifierState> StandaloneModesExtension::get_modifier(std::string_view modifier_id) const {
    std::lock_guard lock(mutex_);
    auto it = modifiers_.find(std::string(modifier_id));
    if (it == modifiers_.end()) return std::nullopt;
    return it->second;
}

std::vector<std::string> StandaloneModesExtension::active_modifier_ids() const {
    std::lock_guard lock(mutex_);
    std::vector<std::string> out;
    for (const auto& [id, st] : modifiers_) {
        if (st.enabled) out.push_back(id);
    }
    std::sort(out.begin(), out.end());
    return out;
}

bool StandaloneModesExtension::is_modifier_enabled(std::string_view modifier_id) const {
    std::lock_guard lock(mutex_);
    auto it = modifiers_.find(std::string(modifier_id));
    return it != modifiers_.end() && it->second.enabled;
}

bool StandaloneModesExtension::has_gameplay_affecting_modifiers() const {
    std::lock_guard lock(mutex_);
    for (const auto& [_, st] : modifiers_) {
        if (st.enabled && st.spec.affects_gameplay) return true;
    }
    return false;
}

std::vector<std::string> StandaloneModesExtension::list_conflicts_for(std::string_view modifier_id) const {
    std::lock_guard lock(mutex_);
    std::vector<std::string> out;
    auto it = modifiers_.find(std::string(modifier_id));
    if (it == modifiers_.end()) return out;
    for (const auto& [other_id, other] : modifiers_) {
        if (modifiers_conflict_locked(it->second.spec, other.spec)) out.push_back(other_id);
    }
    std::sort(out.begin(), out.end());
    return out;
}

ModifierToggleResult StandaloneModesExtension::set_modifier_enabled(std::string_view modifier_id,
                                                                    bool enabled,
                                                                    bool replace_conflicts) {
    ModifierToggleResult res;
    std::vector<std::string> active_after;
    std::vector<ModifierState> active_states;
    bool need_reapply_gameplay = false;
    bool need_latch_not_saved = false;

    {
        std::lock_guard lock(mutex_);
        auto it = modifiers_.find(std::string(modifier_id));
        if (it == modifiers_.end()) {
            res.error = "unknown modifier id";
            return res;
        }
        ModifierState& target = it->second;

        if (enabled) {
            if (target.spec.affects_gameplay &&
                sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
                res.error = "offline sandbox required for gameplay-affecting modifier";
                return res;
            }
            for (const auto& req : target.spec.requires_ids) {
                auto rit = modifiers_.find(req);
                if (rit == modifiers_.end() || !rit->second.enabled) {
                    res.error = "missing required active modifier: " + req;
                    return res;
                }
            }
            std::vector<std::string> conflicts;
            for (const auto& [other_id, other] : modifiers_) {
                if (other.enabled && modifiers_conflict_locked(target.spec, other.spec)) {
                    conflicts.push_back(other_id);
                }
            }
            std::sort(conflicts.begin(), conflicts.end());
            if (!conflicts.empty() && !replace_conflicts) {
                res.error = "modifier conflicts with active modifier: " + conflicts.front();
                return res;
            }
            for (const auto& cid : conflicts) {
                modifiers_[cid].enabled = false;
                res.disabled_conflicts.push_back(cid);
            }
            target.enabled = true;
            if (target.spec.affects_gameplay && gameplay_active_) {
                need_latch_not_saved = true;
            }
        } else {
            target.enabled = false;
            bool changed = true;
            while (changed) {
                changed = false;
                for (auto& [other_id, other] : modifiers_) {
                    if (!other.enabled) continue;
                    for (const auto& req : other.spec.requires_ids) {
                        auto rit = modifiers_.find(req);
                        if (rit == modifiers_.end() || !rit->second.enabled) {
                            other.enabled = false;
                            res.disabled_dependents.push_back(other_id);
                            changed = true;
                            break;
                        }
                    }
                }
            }
            std::sort(res.disabled_dependents.begin(), res.disabled_dependents.end());
        }

        for (const auto& [id, st] : modifiers_) {
            if (st.enabled) {
                active_after.push_back(id);
                active_states.push_back(st);
            }
        }
        std::sort(active_after.begin(), active_after.end());
        need_reapply_gameplay = gameplay_active_ && !replay_modifiers_;
        res.ok = true;
    }

    if (need_latch_not_saved && gameplay_ && gameplay_->latch_chart_not_saved) {
        (void)gameplay_->latch_chart_not_saved("modes:modifier");
    }
    sync_chart_compile_modifiers();
    if (need_reapply_gameplay) {
        clear_builtin_gameplay_modifiers();
        apply_builtin_gameplay_modifiers(active_states);
    }
    if (services_ && !syncing_mod_settings_.load(std::memory_order_acquire)) {
        bool is_builtin_item = false;
        for (const auto& item : kItems) {
            if (modifier_id == item.mod_id) {
                is_builtin_item = true;
                break;
            }
        }
        if (is_builtin_item) {
            if (services_->storage_set_bool) {
                for (const auto& item : kItems) {
                    (void)services_->storage_set_bool(kCallbackOwnerId, item.item_id, is_modifier_enabled(item.mod_id));
                }
                if (services_->storage_save) {
                    (void)services_->storage_save(kCallbackOwnerId);
                }
            }
            sync_builtin_toggle_settings();
        }
    }
    notify_modifiers_changed(active_after);
    return res;
}

bool StandaloneModesExtension::set_modifier_config(std::string_view modifier_id,
                                                   std::string_view key,
                                                   std::string_view value,
                                                   std::string* out_error) {
    if (key.empty() || key.size() > 64) return fail(out_error, "invalid modifier config key");
    if (value.size() > 256) return fail(out_error, "modifier config value too long");

    if (key == "ratio" || key == "pure_ms" || key == "far_ms" || key == "lost_ms" ||
        key == "target_delta_ms" || key == "scroll_speed_mul" || key == "score_multiplier") {
        std::string tmp(value);
        char* end = nullptr;
        const float v = std::strtof(tmp.c_str(), &end);
        if (end == tmp.c_str() || !std::isfinite(v)) return fail(out_error, "numeric modifier config must be finite");
        if (key == "ratio" && (v < 0.0f || v > 0.95f)) {
            return fail(out_error, "visibility ratio must be in [0.0, 0.95]");
        }
    }

    bool reapply = false;
    std::vector<ModifierState> active_states;
    {
        std::lock_guard lock(mutex_);
        auto it = modifiers_.find(std::string(modifier_id));
        if (it == modifiers_.end()) return fail(out_error, "unknown modifier id");
        it->second.config[std::string(key)] = std::string(value);
        if (gameplay_active_ && !replay_modifiers_ && it->second.enabled) {
            reapply = true;
            for (const auto& [_, st] : modifiers_) {
                if (st.enabled) active_states.push_back(st);
            }
        }
    }

    if (reapply) {
        clear_builtin_gameplay_modifiers();
        apply_builtin_gameplay_modifiers(active_states);
    }
    return true;
}

std::optional<std::string> StandaloneModesExtension::get_modifier_config(std::string_view modifier_id,
                                                                         std::string_view key) const {
    std::lock_guard lock(mutex_);
    auto it = modifiers_.find(std::string(modifier_id));
    if (it == modifiers_.end()) return std::nullopt;
    auto kit = it->second.config.find(std::string(key));
    if (kit == it->second.config.end()) return std::nullopt;
    return kit->second;
}

bool StandaloneModesExtension::begin_replay_modifiers(const char* const* ids, size_t count,
                                                     const ArkReplayModifierConfig* config, size_t config_count) {
    if ((count && !ids) || (config_count && !config) || count > 64 || config_count > 256 ||
        sandbox_mode() != ARK_SANDBOX_OFFLINE) return false;
    {
        std::lock_guard lock(mutex_);
        if (replay_modifiers_ || (active_run_ && active_run_->active)) return false;
        std::vector<ModifierState> recorded;
        for (size_t i = 0; i < count; ++i) {
            if (!ids[i]) return false;
            const auto it = modifiers_.find(ids[i]);
            if (it == modifiers_.end() || !it->second.spec.builtin) continue;
            if (std::ranges::any_of(recorded, [&](const auto& state) { return state.spec.id == ids[i]; })) continue;
            ModifierState state = it->second;
            state.enabled = true;
            state.config = state.spec.default_config;
            for (size_t j = 0; j < config_count; ++j) {
                const auto& item = config[j];
                if (!item.modifier_id || !item.key || !item.value || state.spec.id != item.modifier_id) continue;
                if (auto setting = state.config.find(item.key); setting != state.config.end()) {
                    setting->second = item.value;
                }
            }
            recorded.push_back(std::move(state));
        }
        replay_modifiers_ = std::move(recorded);
    }
    sync_chart_compile_modifiers();
    return true;
}

void StandaloneModesExtension::end_replay_modifiers() {
    {
        std::lock_guard lock(mutex_);
        if (!replay_modifiers_) return;
        replay_modifiers_.reset();
    }
    clear_builtin_gameplay_modifiers();
    sync_chart_compile_modifiers();
}

bool StandaloneModesExtension::effective_modifier_enabled_locked(std::string_view id) const {
    if (replay_modifiers_) {
        return std::ranges::any_of(*replay_modifiers_, [&](const auto& state) { return state.spec.id == id; });
    }
    const auto it = modifiers_.find(std::string(id));
    return it != modifiers_.end() && it->second.enabled;
}

} // namespace ark_modes_ext
