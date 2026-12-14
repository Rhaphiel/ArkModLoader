#include "support/test_assert.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_lua_host.hpp"
#include "support/test_nodes.hpp"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "ark/core/binding_profile.hpp"
#include "ark/core/manifest.hpp"
#include "ark/core/mod_bus.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "ark/core/shadow_vtable_manager.hpp"
#include "ark_sdk.hpp"
#include "generated/reflection_descriptors.generated.hpp"
#include "host/reflect_host_port.hpp"
#include "mod_discovery/mod_scanner.hpp"
#include "platform_bridge/platform_bridge_service.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "storage_service/mod_storage_service.hpp"
#include "storage_service/settings_registry.hpp"
#include "ui_service/cocos_bridge.hpp"
#include "ui_service/layout_engine.hpp"
#include "ui_service/ui_tree_service.hpp"

namespace ark::tests {
namespace {

namespace fs = std::filesystem;

struct TestVec2 {
    float x = 0.0f;
    float y = 0.0f;
};

#ifdef _MSC_VER
#define ARK_REFL_NOINLINE __declspec(noinline)
constexpr size_t kFirstVSlot = 1;
#else
#define ARK_REFL_NOINLINE __attribute__((noinline))
constexpr size_t kFirstVSlot = 2;
#endif

struct MockReflectedNode {
    virtual ~MockReflectedNode() = default;
    virtual int32_t get_local_z_order() { return local_z; }
    virtual void set_tag(int32_t value) { tag = value; }
    virtual int32_t get_tag() { return tag; }
    virtual bool is_visible() { return visible; }
    virtual void set_visible(bool value) { visible = value; }
    virtual float get_scale_x() { return scale_x; }
    virtual void set_scale_x(float value) { scale_x = value; }

    uint32_t ref_count = 3;
    int32_t local_z = 11;
    int32_t tag = 42;
    bool visible = true;
    float scale_x = 1.25f;
    TestVec2 position{12.5f, 34.5f};
    void* parent = nullptr;
};

ARK_REFL_NOINLINE int32_t call_virtual_z(MockReflectedNode* node) { return node->get_local_z_order(); }
ARK_REFL_NOINLINE void call_virtual_set_tag(MockReflectedNode* node, int32_t v) { node->set_tag(v); }

std::shared_ptr<core::BindingProfile> build_mock_reflect_profile(const MockReflectedNode& sample) {
    auto profile = std::make_shared<core::BindingProfile>();
    profile->profile_id = "test-reflect-profile";
    profile->schema_version = 3;
    auto off = [&](const void* member) -> size_t {
        return static_cast<size_t>(
            reinterpret_cast<const uint8_t*>(member) - reinterpret_cast<const uint8_t*>(&sample));
    };
    profile->struct_offsets["CocosNodeOffsets.RefCount"] = off(&sample.ref_count);
    profile->struct_offsets["CocosNodeOffsets.Tag"] = off(&sample.tag);
    profile->struct_offsets["CocosNodeOffsets.Visible"] = off(&sample.visible);
    profile->struct_offsets["CocosNodeOffsets.ScaleX"] = off(&sample.scale_x);
    profile->struct_offsets["CocosNodeOffsets.Position"] = off(&sample.position);
    profile->struct_offsets["CocosNodeOffsets.Parent"] = off(&sample.parent);

    profile->vtable_slots["CocosNodeSlots.GetLocalZOrder"] = kFirstVSlot + 0;
    profile->vtable_slots["CocosNodeSlots.SetTag"] = kFirstVSlot + 1;
    profile->vtable_slots["CocosNodeSlots.GetTag"] = kFirstVSlot + 2;
    profile->vtable_slots["CocosNodeSlots.IsVisible"] = kFirstVSlot + 3;
    profile->vtable_slots["CocosNodeSlots.SetVisible"] = kFirstVSlot + 4;
    profile->vtable_slots["CocosNodeSlots.GetScaleX"] = kFirstVSlot + 5;
    profile->vtable_slots["CocosNodeSlots.SetScaleX"] = kFirstVSlot + 6;
    profile->class_vtable_lengths["N7cocos2d4NodeE"] = kFirstVSlot + 7;
    return profile;
}

class MockReflectHostPort final : public runtime::IReflectHostPort {
public:
    MockReflectHostPort(std::shared_ptr<core::BindingProfile> profile,
                        core::ShadowVTableManager* shadow)
        : profile_(std::move(profile)), shadow_(shadow) {}

