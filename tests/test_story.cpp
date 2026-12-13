#include "support/test_assert.hpp"
#include "support/test_dso.hpp"
#include "support/test_elf.hpp"
#include "support/test_game_scene_fixtures.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_nodes.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#include "ark/core/loader.hpp"
#include "ark/core/mod_bus.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "ark/core/vfs.hpp"
#include "ark_story_vn_api.h"
#include "cocos312/game_string.hpp"
#include "extensions/first_party_extensions.hpp"
#include "game/targets.hpp"
#include "gameplay_service/gameplay_events.hpp"
#include "gameplay_service/gameplay_port.hpp"
#include "hook_service/hook_arbitration_service.hpp"
#include "host/runtime_host.hpp"
#include "registry_service/registry_service.hpp"
#include "script_host/lua_script_host.hpp"
#include "song_select_service/song_select_service.hpp"
#include "storage_service/mod_storage_service.hpp"
#include "ui_service/cocos_bridge.hpp"

namespace ark::tests {

namespace {

namespace fs = std::filesystem;

void dummy_vfunc_sentinel() {}

/**
 * In-memory synthetic binary image exposing valid Itanium ABI RTTI (.rodata + .data.rel.ro + .text)
 * so RttiResolver::build_index() discovers mock StorySceneV2, VNScene, VNScript, and VNScriptSay
 * vtables and standalone `ark_story_ext` hooks them live through C-ABI v1.2!
 */
class SyntheticStoryRttiImage final : public core::IBinaryImage {
public:
    struct ClassDef {
        std::string name;
        std::string base_name;
        size_t slot_count = 0;
        std::unordered_map<size_t, void*> slot_fns;
    };

    SyntheticStoryRttiImage(std::vector<ClassDef> defs, std::string build_id_override = {})
        : build_id_(std::move(build_id_override)) {
        // 1. Collect all real function pointers so our synthetic .text covers them
        uintptr_t min_fn = reinterpret_cast<uintptr_t>(&dummy_vfunc_sentinel);
        uintptr_t max_fn = min_fn + 64;
        for (const auto& d : defs) {
            for (const auto& [_, fn] : d.slot_fns) {
                if (!fn) continue;
                const uintptr_t a = reinterpret_cast<uintptr_t>(fn);
                min_fn = std::min(min_fn, a);
                max_fn = std::max(max_fn, a + 64);
            }
        }
        text_start_ = (min_fn > 0x1000) ? (min_fn - 0x1000) : 0;
        text_size_ = (max_fn - text_start_) + 0x1000;

        // 2. Pack Itanium ZTS strings into rodata_ (fixed-capacity vector so pointers stay stable)
        rodata_.reserve(4096);
        std::unordered_map<std::string, size_t> zts_offsets;
        for (const auto& d : defs) {
            const std::string mangled = std::to_string(d.name.size()) + d.name;
            zts_offsets[d.name] = rodata_.size();
            rodata_.insert(rodata_.end(), mangled.begin(), mangled.end());
            rodata_.push_back('\0');
        }

        // 3. Allocate .data.rel.ro word array (fixed size before taking addresses)
        size_t total_words = 16; // leading sentinel
        for (const auto& d : defs) {
            total_words += 4;                // typeinfo: [vptr, zts_ptr, base_ti_ptr, 0]
            total_words += 2 + d.slot_count; // vtable: [offset_to_top=0, ti_ptr, vfuncs...]
            total_words += 2;                // trailing separator zeros
        }
        relro_words_.assign(total_words, 0);

        // First pass: lay out typeinfo structs
        size_t cursor = 2;
        std::unordered_map<std::string, uintptr_t> ti_addrs;
        for (const auto& d : defs) {
            const uintptr_t ti_addr = reinterpret_cast<uintptr_t>(&relro_words_[cursor]);
            ti_addrs[d.name] = ti_addr;
            relro_words_[cursor + 0] = 0; // typeinfo vptr
            relro_words_[cursor + 1] = reinterpret_cast<uintptr_t>(rodata_.data() + zts_offsets[d.name]);
            relro_words_[cursor + 2] = 0; // patched in second pass if single-inheritance base exists
            relro_words_[cursor + 3] = 0;
            cursor += 4;
        }
        // Patch single-inheritance base pointers
        cursor = 2;
        for (const auto& d : defs) {
            if (!d.base_name.empty()) {
                if (auto it = ti_addrs.find(d.base_name); it != ti_addrs.end()) {
                    relro_words_[cursor + 2] = it->second;
                }
            }
            cursor += 4;
        }
        // Second pass: lay out primary vtables
        for (const auto& d : defs) {
            relro_words_[cursor + 0] = 0; // offset_to_top == 0
            relro_words_[cursor + 1] = ti_addrs[d.name];
            void** vt_ptr = reinterpret_cast<void**>(&relro_words_[cursor + 2]);
            vtables_[d.name] = vt_ptr;
            for (size_t s = 0; s < d.slot_count; ++s) {
                auto it = d.slot_fns.find(s);
                void* fn = (it != d.slot_fns.end() && it->second)
                               ? it->second
                               : reinterpret_cast<void*>(&dummy_vfunc_sentinel);
                relro_words_[cursor + 2 + s] = reinterpret_cast<uintptr_t>(fn);
            }
            cursor += 2 + d.slot_count + 2;
        }
    }

    void** vtable_of(const std::string& name) const {
        auto it = vtables_.find(name);
        return it != vtables_.end() ? it->second : nullptr;
    }

    std::string image_name() const override { return "libcocos2dcpp.so"; }
    std::string build_id() const override { return build_id_; }
    uintptr_t base_address() const override { return 0; }
    void* find_exported_symbol(std::string_view) const override { return nullptr; }

    std::optional<core::SectionView> rodata_section() const override {
        return core::SectionView{
            ".rodata",
            reinterpret_cast<uintptr_t>(rodata_.data()),
            rodata_.data(),
            rodata_.size(),
        };
    }

    std::optional<core::SectionView> relro_section() const override {
        return core::SectionView{
            ".data.rel.ro",
            reinterpret_cast<uintptr_t>(relro_words_.data()),
            reinterpret_cast<const uint8_t*>(relro_words_.data()),
            relro_words_.size() * sizeof(uintptr_t),
        };
    }

    std::optional<core::SectionView> text_section() const override {
        return core::SectionView{
            ".text",
            text_start_,
            reinterpret_cast<const uint8_t*>(text_start_),
            text_size_,
        };
    }

