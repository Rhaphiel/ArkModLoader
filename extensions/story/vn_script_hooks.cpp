/**
 * Standalone Story Extension — Native VNScript VTable Hooks, Parser & Command Interceptors.
 */

#include "story_engine.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstring>
#include <limits>
#include <sstream>
#include <utility>

namespace ark_story_ext {
namespace {

constexpr size_t kMaxVnCmdClasses = 32;

constexpr std::array<const char*, 17> kVnCommandClasses = {
    "VNScriptAuto",
    "VNScriptAutoLegacy",
    "VNScriptHide",
    "VNScriptHideTextBox",
    "VNScriptMove",
    "VNScriptPlay",
    "VNScriptPlayGame",
    "VNScriptSay",
    "VNScriptSayLegacy",
    "VNScriptScale",
    "VNScriptShow",
    "VNScriptStop",
    "VNScriptStopGame",
    "VNScriptUnloadTextures",
    "VNScriptVolume",
    "VNScriptVolumeGame",
    "VNScriptWait",
};

using StorySelectEntryFn = int32_t (*)(void* self, void* story_entry_ptr);
using VnSceneInitFn = void (*)(void* self, void* story_entry_ptr, const void* script_name_str,
                               void* finish_cb, uint8_t flag);
using VnScriptLoadFn = bool (*)(void* self, const void* script_path_str);
using VnCmdExecuteFn = void (*)(void* self, void* vn_scene, void* finish_cb);

struct VnCmdSlotEntry {
    std::atomic<uintptr_t> vtable_addr{0};
    std::atomic<void* const*> next_slot{nullptr};
    std::atomic<VnCmdExecuteFn> orig_fn{nullptr};
    std::atomic<const char*> class_name{nullptr};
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

struct VnCmdNextTable {
    std::array<VnCmdSlotEntry, kMaxVnCmdClasses> entries{};
    std::atomic<size_t> count{0};

    void clear() noexcept {
        const size_t n = count.exchange(0, std::memory_order_acq_rel);
        for (size_t i = 0; i < std::min(n, kMaxVnCmdClasses); ++i) {
            entries[i].vtable_addr.store(0, std::memory_order_relaxed);
            entries[i].next_slot.store(nullptr, std::memory_order_relaxed);
            entries[i].orig_fn.store(nullptr, std::memory_order_relaxed);
            entries[i].class_name.store(nullptr, std::memory_order_relaxed);
        }
    }

    void insert(uintptr_t vtable_addr, void* const* next_slot,
                VnCmdExecuteFn orig, const char* name) noexcept {
        if (!vtable_addr || (!orig && !next_slot)) return;
        const size_t cur = count.load(std::memory_order_acquire);
        for (size_t i = 0; i < std::min(cur, kMaxVnCmdClasses); ++i) {
            if (entries[i].vtable_addr.load(std::memory_order_relaxed) == vtable_addr) {
                entries[i].next_slot.store(next_slot, std::memory_order_release);
                entries[i].orig_fn.store(orig, std::memory_order_release);
                entries[i].class_name.store(name, std::memory_order_release);
                return;
            }
        }
        const size_t idx = count.fetch_add(1, std::memory_order_acq_rel);
        if (idx >= kMaxVnCmdClasses) {
            count.store(kMaxVnCmdClasses, std::memory_order_release);
            return;
        }
        entries[idx].class_name.store(name, std::memory_order_relaxed);
        entries[idx].next_slot.store(next_slot, std::memory_order_release);
        entries[idx].orig_fn.store(orig, std::memory_order_release);
        entries[idx].vtable_addr.store(vtable_addr, std::memory_order_release);
    }

