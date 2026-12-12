#include "storage_service/settings_registry.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <unordered_set>

#include "ark/core/fs_utf8.hpp"
#include "ark/core/manifest.hpp"
#include "ark/core/signature_resolver.hpp"
#include "cocos312/node_abi.hpp"
#include "data/atomic_document_store.hpp"

namespace ark::runtime {

namespace {

// Binary-verified signature of SettingsLayerTabContent::create:
// takes a single 64-bit pointer `const cocos2d::Vector<SettingsLayerV2Widget*>*` in X0.
using SettingsTabCreateFn = void* (*)(const void* widgets_vec);

struct SettingsHookState {
    std::atomic<SettingsRegistry*> instance{nullptr};
    std::atomic<void* const*> next_tab_create{nullptr};
    std::atomic<int32_t> tab_counter{0};
};

SettingsHookState& settings_hook_state() {
    static SettingsHookState s;
    return s;
}

int& settings_tab_hook_bypass_depth() noexcept {
    static thread_local int depth = 0;
    return depth;
}

void* hooked_settings_tab_create(const void* widgets_vec) {
    auto& st = settings_hook_state();
    void* tab_node = nullptr;
    if (auto next = core::load_chained_next<SettingsTabCreateFn>(st.next_tab_create)) {
        tab_node = next(widgets_vec);
    }
    if (settings_tab_hook_bypass_depth() == 0) {
        if (auto* reg = st.instance.load(std::memory_order_acquire); reg && tab_node) {
            const int32_t idx = st.tab_counter.fetch_add(1, std::memory_order_relaxed) % 3;
            reg->notify_tab_created(tab_node, idx);
        }
    }
    return tab_node;
}

bool is_persisted_text_control(SettingControlType t) noexcept {
    return t == SettingControlType::TextInput || t == SettingControlType::FilePicker;
}

bool is_readable_text_control(SettingControlType t) noexcept {
    return t == SettingControlType::TextInput ||
           t == SettingControlType::TextDisplay ||
           t == SettingControlType::FilePicker;
}

bool is_actionable_control(SettingControlType t) noexcept {
    return t == SettingControlType::ActionButton ||
           t == SettingControlType::TextInput ||
           t == SettingControlType::Submenu ||
           t == SettingControlType::FilePicker;
}

} // namespace

ScopedSettingsTabHookBypass::ScopedSettingsTabHookBypass() noexcept { ++settings_tab_hook_bypass_depth(); }
ScopedSettingsTabHookBypass::~ScopedSettingsTabHookBypass() noexcept { --settings_tab_hook_bypass_depth(); }

/* ==================== Unified DomainStore Implementation ==================== */

float SettingsRegistry::normalize_slider_value(const SettingItemSpec& spec, float raw) noexcept {
    float v = std::clamp(raw, spec.min_value, spec.max_value);
    if (spec.step > 0.0f && std::isfinite(spec.step)) {
        const float steps = std::round((v - spec.min_value) / spec.step);
        v = std::clamp(spec.min_value + steps * spec.step, spec.min_value, spec.max_value);
    }
    if (spec.is_integer) {
        v = std::clamp(std::round(v), spec.min_value, spec.max_value);
    }
    return v;
}

std::string SettingsRegistry::DomainStore::persist_key(std::string_view mod_id, std::string_view item_id) const {
    if (!scoped_by_mod) return std::string(item_id);
    std::string k;
    k.reserve(mod_id.size() + 1 + item_id.size());
    k.append(mod_id);
    k.push_back('|');
    k.append(item_id);
    return k;
}

std::vector<SettingsRegistry::StoredItem>::iterator
SettingsRegistry::DomainStore::find_item(std::string_view mod_id, std::string_view item_id) {
    return std::find_if(items.begin(), items.end(), [&](const StoredItem& s) {
        return (!scoped_by_mod || s.spec.owner_mod_id == mod_id) && s.spec.id == item_id;
    });
}

std::vector<SettingsRegistry::StoredItem>::const_iterator
SettingsRegistry::DomainStore::find_item(std::string_view mod_id, std::string_view item_id) const {
    return std::find_if(items.begin(), items.end(), [&](const StoredItem& s) {
        return (!scoped_by_mod || s.spec.owner_mod_id == mod_id) && s.spec.id == item_id;
    });
}

bool SettingsRegistry::DomainStore::register_category(SettingCategorySpec category) {
    if (category.id.empty() || category.label.empty()) return false;
    if (scoped_by_mod && category.owner_mod_id.empty()) return false;
    category.target = scoped_by_mod ? SettingTarget::ModConfig : SettingTarget::NativeSettings;

    for (auto& c : categories) {
        if ((!scoped_by_mod || c.owner_mod_id == category.owner_mod_id) && c.id == category.id) {
            c.label = std::move(category.label);
            c.order = category.order;
            return true;
        }
    }
    categories.push_back(std::move(category));
    std::stable_sort(categories.begin(), categories.end(),
                     [scoped = scoped_by_mod](const SettingCategorySpec& a, const SettingCategorySpec& b) {
                         if (scoped && a.owner_mod_id != b.owner_mod_id) return a.owner_mod_id < b.owner_mod_id;
                         return a.order < b.order;
                     });
    return true;
}

bool SettingsRegistry::DomainStore::register_item(SettingItemSpec spec) {
    if (spec.id.empty() || spec.title.empty()) return false;
    if (scoped_by_mod) {
        if (spec.owner_mod_id.empty()) return false;
        if (spec.category.empty()) spec.category = "general";
        spec.target = SettingTarget::ModConfig;
    } else {
        if (spec.category.empty()) return false;
        spec.target = SettingTarget::NativeSettings;
    }

    if (spec.type == SettingControlType::Toggle && spec.options.empty()) {
        spec.options = {"Off", "On"};
    }
    if (!std::isfinite(spec.min_value)) spec.min_value = 0.0f;
    if (!std::isfinite(spec.max_value)) spec.max_value = 1.0f;
    if (spec.min_value > spec.max_value) std::swap(spec.min_value, spec.max_value);
    if (!std::isfinite(spec.default_float)) spec.default_float = spec.min_value;
    if (!std::isfinite(spec.step) || spec.step < 0.0f) spec.step = 0.0f;

    bool cat_exists = false;
    for (const auto& c : categories) {
        if ((!scoped_by_mod || c.owner_mod_id == spec.owner_mod_id) && c.id == spec.category) {
            cat_exists = true;
            break;
        }
    }
    if (!cat_exists) {
        const std::string label =
            (scoped_by_mod && spec.category == "general") ? std::string("常规") : spec.category;
        categories.push_back(SettingCategorySpec{
            spec.category, label, 100,
            scoped_by_mod ? SettingTarget::ModConfig : SettingTarget::NativeSettings,
            scoped_by_mod ? spec.owner_mod_id : std::string{}});
        if (scoped_by_mod) {
            std::stable_sort(categories.begin(), categories.end(),
                             [](const SettingCategorySpec& a, const SettingCategorySpec& b) {
                                 if (a.owner_mod_id != b.owner_mod_id) return a.owner_mod_id < b.owner_mod_id;
                                 return a.order < b.order;
                             });
        }
    }

    const int32_t max_idx = std::max<int32_t>(0, static_cast<int32_t>(spec.options.size()) - 1);
    const std::string pkey = persist_key(spec.owner_mod_id, spec.id);

    StoredItem item;
    item.cur_option = std::clamp(spec.default_option, 0, max_idx);
    item.cur_float = normalize_slider_value(spec, spec.default_float);
    item.cur_text = spec.default_text;

    if (spec.type == SettingControlType::Toggle) {
        if (auto pit = persisted_options.find(pkey); pit != persisted_options.end()) {
            item.cur_option = std::clamp(pit->second, 0, max_idx);
        }
    } else if (spec.type == SettingControlType::Slider) {
        if (auto pit = persisted_floats.find(pkey);
            pit != persisted_floats.end() && std::isfinite(pit->second)) {
            item.cur_float = normalize_slider_value(spec, pit->second);
        }
    } else if (is_persisted_text_control(spec.type)) {
        if (auto pit = persisted_texts.find(pkey); pit != persisted_texts.end()) {
            item.cur_text = pit->second;
        }
    }
    item.spec = std::move(spec);

    if (auto existing = find_item(item.spec.owner_mod_id, item.spec.id); existing != items.end()) {
        // Preserve live/persisted current values on re-registration (clamped to updated bounds)
        item.cur_option = std::clamp(existing->cur_option, 0, max_idx);
        item.cur_float = normalize_slider_value(item.spec, existing->cur_float);
        if (is_persisted_text_control(item.spec.type)) {
            item.cur_text = existing->cur_text;
        }
        // Keep declarative marker if an imperative call attaches callbacks to a declarative setting
        if (existing->spec.declarative && !item.spec.declarative) {
            item.spec.declarative = true;
        }
        *existing = std::move(item);
        return true;
    }
    items.push_back(std::move(item));
    return true;
}

bool SettingsRegistry::DomainStore::update_item(SettingItemSpec spec) {
    if (spec.id.empty() || (scoped_by_mod && spec.owner_mod_id.empty())) return false;
    auto it = find_item(spec.owner_mod_id, spec.id);
    if (it == items.end()) return false;
    if (!spec.title.empty()) it->spec.title = std::move(spec.title);
    if (!spec.description.empty() || spec.type == SettingControlType::TextDisplay ||
        spec.type == SettingControlType::Header) {
        it->spec.description = std::move(spec.description);
    }
    if (!spec.category.empty()) it->spec.category = std::move(spec.category);
    if (!spec.options.empty()) {
        it->spec.options = std::move(spec.options);
        const int32_t max_idx = std::max<int32_t>(0, static_cast<int32_t>(it->spec.options.size()) - 1);
        it->cur_option = std::clamp(it->cur_option, 0, max_idx);
    }
    if (!spec.default_text.empty() || it->spec.type == SettingControlType::TextDisplay) {
        it->spec.default_text = spec.default_text;
        it->cur_text = std::move(spec.default_text);
    }
    if (!spec.hint.empty()) it->spec.hint = std::move(spec.hint);
    if (!spec.submenu_id.empty()) it->spec.submenu_id = std::move(spec.submenu_id);
    if (!spec.target_submenu_id.empty()) it->spec.target_submenu_id = std::move(spec.target_submenu_id);
    if (spec.on_option_changed) it->spec.on_option_changed = std::move(spec.on_option_changed);
    if (spec.on_float_changed) it->spec.on_float_changed = std::move(spec.on_float_changed);
    if (spec.on_action) it->spec.on_action = std::move(spec.on_action);
    if (spec.on_text_changed) it->spec.on_text_changed = std::move(spec.on_text_changed);
    return true;
}

void SettingsRegistry::DomainStore::apply_persisted_option(const std::string& pkey, int32_t val) {
    persisted_options[pkey] = val;
    for (auto& item : items) {
        if (persist_key(item.spec.owner_mod_id, item.spec.id) == pkey &&
            item.spec.type == SettingControlType::Toggle) {
            const int32_t max_idx = std::max<int32_t>(0, static_cast<int32_t>(item.spec.options.size()) - 1);
            item.cur_option = std::clamp(val, 0, max_idx);
            break;
        }
    }
}

void SettingsRegistry::DomainStore::apply_persisted_float(const std::string& pkey, float val) {
    if (!std::isfinite(val)) return;
    persisted_floats[pkey] = val;
    for (auto& item : items) {
        if (persist_key(item.spec.owner_mod_id, item.spec.id) == pkey &&
            item.spec.type == SettingControlType::Slider) {
            item.cur_float = normalize_slider_value(item.spec, val);
            break;
        }
    }
}

void SettingsRegistry::DomainStore::apply_persisted_text(const std::string& pkey, const std::string& val) {
    persisted_texts[pkey] = val;
    for (auto& item : items) {
        if (persist_key(item.spec.owner_mod_id, item.spec.id) == pkey &&
            is_persisted_text_control(item.spec.type)) {
            item.cur_text = val;
            break;
        }
    }
}

/* ==================== SettingsRegistry Public API ==================== */

SettingsRegistry::SettingsRegistry() {
    global_store_.categories = {
        {"gameplay", "Gameplay", 10, SettingTarget::NativeSettings, {}},
        {"features", "Features", 20, SettingTarget::NativeSettings, {}},
        {"custom",   "Custom",   30, SettingTarget::NativeSettings, {}},
        {"audio",    "Audio",    40, SettingTarget::NativeSettings, {}},
        {"visual",   "Visual",   50, SettingTarget::NativeSettings, {}},
    };
}

bool SettingsRegistry::register_category(SettingCategorySpec category) {
    std::lock_guard lock(mutex_);
    return global_store_.register_category(std::move(category));
}

bool SettingsRegistry::register_item(SettingItemSpec spec) {
    std::lock_guard lock(mutex_);
    return global_store_.register_item(std::move(spec));
}

bool SettingsRegistry::update_item(SettingItemSpec spec) {
    std::lock_guard lock(mutex_);
    return global_store_.update_item(std::move(spec));
}

bool SettingsRegistry::unregister_item(std::string_view item_id) {
    if (item_id.empty()) return false;
    std::lock_guard lock(mutex_);
    const size_t before = global_store_.items.size();
    std::erase_if(global_store_.items, [&](const StoredItem& s) { return s.spec.id == item_id; });
    return global_store_.items.size() != before;
}

size_t SettingsRegistry::clear_items(std::string_view owner_mod_id,
                                     std::string_view category,
                                     std::string_view submenu_id) {
    std::lock_guard lock(mutex_);
    const size_t before = global_store_.items.size();
    std::erase_if(global_store_.items, [&](const StoredItem& s) {
        if (!owner_mod_id.empty() && s.spec.owner_mod_id != owner_mod_id) return false;
        if (!category.empty() && s.spec.category != category) return false;
        if (!submenu_id.empty() && s.spec.submenu_id != submenu_id) return false;
        return true;
    });
    return before - global_store_.items.size();
}

void SettingsRegistry::unregister_callback_owner(std::string_view callback_owner_id) {
    if (callback_owner_id.empty()) return;
    std::lock_guard lock(mutex_);
    std::erase_if(global_store_.items, [&](const StoredItem& s) {
        return s.spec.callback_owner_id == callback_owner_id;
    });
}

void SettingsRegistry::unregister_mod(std::string_view mod_id) {
    std::lock_guard lock(mutex_);
    std::erase_if(global_store_.items, [&](const StoredItem& s) { return s.spec.owner_mod_id == mod_id; });
    std::erase_if(global_store_.change_subs, [&](const ChangeSub& s) { return s.owner_mod_id == mod_id; });
    std::erase_if(mod_store_.change_subs, [&](const ChangeSub& s) { return s.owner_mod_id == mod_id; });

    // Remove imperative mod items, while preserving declarative mod.json settings (with runtime
    // callbacks detached) so disabled mods remain pre-configurable in ark.mod_manager.
    std::unordered_set<std::string> retained_cats;
    std::erase_if(mod_store_.items, [&](StoredItem& s) {
        if (s.spec.owner_mod_id != mod_id) return false;
        if (s.spec.declarative) {
            s.spec.on_option_changed = nullptr;
            s.spec.on_float_changed = nullptr;
            s.spec.on_action = nullptr;
            s.spec.on_text_changed = nullptr;
            retained_cats.insert(s.spec.category);
            return false;
        }
        return true;
    });
    std::erase_if(mod_store_.categories, [&](const SettingCategorySpec& c) {
        return c.owner_mod_id == mod_id && !retained_cats.contains(c.id);
    });
}

size_t SettingsRegistry::sync_declarative_mod_settings(const core::ModManifest& manifest) {
    if (manifest.id.empty()) return 0;
    std::lock_guard lock(mutex_);
    std::unordered_set<std::string> active_keys;
    active_keys.reserve(manifest.settings.size());
    for (const auto& ds : manifest.settings) {
        active_keys.insert(ds.key);
    }

    // Remove declarative items that are no longer declared in mod.json
    std::erase_if(mod_store_.items, [&](const StoredItem& s) {
        return s.spec.owner_mod_id == manifest.id && s.spec.declarative && !active_keys.contains(s.spec.id);
    });

    size_t count = 0;
    for (const auto& ds : manifest.settings) {
        SettingItemSpec spec{};
        spec.id = ds.key;
        spec.owner_mod_id = manifest.id;
        spec.category = ds.category.empty() ? std::string("general") : ds.category;
        spec.title = ds.title.empty() ? ds.key : ds.title;
        spec.description = ds.description;
        spec.submenu_id = ds.submenu_id;
        spec.hint = ds.hint;
        spec.file_mime = ds.file_mime.empty() ? std::string("*/*") : ds.file_mime;
        spec.target = SettingTarget::ModConfig;
        spec.requires_restart = ds.requires_restart;
        spec.declarative = true;
        spec.order = ds.order;

        switch (ds.type) {
            case core::DeclarativeSettingType::Bool:
                spec.type = SettingControlType::Toggle;
                spec.options = ds.options.empty() ? std::vector<std::string>{"Off", "On"} : ds.options;
                spec.default_option = ds.default_bool ? 1 : 0;
                break;
            case core::DeclarativeSettingType::Enum:
                spec.type = SettingControlType::Toggle;
                spec.options = ds.options;
                spec.default_option = ds.default_option;
                break;
            case core::DeclarativeSettingType::Int:
                spec.type = SettingControlType::Slider;
                spec.is_integer = true;
                spec.min_value = static_cast<float>(ds.min_value);
                spec.max_value = static_cast<float>(ds.max_value);
                spec.default_float = static_cast<float>(ds.default_int);
                spec.step = static_cast<float>(ds.step >= 1.0 ? ds.step : 1.0);
                break;
            case core::DeclarativeSettingType::Float:
                spec.type = SettingControlType::Slider;
                spec.is_integer = false;
                spec.min_value = static_cast<float>(ds.min_value);
                spec.max_value = static_cast<float>(ds.max_value);
                spec.default_float = static_cast<float>(ds.default_float);
                spec.step = static_cast<float>(ds.step);
                break;
            case core::DeclarativeSettingType::String:
                spec.type = SettingControlType::TextInput;
                spec.default_text = ds.default_string;
                break;
            case core::DeclarativeSettingType::File:
                spec.type = SettingControlType::FilePicker;
                spec.default_text = ds.default_string;
                break;
            case core::DeclarativeSettingType::Header:
                spec.type = SettingControlType::Header;
                break;
        }
        if (mod_store_.register_item(std::move(spec))) {
            ++count;
        }
    }

    // Prune empty categories left over from removed declarative settings
    std::unordered_set<std::string> used_cats;
    for (const auto& it : mod_store_.items) {
        if (it.spec.owner_mod_id == manifest.id) used_cats.insert(it.spec.category);
    }
    std::erase_if(mod_store_.categories, [&](const SettingCategorySpec& c) {
        return c.owner_mod_id == manifest.id && !used_cats.contains(c.id);
    });
    return count;
}

void SettingsRegistry::clear_declarative_mod_settings(std::string_view mod_id) {
    if (mod_id.empty()) return;
    std::lock_guard lock(mutex_);
    std::erase_if(mod_store_.items, [&](const StoredItem& s) {
        return s.spec.owner_mod_id == mod_id && s.spec.declarative;
    });
    std::unordered_set<std::string> used_cats;
    for (const auto& it : mod_store_.items) {
        if (it.spec.owner_mod_id == mod_id) used_cats.insert(it.spec.category);
    }
    std::erase_if(mod_store_.categories, [&](const SettingCategorySpec& c) {
        return c.owner_mod_id == mod_id && !used_cats.contains(c.id);
    });
}

std::vector<SettingCategorySpec> SettingsRegistry::categories() const {
    std::lock_guard lock(mutex_);
    return global_store_.categories;
}

std::vector<SettingItemSpec> SettingsRegistry::items_in_category(std::string_view category_id) const {
    std::lock_guard lock(mutex_);
    std::vector<SettingItemSpec> out;
    for (const auto& it : global_store_.items) {
        if (it.spec.category == category_id) out.push_back(it.spec);
    }
    return out;
}

std::vector<SettingItemSnapshot> SettingsRegistry::all_item_snapshots(std::string_view category_filter) const {
    std::lock_guard lock(mutex_);
    std::vector<SettingItemSnapshot> out;
    for (const auto& it : global_store_.items) {
        if (category_filter.empty() || it.spec.category == category_filter) {
            out.push_back(SettingItemSnapshot{it.spec, it.cur_option, it.cur_float, it.cur_text});
        }
    }
    return out;
}

std::vector<SettingItemSnapshot> SettingsRegistry::all_item_snapshots_in_submenu(
    std::string_view category_filter, std::string_view submenu_id) const {
    std::lock_guard lock(mutex_);
    std::vector<SettingItemSnapshot> out;
    for (const auto& it : global_store_.items) {
        if (it.spec.submenu_id == submenu_id &&
            (category_filter.empty() || it.spec.category == category_filter)) {
            out.push_back(SettingItemSnapshot{it.spec, it.cur_option, it.cur_float, it.cur_text});
        }
    }
    return out;
}

uint64_t SettingsRegistry::add_change_listener(std::string mod_id,
                                               std::string item_id,
                                               SettingChangeListener listener) {
    if (!listener) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t id = next_change_sub_id_++;
    global_store_.change_subs.push_back(ChangeSub{id, std::move(mod_id), std::move(item_id), std::move(listener)});
    return id;
}

void SettingsRegistry::remove_change_listener(uint64_t id) {
    std::lock_guard lock(mutex_);
    std::erase_if(global_store_.change_subs, [&](const ChangeSub& s) { return s.id == id; });
    std::erase_if(mod_store_.change_subs, [&](const ChangeSub& s) { return s.id == id; });
}

void SettingsRegistry::set_persistence_path(std::string path) {
    std::lock_guard lock(mutex_);
    persistence_path_ = std::move(path);
}

void SettingsRegistry::set_writes_paused(bool paused) {
    std::lock_guard lock(mutex_);
    writes_paused_.store(paused, std::memory_order_release);
}

bool SettingsRegistry::writes_paused() const {
    return writes_paused_.load(std::memory_order_acquire);
}

bool SettingsRegistry::save_persisted() const {
    std::string path;
    {
        std::lock_guard lock(mutex_);
        path = persistence_path_;
    }
    if (path.empty()) return true;
    return save_to_file(path);
}

bool SettingsRegistry::reload_from_disk() {
    std::string path;
    {
        std::lock_guard lock(mutex_);
        path = persistence_path_;
        if (path.empty()) return false;
        auto reset_store = [](DomainStore& st) {
            st.persisted_options.clear();
            st.persisted_floats.clear();
            st.persisted_texts.clear();
            for (auto& item : st.items) {
                const int32_t max_idx = std::max<int32_t>(0, static_cast<int32_t>(item.spec.options.size()) - 1);
                item.cur_option = std::clamp(item.spec.default_option, 0, max_idx);
                item.cur_float = normalize_slider_value(item.spec, item.spec.default_float);
                item.cur_text = item.spec.default_text;
            }
        };
        reset_store(global_store_);
        reset_store(mod_store_);
    }
    return load_from_file(path);
}

bool SettingsRegistry::set_option(std::string_view item_id, int32_t option_index) {
    std::function<void(int32_t)> cb;
    std::vector<SettingChangeListener> listeners;
    std::string persist_path;
    int32_t clamped = 0;
    float cur_f = 0.0f;
    {
        std::lock_guard lock(mutex_);
        if (writes_paused_.load(std::memory_order_acquire)) return false;
        auto it = global_store_.find_item({}, item_id);
        if (it == global_store_.items.end() || it->spec.type != SettingControlType::Toggle) return false;
        const int32_t max_idx = std::max<int32_t>(0, static_cast<int32_t>(it->spec.options.size()) - 1);
        clamped = std::clamp(option_index, 0, max_idx);
        it->cur_option = clamped;
        global_store_.persisted_options[it->spec.id] = clamped;
        cur_f = it->cur_float;
        cb = it->spec.on_option_changed;
        persist_path = persistence_path_;
        for (const auto& sub : global_store_.change_subs) {
            if (sub.cb && (sub.item_id.empty() || sub.item_id == item_id)) {
                listeners.push_back(sub.cb);
            }
        }
    }
    if (!persist_path.empty()) save_to_file(persist_path);
    if (cb) cb(clamped);
    for (const auto& l : listeners) l(item_id, clamped, cur_f);
    return true;
}

std::optional<int32_t> SettingsRegistry::get_option(std::string_view item_id) const {
    std::lock_guard lock(mutex_);
    auto it = global_store_.find_item({}, item_id);
    if (it == global_store_.items.end() || it->spec.type != SettingControlType::Toggle) return std::nullopt;
    return it->cur_option;
}

bool SettingsRegistry::set_float(std::string_view item_id, float value) {
    if (!std::isfinite(value)) return false;
    std::function<void(float)> cb;
    std::vector<SettingChangeListener> listeners;
    std::string persist_path;
    float clamped = value;
    int32_t cur_opt = 0;
    {
        std::lock_guard lock(mutex_);
        if (writes_paused_.load(std::memory_order_acquire)) return false;
        auto it = global_store_.find_item({}, item_id);
        if (it == global_store_.items.end() || it->spec.type != SettingControlType::Slider) return false;
        clamped = normalize_slider_value(it->spec, value);
        it->cur_float = clamped;
        global_store_.persisted_floats[it->spec.id] = clamped;
        cur_opt = it->cur_option;
        cb = it->spec.on_float_changed;
        persist_path = persistence_path_;
        for (const auto& sub : global_store_.change_subs) {
            if (sub.cb && (sub.item_id.empty() || sub.item_id == item_id)) {
                listeners.push_back(sub.cb);
            }
        }
    }
    if (!persist_path.empty()) save_to_file(persist_path);
    if (cb) cb(clamped);
    for (const auto& l : listeners) l(item_id, cur_opt, clamped);
    return true;
}

std::optional<float> SettingsRegistry::get_float(std::string_view item_id) const {
    std::lock_guard lock(mutex_);
    auto it = global_store_.find_item({}, item_id);
    if (it == global_store_.items.end() || it->spec.type != SettingControlType::Slider) return std::nullopt;
    return it->cur_float;
}

bool SettingsRegistry::set_text(std::string_view item_id, std::string_view value) {
    std::function<void(const std::string&)> cb;
    std::vector<SettingChangeListener> listeners;
    std::string persist_path;
    std::string val_copy(value);
    int32_t cur_opt = 0;
    float cur_f = 0.0f;
    {
        std::lock_guard lock(mutex_);
        if (writes_paused_.load(std::memory_order_acquire)) return false;
        auto it = global_store_.find_item({}, item_id);
        if (it == global_store_.items.end() || !is_readable_text_control(it->spec.type)) return false;
        it->cur_text = val_copy;
        if (is_persisted_text_control(it->spec.type)) {
            global_store_.persisted_texts[it->spec.id] = val_copy;
            persist_path = persistence_path_;
        }
        cur_opt = it->cur_option;
        cur_f = it->cur_float;
        cb = it->spec.on_text_changed;
        for (const auto& sub : global_store_.change_subs) {
            if (sub.cb && (sub.item_id.empty() || sub.item_id == item_id)) {
                listeners.push_back(sub.cb);
            }
        }
    }
    if (!persist_path.empty()) save_to_file(persist_path);
    if (cb) cb(val_copy);
    for (const auto& l : listeners) l(item_id, cur_opt, cur_f);
    return true;
}

std::optional<std::string> SettingsRegistry::get_text(std::string_view item_id) const {
    std::lock_guard lock(mutex_);
    auto it = global_store_.find_item({}, item_id);
    if (it == global_store_.items.end() || !is_readable_text_control(it->spec.type)) return std::nullopt;
    return it->cur_text;
}

bool SettingsRegistry::trigger_action(std::string_view item_id) {
    std::function<void()> cb;
    {
        std::lock_guard lock(mutex_);
        auto it = global_store_.find_item({}, item_id);
        if (it == global_store_.items.end() || !is_actionable_control(it->spec.type)) return false;
        cb = it->spec.on_action;
    }
    if (cb) cb();
    return true;
}

bool SettingsRegistry::register_mod_category(std::string mod_id, SettingCategorySpec category) {
    if (mod_id.empty()) return false;
    category.owner_mod_id = std::move(mod_id);
    std::lock_guard lock(mutex_);
    return mod_store_.register_category(std::move(category));
}

bool SettingsRegistry::register_mod_item(SettingItemSpec spec) {
    std::lock_guard lock(mutex_);
    return mod_store_.register_item(std::move(spec));
}

bool SettingsRegistry::update_mod_item(SettingItemSpec spec) {
    std::lock_guard lock(mutex_);
    return mod_store_.update_item(std::move(spec));
}

bool SettingsRegistry::remove_mod_item(std::string_view mod_id, std::string_view item_id) {
    if (mod_id.empty() || item_id.empty()) return false;
    std::lock_guard lock(mutex_);
    const size_t before = mod_store_.items.size();
    std::erase_if(mod_store_.items, [&](const StoredItem& s) {
        return s.spec.owner_mod_id == mod_id && s.spec.id == item_id;
    });
    return mod_store_.items.size() != before;
}

size_t SettingsRegistry::clear_mod_items(std::string_view mod_id,
                                         std::string_view category,
                                         std::string_view submenu_id) {
    if (mod_id.empty()) return 0;
    std::lock_guard lock(mutex_);
    const size_t before = mod_store_.items.size();
    std::erase_if(mod_store_.items, [&](const StoredItem& s) {
        if (s.spec.owner_mod_id != mod_id) return false;
        if (!category.empty() && s.spec.category != category) return false;
        if (!submenu_id.empty() && s.spec.submenu_id != submenu_id) return false;
        return true;
    });
    return before - mod_store_.items.size();
}

bool SettingsRegistry::has_mod_config(std::string_view mod_id) const {
    if (mod_id.empty()) return false;
    std::lock_guard lock(mutex_);
    return std::any_of(mod_store_.items.begin(), mod_store_.items.end(),
                       [&](const StoredItem& s) { return s.spec.owner_mod_id == mod_id; });
}

std::vector<SettingCategorySpec> SettingsRegistry::mod_categories(std::string_view mod_id) const {
    std::lock_guard lock(mutex_);
    std::vector<SettingCategorySpec> out;
    for (const auto& c : mod_store_.categories) {
        if (c.owner_mod_id == mod_id) out.push_back(c);
    }
    return out;
}

std::vector<SettingItemSnapshot> SettingsRegistry::mod_item_snapshots(
    std::string_view mod_id, std::string_view category_filter) const {
    std::lock_guard lock(mutex_);
    std::vector<SettingItemSnapshot> out;
    for (const auto& it : mod_store_.items) {
        if (it.spec.owner_mod_id == mod_id &&
            (category_filter.empty() || it.spec.category == category_filter)) {
            out.push_back(SettingItemSnapshot{it.spec, it.cur_option, it.cur_float, it.cur_text});
        }
    }
    return out;
}

std::vector<SettingItemSnapshot> SettingsRegistry::mod_item_snapshots_in_submenu(
    std::string_view mod_id, std::string_view category_filter, std::string_view submenu_id) const {
    std::lock_guard lock(mutex_);
    std::vector<SettingItemSnapshot> out;
    for (const auto& it : mod_store_.items) {
        if (it.spec.owner_mod_id == mod_id &&
            it.spec.submenu_id == submenu_id &&
            (category_filter.empty() || it.spec.category == category_filter)) {
            out.push_back(SettingItemSnapshot{it.spec, it.cur_option, it.cur_float, it.cur_text});
        }
    }
    return out;
}

uint64_t SettingsRegistry::add_mod_change_listener(std::string mod_id,
                                                   std::string item_id,
                                                   SettingChangeListener listener) {
    if (mod_id.empty() || !listener) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t id = next_change_sub_id_++;
    mod_store_.change_subs.push_back(ChangeSub{id, std::move(mod_id), std::move(item_id), std::move(listener)});
    return id;
}

bool SettingsRegistry::set_mod_option(std::string_view mod_id, std::string_view item_id, int32_t option_index) {
    std::function<void(int32_t)> cb;
    std::vector<SettingChangeListener> listeners;
    std::string persist_path;
    int32_t clamped = 0;
    float cur_f = 0.0f;
    {
        std::lock_guard lock(mutex_);
        if (writes_paused_.load(std::memory_order_acquire)) return false;
        auto it = mod_store_.find_item(mod_id, item_id);
        if (it == mod_store_.items.end() || it->spec.type != SettingControlType::Toggle) return false;
        const int32_t max_idx = std::max<int32_t>(0, static_cast<int32_t>(it->spec.options.size()) - 1);
        clamped = std::clamp(option_index, 0, max_idx);
        it->cur_option = clamped;
        mod_store_.persisted_options[mod_store_.persist_key(it->spec.owner_mod_id, it->spec.id)] = clamped;
        cur_f = it->cur_float;
        cb = it->spec.on_option_changed;
        persist_path = persistence_path_;
        for (const auto& sub : mod_store_.change_subs) {
            if (sub.cb && sub.owner_mod_id == mod_id && (sub.item_id.empty() || sub.item_id == item_id)) {
                listeners.push_back(sub.cb);
            }
        }
    }
    if (!persist_path.empty()) save_to_file(persist_path);
    if (cb) cb(clamped);
    for (const auto& l : listeners) l(item_id, clamped, cur_f);
    return true;
}

std::optional<int32_t> SettingsRegistry::get_mod_option(std::string_view mod_id, std::string_view item_id) const {
    std::lock_guard lock(mutex_);
    auto it = mod_store_.find_item(mod_id, item_id);
    if (it == mod_store_.items.end() || it->spec.type != SettingControlType::Toggle) return std::nullopt;
    return it->cur_option;
}

bool SettingsRegistry::set_mod_float(std::string_view mod_id, std::string_view item_id, float value) {
    if (!std::isfinite(value)) return false;
    std::function<void(float)> cb;
    std::vector<SettingChangeListener> listeners;
    std::string persist_path;
    float clamped = value;
    int32_t cur_opt = 0;
    {
        std::lock_guard lock(mutex_);
        if (writes_paused_.load(std::memory_order_acquire)) return false;
        auto it = mod_store_.find_item(mod_id, item_id);
        if (it == mod_store_.items.end() || it->spec.type != SettingControlType::Slider) return false;
        clamped = normalize_slider_value(it->spec, value);
        it->cur_float = clamped;
        mod_store_.persisted_floats[mod_store_.persist_key(it->spec.owner_mod_id, it->spec.id)] = clamped;
        cur_opt = it->cur_option;
        cb = it->spec.on_float_changed;
        persist_path = persistence_path_;
        for (const auto& sub : mod_store_.change_subs) {
            if (sub.cb && sub.owner_mod_id == mod_id && (sub.item_id.empty() || sub.item_id == item_id)) {
                listeners.push_back(sub.cb);
            }
        }
    }
    if (!persist_path.empty()) save_to_file(persist_path);
    if (cb) cb(clamped);
    for (const auto& l : listeners) l(item_id, cur_opt, clamped);
    return true;
}

std::optional<float> SettingsRegistry::get_mod_float(std::string_view mod_id, std::string_view item_id) const {
    std::lock_guard lock(mutex_);
    auto it = mod_store_.find_item(mod_id, item_id);
    if (it == mod_store_.items.end() || it->spec.type != SettingControlType::Slider) return std::nullopt;
    return it->cur_float;
}

bool SettingsRegistry::set_mod_text(std::string_view mod_id, std::string_view item_id, std::string_view value) {
    std::function<void(const std::string&)> cb;
    std::vector<SettingChangeListener> listeners;
    std::string persist_path;
    std::string val_copy(value);
    int32_t cur_opt = 0;
    float cur_f = 0.0f;
    {
        std::lock_guard lock(mutex_);
        if (writes_paused_.load(std::memory_order_acquire)) return false;
        auto it = mod_store_.find_item(mod_id, item_id);
        if (it == mod_store_.items.end() || !is_readable_text_control(it->spec.type)) return false;
        it->cur_text = val_copy;
        if (is_persisted_text_control(it->spec.type)) {
            mod_store_.persisted_texts[mod_store_.persist_key(it->spec.owner_mod_id, it->spec.id)] = val_copy;
            persist_path = persistence_path_;
        }
        cur_opt = it->cur_option;
        cur_f = it->cur_float;
        cb = it->spec.on_text_changed;
        for (const auto& sub : mod_store_.change_subs) {
            if (sub.cb && sub.owner_mod_id == mod_id && (sub.item_id.empty() || sub.item_id == item_id)) {
                listeners.push_back(sub.cb);
            }
        }
    }
    if (!persist_path.empty()) save_to_file(persist_path);
    if (cb) cb(val_copy);
    for (const auto& l : listeners) l(item_id, cur_opt, cur_f);
    return true;
}

std::optional<std::string> SettingsRegistry::get_mod_text(std::string_view mod_id, std::string_view item_id) const {
    std::lock_guard lock(mutex_);
    auto it = mod_store_.find_item(mod_id, item_id);
    if (it == mod_store_.items.end() || !is_readable_text_control(it->spec.type)) return std::nullopt;
    return it->cur_text;
}

bool SettingsRegistry::trigger_mod_action(std::string_view mod_id, std::string_view item_id) {
    std::function<void()> cb;
    {
        std::lock_guard lock(mutex_);
        auto it = mod_store_.find_item(mod_id, item_id);
        if (it == mod_store_.items.end() || !is_actionable_control(it->spec.type)) return false;
        cb = it->spec.on_action;
    }
    if (cb) cb();
    return true;
}

size_t SettingsRegistry::mod_item_count(std::string_view mod_id) const {
    std::lock_guard lock(mutex_);
    size_t n = 0;
    for (const auto& it : mod_store_.items) {
        if (it.spec.owner_mod_id == mod_id) ++n;
    }
    return n;
}

bool SettingsRegistry::save_to_file(std::string_view path) const {
    if (path.empty() || writes_paused_.load(std::memory_order_acquire)) return false;
    core::json::JsonObject root;
    {
        std::lock_guard lock(mutex_);
        auto merge_store = [](const DomainStore& st,
                              std::unordered_map<std::string, int32_t>& opts,
                              std::unordered_map<std::string, float>& flts,
                              std::unordered_map<std::string, std::string>& txts) {
            opts = st.persisted_options;
            flts = st.persisted_floats;
            txts = st.persisted_texts;
            for (const auto& item : st.items) {
                const std::string pkey = st.persist_key(item.spec.owner_mod_id, item.spec.id);
                if (item.spec.type == SettingControlType::Toggle) {
                    opts[pkey] = item.cur_option;
                } else if (item.spec.type == SettingControlType::Slider) {
                    flts[pkey] = item.cur_float;
                } else if (is_persisted_text_control(item.spec.type)) {
                    txts[pkey] = item.cur_text;
                }
            }
        };

        std::unordered_map<std::string, int32_t> merged_opts, merged_mod_opts;
        std::unordered_map<std::string, float> merged_floats, merged_mod_floats;
        std::unordered_map<std::string, std::string> merged_texts, merged_mod_texts;
        merge_store(global_store_, merged_opts, merged_floats, merged_texts);
        merge_store(mod_store_, merged_mod_opts, merged_mod_floats, merged_mod_texts);

        auto pack_ints = [](const std::unordered_map<std::string, int32_t>& m) {
            std::vector<std::pair<std::string, int32_t>> sorted(m.begin(), m.end());
            std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
            core::json::JsonObject obj;
            obj.reserve(sorted.size());
            for (const auto& [k, v] : sorted) obj.emplace_back(k, core::json::JsonVal{static_cast<double>(v)});
            return core::json::JsonVal{std::move(obj)};
        };
        auto pack_floats = [](const std::unordered_map<std::string, float>& m) {
            std::vector<std::pair<std::string, float>> sorted(m.begin(), m.end());
            std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
            core::json::JsonObject obj;
            obj.reserve(sorted.size());
            for (const auto& [k, v] : sorted) {
                if (std::isfinite(v)) obj.emplace_back(k, core::json::JsonVal{static_cast<double>(v)});
            }
            return core::json::JsonVal{std::move(obj)};
        };
        auto pack_strings = [](const std::unordered_map<std::string, std::string>& m) {
            std::vector<std::pair<std::string, std::string>> sorted(m.begin(), m.end());
            std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
            core::json::JsonObject obj;
            obj.reserve(sorted.size());
            for (const auto& [k, v] : sorted) obj.emplace_back(k, core::json::JsonVal{v});
            return core::json::JsonVal{std::move(obj)};
        };

        root.emplace_back("options", pack_ints(merged_opts));
        root.emplace_back("floats", pack_floats(merged_floats));
        root.emplace_back("texts", pack_strings(merged_texts));
        root.emplace_back("mod_options", pack_ints(merged_mod_opts));
        root.emplace_back("mod_floats", pack_floats(merged_mod_floats));
        root.emplace_back("mod_texts", pack_strings(merged_mod_texts));
    }

    return data::save_versioned_document(
        core::path_from_utf8(path), "settings", /*schema_version=*/1,
        core::json::JsonVal{std::move(root)});
}

bool SettingsRegistry::load_from_file(std::string_view path) {
    if (path.empty()) return false;
    const auto doc = data::load_versioned_document(
        core::path_from_utf8(path), "settings", /*current_schema_version=*/1);
    if (doc.ok() && doc.payload.is_obj()) {
        std::lock_guard lock(mutex_);
        auto load_domain = [&](DomainStore& st, const char* o_key, const char* f_key, const char* t_key) {
            if (const auto* o = doc.payload.find(o_key); o && o->is_obj()) {
                for (const auto& [k, v] : *o->as_obj()) {
                    if (v.is_num()) st.apply_persisted_option(k, static_cast<int32_t>(v.as_int()));
                }
            }
            if (const auto* f = doc.payload.find(f_key); f && f->is_obj()) {
                for (const auto& [k, v] : *f->as_obj()) {
                    if (v.is_num()) st.apply_persisted_float(k, static_cast<float>(v.as_num()));
                }
            }
            if (const auto* t = doc.payload.find(t_key); t && t->is_obj()) {
                for (const auto& [k, v] : *t->as_obj()) {
                    if (v.is_str()) st.apply_persisted_text(k, v.as_str());
                }
            }
        };
        load_domain(global_store_, "options", "floats", "texts");
        load_domain(mod_store_, "mod_options", "mod_floats", "mod_texts");
        return true;
    }
    if (doc.status != data::DocumentLoadStatus::LegacyFormat) return false;

    // Seamless read fallback for legacy `I:/F:/MI:/MF:` line format
    std::ifstream ifs(core::path_from_utf8(path), std::ios::binary);
    if (!ifs) return false;
    std::lock_guard lock(mutex_);
    std::string line;
    while (std::getline(ifs, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.size() >= 5 && line[0] == 'M' && (line[1] == 'I' || line[1] == 'F') && line[2] == ':') {
            const size_t eq = line.find('=', 3);
            if (eq == std::string::npos) continue;
            const std::string pkey = line.substr(3, eq - 3);
            const std::string val = line.substr(eq + 1);
            if (line[1] == 'I') {
                mod_store_.apply_persisted_option(pkey, static_cast<int32_t>(std::atoi(val.c_str())));
            } else {
                mod_store_.apply_persisted_float(pkey, static_cast<float>(std::atof(val.c_str())));
            }
            continue;
        }
        if (line.size() < 4 || line[1] != ':') continue;
        const size_t eq = line.find('=', 2);
        if (eq == std::string::npos) continue;
        const char kind = line[0];
        const std::string key = line.substr(2, eq - 2);
        const std::string val = line.substr(eq + 1);
        if (kind == 'I') {
            global_store_.apply_persisted_option(key, static_cast<int32_t>(std::atoi(val.c_str())));
        } else if (kind == 'F') {
            global_store_.apply_persisted_float(key, static_cast<float>(std::atof(val.c_str())));
        }
    }
    return true;
}

size_t SettingsRegistry::item_count() const {
    std::lock_guard lock(mutex_);
    return global_store_.items.size();
}

SettingsSignatureStatus SettingsRegistry::verify_host_signatures(const core::IBinaryImage& image) const {
    core::SignatureResolver sig(image);
    SettingsSignatureStatus st{};
    st.tab_content_create_ok = sig.verify_entry(bindings::CocosFactorySignatures::kSettingsTabContent).has_value();
    st.create_row_ok         = sig.verify_entry(bindings::CocosFactorySignatures::kSettingsRowFactory).has_value();
    return st;
}

bool SettingsRegistry::install_inline_hooks(const core::IBinaryImage& /*image*/,
                                            core::NativeHookRegistry& registry,
                                            core::ILogger* logger) {
    if (inline_installed_) return true;
    if (!registry.is_inline_hooking_available()) return false;

    auto& st = settings_hook_state();
    st.instance.store(this, std::memory_order_release);

    ArkHookResult res{};
    if (!registry.hook_inline_verified("ark:settings_registry",
                                       bindings::CocosFactorySignatures::kSettingsTabContent,
                                       reinterpret_cast<void*>(&hooked_settings_tab_create),
                                       100, &res)) {
        st.instance.store(nullptr, std::memory_order_release);
        if (logger) {
            logger->log(ARK_LOG_WARN, "SettingsRegistry",
                        "Signature mismatch or hook error on SettingsLayerTabContent::create; chained hook skipped");
        }
        return false;
    }

    st.next_tab_create.store(res.next_fn_slot, std::memory_order_release);
    registry_ = &registry;
    registry_hook_handle_ = res.handle;
    inline_installed_ = true;
    if (logger) {
        logger->log(ARK_LOG_INFO, "SettingsRegistry",
                    "Installed chained SettingsLayerTabContent::create hook");
    }
    return true;
}

void SettingsRegistry::uninstall_inline_hooks() {
    if (!inline_installed_) return;
    if (registry_ && registry_hook_handle_ != 0) {
        registry_->unhook(registry_hook_handle_, "ark:settings_registry");
    }
    registry_hook_handle_ = 0;
    registry_ = nullptr;
    inline_installed_ = false;
    auto& st = settings_hook_state();
    st.next_tab_create.store(nullptr, std::memory_order_release);
    st.instance.store(nullptr, std::memory_order_release);
}

void SettingsRegistry::set_tab_created_listener(SettingsTabCreatedListener listener) {
    std::lock_guard lock(mutex_);
    tab_listener_ = std::move(listener);
}

void SettingsRegistry::notify_tab_created(void* tab_content_node, int32_t tab_index) {
    SettingsTabCreatedListener cb;
    {
        std::lock_guard lock(mutex_);
        cb = tab_listener_;
    }
    if (cb) cb(tab_content_node, tab_index);
}

} // namespace ark::runtime