    std::optional<uintptr_t> read_relro_pointer(uintptr_t vaddr) const override {
        const uintptr_t base = reinterpret_cast<uintptr_t>(relro_words_.data());
        const size_t bytes = relro_words_.size() * sizeof(uintptr_t);
        if (vaddr < base || (vaddr + sizeof(uintptr_t)) > (base + bytes)) return std::nullopt;
        uintptr_t val = 0;
        std::memcpy(&val, reinterpret_cast<const void*>(vaddr), sizeof(val));
        return val;
    }

private:
    std::string build_id_;
    std::vector<uint8_t> rodata_;
    std::vector<uintptr_t> relro_words_;
    uintptr_t text_start_ = 0;
    size_t text_size_ = 0;
    std::unordered_map<std::string, void**> vtables_;
};

runtime::RuntimeHostConfig make_story_host_config(const fs::path& root,
                                                  std::unique_ptr<core::IBinaryImage> image,
                                                  MockNodeOps** out_ops = nullptr) {
    runtime::RuntimeHostConfig cfg;
    runtime::configure_first_party_extensions(cfg);
    // SyntheticStoryRttiImage exposes only 1-3 mock RTTI classes on Windows host-test (not a full ARM64
    // libcocos2dcpp.so with matching profile), so relax production required_binding_keys for this unit fixture.
    for (auto& mf : cfg.first_party_extensions) {
        mf.required_binding_keys.clear();
    }
    cfg.open_first_party_extension = make_test_first_party_dso_opener();
    cfg.platform = "host-test";
    cfg.base_files_dir = root.generic_string();
    cfg.auto_provision_builtin_manager = false;
    cfg.image = std::move(image);
    cfg.hook_backend = std::make_unique<WritableVTableHookBackend>();
    cfg.logger = std::make_unique<ConsoleLogger>();
    cfg.storage = std::make_unique<TempDirectoryStorage>(root);
    cfg.create_node_ops = [out_ops](const core::IBinaryImage&, core::ILogger*, const core::RttiResolver*) {
        auto ops = std::make_unique<MockNodeOps>();
        if (out_ops) *out_ops = ops.get();
        return ops;
    };
    return cfg;
}

int g_m31_story_sel = 0;
int g_m31_vn_init = 0;
int g_m31_vn_load = 0;
std::string g_captured_vn_script_path;
std::string g_captured_vn_say_text;

int32_t fake_story_select_entry(void*, void*) {
    ++g_m31_story_sel;
    return 1;
}

void fake_vn_scene_init(void*, void*, const void*, void*, uint8_t) {
    ++g_m31_vn_init;
}

bool fake_vn_script_load(void* /*self*/, const void* script_path_str) {
    ++g_m31_vn_load;
    if (!script_path_str) return false;
    bindings::GameStdString gs{};
    std::memcpy(&gs, script_path_str, sizeof(gs));
    g_captured_vn_script_path = std::string(gs.view());
    return true;
}

void fake_vn_say_execute(void* self, void* /*vn_scene*/, void* /*finish_cb*/) {
    if (!self) return;
    bindings::GameStdString gs{};
    std::memcpy(&gs,
                static_cast<const uint8_t*>(self) + bindings::StoryVnCommandSeams::kVnSayTextOffset,
                sizeof(gs));
    g_captured_vn_say_text = std::string(gs.view());
}

bindings::GameStdString* heap_game_string_assign(bindings::GameStdString* self,
                                                 const char* data, size_t len) {
    if (!self) return nullptr;
    if (len <= bindings::GameStdString::kMaxShortLen) {
        self->s.size_shifted = static_cast<uint8_t>(len << 1);
        if (len > 0) std::memcpy(self->s.chars, data, len);
        self->s.chars[len] = '\0';
        return self;
    }
    const size_t cap = ((len + 16u) & ~15u);
    char* buf = static_cast<char*>(::operator new(cap));
    std::memcpy(buf, data, len);
    buf[len] = '\0';
    self->l.cap_flag = cap | 1u;
    self->l.size = len;
    self->l.ptr = buf;
    return self;
}

void heap_game_string_delete(void* ptr) {
    ::operator delete(ptr);
}

} // namespace

void test_story_mode_routes_vnscript_commands_and_song_transition() {
    using namespace ark::core;
    using namespace ark::bindings;
    using namespace ark::runtime;

    const auto tmp_dir = fs::temp_directory_path() / "ark_m31_test";
    std::error_code ec;
    fs::remove_all(tmp_dir, ec);
    fs::create_directories(tmp_dir, ec);

    g_m31_story_sel = g_m31_vn_init = g_m31_vn_load = 0;
    g_captured_vn_script_path.clear();

    auto synth_img = std::make_unique<SyntheticStoryRttiImage>(std::vector<SyntheticStoryRttiImage::ClassDef>{
        {"StorySceneV2", "", StorySeams::kStorySceneExpectedSlots,
         {{StorySeams::kStorySceneOpenEntrySlot, reinterpret_cast<void*>(&fake_story_select_entry)}}},
        {"VNScene", "", StorySeams::kVNSceneExpectedSlots,
         {{StorySeams::kVNSceneInitWithScriptSlot, reinterpret_cast<void*>(&fake_vn_scene_init)}}},
        {"VNScript", "", StorySeams::kVNScriptExpectedSlots,
         {{StorySeams::kVNScriptLoadSlot, reinterpret_cast<void*>(&fake_vn_script_load)}}},
    });
    auto* synth_raw = synth_img.get();

    MockNodeOps* ops_raw = nullptr;
    RuntimeHost host;
    const auto summary = host.start(make_story_host_config(tmp_dir, std::move(synth_img), &ops_raw));
    ARK_CHECK(summary.error.empty() && host.is_started());

    auto& modules = host.module_registry();
    auto* bridge = modules.service<CocosBridge>();
    auto* ss_svc = modules.service<SongSelectService>();
    auto* registry = modules.service<RegistryService>();
    auto* hook_arb = modules.service<HookArbitrationService>();
    auto* lua = host.lua_host();
    ARK_CHECK(bridge && ss_svc && registry && hook_arb && lua && ops_raw);

    ARK_CHECK(registry->has("service", "ark:story"));
    ARK_CHECK(hook_arb->describe_point("ark:story.browser_presentation").has_value());
    ARK_CHECK(hook_arb->describe_point("ark:story.script").has_value());

    int launched_count = 0;
    std::string launched_song;
    int32_t launched_diff = -1;
    ss_svc->set_retry_launcher([&](std::string_view sid, int32_t diff, int32_t, std::string*) -> bool {
        ++launched_count;
        launched_song = std::string(sid);
        launched_diff = diff;
        return true;
    });

    // 1. Call live VTable slots hooked by standalone ark_story_ext via C-ABI v1.2
    void** story_vt = synth_raw->vtable_of("StorySceneV2");
    void** vn_vt = synth_raw->vtable_of("VNScene");
    void** script_vt = synth_raw->vtable_of("VNScript");
    ARK_CHECK(story_vt && vn_vt && script_vt);

    struct MockStoryEntry {
        void* vptr = nullptr;
        GameStdString id{};
    } fake_entry;
    const char* eid_s = "1-1";
    fake_entry.id.s.size_shifted = static_cast<uint8_t>(std::strlen(eid_s) << 1);
    std::memcpy(fake_entry.id.s.chars, eid_s, std::strlen(eid_s) + 1);
    GameStdString script_name{};
    const char* sname = "1-1.txt";
    script_name.s.size_shifted = static_cast<uint8_t>(std::strlen(sname) << 1);
    std::memcpy(script_name.s.chars, sname, std::strlen(sname) + 1);

    auto fn_sel = reinterpret_cast<int32_t(*)(void*, void*)>(story_vt[StorySeams::kStorySceneOpenEntrySlot]);
    auto fn_vn = reinterpret_cast<void(*)(void*, void*, const void*, void*, uint8_t)>(vn_vt[StorySeams::kVNSceneInitWithScriptSlot]);
    auto fn_ld = reinterpret_cast<bool(*)(void*, const void*)>(script_vt[StorySeams::kVNScriptLoadSlot]);
    ARK_CHECK(fn_sel(nullptr, &fake_entry) == 1);
    fn_vn(nullptr, &fake_entry, &script_name, nullptr, 0);
    ARK_CHECK(fn_ld(nullptr, &script_name) == true);
    ARK_CHECK(g_m31_story_sel == 1 && g_m31_vn_init == 1 && g_m31_vn_load == 1);

    // 2. Attach StoryBrowser & StoryPlay scenes and run Lua custom story + VNScript + song transition E2E
    MockNode* sb_node = ops_raw->alloc_node("StorySceneV2");
    MockNode* vn_node = ops_raw->alloc_node("VNScene");
    const ArkNodeHandle sb_root = bridge->register_scene_root(sb_node, "StorySceneV2");
    const ArkNodeHandle vn_root = bridge->register_scene_root(vn_node, "VNScene");
    modules.events().publish(SceneEnterEvent{RuntimeSceneEvent{"StorySceneV2", sb_node, sb_root, false}});
    modules.events().publish(PostSceneEnterEvent{RuntimeSceneEvent{"StorySceneV2", sb_node, sb_root, false}});
    modules.events().publish(SceneEnterEvent{RuntimeSceneEvent{"VNScene", vn_node, vn_root, false}});
    modules.events().publish(PostSceneEnterEvent{RuntimeSceneEvent{"VNScene", vn_node, vn_root, false}});

    std::string err;
    const bool ok = lua->execute_script("mod_custom_story", 20, R"LUA(
        local scs = ark.scenes.list()
        assert(#scs >= 2)
        assert(ark.story.get_playback_state().script_path == "1-1.txt")
        assert(ark.story.register_route({ id = "chronicle", title = "Community Chronicle", order = 1 }))
        assert(ark.story.register_act({ id = "act_1", route_id = "chronicle", title = "Act I: Glass Sky", order = 1 }))

        _G.custom_cmd_hits = 0
        assert(ark.story.register_command("flash", function(ctx)
            _G.custom_cmd_hits = _G.custom_cmd_hits + 1
            return { speaker = "FX", text = "Flash intensity=" .. tostring(ctx.args[1]) }
        end))

        ark.hooks.modify("ark:story.script", function(ctx)
            if ctx.speaker == "Hikari" then
                ctx.text = "[MOD] " .. ctx.text
            end
            return ctx
        end, 10)

        local script1 = [[
@bg bg/glass_sky.jpg
@bgm bgm/prologue.ogg
Hikari: Welcome to the custom chapter.
@flash 0.85
Tairitsu: Choose your trial.
@choice fight|Challenge Now|song:grievouslady:2
@choice skip|Continue Reading|2
]]
        assert(ark.story.register_entry({
            id = "chronicle_1",
            act_id = "act_1",
            title = "Prologue",
            script = script1
        }))
        assert(ark.story.register_entry({
            id = "chronicle_2",
            act_id = "act_1",
            title = "Epilogue",
            prerequisites = { "chronicle_1" },
            script = "Hikari: You unlocked the epilogue!"
        }))

        -- Compliance check: refusing official/unregistered story completion mutation
        local off_ok, off_err = ark.story.mark_completed("1-1", true)
        assert(not off_ok and tostring(off_err):find("prohibited") ~= nil)

        -- Prerequisite check: chronicle_2 locked until chronicle_1 completed
        local u2, missing = ark.story.is_unlocked("chronicle_2")
        assert(not u2 and missing == "chronicle_1")
        local start2_ok = ark.story.start_entry("chronicle_2")
        assert(not start2_ok)

        assert(#ark.story.list_routes() == 1)
        assert(#ark.story.list_entries() == 2)
        assert(ark.story.select_entry("chronicle_1"))

        -- Start chronicle_1 -> segment 0 modified by ark:story.script hook
        assert(ark.story.start_entry("chronicle_1"))
        local pb0 = assert(ark.story.get_playback_state())
        assert(pb0.active == true)
        assert(pb0.entry_id == "chronicle_1")
        assert(pb0.speaker == "Hikari")
        assert(pb0.text == "[MOD] Welcome to the custom chapter.")
        assert(pb0.background == "bg/glass_sky.jpg")

        -- Advance to segment 1 -> executes custom @flash command!
        local a1, pb1 = ark.story.advance()
        assert(a1 and _G.custom_cmd_hits == 1 and pb1.text == "Flash intensity=0.85")

        -- Advance to segment 2 -> waiting for branch choice
        local a2, pb2 = ark.story.advance()
        assert(a2 and pb2.waiting_choice == true and #pb2.choices == 2)
        local blocked_adv = ark.story.advance()
        assert(not blocked_adv)

        -- Pick branch "fight" -> completes chronicle_1 (unlocking chronicle_2!) & launches song!
        local chok, cherr = ark.story.choose("fight")
        assert(chok, tostring(cherr))
        assert(ark.story.is_completed("chronicle_1") == true)
        assert(ark.story.is_unlocked("chronicle_2") == true)
    )LUA", &err);
    if (!ok) std::cerr << err << '\n';
    ARK_CHECK(ok);
    ARK_CHECK(launched_count == 1);
    ARK_CHECK(launched_song == "grievouslady");
    ARK_CHECK(launched_diff == 2);

    // 3. Mod unload cleans up all story routes/acts/entries/commands
    modules.notify_mod_unload("mod_custom_story");
    ARK_CHECK(lua->execute_script("verify.cleanup", 0, R"LUA(
        assert(#ark.story.list_routes() == 0)
        assert(#ark.story.list_entries() == 0)
    )LUA", &err));

    // 4. Real clean-baseline libcocos2dcpp.so RTTI checks for all 9 M3.1 classes
    const std::string so_path = ark::tests::find_baseline_so_path();
    if (!so_path.empty()) {
        OfflineElf64Image elf;
        ARK_CHECK(elf.load(so_path));
        RttiResolver real_rtti(elf);
        ARK_CHECK(real_rtti.build_index() > 0);
        ARK_CHECK(real_rtti.find_class(CoreTargetNames::kStorySceneV2) != nullptr);
        ARK_CHECK(real_rtti.find_class(CoreTargetNames::kStoryLayerV2) != nullptr);
        ARK_CHECK(real_rtti.find_class(CoreTargetNames::kStoryActSelectionLayer) != nullptr);
        ARK_CHECK(real_rtti.find_class(CoreTargetNames::kStoryActOverviewLayer) != nullptr);
        ARK_CHECK(real_rtti.find_class(CoreTargetNames::kStoryAct) != nullptr);
        ARK_CHECK(real_rtti.find_class(CoreTargetNames::kStoryEntry) != nullptr);
        ARK_CHECK(real_rtti.find_class(CoreTargetNames::kStoryPathV2) != nullptr);
        ARK_CHECK(real_rtti.find_class(CoreTargetNames::kVNScene) != nullptr);
        ARK_CHECK(real_rtti.find_class(CoreTargetNames::kVNScript) != nullptr);
    } else {
        ARK_NOTE_SKIPPED_BASELINE_SO("test_story:m3_1_story_rtti");
    }

    modules.events().publish(SceneExitPreEvent{RuntimeSceneEvent{"VNScene", vn_node, vn_root, false}});
    modules.events().publish(SceneExitEvent{RuntimeSceneEvent{"VNScene", vn_node, vn_root, false}});
    modules.events().publish(SceneExitPreEvent{RuntimeSceneEvent{"StorySceneV2", sb_node, sb_root, false}});
    modules.events().publish(SceneExitEvent{RuntimeSceneEvent{"StorySceneV2", sb_node, sb_root, false}});
    bridge->cleanup_scene(vn_node, false);
    bridge->cleanup_scene(sb_node, false);
    host.shutdown();
    fs::remove_all(tmp_dir, ec);
}

void test_story_choices_native_overrides_and_gameplay_return() {
    using namespace ark::bindings;
    using namespace ark::core;
    using namespace ark::runtime;

    const auto prev_assign = GameStdStringBridge::bound_assign_fn();
    const auto prev_delete = GameStdStringBridge::bound_delete_fn();
    GameStdStringBridge::bind_assign_fn(&heap_game_string_assign);
    GameStdStringBridge::bind_delete_fn(&heap_game_string_delete);

    const auto dir = fs::temp_directory_path() / "ark_m63_test";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);

    // Expose live VNScene + VNScriptElement + VNScriptSay vtables under baseline build_id so
    // ark_story_ext installs both Tier-1 VNScene and Tier-2 VNScriptSay vtable hooks!
    auto synth_img = std::make_unique<SyntheticStoryRttiImage>(
        std::vector<SyntheticStoryRttiImage::ClassDef>{
            {"VNScene", "", StorySeams::kVNSceneExpectedSlots,
             {{StorySeams::kVNSceneInitWithScriptSlot, reinterpret_cast<void*>(&fake_vn_scene_init)}}},
            {"VNScriptElement", "", StoryVnCommandSeams::kVnCommandExpectedSlots, {}},
            {"VNScriptSay", "VNScriptElement", StoryVnCommandSeams::kVnCommandExpectedSlots,
             {{StoryVnCommandSeams::kVnCommandExecuteSlot, reinterpret_cast<void*>(&fake_vn_say_execute)}}},
        },
        std::string(StoryVnCommandSeams::kBuildId));
    auto* synth_raw = synth_img.get();

    MockNodeOps* nodes = nullptr;
    RuntimeHost host;
    const auto summary = host.start(make_story_host_config(dir, std::move(synth_img), &nodes));
    ARK_CHECK(summary.error.empty() && host.is_started());

    auto& loader = *host.loader();
    auto& bus = loader.mod_bus();
    auto& modules = host.module_registry();
    auto* ui = modules.service<CocosBridge>();
    auto* songs = modules.service<SongSelectService>();
    auto* lua = host.lua_host();
    ARK_CHECK(ui && songs && lua && nodes);

    ArkModApiExport exported{};
    ARK_CHECK(bus.import_native_api(ARK_STORY_VN_API_MOD_ID, ARK_STORY_VN_API_NAME,
                                    ARK_STORY_VN_API_VERSION, &exported));
    const auto* api = static_cast<const ArkStoryVnAPI*>(exported.api_table);
    ARK_CHECK(api && api->struct_size == sizeof(*api));
    ArkStoryVnStatus st0{};
    ARK_CHECK(api->get_status(&st0));
    ARK_CHECK(st0.story_hooks_installed && st0.hooked_vn_command_classes == 1u);

    ARK_CHECK(api->register_dialogue_override("story.alpha", "Original", "First"));
    ARK_CHECK(api->register_dialogue_override("story.beta", "Original", "Second"));
    ARK_CHECK(api->register_dialogue_override("story.beta", "native_entry:0", "Indexed"));

    auto* vn = nodes->alloc_node("VNScene");
    void** vn_vt = synth_raw->vtable_of("VNScene");
    void** say_vt = synth_raw->vtable_of("VNScriptSay");
    ARK_CHECK(vn_vt && say_vt);

    struct MockStoryEntry {
        void* vptr = nullptr;
        GameStdString id{};
    } native_entry{};
    ARK_CHECK(GameStdStringBridge::init_from_view(&native_entry.id, "native_entry"));
    GameStdString sname{};
    ARK_CHECK(GameStdStringBridge::init_from_view(&sname, "test"));
    auto fn_vn_init = reinterpret_cast<void(*)(void*, void*, const void*, void*, uint8_t)>(
        vn_vt[StorySeams::kVNSceneInitWithScriptSlot]);
    fn_vn_init(vn, &native_entry, &sname, nullptr, 0);

    // Invoke live hooked VNScriptSay::execute via vtable slot[2]
    struct MockVnSayCmd {
        void* vptr = nullptr;
        uint64_t pad = 0;
        GameStdString text{};
    } say_cmd{};
    say_cmd.vptr = say_vt;
    ARK_CHECK(GameStdStringBridge::init_from_view(&say_cmd.text, "Original"));
    auto fn_say = reinterpret_cast<void(*)(void*, void*, void*)>(say_vt[StoryVnCommandSeams::kVnCommandExecuteSlot]);

    auto run_say = [&](void* scene) -> std::string {
        g_captured_vn_say_text.clear();
        fn_say(&say_cmd, scene, nullptr);
        return g_captured_vn_say_text;
    };
    ARK_CHECK(run_say(nullptr) == "Original");
    ARK_CHECK(run_say(vn) == "Indexed");
    ARK_CHECK(run_say(vn) == "Second");
    modules.notify_mod_unload("story.beta");
    const auto vn_root = ui->register_scene_root(vn, "VNScene");
    modules.events().publish(SceneEnterEvent{RuntimeSceneEvent{"VNScene", vn, vn_root, false}});
    ARK_CHECK(run_say(vn) == "First");
    modules.events().publish(SceneExitEvent{RuntimeSceneEvent{"VNScene", vn, vn_root, false}});
    ARK_CHECK(run_say(vn) == "Original");
    GameStdStringBridge::destroy(&say_cmd.text);
    GameStdStringBridge::destroy(&native_entry.id);
    GameStdStringBridge::destroy(&sname);

    std::string lua_err;
    auto run_lua = [&](std::string_view code, std::string_view mod_id = "story.alpha") {
        const bool ok = lua->execute_script(mod_id, 0, code, &lua_err);
        if (!ok) std::cerr << lua_err << '\n';
        return ok;
    };

    ARK_CHECK(run_lua(R"LUA(
        assert(ark.story.register_route({ id = "route", title = "Route", order = 0 }))
        assert(ark.story.register_act({ id = "act", route_id = "route", title = "Act", order = 0 }))
        assert(ark.story.register_entry({
            id = "chapter",
            act_id = "act",
            title = "Chapter",
            script = "Guide: Choose a path.\n@choice go|Go|1\n@set story.test blue sky\n"
                  .. "@if story.test == blue sky goto 4\nSkipped text\n"
                  .. "@play test_song 2 chapter 5\nGuide: Resumed\n",
        }))
    )LUA", "story.alpha"));

    int launches = 0;
    songs->set_retry_launcher([&](std::string_view song, int32_t diff, int32_t, std::string*) {
        ++launches;
        return song == "test_song" && diff == 2;
    });

    auto* browser = nodes->alloc_node("StorySceneV2");
    const auto browser_root = ui->register_scene_root(browser, "StorySceneV2");
    modules.events().publish(SceneEnterEvent{RuntimeSceneEvent{"StorySceneV2", browser, browser_root, false}});

    auto click = [&](MockNode* scene, size_t index) {
        for (void* child : nodes->children_map[scene]) {
            auto* button = nodes->as_mock(child);
            if (button && button->native_click_dispatch && index-- == 0) {
                nodes->simulate_native_click(button);
                return true;
            }
        }
        return false;
    };
    ARK_CHECK(click(browser, 0));
    ARK_CHECK(run_lua("assert(ark.story.get_playback_state().waiting_choice == true)"));
    ARK_CHECK(click(browser, 1));
    ARK_CHECK(run_lua("assert(ark.story.get_playback_state().segment_index == 1)"));

    // Verify persisted story var on disk
    ModStorageService reopened((dir / "mod_data").generic_string());
    ARK_CHECK(reopened.get_string("ark.story_vars", "story.test") == "blue sky");

    ARK_CHECK(run_lua(R"LUA(
        local ok1, pb1 = ark.story.advance()
        assert(ok1 and pb1.segment_index == 2)
        local ok2, pb2 = ark.story.advance()
        assert(ok2 and not pb2.active)
    )LUA"));
    ARK_CHECK(launches == 1);

    // Simulate unfinished gameplay exit vs retry finished exit -> NormalGameResultScene resumes segment 5
    auto* game = nodes->alloc_node("GameScene");
    const auto game_root = ui->register_scene_root(game, "GameScene");
    auto* retry = nodes->alloc_node("GameScene");
    const auto retry_root = ui->register_scene_root(retry, "GameScene");
    auto* results = nodes->alloc_node("NormalGameResultScene");
    const auto results_root = ui->register_scene_root(results, "NormalGameResultScene");

    // Entering results before gameplay finishes does not trigger return
    modules.events().publish(SceneEnterEvent{RuntimeSceneEvent{"NormalGameResultScene", results, results_root, false}});
    ARK_CHECK(run_lua("assert(not ark.story.get_playback_state().active)"));

    modules.events().publish(ChartReadyEvent{RuntimeChartEvent{game, game_root, "test_song", 2, 1}});
    {
        LiveGameplayState st{};
        st.finished = false;
        const RuntimeSceneEvent sc{"GameScene", game, game_root, true};
        RuntimeGameExitEvent ev{sc, &st, nullptr, nullptr, {}, 2};
        modules.events().publish(GameplayExitEvent{&ev});
    }
    modules.events().publish(SceneEnterEvent{RuntimeSceneEvent{"NormalGameResultScene", results, results_root, false}});
    ARK_CHECK(run_lua("assert(not ark.story.get_playback_state().active)"));

    modules.events().publish(ChartReadyEvent{RuntimeChartEvent{retry, retry_root, "test_song", 2, 2}});
    {
        // Stale exit from old `game` scene must be ignored
        LiveGameplayState st{};
        st.finished = true;
        const RuntimeSceneEvent sc{"GameScene", game, game_root, true};
        RuntimeGameExitEvent ev{sc, &st, nullptr, nullptr, {}, 2};
        modules.events().publish(GameplayExitEvent{&ev});
    }
    modules.events().publish(SceneEnterEvent{RuntimeSceneEvent{"NormalGameResultScene", results, results_root, false}});
    ARK_CHECK(run_lua("assert(not ark.story.get_playback_state().active)"));

    {
        LiveGameplayState st{};
        st.finished = true;
        const RuntimeSceneEvent sc{"GameScene", retry, retry_root, true};
        RuntimeGameExitEvent ev{sc, &st, nullptr, nullptr, {}, 2};
        modules.events().publish(GameplayExitEvent{&ev});
    }
    modules.events().publish(SceneEnterEvent{RuntimeSceneEvent{"NormalGameResultScene", results, results_root, false}});
    ARK_CHECK(run_lua(R"LUA(
        local pb = ark.story.get_playback_state()
        assert(pb.active and pb.segment_index == 5 and pb.text == "Resumed")
    )LUA"));
    ARK_CHECK(launches == 1);

    // Invalid post-game return targets rejected
    ARK_CHECK(!api->set_post_game_return_entry("official", 0));
    ARK_CHECK(!api->set_post_game_return_entry("chapter", 6));
    ARK_CHECK(api->set_post_game_return_entry("chapter", 5));

    // Unfinished gameplay + SongSelectScene cancels post-game return
    modules.events().publish(ChartReadyEvent{RuntimeChartEvent{game, game_root, "test_song", 2, 3}});
    {
        LiveGameplayState st{};
        st.finished = false;
        const RuntimeSceneEvent sc{"GameScene", game, game_root, true};
        RuntimeGameExitEvent ev{sc, &st, nullptr, nullptr, {}, 2};
        modules.events().publish(GameplayExitEvent{&ev});
    }
    auto* song_sel = nodes->alloc_node("SongSelectScene");
    const auto ss_root = ui->register_scene_root(song_sel, "SongSelectScene");
    modules.events().publish(SceneEnterEvent{RuntimeSceneEvent{"SongSelectScene", song_sel, ss_root, false}});
    ARK_CHECK(run_lua("ark.story.stop()"));
    modules.events().publish(ChartReadyEvent{RuntimeChartEvent{retry, retry_root, "test_song", 2, 4}});
    {
        LiveGameplayState st{};
        st.finished = true;
        const RuntimeSceneEvent sc{"GameScene", retry, retry_root, true};
        RuntimeGameExitEvent ev{sc, &st, nullptr, nullptr, {}, 2};
        modules.events().publish(GameplayExitEvent{&ev});
    }
    modules.events().publish(SceneEnterEvent{RuntimeSceneEvent{"NormalGameResultScene", results, results_root, false}});
    ARK_CHECK(run_lua("assert(not ark.story.get_playback_state().active)"));

    ARK_CHECK(api->set_post_game_return_entry("chapter", 5));
    modules.notify_mod_unload("story.alpha");
    ARK_CHECK(nodes->children_map[results].empty());

    // Execute showcase fixture mod `tests/fixtures/mods/story_vn_diagnostics_mod/main.lua` end-to-end
    std::ifstream sample_file("tests/fixtures/mods/story_vn_diagnostics_mod/main.lua");
    ARK_CHECK(sample_file);
    std::ostringstream sample;
    sample << sample_file.rdbuf();
    ARK_CHECK(run_lua(sample.str(), "dev.story_vn_diagnostics"));
    ArkStoryVnStatus sample_st{};
    ARK_CHECK(api->get_status(&sample_st));
    ARK_CHECK(sample_st.custom_entries == 2 && sample_st.vn_interceptors == 1);
    modules.notify_mod_unload("dev.story_vn_diagnostics");

    const std::string so_path = ark::tests::find_baseline_so_path();
    if (!so_path.empty()) {
        OfflineElf64Image elf;
        ARK_CHECK(elf.load(so_path));
        if (elf.build_id() == StoryVnCommandSeams::kBuildId) {
            RttiResolver baseline(elf);
            ARK_CHECK(baseline.build_index() > 0);
            for (const auto name : StoryVnCommandSeams::kVnCommandClasses) {
                const auto* klass = baseline.find_class(name);
                ARK_CHECK(klass && klass->vfunc_count() == StoryVnCommandSeams::kVnCommandExpectedSlots);
                ARK_CHECK(baseline.is_derived_from(name, "VNScriptElement"));
                ARK_CHECK(klass->vfuncs[StoryVnCommandSeams::kVnCommandExecuteSlot] != 0);
            }
        }
    } else {
        ARK_NOTE_SKIPPED_BASELINE_SO("test_story:vn_command_rtti");
    }

    host.shutdown();
    GameStdStringBridge::bind_assign_fn(prev_assign);
    GameStdStringBridge::bind_delete_fn(prev_delete);
    fs::remove_all(dir, ec);
}

void test_native_vn_assets_script_override_and_story_graph() {
    using namespace ark::bindings;
    using namespace ark::core;
    using namespace ark::runtime;

    const auto prev_assign = GameStdStringBridge::bound_assign_fn();
    const auto prev_delete = GameStdStringBridge::bound_delete_fn();
    GameStdStringBridge::bind_assign_fn(&heap_game_string_assign);
    GameStdStringBridge::bind_delete_fn(&heap_game_string_delete);

    const auto dir = fs::temp_directory_path() / "ark_m63_native_ext_test";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir / "assets", ec);

    const auto host_bg = dir / "assets" / "custom_bg.png";
    const auto host_bgm = dir / "assets" / "custom_bgm.ogg";
    const auto host_script = dir / "assets" / "ep1.vn";
    { std::ofstream(host_bg) << "PNG"; }
    { std::ofstream(host_bgm) << "OGG"; }
    { std::ofstream(host_script) << "say Hello Native VN\n"; }

    auto synth_img = std::make_unique<SyntheticStoryRttiImage>(std::vector<SyntheticStoryRttiImage::ClassDef>{
        {"VNScript", "", StorySeams::kVNScriptExpectedSlots,
         {{StorySeams::kVNScriptLoadSlot, reinterpret_cast<void*>(&fake_vn_script_load)}}},
    });
    auto* synth_raw = synth_img.get();

    MockNodeOps* nodes = nullptr;
    RuntimeHost host;
    const auto summary = host.start(make_story_host_config(dir, std::move(synth_img), &nodes));
    ARK_CHECK(summary.error.empty() && host.is_started());

    auto& loader = *host.loader();
    auto& bus = loader.mod_bus();
    auto& vfs = loader.vfs();
    auto& modules = host.module_registry();
    auto* ui = modules.service<CocosBridge>();
    auto* lua = host.lua_host();
    ARK_CHECK(ui && lua && nodes);

    std::string lua_err;
    auto run_lua = [&](std::string_view code, std::string_view mod_id = "mod.vn") {
        const bool ok = lua->execute_script(mod_id, 0, code, &lua_err);
        if (!ok) std::cerr << lua_err << '\n';
        return ok;
    };

    // 1. Mount native VN assets, audio, file script, and inline text script into VFS via Lua
    const std::string mount_lua =
        "assert(ark.story.mount_vn_asset('custom_bg.png', '" + host_bg.generic_string() + "', 20))\n"
        "assert(ark.story.mount_vn_audio('audio/vn_custom.ogg', '" + host_bgm.generic_string() + "', 15))\n"
        "assert(ark.story.mount_vn_script('ep1.vn', '" + host_script.generic_string() + "', 10))\n"
        "assert(ark.story.mount_vn_script_text('inline_ep2.vn', 'say Inline Script\\n', 10))\n"
        "-- Reject path traversal & illegal characters\n"
        "assert(not ark.story.mount_vn_asset('../escape.png', '" + host_bg.generic_string() + "', 10))\n"
        "assert(not ark.story.mount_vn_script('/abs.vn', '" + host_script.generic_string() + "', 10))\n"
        "assert(not ark.story.mount_vn_audio('bad:audio.ogg', '" + host_bgm.generic_string() + "', 10))\n"
        "assert(#ark.story.list_vn_assets('mod.vn') == 4)\n";
    ARK_CHECK(run_lua(mount_lua, "mod.vn"));

    const auto res_bg = vfs.resolve("app-data/story/vn/res/custom_bg.png");
    ARK_CHECK(res_bg.has_value() && fs::path(res_bg->host_path) == host_bg);
    const auto res_bgm = vfs.resolve("audio/vn_custom.ogg");
    ARK_CHECK(res_bgm.has_value() && fs::path(res_bgm->host_path) == host_bgm);
    const auto res_ep1 = vfs.resolve("app-data/story/vn/ep1.vn");
    ARK_CHECK(res_ep1.has_value() && fs::path(res_ep1->host_path) == host_script);
    const auto res_ep2 = vfs.resolve("app-data/story/vn/inline_ep2.vn");
    ARK_CHECK(res_ep2.has_value() && fs::exists(res_ep2->host_path));
    {
        std::ifstream ifs(res_ep2->host_path);
        std::string content((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        ARK_CHECK(content == "say Inline Script\n");
    }

    // 2. Live VNScript::slot[2] script-path override interception inside standalone ark_story_ext
    ARK_CHECK(run_lua("assert(ark.story.register_vn_script_override('1-1.vn', 'inline_ep2.vn'))", "mod.vn"));
    void** script_vt = synth_raw->vtable_of("VNScript");
    ARK_CHECK(script_vt != nullptr);

    g_captured_vn_script_path.clear();
    GameStdString req_path{};
    ARK_CHECK(GameStdStringBridge::init_from_view(&req_path, "app-data/story/vn/1-1.vn"));
    using VnLoadFn = bool (*)(void*, const void*);
    auto hooked_load = reinterpret_cast<VnLoadFn>(script_vt[StorySeams::kVNScriptLoadSlot]);
    ARK_CHECK(hooked_load(nullptr, &req_path));
    ARK_CHECK(g_captured_vn_script_path == "app-data/story/vn/inline_ep2.vn");
    GameStdStringBridge::destroy(&req_path);

    // 3. C-ABI v1.1 ArkStoryVnAPI export check
    ArkModApiExport exported{};
    ARK_CHECK(bus.import_native_api(ARK_STORY_VN_API_MOD_ID, ARK_STORY_VN_API_NAME,
                                    ARK_STORY_VN_API_VERSION, &exported));
    const auto* api = static_cast<const ArkStoryVnAPI*>(exported.api_table);
    ARK_CHECK(api && api->api_version == ARK_STORY_VN_API_VERSION && api->struct_size == sizeof(ArkStoryVnAPI));
    ARK_CHECK(api->mount_native_vn_asset && api->mount_native_vn_script && api->register_vn_script_override);
    ARK_CHECK(api->mount_native_vn_asset("mod.capi", "capi_bg.png", host_bg.string().c_str(), 12));
    ARK_CHECK(api->mount_native_vn_script("mod.capi", "capi_ep.vn", host_script.string().c_str(), 12));
    ARK_CHECK(api->register_vn_script_override("mod.capi", "2-1.vn", "capi_ep.vn"));
    ARK_CHECK(vfs.resolve("app-data/story/vn/res/capi_bg.png").has_value());

    // Confirm live override works for 2-1.vn, then clears on clear_mod_story_extensions
    g_captured_vn_script_path.clear();
    GameStdString req2{};
    ARK_CHECK(GameStdStringBridge::init_from_view(&req2, "app-data/story/vn/2-1.vn"));
    ARK_CHECK(hooked_load(nullptr, &req2));
    ARK_CHECK(g_captured_vn_script_path == "app-data/story/vn/capi_ep.vn");
    api->clear_mod_story_extensions("mod.capi");
    ARK_CHECK(!vfs.resolve("app-data/story/vn/res/capi_bg.png").has_value());
    g_captured_vn_script_path.clear();
    ARK_CHECK(hooked_load(nullptr, &req2));
    ARK_CHECK(g_captured_vn_script_path == "app-data/story/vn/2-1.vn");
    GameStdStringBridge::destroy(&req2);

    // 4. StorySceneV2 Character Tabs (CharaV2StoryCell) & Graph Layout (StoryEntryNode / StoryPathV2)
    ARK_CHECK(run_lua(R"LUA(
        assert(ark.story.register_route({ id = "r_custom", title = "Custom Route", order = 1 }))
        assert(ark.story.register_act({ id = "a_custom", route_id = "r_custom", title = "Act I", order = 1 }))
        assert(ark.story.register_entry({
            id = "ep_a", act_id = "a_custom", title = "Prologue", script = "Hikari: Hello graph.\n"
        }))
        assert(ark.story.register_entry({
            id = "ep_b", act_id = "a_custom", title = "Epilogue", prerequisites = { "ep_a" },
            script = "Tairitsu: Unlocked.\n"
        }))
        assert(not ark.story.register_character_tab({ id = "ark:reserved", character_name = "Bad" }))
        assert(ark.story.register_character_tab({
            id = "tab_hikari", character_name = "Hikari", subtitle = "Light",
            route_id = "r_custom", entry_ids = { "ep_a", "ep_b" }, order = 2
        }))
        assert(ark.story.register_character_tab({
            id = "tab_tairitsu", character_name = "Tairitsu", subtitle = "Conflict",
            route_id = "r_custom", entry_ids = { "ep_b" }, order = 1
        }))
    )LUA", "mod.vn"));
    ARK_CHECK(run_lua(R"LUA(
        assert(not ark.story.register_character_tab({ id = "tab_hikari", character_name = "Hijack" }))
        local tabs = ark.story.list_character_tabs()
        assert(#tabs == 2 and tabs[1].id == "tab_tairitsu" and tabs[2].id == "tab_hikari")
        assert(ark.story.select_character_tab("tab_hikari"))
    )LUA", "mod.other"));

    // Graph layout validation & render requires active StorySceneV2
    ARK_CHECK(run_lua(R"LUA(
        assert(not ark.story.set_graph_layout("official_story_1", 0.5, 0.5, "main"))
        assert(not ark.story.set_graph_layout("ep_a", 1.5, 0.5, "main"))
        assert(not ark.story.set_graph_layout("ep_a", 0/0, 0.5, "main"))
        assert(ark.story.set_graph_layout("ep_a", 0.25, 0.55, "main"))
        assert(ark.story.set_graph_layout("ep_b", 0.75, 0.55, "boss"))
        assert(not ark.story.render_graph_overlay())
    )LUA", "mod.vn"));

    auto* browser = nodes->alloc_node("StorySceneV2");
    const auto browser_root = ui->register_scene_root(browser, "StorySceneV2");
    modules.events().publish(SceneEnterEvent{RuntimeSceneEvent{"StorySceneV2", browser, browser_root, false}});
    ARK_CHECK(run_lua("assert(ark.story.render_graph_overlay())", "mod.vn"));
    ARK_CHECK(!nodes->children_map[browser].empty());

    // Detach browser clears graph overlay cleanly
    modules.events().publish(SceneExitEvent{RuntimeSceneEvent{"StorySceneV2", browser, browser_root, false}});
    ARK_CHECK(nodes->children_map[browser].empty());

    // 5. Lua 5.4 bindings for all 12 new M6.3 APIs
    const auto browser_root2 = ui->register_scene_root(browser, "StorySceneV2");
    modules.events().publish(SceneEnterEvent{RuntimeSceneEvent{"StorySceneV2", browser, browser_root2, false}});
    const std::string lua_script =
        "assert(ark.story.mount_vn_asset('lua_bg.png', '" + host_bg.generic_string() + "', 15))\n"
        "assert(ark.story.mount_vn_audio('audio/lua_vn.ogg', '" + host_bgm.generic_string() + "', 15))\n"
        "assert(ark.story.mount_vn_script('lua_file.vn', '" + host_script.generic_string() + "', 15))\n"
        "assert(ark.story.mount_vn_script_text('lua_inline.vn', 'say From Lua\\n', 15))\n"
        "assert(ark.story.register_vn_script_override('3-1.vn', 'lua_inline.vn'))\n"
        "local assets = ark.story.list_vn_assets('mod.lua_vn')\n"
        "assert(#assets == 4, 'expected 4 mounted VN assets, got ' .. tostring(#assets))\n"
        "assert(ark.story.register_route({ id = 'lr', title = 'Lua Route' }))\n"
        "assert(ark.story.register_act({ id = 'la', route_id = 'lr', title = 'Lua Act' }))\n"
        "assert(ark.story.register_entry({ id = 'le1', act_id = 'la', title = 'Lua Node', script = 'Hikari: Hi' }))\n"
        "assert(ark.story.register_character_tab({ id = 'ltab', name = 'Saya', route_id = 'lr', entry_ids = {'le1'}, order = 5 }))\n"
        "assert(#ark.story.list_character_tabs() >= 3)\n"
        "assert(ark.story.select_character_tab('ltab'))\n"
        "assert(ark.story.set_graph_layout('le1', 0.4, 0.6, 'main'))\n"
        "assert(ark.story.render_graph_overlay())\n"
        "ark.story.clear_graph_overlay()\n";
    ARK_CHECK(run_lua(lua_script, "mod.lua_vn"));
    ARK_CHECK(vfs.resolve("app-data/story/vn/res/lua_bg.png").has_value());
    ARK_CHECK(vfs.resolve("app-data/story/vn/lua_inline.vn").has_value());

    // 6. Hot-reload / unload teardown zero-leak verification
    modules.notify_mod_unload("mod.lua_vn");
    ARK_CHECK(!vfs.resolve("app-data/story/vn/res/lua_bg.png").has_value());
    ARK_CHECK(!vfs.resolve("app-data/story/vn/lua_inline.vn").has_value());

    modules.notify_mod_unload("mod.vn");
    ARK_CHECK(!vfs.resolve("app-data/story/vn/res/custom_bg.png").has_value());
    ARK_CHECK(!vfs.resolve("audio/vn_custom.ogg").has_value());
    ARK_CHECK(run_lua("assert(#ark.story.list_character_tabs() == 0)", "verify.clean"));

    host.shutdown();
    GameStdStringBridge::bind_assign_fn(prev_assign);
    GameStdStringBridge::bind_delete_fn(prev_delete);
    fs::remove_all(dir, ec);
}

ARK_REGISTER_TEST(extensions, test_story_mode_routes_vnscript_commands_and_song_transition);
ARK_REGISTER_TEST(extensions, test_story_choices_native_overrides_and_gameplay_return);
ARK_REGISTER_TEST(extensions, test_native_vn_assets_script_override_and_story_graph);

} // namespace ark::tests