    const VnCmdSlotEntry* find(uintptr_t vtable_addr) const noexcept {
        if (!vtable_addr) return nullptr;
        const size_t n = std::min(count.load(std::memory_order_acquire), kMaxVnCmdClasses);
        for (size_t i = 0; i < n; ++i) {
            if (entries[i].vtable_addr.load(std::memory_order_acquire) == vtable_addr) {
                return &entries[i];
            }
        }
        return nullptr;
    }
};

std::atomic<void* const*> g_next_story_select{nullptr};
std::atomic<void* const*> g_next_vn_init{nullptr};
std::atomic<void* const*> g_next_vn_script_load{nullptr};
VnCmdNextTable g_vn_cmd_table{};

template <typename Fn>
Fn load_chained(const std::atomic<void* const*>& slot_atomic) noexcept {
    void* const* slot = slot_atomic.load(std::memory_order_acquire);
    if (!slot) return nullptr;
    return reinterpret_cast<Fn>(*slot);
}

std::vector<std::string> split_ws(std::string_view sv) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i < sv.size()) {
        while (i < sv.size() && std::isspace(static_cast<unsigned char>(sv[i]))) ++i;
        if (i >= sv.size()) break;
        const size_t start = i;
        while (i < sv.size() && !std::isspace(static_cast<unsigned char>(sv[i]))) ++i;
        out.emplace_back(sv.substr(start, i - start));
    }
    return out;
}

std::vector<std::string> split_char(std::string_view sv, char sep) {
    std::vector<std::string> out;
    size_t pos = 0;
    while (pos <= sv.size()) {
        const size_t next = sv.find(sep, pos);
        if (next == std::string_view::npos) {
            out.push_back(trim_sv(sv.substr(pos)));
            break;
        }
        out.push_back(trim_sv(sv.substr(pos, next - pos)));
        pos = next + 1;
    }
    return out;
}

std::string read_game_string_via_cabi(const StandaloneStoryExtension* ext,
                                      const void* base_ptr,
                                      size_t offset,
                                      size_t max_len = 256) {
    if (!ext || !base_ptr) return {};
    const auto* svc = ext->services();
    if (!svc || !svc->read_game_std_string) return {};
    const void* field = static_cast<const uint8_t*>(base_ptr) + offset;
    std::string buf(max_len + 1, '\0');
    size_t len = 0;
    if (!svc->read_game_std_string(field, buf.data(), buf.size(), &len)) return {};
    buf.resize(std::min(len, max_len));
    return buf;
}

int32_t hooked_story_select_entry(void* self, void* story_entry_ptr) {
    if (auto* owner = active_extension()) {
        const std::string entry_id =
            read_game_string_via_cabi(owner, story_entry_ptr, owner->story_entry_id_offset(), 256);
        owner->on_native_story_entry_selected(entry_id);
    }
    if (auto orig = load_chained<StorySelectEntryFn>(g_next_story_select)) {
        return orig(self, story_entry_ptr);
    }
    return 0;
}

void hooked_vn_scene_init(void* self,
                          void* story_entry_ptr,
                          const void* script_name_str,
                          void* finish_cb,
                          uint8_t flag) {
    if (auto* owner = active_extension()) {
        const std::string entry_id =
            read_game_string_via_cabi(owner, story_entry_ptr, owner->story_entry_id_offset(), 256);
        const std::string script_name = read_game_string_via_cabi(owner, script_name_str, 0, 512);
        owner->on_native_vn_init(entry_id, script_name, self);
    }
    if (auto orig = load_chained<VnSceneInitFn>(g_next_vn_init)) {
        orig(self, story_entry_ptr, script_name_str, finish_cb, flag);
    }
}

bool hooked_vn_script_load(void* self, const void* script_path_str) {
    auto* owner = active_extension();
    const std::string path = owner ? read_game_string_via_cabi(owner, script_path_str, 0, 512) : std::string{};
    std::optional<std::string> override_path;
    if (owner) {
        override_path = owner->resolve_native_vn_script_override(path);
        owner->on_native_vn_script_loaded(override_path ? *override_path : path);
    }
    if (auto orig = load_chained<VnScriptLoadFn>(g_next_vn_script_load)) {
        const auto* svc = owner ? owner->services() : nullptr;
        if (override_path && svc && svc->init_game_std_string && svc->destroy_game_std_string) {
            alignas(8) uint8_t replaced[24]{};
            if (svc->init_game_std_string(replaced, override_path->data(), override_path->size())) {
                const bool ok = orig(self, replaced);
                svc->destroy_game_std_string(replaced);
                return ok;
            }
        }
        return orig(self, script_path_str);
    }
    return true;
}

void hooked_vn_command_execute(void* self, void* vn_scene, void* finish_cb) {
    const uintptr_t vtable_addr = resolve_canonical_vtable(self);
    const VnCmdSlotEntry* slot = g_vn_cmd_table.find(vtable_addr);
    VnCmdExecuteFn orig = nullptr;
    if (slot) {
        orig = load_chained<VnCmdExecuteFn>(slot->next_slot);
        if (!orig) {
            orig = slot->orig_fn.load(std::memory_order_acquire);
        }
    }
    if (!orig) return;
    const char* cls_name = slot->class_name.load(std::memory_order_acquire);

    if (auto* owner = active_extension(); owner && cls_name) {
        NativeVnCommandInvocation inv;
        inv.command_type = cls_name;
        inv.vn_scene_ptr = vn_scene;

        const bool is_say = (inv.command_type == "VNScriptSay" || inv.command_type == "VNScriptSayLegacy");
        const bool is_play_game = (inv.command_type == "VNScriptPlayGame");
        if (is_say && self) {
            inv.text_or_arg = read_game_string_via_cabi(owner, self, owner->vn_say_text_offset(), 4096);
        } else if (is_play_game && self) {
            inv.text_or_arg = read_game_string_via_cabi(owner, self, owner->vn_play_game_song_id_offset(), 256);
        }

        owner->dispatch_native_vn_command(inv);

        const auto* svc = owner->services();
        if (is_say && self && inv.override_text && svc &&
            svc->init_game_std_string && svc->destroy_game_std_string) {
            alignas(8) uint8_t replacement[24]{};
            if (svc->init_game_std_string(replacement, inv.override_text->data(), inv.override_text->size())) {
                auto* field = static_cast<uint8_t*>(self) + owner->vn_say_text_offset();
                alignas(8) uint8_t saved[24]{};
                std::memcpy(saved, field, sizeof(saved));
                std::memcpy(field, replacement, sizeof(replacement));
                orig(self, vn_scene, finish_cb);
                svc->destroy_game_std_string(field);
                std::memcpy(field, saved, sizeof(saved));
                return;
            }
        }
    }

    orig(self, vn_scene, finish_cb);
}

} // namespace