    void bind_object_rtti(const void* obj, std::string rtti) {
        rtti_map_[obj] = std::move(rtti);
    }

    std::shared_ptr<const core::BindingProfile> binding_profile() const override { return profile_; }
    const core::RttiResolver* rtti_resolver() const override { return nullptr; }
    core::ShadowVTableManager* shadow_vtables() const override { return shadow_; }
    bool is_main_thread() const override { return main_thread_; }
    bool is_safe_mode() const override { return safe_mode_; }
    bool supports_native_game_abi() const override { return false; }

    std::string identify_rtti_class(const void* obj) const override {
        const auto it = rtti_map_.find(obj);
        return it != rtti_map_.end() ? it->second : std::string{};
    }

    bool track_object_lifetime(void* obj,
                               std::string_view expected_rtti,
                               void*** out_orig_vtable,
                               size_t* out_vtable_slots) override {
        if (!obj || !shadow_ || !profile_) return false;
        const auto len_it = profile_->class_vtable_lengths.find(std::string(expected_rtti));
        if (len_it == profile_->class_vtable_lengths.end()) return false;
        void** orig_vt = shadow_->original_vtable(obj);
        if (!orig_vt) orig_vt = *reinterpret_cast<void***>(obj);
        if (!shadow_->track(obj, {orig_vt, len_it->second, true})) return false;
        if (out_orig_vtable) *out_orig_vtable = orig_vt;
        if (out_vtable_slots) *out_vtable_slots = len_it->second;
        return true;
    }

    void track_existing_class_objects() override {}

    void on_mod_unloaded(std::string_view mod_id) override {
        if (shadow_ && !mod_id.empty()) (void)shadow_->unregister_mod(mod_id);
    }