void set_vn_shadow_vtable(const ArkShadowVTableAPI* api) noexcept {
    g_shadow_vtable.store(api, std::memory_order_release);
}

bool StandaloneStoryExtension::install_tier1_vtables() {
    if (installed_) return true;
    const auto* hk = sdk_.hook();
    if (!sdk_.bound() || !hk || !hk->resolve_rtti_class || !hk->hook_vtable_slot ||
        !hk->is_vtable_hooking_available || !hk->is_vtable_hooking_available()) {
        return false;
    }

    size_t ss_expected = 170, ss_slot = 162;
    size_t vn_expected = 163, vn_slot = 162;
    size_t sc_expected = 3, sc_slot = 2;
    if (sdk_.binding() && sdk_.binding()->query_vtable_slot) {
        (void)sdk_.binding()->query_vtable_slot(sdk_.ctx(), "StorySeams.StorySceneExpectedSlots", &ss_expected);
        (void)sdk_.binding()->query_vtable_slot(sdk_.ctx(), "StorySeams.StorySceneOpenEntrySlot", &ss_slot);
        (void)sdk_.binding()->query_vtable_slot(sdk_.ctx(), "StorySeams.VNSceneExpectedSlots", &vn_expected);
        (void)sdk_.binding()->query_vtable_slot(sdk_.ctx(), "StorySeams.VNSceneInitWithScriptSlot", &vn_slot);
        (void)sdk_.binding()->query_vtable_slot(sdk_.ctx(), "StorySeams.VNScriptExpectedSlots", &sc_expected);
        (void)sdk_.binding()->query_vtable_slot(sdk_.ctx(), "StorySeams.VNScriptLoadSlot", &sc_slot);
    }

    size_t hooked = 0;
    ArkRttiClassInfo info{};

    if (hk->resolve_rtti_class(sdk_.ctx(), "StorySceneV2", &info) && info.vtable_addr &&
        info.vfunc_count >= ss_expected && ss_slot < info.vfunc_count) {
        auto** vt = reinterpret_cast<void**>(info.vtable_addr);
        story_select_hook_ = sdk_.hook_vtable(&vt[ss_slot], reinterpret_cast<void*>(&hooked_story_select_entry), 0);
        if (story_select_hook_) {
            g_next_story_select.store(story_select_hook_.next_fn_slot(), std::memory_order_release);
            ++hooked;
        }
    }

    info = {};
    if (hk->resolve_rtti_class(sdk_.ctx(), "VNScene", &info) && info.vtable_addr &&
        info.vfunc_count >= vn_expected && vn_slot < info.vfunc_count) {
        auto** vt = reinterpret_cast<void**>(info.vtable_addr);
        vn_init_hook_ = sdk_.hook_vtable(&vt[vn_slot], reinterpret_cast<void*>(&hooked_vn_scene_init), 0);
        if (vn_init_hook_) {
            g_next_vn_init.store(vn_init_hook_.next_fn_slot(), std::memory_order_release);
            ++hooked;
        }
    }

    info = {};
    if (hk->resolve_rtti_class(sdk_.ctx(), "VNScript", &info) && info.vtable_addr &&
        info.vfunc_count >= sc_expected && sc_slot < info.vfunc_count) {
        auto** vt = reinterpret_cast<void**>(info.vtable_addr);
        vn_script_hook_ = sdk_.hook_vtable(&vt[sc_slot], reinterpret_cast<void*>(&hooked_vn_script_load), 0);
        if (vn_script_hook_) {
            g_next_vn_script_load.store(vn_script_hook_.next_fn_slot(), std::memory_order_release);
            ++hooked;
        }
    }

    installed_ = (hooked > 0);
    if (installed_) {
        log(ARK_LOG_INFO,
            "Installed " + std::to_string(hooked) + " Story/VN VTable hooks via C-ABI");
    }
    return installed_;
}

size_t StandaloneStoryExtension::install_native_vn_commands() {
    if (hooked_vn_cmd_count_ > 0) return hooked_vn_cmd_count_;
    const auto* hk = sdk_.hook();
    const auto* bd = sdk_.binding();
    if (!sdk_.bound() || !hk || !bd || !bd->has_verified_binding_profile || !bd->has_verified_binding_profile() ||
        !hk->is_vtable_hooking_available || !hk->is_vtable_hooking_available() ||
        !hk->resolve_rtti_class || !hk->is_rtti_derived_from || !hk->hook_vtable_slot) {
        return 0;
    }

    size_t expected_slots = 3;
    size_t execute_slot = 2;
    if (bd->query_vtable_slot) {
        (void)bd->query_vtable_slot(sdk_.ctx(), "StoryVnCommandSeams.VnCommandExpectedSlots", &expected_slots);
        (void)bd->query_vtable_slot(sdk_.ctx(), "StoryVnCommandSeams.VnCommandExecuteSlot", &execute_slot);
    }

    size_t hooked = 0;
    for (const char* cls_name : kVnCommandClasses) {
        ArkRttiClassInfo info{};
        if (!hk->resolve_rtti_class(sdk_.ctx(), cls_name, &info) || !info.vtable_addr ||
            info.vfunc_count != expected_slots || execute_slot >= info.vfunc_count ||
            !hk->is_rtti_derived_from(sdk_.ctx(), cls_name, "VNScriptElement")) {
            continue;
        }
        auto** vt = reinterpret_cast<void**>(info.vtable_addr);
        void** slot_addr = &vt[execute_slot];
        auto reg = sdk_.hook_vtable(slot_addr, reinterpret_cast<void*>(&hooked_vn_command_execute), 100);
        if (reg) {
            g_vn_cmd_table.insert(info.vtable_addr,
                                  reg.next_fn_slot(),
                                  reinterpret_cast<VnCmdExecuteFn>(reg.original_fn()),
                                  cls_name);
            vn_cmd_hooks_.push_back(std::move(reg));
            ++hooked;
        }
    }

    hooked_vn_cmd_count_ = static_cast<uint32_t>(hooked);
    if (hooked > 0) {
        log(ARK_LOG_INFO,
            "Hooked " + std::to_string(hooked) + "/17 native VNScript* command classes via C-ABI");
    }
    return hooked;
}

void StandaloneStoryExtension::uninstall_hooks() {
    story_select_hook_.reset();
    vn_init_hook_.reset();
    vn_script_hook_.reset();
    vn_cmd_hooks_.clear();
    hooked_vn_cmd_count_ = 0;
    g_vn_cmd_table.clear();
    g_next_story_select.store(nullptr, std::memory_order_release);
    g_next_vn_init.store(nullptr, std::memory_order_release);
    g_next_vn_script_load.store(nullptr, std::memory_order_release);
    g_shadow_vtable.store(nullptr, std::memory_order_release);
    installed_ = false;
}