    bool main_thread_ = true;
    bool safe_mode_ = false;

private:
    std::shared_ptr<core::BindingProfile> profile_;
    core::ShadowVTableManager* shadow_ = nullptr;
    std::unordered_map<const void*, std::string> rtti_map_;
};

void test_reflect_security_redlines_and_standard_readonly() {
    // 1. Compile-time metadata redline: forbidden classes must not exist in kClasses at all
    for (const auto& cls : bindings::reflection::kClasses) {
        ARK_CHECK(cls.name != "UserData" && cls.rtti != "UserData");
        ARK_CHECK(cls.name != "ScorePolicy" && cls.rtti != "ScorePolicy");
        ARK_CHECK(cls.name != "cocos2d::network::HttpClient");
    }
    ARK_CHECK(core::ModManifest::parse_capability_name("engine_reflect") == ARK_CAP_ENGINE_REFLECT);
    ARK_CHECK(core::ModManifest::capability_id_for_flag(ARK_CAP_ENGINE_REFLECT) == ARK_CAP_ID_ENGINE_REFLECT);
    ARK_CHECK(core::ModManifest::is_high_risk_capability_id("engine_reflect"));

    MockReflectedNode parent_node;
    parent_node.tag = 100;
    MockReflectedNode child_node;
    child_node.parent = &parent_node;

    auto profile = build_mock_reflect_profile(child_node);
    core::ShadowVTableManager shadow;
    MockReflectHostPort rhost(profile, &shadow);
    rhost.bind_object_rtti(&parent_node, "N7cocos2d4NodeE");
    rhost.bind_object_rtti(&child_node, "N7cocos2d4NodeE");

    MockReflectedNode forbidden_obj;
    rhost.bind_object_rtti(&forbidden_obj, "UserData");

    runtime::CocosBridge bridge(std::make_unique<MockNodeOps>());
    runtime::OnlineSyncIsolator isolator;
    isolator.set_sandbox_mode(ARK_SANDBOX_STANDARD);
    const uint64_t child_h = bridge.wrap_borrowed_node(&child_node, &parent_node);
    const uint64_t forbidden_h = bridge.wrap_borrowed_node(&forbidden_obj, &parent_node);

    TestLuaBindings bind;
    bind.ui = &bridge;
    bind.isolator = &isolator;
    bind.reflect_host = &rhost;
    bind.sandbox_mode = ARK_SANDBOX_STANDARD;
    TestLuaHost lua(bind);

    lua.set_mod_capabilities("mod.no_cap", ARK_CAP_HUD_OVERLAY);
    lua.set_mod_capabilities("mod.reader", ARK_CAP_ENGINE_REFLECT);

    // 2. Mod without engine_reflect permission is blocked from every ark.reflect API
    std::string err;
    ARK_CHECK(lua.execute_script("mod.no_cap", 0, R"LUA(
        local cls, e1 = ark.reflect.classes()
        assert(cls == nil and e1 ~= nil)
        local desc, e2 = ark.reflect.describe("cocos2d::Node")
        assert(desc == nil and e2 ~= nil)
        local ref, e3 = ark.reflect.wrap()
        assert(ref == nil and e3 ~= nil)
    )LUA", &err));

    // 3. Mod with engine_reflect in Standard mode: read-only whitelisted fields/getters OK,
    //    forbidden classes rejected, raw pointer addresses never exposed, mutations blocked!
    const std::string script =
        "local child_h = " + std::to_string(child_h) + "\n"
        "local forbidden_h = " + std::to_string(forbidden_h) + "\n"
        R"LUA(
        assert(ark.CAP_ENGINE_REFLECT == (1 << 15))
        local classes = ark.reflect.classes()
        assert(type(classes) == "table" and #classes >= 4)
        local seen_node = false
        for _, name in ipairs(classes) do
            assert(name ~= "UserData" and name ~= "ScorePolicy" and name ~= "cocos2d::network::HttpClient")
            if name == "cocos2d::Node" then seen_node = true end
        end
        assert(seen_node)

        local ud, uerr = ark.reflect.describe("UserData")
        assert(ud == nil and uerr ~= nil)
        local sp, serr = ark.reflect.describe("ScorePolicy")
        assert(sp == nil and serr ~= nil)
        local nd = ark.reflect.describe("cocos2d::Node")
        assert(nd ~= nil and nd.rtti == "N7cocos2d4NodeE" and #nd.fields >= 10 and #nd.methods >= 10)

        local bad_ref, bad_err = ark.reflect.wrap(forbidden_h)
        assert(bad_ref == nil and bad_err ~= nil)

        local ref = ark.reflect.wrap(child_h)
        assert(ref ~= nil and ref:is_valid())
        assert(ref:class_name() == "cocos2d::Node")
        assert(ref:rtti() == "N7cocos2d4NodeE")
        assert(getmetatable(ref) == "locked")
        local ts = tostring(ref)
        assert(ts == "ReflectRef<cocos2d::Node>", "must not leak raw address: " .. tostring(ts))

        -- Read whitelisted fields & inherited cocos2d::Ref field in Standard mode
        assert(ref:get("refCount") == 3)
        assert(ref:get("tag") == 42)
        assert(ref:get("visible") == true)
        assert(math.abs(ref:get("scaleX") - 1.25) < 1e-4)
        local pos = ref:get("position")
        assert(type(pos) == "table" and math.abs(pos.x - 12.5) < 1e-4 and math.abs(pos.y - 34.5) < 1e-4)

        -- Object pointer field returns a managed ReflectRef, NEVER a raw integer address!
        local pref = ref:get("parent")
        assert(type(pref) == "userdata" and pref:is_valid() and pref:get("tag") == 100)

        -- Read-only virtual getters work in Standard mode
        assert(ref:call("getLocalZOrder") == 11)
        assert(ref:call("getTag") == 42)
        assert(ref:call("isVisible") == true)

        -- Standard mode strictly blocks field writes, mutating calls, and vmethod hooks
        local ok_set, err_set = ref:set("tag", 99)
        assert(not ok_set and err_set ~= nil)
        local ok_call, err_call = ref:call("setTag", 99)
        assert(ok_call == nil and err_call ~= nil)
        local hid, err_hook = ark.reflect.hook_vmethod(ref, "getLocalZOrder", function() return 0 end)
        assert(hid == nil and err_hook ~= nil)

        -- Keep ref globally inside mod.reader to verify invalidation below
        _G.__saved_ref = ref
    )LUA";
    ARK_CHECK(lua.execute_script("mod.reader", 0, script, &err));
    ARK_CHECK(child_node.tag == 42);
    ARK_CHECK(!isolator.is_reflect_isolation_latched());
    ARK_CHECK(!isolator.is_session_modified());

    // 4. Handle invalidation (ABA-safe): destroyed handle fails is_valid() & get()
    ARK_CHECK(bridge.invalidate_node_tree(child_h));
    ARK_CHECK(lua.execute_script("mod.reader", 0, R"LUA(
        assert(not _G.__saved_ref:is_valid())
        local v, e = _G.__saved_ref:get("tag")
        assert(v == nil and e ~= nil)
    )LUA", &err));
}

void test_reflect_offline_mutations_vmethod_hooks_and_isolation() {
    MockReflectedNode node;
    void** const original_vt = *reinterpret_cast<void***>(&node);
    auto profile = build_mock_reflect_profile(node);
    core::ShadowVTableManager shadow;
    MockReflectHostPort rhost(profile, &shadow);
    rhost.bind_object_rtti(&node, "N7cocos2d4NodeE");

    runtime::CocosBridge bridge(std::make_unique<MockNodeOps>());
    runtime::OnlineSyncIsolator isolator;
    isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    const uint64_t h = bridge.wrap_borrowed_node(&node, &node);

    TestLuaBindings bind;
    bind.ui = &bridge;
    bind.isolator = &isolator;
    bind.reflect_host = &rhost;
    bind.sandbox_mode = ARK_SANDBOX_OFFLINE;
    TestLuaHost lua(bind);

    lua.set_mod_capabilities("mod.reflect_a", ARK_CAP_ENGINE_REFLECT);
    lua.set_mod_capabilities("mod.reflect_b", ARK_CAP_ENGINE_REFLECT);

    // 1. Offline field writes & mutating calls succeed, read-only fields remain blocked
    std::string err;
    const std::string script_a =
        "local h = " + std::to_string(h) + "\n"
        R"LUA(
        local ref = ark.reflect.wrap(h)
        assert(ref ~= nil and ref:is_valid())
        assert(ref:set("tag", 777))
        assert(ref:set("visible", false))
        assert(ref:set("scaleX", 2.5))
        assert(ref:set("position", { x = 120.0, y = 240.0 }))

        -- Inherited read-only field (refCount) is still rejected even in Offline mode
        local ro_ok, ro_err = ref:set("refCount", 99)
        assert(not ro_ok and ro_err ~= nil)

        -- Mutating virtual call works in Offline mode
        assert(ref:call("setVisible", true))
        assert(ref:call("isVisible") == true)

        -- Install Shadow VTable hook on getLocalZOrder (override return value via CANCEL_DEFAULT)
        local h1, e1 = ark.reflect.hook_vmethod(ref, "getLocalZOrder", { priority = 10 }, function(ctx)
            assert(ctx.self ~= nil and ctx.self:is_valid() and ctx.self:class_name() == "cocos2d::Node")
            assert(ctx.method == "getLocalZOrder")
            return ark.events.STOP | ark.events.CANCEL_DEFAULT, 4242
        end)
        assert(type(h1) == "number" and h1 > 0, tostring(e1))

        -- Install Shadow VTable hook on setTag (mutate scalar argument and propagate to original)
        local h2, e2 = ark.reflect.hook_vmethod(ref, "setTag", { priority = 5 }, function(ctx)
            ctx.args[1] = ctx.args[1] * 2
            return ark.events.PROPAGATE
        end)
        assert(type(h2) == "number" and h2 > 0, tostring(e2))
        _G.__hook_id = h1
    )LUA";
    ARK_CHECK(lua.execute_script("mod.reflect_a", 0, script_a, &err));

    // Verify fields updated
    ARK_CHECK(node.tag == 777);
    ARK_CHECK(node.visible == true);
    ARK_CHECK(std::fabs(node.scale_x - 2.5f) < 1e-4f);
    ARK_CHECK(std::fabs(node.position.x - 120.0f) < 1e-4f && std::fabs(node.position.y - 240.0f) < 1e-4f);
    ARK_CHECK(node.ref_count == 3);

    // 2. Verify hard OnlineSyncIsolator latch & *.lowiro.com physical block
    ARK_CHECK(isolator.is_reflect_isolation_latched());
    ARK_CHECK(isolator.should_force_result_not_saved("sayonarahatsukoi"));
    ARK_CHECK(isolator.should_block_online_submit("sayonarahatsukoi"));
    ARK_CHECK(isolator.should_block_http_score_upload("https://arcapi.lowiro.com/coffee/34/score/song"));
    ARK_CHECK(isolator.should_block_official_http_request("https://arcapi.lowiro.com/coffee/34/user/me"));
    // Latch MUST survive new gameplay session and explicit set_force_not_saved(false)
    isolator.begin_gameplay_session("sayonarahatsukoi");
    isolator.set_force_not_saved(false);
    ARK_CHECK(isolator.should_force_result_not_saved("sayonarahatsukoi"));
    ARK_CHECK(isolator.should_block_official_http_request("https://webapi.lowiro.com/webapi/user/me"));

    // 3. Verify live C++ virtual calls route through Lua Shadow VTable hooks
    ARK_CHECK(*reinterpret_cast<void***>(&node) != original_vt);
    ARK_CHECK(call_virtual_z(&node) == 4242);
    call_virtual_set_tag(&node, 150);
    ARK_CHECK(node.tag == 300);

    // 4. Verify cross-mod unhook ownership isolation: mod.reflect_b cannot unhook mod.reflect_a's hook
    ARK_CHECK(lua.execute_script("mod.reflect_b", 0, R"LUA(
        assert(ark.reflect.unhook(1) == false)
    )LUA", &err));
    ARK_CHECK(call_virtual_z(&node) == 4242);

    // 5. Verify unloading mod.reflect_a removes all hooks and restores original vptr 100%
    lua.remove_callbacks_for_mod("mod.reflect_a");
    ARK_CHECK(*reinterpret_cast<void***>(&node) == original_vt);
    ARK_CHECK(call_virtual_z(&node) == 11);
    call_virtual_set_tag(&node, 55);
    ARK_CHECK(node.tag == 55);
}

void test_ark_stdlib_readonly_sandbox_and_capability_enforcement() {
    auto ops = std::make_unique<MockNodeOps>();
    auto* root_raw = ops->alloc_node("scene");
    runtime::CocosBridge bridge(std::move(ops));
    runtime::UiTreeService tree(&bridge);
    runtime::LayoutEngine layout(bridge);
    tree.set_layout_engine(&layout);
    const uint64_t root_h = bridge.wrap_borrowed_node(root_raw, root_raw);

    core::ModBus bus;
    TestLuaBindings bind;
    bind.ui = &bridge;
    bind.ui_tree = &tree;
    bind.mod_bus = &bus;
    bind.sandbox_mode = ARK_SANDBOX_OFFLINE;
    TestLuaHost lua(bind);

    // Mod A has NO mod_script_root and NO HUD capability:
    //  - Can require all embedded ark_stdlib modules
    //  - Cannot mutate or rawset stdlib exports
    //  - Cannot traverse or require nonexistent stdlib paths
    //  - Cannot escalate privileges via ark_stdlib.ui_components
    lua.set_mod_capabilities("mod.unpriv_stdlib", ARK_CAP_NONE);
    std::string err;
    ARK_CHECK(lua.execute_script("mod.unpriv_stdlib", 0, R"LUA(
        local idx = require("ark_stdlib")
        assert(idx.version == "2.3.0" and #idx.modules == 8)
        local pkit = idx.load("parser_kit")
        assert(pkit.IR_VERSION == 1)
        assert(not pcall(function() pkit.IR_VERSION = 99 end))
        local sample_ir = assert(pkit.make_ir("song", "demo_ir", { id = "demo_ir" }))
        assert(sample_ir.kind == "song" and sample_ir.ir_version == 1)
        local data = idx.load("data")
        assert(not pcall(function() data.DELETE.tamper = 1 end))
        local sschema = data.schema("song")
        assert(sschema and sschema.fields.difficulties.required == true and sschema.fields.id.writable == false)
        local pops = assert(data.compile_patch({
            title_localized = { en = "Hi" },
            removed_key = data.DELETE,
            null_key = data.NULL,
        }))
        assert(#pops == 3)
        local edits = idx.load("text_edits")
        local raw = "AudioOffset:0\r\nTitle:名称\r\n-\r\n  (12,1); // keep\r\ntiming(0,123.456,4);\r\n"
        local parsed = ark.aff.parse(raw)
        local function original(text, range)
            return text:sub(range.source_start, range.source_end)
        end
        assert(original(raw, parsed.source_audio_offset) == "AudioOffset:0")
        assert(original(raw, parsed.source_headers[1]) == "Title:名称")
        local grouped = "TimingPointDensityFactor:1.00\n-\n  timinggroup(noinput){\n  (1,2);\n};"
        local doc = ark.aff.parse(grouped)
        assert(original(grouped, doc.source_density_factor) == "TimingPointDensityFactor:1.00")
        assert(doc.timing_groups[1].source_start == nil)
        assert(original(grouped, doc.timing_groups[2]) == "timinggroup(noinput){")
        assert(original(grouped, doc.events[1]) == "(1,2);")
        local tap = parsed.events[1]
        assert(raw:sub(tap.source_start, tap.source_end) == "(12,1);")
        local changed = assert(edits.apply(raw, {
            {first=#raw + 1, last=#raw, text="end"},
            {range=tap, expected="(12,1);", text="(13,2);"}
        }))
        assert(changed == raw:gsub("%(12,1%);", "(13,2);") .. "end")
        assert(edits.apply("abc", {{first=2, last=2, text=""}}) == "ac")
        assert(not edits.apply("abc", {{first=1,last=2,text=""},{first=2,last=3,text=""}}))
        assert(not edits.apply("abc", {{first=0,last=2,text=""}}))
        assert(not edits.apply("abc", {{first=1,last=1,text="",expected="z"}}))
        assert(not edits.apply("abc", {[2]={first=1,last=1,text=""}}))
        local ev = require("ark_stdlib.event_helpers")
        local lp = require("ark_stdlib.layout_presets")
        local ui = require("ark_stdlib.ui_components")
        local tk = require("ark_stdlib.theme_kit")
        local pk = require("ark_stdlib.practice_kit")

        -- Read-only enforcement (both direct assignment and rawset blocked)
        assert(not pcall(function() ev.STOP = 999 end))
        assert(not pcall(rawset, ev, "STOP", 999))
        assert(not pcall(function() idx.modules[1] = "tampered" end))

        -- Path traversal / unknown stdlib module rejected without falling through to host FS
        assert(not pcall(require, "ark_stdlib.does_not_exist"))
        assert(not pcall(require, "ark_stdlib/../host_secret"))
        assert(not pcall(require, "ark_stdlib/../../etc/passwd"))

        -- Pure Lua helpers work cleanly
        assert(pk.format_time_ms(83400) == "1:23.4")
        local a, b = pk.clamp_ab_range(1000, 1200, 60000, 2000)
        assert(a == 1000 and b == 3000)
        assert(math.abs(pk.snap_rate(0.73, 0.5, 2.0, 0.05) - 0.75) < 1e-4)

        -- Capability enforcement: calling ui_components without hud_overlay cannot create nodes
        local card = ui.create_card(1, { title = "Blocked" })
        assert(card == nil)
    )LUA", &err));

    // Mod B has HUD capability: ui_components.create_modal + layout_presets + theme_kit.scene_state work end-to-end
    lua.set_mod_capabilities("mod.priv_stdlib", ARK_CAP_HUD_OVERLAY);
    const std::string priv_script =
        "local root_h = " + std::to_string(root_h) + "\n"
        R"LUA(
        local ui = require("ark_stdlib.ui_components")
        local lp = require("ark_stdlib.layout_presets")
        local tk = require("ark_stdlib.theme_kit")

        local sr = lp.safe_rect(10)
        assert(sr.width > 0 and sr.height > 0)
        local modal = ui.create_modal(root_h, {
            title = "Stdlib Modal",
            message = "Declarative layout modal",
            buttons = { { text = "Confirm" }, { text = "Cancel" } },
        })
        assert(modal ~= nil and modal.root ~= 0 and #modal.buttons == 2)
        local st = tk.scene_state(root_h, "demo")
        st.marker = 123
        assert(tk.scene_state(root_h, "demo").marker == 123)
        modal.close()
    )LUA";
    ARK_CHECK(lua.execute_script("mod.priv_stdlib", 0, priv_script, &err));
}

void test_upgraded_six_examples_v2_manifests_and_sandbox_execution() {
    const fs::path examples_dir = fs::exists("examples") ? fs::path("examples") : fs::path("../examples");
    const auto scanned = runtime::ModScanner::scan_directory(examples_dir.generic_string());

    const std::vector<std::string> expected_ids = {
        "ark.arctap_sfx_patch",
        "demo.hitbox_visualizer",
        "demo.judgement_bar",
        "ark.practice",
        "ark.custom_importer",
        "ark.theme.gemini_hakimi",
    };

    const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path tmp = fs::temp_directory_path() / ("ark_wp220_examples_" + std::to_string(nonce));
    std::error_code ec;
    fs::create_directories(tmp / "mod_data", ec);
    fs::create_directories(tmp / "store", ec);
    fs::create_directories(tmp / "stage", ec);

    runtime::CocosBridge bridge(std::make_unique<MockNodeOps>());
    runtime::UiTreeService tree(&bridge);
    runtime::SettingsRegistry settings;
    runtime::ModStorageService storage((tmp / "mod_data").generic_string());
    runtime::PlatformBridgeService platform((tmp / "store").generic_string(), (tmp / "stage").generic_string());
    runtime::GameplayContext gameplay(&bridge, nullptr);
    core::ModBus bus;

    TestLuaBindings bind;
    bind.ui = &bridge;
    bind.ui_tree = &tree;
    bind.settings = &settings;
    bind.storage = &storage;
    bind.platform_bridge = &platform;
    bind.gameplay = &gameplay;
    bind.mod_bus = &bus;
    bind.sandbox_mode = ARK_SANDBOX_OFFLINE;
    TestLuaHost lua(bind);

    for (const auto& id : expected_ids) {
        const auto it = std::find_if(scanned.begin(), scanned.end(),
                                     [&](const core::ModManifest& mf) { return mf.id == id; });
        ARK_CHECK(it != scanned.end());
        ARK_CHECK(it->manifest_version == 2);
        ARK_CHECK(it->version == (core::SemVer{2, 0, 0}));
        ARK_CHECK(!it->settings.empty());
        ARK_CHECK(settings.sync_declarative_mod_settings(*it) == it->settings.size());

        lua.set_mod_capabilities(it->id, it->capabilities);
        lua.set_mod_experimental_apis(it->id, it->experimental_apis);
        std::string err;
        ARK_CHECK(lua.execute_file(it->id, it->priority, it->entry_script, &err));
    }

    // Verify upgraded examples registered typed ark.dispatch RPCs
    std::string reply;
    ARK_CHECK(bus.call_dispatch("ark.practice:get_range", 0, "null", reply) == ARK_DISPATCH_OK);
    ARK_CHECK(reply.find("\"rate\"") != std::string::npos);
    ARK_CHECK(bus.call_dispatch("ark.custom_importer:status", 0, "null", reply) == ARK_DISPATCH_OK);
    ARK_CHECK(reply.find("\"custom\"") != std::string::npos);

    fs::remove_all(tmp, ec);
}

} // namespace

ARK_REGISTER_TEST(wp220, test_reflect_security_redlines_and_standard_readonly);
ARK_REGISTER_TEST(wp220, test_reflect_offline_mutations_vmethod_hooks_and_isolation);
ARK_REGISTER_TEST(wp220, test_ark_stdlib_readonly_sandbox_and_capability_enforcement);
ARK_REGISTER_TEST(wp220, test_upgraded_six_examples_v2_manifests_and_sandbox_execution);

} // namespace ark::tests