std::vector<StorySegment> StandaloneStoryExtension::parse_vn_script(std::string_view script_text) {
    std::vector<StorySegment> segments;
    std::string cur_bg;
    std::string cur_bgm;
    std::string cur_chara;
    std::string cur_speaker;
    std::vector<StoryChoiceSpec> pending_choices;

    std::istringstream iss{std::string(script_text)};
    std::string raw_line;
    while (std::getline(iss, raw_line)) {
        const std::string line = trim_sv(raw_line);
        if (line.empty() || line.starts_with("#") || line.starts_with("//")) continue;

        if (line[0] == '@') {
            const auto tokens = split_ws(std::string_view(line).substr(1));
            if (tokens.empty()) continue;
            const std::string& cmd = tokens[0];
            const std::string rest = (line.size() > 1 + cmd.size())
                                         ? trim_sv(std::string_view(line).substr(1 + cmd.size()))
                                         : std::string{};
            if (cmd == "bg") {
                cur_bg = rest;
            } else if (cmd == "bgm") {
                cur_bgm = rest;
            } else if (cmd == "chara") {
                cur_chara = rest;
            } else if (cmd == "speaker") {
                cur_speaker = rest;
            } else if (cmd == "choice") {
                const auto parts = split_char(rest, '|');
                if (parts.size() >= 2) {
                    StoryChoiceSpec ch;
                    ch.id = parts[0];
                    ch.label = parts[1];
                    if (parts.size() >= 3 && !parts[2].empty()) {
                        if (parts[2].starts_with("song:")) {
                            const auto sp = split_char(std::string_view(parts[2]).substr(5), ':');
                            if (!sp.empty()) ch.launch_song_id = sp[0];
                            if (sp.size() >= 2) {
                                if (auto parsed = parse_story_index(sp[1])) ch.launch_difficulty = *parsed;
                            }
                        } else {
                            if (auto parsed = parse_story_index(parts[2])) ch.next_segment_index = *parsed;
                        }
                    }
                    if (!segments.empty()) {
                        segments.back().choices.push_back(std::move(ch));
                    } else {
                        pending_choices.push_back(std::move(ch));
                    }
                }
            } else {
                StorySegment seg;
                seg.index = static_cast<int32_t>(segments.size());
                seg.speaker = cur_speaker;
                seg.background = cur_bg;
                seg.bgm = cur_bgm;
                seg.character_sprite = cur_chara;
                seg.command = cmd;
                for (size_t i = 1; i < tokens.size(); ++i) {
                    seg.command_args.push_back(tokens[i]);
                }
                if (!pending_choices.empty()) {
                    seg.choices = std::move(pending_choices);
                    pending_choices.clear();
                }
                segments.push_back(std::move(seg));
            }
            continue;
        }

        StorySegment seg;
        seg.index = static_cast<int32_t>(segments.size());
        seg.background = cur_bg;
        seg.bgm = cur_bgm;
        seg.character_sprite = cur_chara;
        const size_t colon = line.find(':');
        if (colon != std::string::npos && colon > 0 && colon < 32 &&
            line.find(' ', 0) > colon) {
            seg.speaker = trim_sv(std::string_view(line).substr(0, colon));
            seg.text = trim_sv(std::string_view(line).substr(colon + 1));
            cur_speaker = seg.speaker;
        } else {
            seg.speaker = cur_speaker;
            seg.text = line;
        }
        if (!pending_choices.empty()) {
            seg.choices = std::move(pending_choices);
            pending_choices.clear();
        }
        segments.push_back(std::move(seg));
    }
    return segments;
}

bool StandaloneStoryExtension::register_lua_command(std::string mod_id,
                                                    std::string command_name,
                                                    ArkLuaCallbackRef cb_ref,
                                                    std::string* out_error) {
    if (mod_id.empty() || command_name.empty() || cb_ref == ARK_INVALID_LUA_CALLBACK_REF) {
        if (out_error) *out_error = "story command requires mod_id, command_name, and handler";
        return false;
    }
    ArkLuaCallbackRef old_ref = ARK_INVALID_LUA_CALLBACK_REF;
    {
        std::lock_guard lock(mutex_);
        if (auto it = commands_.find(command_name); it != commands_.end()) {
            old_ref = it->second.cb_ref;
        }
        commands_[command_name] = RegisteredLuaCommand{mod_id, cb_ref};
    }
    if (old_ref != ARK_INVALID_LUA_CALLBACK_REF && sdk_.bound() && sdk_.lua() && sdk_.lua()->lua_release_callback) {
        sdk_.lua()->lua_release_callback(sdk_.ctx(), old_ref);
    }
    if (services_ && services_->registry_register_descriptor) {
        const std::string reg_id = mod_id + ":" + command_name;
        const std::string desc_str = "Custom VNScript @" + command_name + " command";
        ArkRegistryDescriptorSpec desc{};
        desc.description = desc_str.c_str();
        desc.access_tier = 0;
        (void)services_->registry_register_descriptor(
            mod_id.c_str(), "story_command", reg_id.c_str(), &desc, true, nullptr, 0);
    }
    return true;
}

uint64_t StandaloneStoryExtension::register_native_vn_command_interceptor_c(
    std::string mod_id, std::string command_filter, ArkNativeVnCommandFn cb, void* user_data) {
    if (mod_id.empty() || !cb) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t id = next_sub_id_++;
    vn_interceptors_.push_back(NativeVnInterceptorEntry{
        id, std::move(mod_id), command_filter.empty() ? "*" : std::move(command_filter),
        cb, user_data, ARK_INVALID_LUA_CALLBACK_REF
    });
    return id;
}

uint64_t StandaloneStoryExtension::register_native_vn_command_interceptor_lua(
    std::string mod_id, std::string command_filter, ArkLuaCallbackRef cb_ref) {
    if (mod_id.empty() || cb_ref == ARK_INVALID_LUA_CALLBACK_REF) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t id = next_sub_id_++;
    vn_interceptors_.push_back(NativeVnInterceptorEntry{
        id, std::move(mod_id), command_filter.empty() ? "*" : std::move(command_filter),
        nullptr, nullptr, cb_ref
    });
    return id;
}

bool StandaloneStoryExtension::unregister_native_vn_command_interceptor(uint64_t handle, std::string_view mod_id) {
    if (handle == 0) return false;
    std::vector<ArkLuaCallbackRef> to_release;
    bool removed = false;
    {
        std::lock_guard lock(mutex_);
        const size_t before = vn_interceptors_.size();
        for (auto it = vn_interceptors_.begin(); it != vn_interceptors_.end();) {
            if (it->id == handle && (mod_id.empty() || it->mod_id == mod_id)) {
                if (it->lua_cb != ARK_INVALID_LUA_CALLBACK_REF) to_release.push_back(it->lua_cb);
                it = vn_interceptors_.erase(it);
            } else {
                ++it;
            }
        }
        removed = (vn_interceptors_.size() != before);
    }
    if (sdk_.bound() && sdk_.lua() && sdk_.lua()->lua_release_callback) {
        for (const auto ref : to_release) sdk_.lua()->lua_release_callback(sdk_.ctx(), ref);
    }
    return removed;
}

bool StandaloneStoryExtension::register_dialogue_override(std::string mod_id,
                                                          std::string match_key,
                                                          std::string replacement_utf8) {
    if (mod_id.empty() || match_key.empty()) return false;
    std::lock_guard lock(mutex_);
    auto& overrides = dialogue_overrides_[std::move(match_key)];
    std::erase_if(overrides, [&](const auto& entry) { return entry.mod_id == mod_id; });
    overrides.push_back({std::move(mod_id), std::move(replacement_utf8)});
    return true;
}

ArkStoryVnStatus StandaloneStoryExtension::native_vn_status() const {
    std::lock_guard lock(mutex_);
    ArkStoryVnStatus st{};
    st.story_hooks_installed = installed_;
    st.hooked_vn_command_classes = hooked_vn_cmd_count_;
    st.browser_active = (active_browser_ != nullptr);
    st.native_vn_active = playback_.native_vn_active;
    st.custom_routes = static_cast<uint32_t>(routes_.size());
    st.custom_acts = static_cast<uint32_t>(acts_.size());
    st.custom_entries = static_cast<uint32_t>(entries_.size());
    for (const auto& [_, overrides] : dialogue_overrides_) {
        st.dialogue_overrides += static_cast<uint32_t>(overrides.size());
    }
    st.vn_interceptors = static_cast<uint32_t>(vn_interceptors_.size());
    st.variables_count = static_cast<uint32_t>(vars_.size());
    return st;
}

void StandaloneStoryExtension::on_native_story_entry_selected(std::string_view entry_id) {
    std::lock_guard lock(mutex_);
    if (!entry_id.empty()) {
        browser_.entry_id = std::string(entry_id);
    }
}

void StandaloneStoryExtension::on_native_vn_init(std::string_view entry_id, std::string_view script_name, void* scene) {
    StoryPlaybackState snap;
    {
        std::lock_guard lock(mutex_);
        playback_.native_vn_active = true;
        native_command_scene_ = scene;
        native_entry_id_ = std::string(entry_id);
        native_cmd_counter_ = 0;
        if (!playback_.active) playback_.entry_id = std::string(entry_id);
        if (!script_name.empty()) playback_.script_path = "app-data/story/vn/" + std::string(script_name);
        snap = playback_;
    }
    notify_segment_listeners(snap);
}

void StandaloneStoryExtension::on_native_vn_script_loaded(std::string_view script_path) {
    std::lock_guard lock(mutex_);
    if (!script_path.empty()) {
        playback_.script_path = std::string(script_path);
    }
}

void StandaloneStoryExtension::dispatch_native_vn_command(NativeVnCommandInvocation& inv) {
    struct MatchedInterceptor {
        ArkNativeVnCommandFn c_cb = nullptr;
        void* c_ud = nullptr;
        ArkLuaCallbackRef lua_cb = ARK_INVALID_LUA_CALLBACK_REF;
    };
    std::vector<MatchedInterceptor> matched;
    {
        std::lock_guard lock(mutex_);
        if (native_command_scene_ != inv.vn_scene_ptr || !playback_.native_vn_active) return;
        inv.entry_id = native_entry_id_;
        inv.command_index = native_cmd_counter_;
        if (native_cmd_counter_ < std::numeric_limits<int32_t>::max()) ++native_cmd_counter_;

        if (inv.command_type == "VNScriptSay" || inv.command_type == "VNScriptSayLegacy") {
            const std::string indexed_key = inv.entry_id + ":" + std::to_string(inv.command_index);
            auto it = dialogue_overrides_.find(indexed_key);
            if (it == dialogue_overrides_.end()) it = dialogue_overrides_.find(inv.text_or_arg);
            if (it != dialogue_overrides_.end() && !it->second.empty()) {
                inv.override_text = it->second.back().replacement;
            }
        }

        for (const auto& entry : vn_interceptors_) {
            if (entry.filter == "*" || entry.filter.empty() || entry.filter == inv.command_type) {
                matched.push_back(MatchedInterceptor{entry.c_cb, entry.c_ud, entry.lua_cb});
            }
        }
    }

    for (const auto& m : matched) {
        if (m.c_cb) {
            std::array<char, 2048> ov_buf{};
            ArkNativeVnCommandEvent ev{};
            ev.command_type = inv.command_type.c_str();
            ev.entry_id = inv.entry_id.c_str();
            ev.text_or_arg = inv.text_or_arg.c_str();
            ev.command_index = inv.command_index;
            ev.override_text_buf = ov_buf.data();
            ev.override_text_cap = ov_buf.size();
            ev.text_overridden = false;
            m.c_cb(&ev, m.c_ud);
            if (ev.text_overridden) {
                ov_buf.back() = '\0';
                inv.override_text = std::string(ov_buf.data());
            }
        } else if (m.lua_cb != ARK_INVALID_LUA_CALLBACK_REF && sdk_.bound() && sdk_.lua() &&
                   sdk_.lua()->lua_invoke_callback_ex) {
            struct LuaInvCtx {
                const ArkHostLuaBridgeAPI* lua;
                NativeVnCommandInvocation* inv;
            };
            LuaInvCtx lic{sdk_.lua(), &inv};
            auto setup = [](ArkLuaCallContext* call, void* ud) {
                auto* l = static_cast<LuaInvCtx*>(ud);
                push_native_vn_inv_arg(call, l->lua, *l->inv);
            };
            auto handle = [](ArkLuaCallContext* call, const ArkValue* results, size_t count, void* ud) {
                auto* l = static_cast<LuaInvCtx*>(ud);
                if (count > 0 && results) {
                    apply_native_vn_inv_result(call, l->lua, results[0], *l->inv);
                }
            };
            (void)sdk_.lua()->lua_invoke_callback_ex(sdk_.ctx(), m.lua_cb, setup, &lic, handle, &lic);
        }
    }
}

} // namespace ark_story_ext
