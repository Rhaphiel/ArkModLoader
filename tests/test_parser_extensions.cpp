#include "support/test_assert.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_lua_host.hpp"
#include "support/test_nodes.hpp"

#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "ark/core/native_hook_registry.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "ark/core/vfs.hpp"
#include "chart_service/catalog_service.hpp"
#include "chart_service/live_catalog_service.hpp"
#include "chart_service/parser_extension_service.hpp"
#include "gameplay_service/gameplay_context.hpp"
#include "hook_service/hook_arbitration_service.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "song_select_service/song_select_service.hpp"
#include "ui_service/cocos_bridge.hpp"

namespace ark::tests {
namespace {

using namespace ark::core;
using namespace ark::runtime;
namespace fs = std::filesystem;

struct ParserTestFixture {
    VirtualFileSystem vfs;
    OnlineSyncIsolator isolator;
    CatalogService catalog;
    ParserExtensionService parser_ext;
    LiveCatalogService live;
    DummyBinaryImage fake_image;
    RttiResolver rtti;
    WritableVTableHookBackend hook_backend;
    NativeHookRegistry hook_reg;
    std::unique_ptr<CocosBridge> bridge;
    HookArbitrationService hook_arb;
    GameplayContext gameplay;
    SongSelectService song_select;
    void* ss_scene = nullptr;
    std::string launched_song_id;
    int32_t launched_difficulty = -1;
    int32_t launch_count = 0;

    ParserTestFixture()
        : isolator(),
          catalog(nullptr, nullptr, nullptr),
          parser_ext(nullptr),
          live(&vfs, &catalog, nullptr, &isolator, nullptr, nullptr),
          rtti(fake_image),
          hook_reg(&fake_image, &hook_backend),
          bridge([this]() {
              auto ops = std::make_unique<MockNodeOps>();
              ss_scene = ops->alloc_node("SongSelectScene");
              return std::make_unique<CocosBridge>(std::move(ops));
          }()),
          gameplay(bridge.get(), nullptr),
          song_select(fake_image, rtti, hook_reg, bridge.get(), &catalog, nullptr) {
        isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        catalog.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        gameplay.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        catalog.set_asset_reader([](std::string_view vpath) -> std::optional<std::string> {
            if (vpath == "songs/packlist") return std::string(R"({"packs":[]})");
            if (vpath == "songs/songlist") return std::string(R"({"songs":[]})");
            return std::nullopt;
        });
        (void)catalog.reload();

        live.set_parser_extensions(&parser_ext);
        live.set_catalog_invalidator([this](const CatalogInvalidation& inv) {
            if (inv.song_select) song_select.invalidate_song_cache(inv.song_ids);
        });

        const ArkNodeHandle root_h = bridge->register_scene_root(ss_scene, "SongSelectScene");
        song_select.bind_hook_arbitration(&hook_arb);
        song_select.bind_gameplay(&gameplay);
        song_select.bind_parser_extensions(&parser_ext);
        song_select.attach_scene(ss_scene, root_h, true);
        song_select.set_retry_launcher([this](std::string_view sid, int32_t diff, int32_t, std::string*) {
            launched_song_id = std::string(sid);
            launched_difficulty = diff;
            ++launch_count;
            return true;
        });
    }

    bool run_lua(TestLuaHost& lua, std::string_view mod_id, std::string_view src) {
        std::string err;
        if (!lua.execute_script(mod_id, 0, src, &err)) {
            std::cerr << "[LUA ERROR in " << mod_id << "] " << err << "\n";
            return false;
        }
        return true;
    }

    TestLuaBindings make_bindings() {
        TestLuaBindings b;
        b.vfs = &vfs;
        b.isolator = &isolator;
        b.catalog = &catalog;
        b.live_catalog = &live;
        b.parser_ext = &parser_ext;
        b.song_select = &song_select;
        b.gameplay = &gameplay;
        b.hooks = &hook_arb;
        b.ui = bridge.get();
        b.sandbox_mode = ARK_SANDBOX_OFFLINE;
        return b;
    }
};

// -----------------------------------------------------------------------------
// Test 1 (E2a): 4 Parser Modes (observe/transform/extend/replace), 7-layer
// describe(), replace zero-native-call bypass, explicit call_original/call_next,
// recursion/duplicate guards, restore, and unsupported-target rejection.
// -----------------------------------------------------------------------------
void test_parser_four_modes_delegation_guards_and_replace_bypass() {
    ParserTestFixture fx;
    TestLuaHost lua(fx.make_bindings());
    lua.set_mod_capabilities("mod.parser_a", ARK_CAP_CUSTOM_CHART | ARK_CAP_SONG_SELECT);
    lua.set_mod_capabilities("mod.parser_b", ARK_CAP_CUSTOM_CHART | ARK_CAP_SONG_SELECT);

    std::string err;
    ARK_CHECK(lua.execute_script("mod.parser_a", 0, R"LUA(
        -- 1. List & 7-layer honest describe()
        local listed = ark.parser.list()
        assert(type(listed.targets) == "table" and #listed.targets == 4)

        local desc = ark.parser.describe("song")
        assert(desc and desc.target == "song" and desc.supports_replace == true)
        assert(type(desc.layers) == "table" and #desc.layers == 7)
        local seen_layers = {}
        for _, l in ipairs(desc.layers) do seen_layers[l.layer] = l.status end
        assert(seen_layers.lex == "supported")
        assert(seen_layers.parse == "supported")
        assert(seen_layers.compile_construct == "host_only")
        assert(seen_layers.logic == "supported")
        assert(seen_layers.render == "unsupported")
        assert(seen_layers.judgement == "unsupported")
        assert(seen_layers.lifecycle == "supported")

        -- Refusing silent downgrade on unsupported target
        local bad_desc = ark.parser.describe("unknown_target")
        assert(bad_desc and bad_desc.supports_replace == false)
        local bad_h, bad_err = ark.parser.replace("unknown_target", function() return nil end)
        assert(bad_h == nil and type(bad_err) == "string")

        local sample = ark.json.encode({
            id = "mode_song",
            set = "mode_pack",
            title_localized = { en = "Mode Song" },
            artist = "Base Artist",
            bpm = "150",
            bpm_base = 150,
            difficulties = { { ratingClass = 2, rating = 9 } },
            extra_note = "raw_ext",
        })

        -- 2. Observe mode: read-only, native parse runs
        local observed_id = nil
        local h_obs = assert(ark.parser.register("song", "observe", function(ir, ctx)
            observed_id = ir.id
            ir.fields.artist = "MUTATED_IN_OBSERVE_IGNORED"
        end))
        local r_obs = ark.parser.parse("song", sample)
        assert(r_obs.ok and observed_id == "mode_song")
        assert(r_obs.ir.fields.artist == "Base Artist")
        assert(r_obs.replaced_native == false)
        local d1 = ark.parser.get_diagnostics()
        assert((d1.native_parse_calls.song or 0) == 1)
        assert(ark.parser.restore(h_obs))

        -- 3. Transform mode: rewrites text before built-in parse
        local h_tr = assert(ark.parser.register("song", "transform", function(text)
            return text:gsub("Base Artist", "Transformed Artist")
        end))
        local r_tr = ark.parser.parse("song", sample)
        assert(r_tr.ok and r_tr.ir.fields.artist == "Transformed Artist")
        assert(r_tr.replaced_native == false)
        local d2 = ark.parser.get_diagnostics()
        assert((d2.native_parse_calls.song or 0) == 2)
        assert(ark.parser.restore(h_tr))

        -- 4. Extend mode: intercepts unknown field explicitly via on_unknown
        local h_unk = ark.parser.on_unknown("song", function(seg)
            if seg.key == "extra_note" then
                return { action = "transform", value = "EXTENDED_VAL" }
            end
            return "keep"
        end)
        local r_ext = ark.parser.parse("song", sample)
        assert(r_ext.ok and r_ext.ir.fields.extra_note == "EXTENDED_VAL")
        assert(r_ext.replaced_native == false)
        assert((ark.parser.get_diagnostics().native_parse_calls.song or 0) == 3)
        assert(ark.parser.unregister(h_unk))

        -- 5. Replace mode: native parser MUST NOT run (native_parse_calls delta == 0!)
        local before_native = ark.parser.get_diagnostics().native_parse_calls.song or 0
        local h_rep = assert(ark.parser.replace("song", function(input, ctx)
            return {
                ir_version = 1,
                kind = "song",
                id = "mode_song",
                source = { origin = ctx.origin, format = "custom_replace", mode_used = "replace" },
                fields = {
                    id = "mode_song",
                    set = "mode_pack",
                    title_localized = { en = "Replaced Title" },
                    artist = "Replaced Artist",
                    bpm = "180",
                    bpm_base = 180,
                    difficulties = { { ratingClass = 2, rating = 10 } },
                },
                children = { { ratingClass = 2, rating = 10 } },
                refs = { { kind = "pack", id = "mode_pack", field = "set" } },
                unknown = {},
                diagnostics = {},
            }
        end, { priority = 10 }))

        local r_rep = ark.parser.parse("song", "NOT EVEN VALID JSON <<<>>>")
        assert(r_rep.ok and r_rep.replaced_native == true)
        assert(r_rep.ir.fields.artist == "Replaced Artist")
        local d_rep = ark.parser.get_diagnostics()
        assert((d_rep.native_parse_calls.song or 0) == before_native,
               "replace mode must not call native parser!")
        assert((d_rep.replace_bypass_calls.song or 0) == 1)

        -- 6. Replace failure MUST NOT silently downgrade to native parser!
        local h_fail = assert(ark.parser.replace("song", function()
            return nil, "intentional replace failure"
        end, { priority = 50 }))
        local r_fail = ark.parser.parse("song", sample)
        assert(not r_fail.ok and r_fail.error:find("intentional replace failure"))
        assert((ark.parser.get_diagnostics().native_parse_calls.song or 0) == before_native,
               "replace failure must never silently fall back to native!")
        assert(ark.parser.restore(h_fail))

        -- 7. Priority chain + call_next + duplicate call_next guard + replace end-of-chain error
        local dup_err = nil
        local h_chain_top = assert(ark.parser.replace("song", function(input, ctx)
            local first = ark.parser.call_next(ctx)
            assert(first.ok and first.ir.fields.artist == "Replaced Artist")
            local second = ark.parser.call_next(ctx)
            assert(not second.ok)
            dup_err = second.error
            first.ir.fields.artist = first.ir.fields.artist .. "+ChainTop"
            return first.ir
        end, { priority = 30 }))
        local r_chain = ark.parser.parse("song", "CUSTOM_FORMAT_TEXT")
        assert(r_chain.ok and r_chain.ir.fields.artist == "Replaced Artist+ChainTop")
        assert(dup_err and dup_err:find("Duplicate call_next"))
        assert((ark.parser.get_diagnostics().native_parse_calls.song or 0) == before_native)
        assert(ark.parser.restore(h_chain_top))
        assert(ark.parser.restore(h_rep))

        -- End of replace chain calling call_next must error instead of invoking native
        local end_err = nil
        local h_end = assert(ark.parser.replace("song", function(input, ctx)
            local nxt = ark.parser.call_next(ctx)
            end_err = nxt.error
            return nil, nxt.error
        end, { priority = 10 }))
        local r_end = ark.parser.parse("song", sample)
        assert(not r_end.ok and end_err and end_err:find("End of replace handler chain"))
        assert((ark.parser.get_diagnostics().native_parse_calls.song or 0) == before_native)
        assert(ark.parser.restore(h_end))

        -- 8. Explicit call_original works (increments native_parse_calls)
        local h_orig = assert(ark.parser.replace("song", function(input, ctx)
            local orig = ark.parser.call_original(ctx)
            assert(orig.ok and orig.ir.fields.artist == "Base Artist")
            orig.ir.fields.artist = "Wrapped Original"
            return orig.ir
        end, { priority = 20 }))
        local r_orig = ark.parser.parse("song", sample)
        assert(r_orig.ok and r_orig.ir.fields.artist == "Wrapped Original")
        assert(r_orig.replaced_native == false)
        assert((ark.parser.get_diagnostics().native_parse_calls.song or 0) == before_native + 1)

        -- Restore by target name removes remaining caller handlers
        local restored_ok, restored_n = ark.parser.restore("song")
        assert(restored_ok and restored_n == 1)
    )LUA", &err));
}

// -----------------------------------------------------------------------------
// Test 2 (E2a): Unknown statements/fields (keep/transform/reject), grammar
// conflict policies (reject/override/priority), AFF stage hooks & on_error.
// -----------------------------------------------------------------------------
void test_parser_unknown_segments_grammars_aff_hooks_and_errors() {
    ParserTestFixture fx;
    TestLuaHost lua(fx.make_bindings());
    lua.set_mod_capabilities("mod.g1", ARK_CAP_CUSTOM_CHART);
    lua.set_mod_capabilities("mod.g2", ARK_CAP_CUSTOM_CHART);

    std::string err;
    ARK_CHECK(lua.execute_script("mod.g1", 0, R"LUA(
        _G.captured_errors = {}
        ark.parser.on_error("aff", function(diag)
            _G.captured_errors[#_G.captured_errors + 1] = diag
        end)

        -- Grammar conflict policy: reject
        local g1 = assert(ark.parser.register_grammar({
            target = "aff",
            name = "beam_syntax",
            keywords = { "mybeam" },
            conflict_policy = "reject",
            priority = 10,
        }))
        assert(g1 > 0)

        -- Grammar with priority policy so mod.g2 can coexist
        assert(ark.parser.register_grammar({
            target = "aff",
            name = "wave_a",
            keywords = { "mywave" },
            conflict_policy = "priority",
            priority = 10,
        }))
    )LUA", &err));

    ARK_CHECK(lua.execute_script("mod.g2", 0, R"LUA(
        -- Overlapping "mybeam" with mod.g1's reject grammar MUST fail and log conflict
        local g_bad, g_err = ark.parser.register_grammar({
            target = "aff",
            name = "beam_clash",
            keywords = { "mybeam" },
            conflict_policy = "override",
            priority = 100,
        })
        assert(g_bad == nil and type(g_err) == "string")

        -- Overlapping "mywave" with priority policy succeeds
        local g_ok = assert(ark.parser.register_grammar({
            target = "aff",
            name = "wave_b",
            keywords = { "mywave" },
            conflict_policy = "priority",
            priority = 20,
        }))
        assert(g_ok > 0)
        assert(#ark.parser.get_diagnostics().conflicts >= 1)
    )LUA", &err));

    ARK_CHECK(lua.execute_script("mod.g1", 0, R"LUA(
        local aff_src = table.concat({
            "AudioOffset:0",
            "CustomHeader:v1",
            "-",
            "timing(0,180.00,4.00);",
            "mybeam(100,200);",
            "mystery_cmd(500,1);",
        }, "\n") .. "\n"

        -- Tokenize + statement hook on AFF
        local h_tok = ark.parser.on_tokenize("aff", function(text)
            return { { kind = "len", value = #text } }
        end)
        local h_stmt = ark.parser.on_statement("aff", function(stmt)
            if stmt.keyword == "mybeam" then
                stmt.type = "beam_event"
                stmt.handled = true
                return stmt
            end
            return nil
        end)

        -- 1. Unknown keep
        local h_unk = ark.parser.on_unknown("aff", function(seg) return "keep" end)
        local r_keep = ark.parser.parse("aff", aff_src)
        assert(r_keep.ok)
        assert(r_keep.ir.fields.tokens and r_keep.ir.fields.tokens[1].kind == "len")
        assert(#r_keep.ir.unknown == 1)
        assert(r_keep.ir.unknown[1].keyword == "mystery_cmd")
        assert(r_keep.ir.unknown[1].disposition == "keep")
        assert(r_keep.ir.unknown[1].line == 6)
        local saw_beam = false
        for _, ch in ipairs(r_keep.ir.children) do
            if ch.type == "beam_event" then saw_beam = true end
        end
        assert(saw_beam)
        ark.parser.unregister(h_unk)

        -- 2. Unknown transform
        local h_utr = ark.parser.on_unknown("aff", function(seg)
            if seg.keyword == "mystery_cmd" then
                return { action = "transform", value = { type = "resolved_mystery", time = 500 } }
            end
            return "keep"
        end)
        local r_utr = ark.parser.parse("aff", aff_src)
        assert(r_utr.ok and r_utr.ir.unknown[1].disposition == "transformed")
        local saw_resolved = false
        for _, ch in ipairs(r_utr.ir.children) do
            if ch.type == "resolved_mystery" then saw_resolved = true end
        end
        assert(saw_resolved)
        ark.parser.unregister(h_utr)

        -- 3. Unknown reject triggers on_error with exact line number and fails cleanly
        local err_before = #_G.captured_errors
        local h_urej = ark.parser.on_unknown("aff", function(seg)
            return { action = "reject", reason = "forbidden statement " .. tostring(seg.keyword) }
        end)
        local r_rej = ark.parser.parse("aff", aff_src)
        assert(not r_rej.ok and r_rej.error:find("forbidden statement mystery_cmd"))
        assert(#_G.captured_errors == err_before + 1)
        assert(_G.captured_errors[#_G.captured_errors].line == 6)
        assert(_G.captured_errors[#_G.captured_errors].stage == "unknown")
        ark.parser.unregister(h_urej)
        ark.parser.unregister(h_tok)
        ark.parser.unregister(h_stmt)

        -- 4. ark.aff.parse honors before_parse & validator diagnostics
        local h_bp = ark.parser.on_before_parse("aff", function(text)
            return text:gsub("AudioOffset:0", "AudioOffset:42")
        end)
        local h_val = ark.parser.register_validator("aff", function(ir)
            return { { code = "custom_warn", severity = "warning", message = "checked by validator" } }
        end)
        local doc = ark.aff.parse("AudioOffset:0\n-\ntiming(0,120.00,4.00);\n")
        assert(doc.audio_offset == 42)
        local found_warn = false
        for _, w in ipairs(doc.warnings) do
            if w:find("checked by validator") then found_warn = true end
        end
        assert(found_warn)
        ark.parser.unregister(h_bp)
        ark.parser.unregister(h_val)
    )LUA", &err));
}

// -----------------------------------------------------------------------------
// Test 3 (E2b + E2c): Two different source formats (custom KV vs JSON) producing
// semantically equivalent Unified IR -> ark.object lifecycle -> identical runtime
// behavior without re-parsing native text, plus handle invalidation & rollback.
// -----------------------------------------------------------------------------
void test_unified_ir_dual_formats_object_lifecycle_and_publish() {
    ParserTestFixture fx;
    TestLuaHost lua(fx.make_bindings());
    lua.set_mod_capabilities("mod.dual_fmt", ARK_CAP_CUSTOM_CHART | ARK_CAP_SONG_SELECT);

    ARK_CHECK(fx.run_lua(lua, "mod.dual_fmt", R"LUA(
        -- Register a custom non-JSON key=value decoder producing Unified IR directly
        assert(ark.parser.register_decoder("kv", function(raw, ctx)
            local kv = {}
            for line in (raw .. "\n"):gmatch("([^\r\n]+)\n") do
                local k, v = line:match("^([%w_]+)=(.*)$")
                if k then kv[k] = v end
            end
            local rating = tonumber(kv.rating) or 8
            local bpm_num = tonumber(kv.bpm) or 140
            local diff = { ratingClass = 2, rating = rating }
            return {
                ir_version = 1,
                kind = "song",
                id = kv.id,
                source = { origin = ctx.origin, format = "kv", mode_used = "replace" },
                fields = {
                    id = kv.id,
                    set = kv.set,
                    title_localized = { en = kv.title },
                    artist = kv.artist,
                    bpm = tostring(bpm_num),
                    bpm_base = bpm_num,
                    difficulties = { diff },
                    origin_tag = kv.tag,
                },
                children = { diff },
                refs = { { kind = "pack", id = kv.set, field = "set" } },
                unknown = {},
                diagnostics = {},
            }
        end, { target = "song", priority = 20 }))

        -- Verify describe("song") now lists "kv" in input_formats
        local d_song = ark.parser.describe("song")
        local saw_kv = false
        for _, f in ipairs(d_song.input_formats) do if f == "kv" then saw_kv = true end end
        assert(saw_kv)

        -- Create & publish pack via ark.object lifecycle
        local hp = assert(ark.object.create("pack", {
            id = "dual_pack",
            fields = { id = "dual_pack", name_localized = { en = "Dual Pack" } },
        }))
        -- Publishing unconstructed draft without auto_construct must fail
        local pub_draft = ark.object.publish(hp)
        assert(not pub_draft.ok and pub_draft.state == "draft")
        assert(ark.object.construct(hp))
        assert(ark.object.validate(hp).ok)
        local pub_p = ark.object.publish(hp)
        assert(pub_p.ok and pub_p.state == "published" and pub_p.generation == 1)
        -- Published handle is read-only
        local ro_ok = ark.object.set_field(hp, "name_localized.en", "Illegal")
        assert(not ro_ok)

        -- Format A (custom KV) -> Unified IR A -> ark.object -> publish (0 native parse calls!)
        local native_before_kv = ark.parser.get_diagnostics().native_parse_calls.song or 0
        local kv_src = "id=dual_song_kv\nset=dual_pack\ntitle=Dual Harmony\nartist=Dual Artist\nbpm=165\nrating=10\ntag=SAME\n"
        local p_kv = ark.parser.parse("song", kv_src, { format = "kv" })
        assert(p_kv.ok and p_kv.replaced_native == true)

        local h_kv = assert(ark.object.create("song", { ir = p_kv.ir }))
        assert(ark.object.get_field(h_kv, "title_localized.en") == "Dual Harmony")
        assert(ark.object.get_field(h_kv, "origin_tag") == "SAME")
        assert(ark.object.construct(h_kv))
        assert(ark.object.validate(h_kv).ok)
        local pub_kv = ark.object.publish(h_kv, { strict_refs = true })
        assert(pub_kv.ok and pub_kv.generation == 1 and pub_kv.state == "published")
        assert((ark.parser.get_diagnostics().native_parse_calls.song or 0) == native_before_kv,
               "KV -> IR -> object -> publish must never invoke native text re-parse!")

        -- Format B (standard JSON) -> Unified IR B -> ark.object -> publish
        local json_src = ark.json.encode({
            id = "dual_song_json",
            set = "dual_pack",
            title_localized = { en = "Dual Harmony" },
            artist = "Dual Artist",
            bpm = "165",
            bpm_base = 165,
            difficulties = { { ratingClass = 2, rating = 10 } },
            origin_tag = "SAME",
        })
        local p_json = ark.parser.parse("song", json_src, { format = "json" })
        assert(p_json.ok)
        assert(p_kv.ir.fields.title_localized.en == p_json.ir.fields.title_localized.en)
        assert(p_kv.ir.fields.artist == p_json.ir.fields.artist)
        assert(p_kv.ir.fields.bpm_base == p_json.ir.fields.bpm_base)
        assert(p_kv.ir.fields.origin_tag == p_json.ir.fields.origin_tag)

        local h_json = assert(ark.object.create("song", { ir = p_json.ir }))
        assert(ark.object.construct(h_json))
        local pub_json = ark.object.publish(h_json, { strict_refs = true })
        assert(pub_json.ok and pub_json.generation == 1)

        -- Both songs behave identically in SongSelect and launch!
        local vis = ark.song_select.get_visible_songs("dual_pack")
        assert(#vis == 2)
        local by_id = {}
        for _, row in ipairs(vis) do by_id[row.id] = row end
        assert(by_id.dual_song_kv.display_title == by_id.dual_song_json.display_title)
        assert(by_id.dual_song_kv.display_artist == by_id.dual_song_json.display_artist)
        assert(ark.play.launch("dual_song_kv", 2))
        assert(ark.play.launch("dual_song_json", 2))

        -- Invalid publish (missing pack ref with strict_refs) rolls back cleanly without polluting catalog
        local h_bad = assert(ark.object.create("song", {
            id = "broken_song",
            fields = {
                id = "broken_song",
                set = "nonexistent_pack",
                title_localized = { en = "Broken" },
                artist = "Nobody",
                bpm = "100",
                bpm_base = 100,
                difficulties = { { ratingClass = 2, rating = 5 } },
            },
        }))
        assert(ark.object.construct(h_bad))
        local pub_bad = ark.object.publish(h_bad, { strict_refs = true })
        assert(not pub_bad.ok)
        assert(ark.catalog.get_song("broken_song") == nil)
        assert(ark.object.release(h_bad))
        local insp_rel = ark.object.inspect(h_bad)
        assert(not insp_rel.valid and insp_rel.state == "released")
        local v_rel, e_rel = ark.object.get_field(h_bad, "id")
        assert(v_rel == nil and e_rel ~= nil)

        -- Re-publish same song ID -> mints generation 2 AND invalidates old handle h_kv!
        local h_kv2 = assert(ark.object.create("song", { ir = p_kv.ir }))
        assert(ark.object.set_field(h_kv2, "title_localized.en", "Dual Harmony v2"))
        assert(ark.object.construct(h_kv2))
        local pub_kv2 = ark.object.publish(h_kv2, { strict_refs = true })
        assert(pub_kv2.ok and pub_kv2.generation == 2)
        local insp_old = ark.object.inspect(h_kv)
        assert(not insp_old.valid and insp_old.state == "invalidated")
        local old_val, old_err = ark.object.get_field(h_kv, "id")
        assert(old_val == nil and old_err ~= nil)
        assert(ark.object.get_field(h_kv2, "title_localized.en") == "Dual Harmony v2")

        -- Removing song via catalog transaction invalidates h_kv2 too!
        local tx_rm = ark.catalog.apply_changes({
            ops = { { op = "remove", kind = "song", id = "dual_song_kv" } },
        })
        assert(tx_rm.ok)
        local insp_kv2 = ark.object.inspect(h_kv2)
        assert(not insp_kv2.valid and insp_kv2.state == "invalidated")
    )LUA"));
    ARK_CHECK(fx.launch_count == 2);
}

// -----------------------------------------------------------------------------
// Test 4 (E2 Core): Full custom-field lifecycle (before_parse -> rename_from &
// migrate -> after_parse rollback -> validator -> on_object_created handle ->
// real SongSelect & launch consumers -> broken callback fallback -> diagnostics
// -> mod unload cleanup & display revert).
// -----------------------------------------------------------------------------
void test_custom_field_end_to_end_migration_consumers_fallback_and_unload() {
    ParserTestFixture fx;
    TestLuaHost lua(fx.make_bindings());
    lua.set_mod_capabilities("mod.field_e2e", ARK_CAP_CUSTOM_CHART | ARK_CAP_SONG_SELECT);
    lua.set_mod_capabilities("mod.field_clash", ARK_CAP_CUSTOM_CHART);

    ARK_CHECK(fx.run_lua(lua, "mod.field_e2e", R"LUA(
        _G.created_events = {}
        _G.launch_saw_badge = nil

        -- Register consumed field with rename_from migration + callback transform + default
        assert(ark.parser.register_field({
            target = "song",
            key = "subtitle_badge",
            type = "string",
            default = "STD",
            rename_from = "legacy_badge",
            migrate = function(val) return string.upper(tostring(val)) end,
        }))

        -- Register intentionally unconsumed field & unmet-capability type for diagnostics
        assert(ark.parser.register_field({
            target = "song",
            key = "unused_meta",
            type = "string",
            default = "none",
        }))
        assert(ark.parser.register_type({
            target = "song",
            name = "custom_shader_fx",
            required_capabilities = { "nonexistent.host.capability" },
            consumer_stage = "render",
            doc = "Requires unavailable capability to test unmet_types",
        }))

        -- on_before_parse + valid on_after_parse + broken on_after_parse (rolled back!)
        ark.parser.on_before_parse("song", function(text)
            return text:gsub("__TRIM__", "")
        end)
        ark.parser.on_after_parse("song", function(ir)
            ir.fields.parsed_marker = true
            return ir
        end, 20)
        ark.parser.on_after_parse("song", function()
            return { broken_not_an_ir = true } -- must be rolled back safely!
        end, 10)

        -- Validator
        ark.parser.register_validator("song", function(ir)
            if ir.fields.subtitle_badge == "FORBIDDEN" then
                return { { code = "bad_badge", severity = "error", path = "/subtitle_badge", message = "Forbidden badge" } }
            end
            return {}
        end)

        -- Track on_object_created handles
        ark.parser.on_object_created("song", function(info)
            _G.created_events[#_G.created_events + 1] = info
        end)

        -- Broken consumer callback throws error; sibling real consumer must still apply!
        ark.parser.on_field_apply("song", "subtitle_badge", "song_select_display", function()
            error("simulated consumer crash")
        end, 50)
        ark.parser.on_field_apply("song", "subtitle_badge", "song_select_display", function(val, ctx)
            return { title = "[" .. tostring(val) .. "] " .. tostring(ctx.display.title) }
        end, 10)

        -- Real before_launch consumer: blocks "LOCKED", otherwise adjusts scroll_speed
        ark.parser.on_field_apply("song", "subtitle_badge", "before_launch", function(val, ctx)
            _G.launch_saw_badge = val
            if val == "LOCKED" then
                return { allow = false, reason = "Locked by subtitle_badge" }
            end
            return { scroll_speed = 4.5 }
        end, 10)

        -- Insert pack + song with legacy_badge via transaction
        local tx = ark.catalog.apply_changes({
            ops = {
                { op = "insert", kind = "pack", id = "e2e_pack", spec = {
                    pack_id = "e2e_pack",
                    pack_json = { id = "e2e_pack", name_localized = { en = "E2E Pack" } },
                }},
                { op = "insert", kind = "song", id = "e2e_song", spec = {
                    song_id = "e2e_song",
                    pack_id = "e2e_pack",
                    song_json = {
                        id = "e2e_song",
                        set = "e2e_pack",
                        title_localized = { en = "Clean__TRIM__ Title" },
                        artist = "E2E Artist",
                        bpm = "140",
                        bpm_base = 140,
                        difficulties = { { ratingClass = 2, rating = 9 } },
                        legacy_badge = "beta",
                    },
                }},
            },
        })
        assert(tx.ok, tostring(tx.error))

        -- Verify migration + before_parse + valid after_parse survived invalid after_parse rollback!
        local raw_rec = ark.json.decode(ark.catalog.read_record_json("song", "e2e_song"))
        assert(raw_rec.title_localized.en == "Clean Title")
        assert(raw_rec.subtitle_badge == "BETA")
        assert(raw_rec.legacy_badge == nil)
        assert(raw_rec.parsed_marker == true)

        -- Verify on_object_created minted H1 (generation 1)
        assert(#_G.created_events == 1)
        local h1 = _G.created_events[1].handle
        assert(_G.created_events[1].generation == 1 and ark.object.inspect(h1).valid)

        -- Verify REAL SongSelect consumer reflected [BETA] despite crashing sibling callback!
        local vis = ark.song_select.get_visible_songs("e2e_pack")
        assert(#vis == 1 and vis[1].display_title == "[BETA] Clean Title")

        -- Verify REAL before_launch consumer ran and modified scroll_speed
        assert(ark.play.launch("e2e_song", 2))
        assert(_G.launch_saw_badge == "BETA")

        -- Validator rejects FORBIDDEN badge cleanly without mutating stored song
        local ok_bad = ark.catalog.hot_update_song("e2e_song", {
            song_json = {
                id = "e2e_song",
                set = "e2e_pack",
                title_localized = { en = "Should Not Apply" },
                artist = "E2E Artist",
                bpm = "140",
                bpm_base = 140,
                difficulties = { { ratingClass = 2, rating = 9 } },
                subtitle_badge = "FORBIDDEN",
            },
        })
        assert(not ok_bad)
        assert(ark.song_select.get_visible_songs("e2e_pack")[1].display_title == "[BETA] Clean Title")

        -- Update badge to "locked" (migrated -> "LOCKED"): mints H2 gen 2, invalidates H1, blocks launch!
        assert(ark.catalog.hot_update_song("e2e_song", {
            song_json = {
                id = "e2e_song",
                set = "e2e_pack",
                title_localized = { en = "Clean Title" },
                artist = "E2E Artist",
                bpm = "140",
                bpm_base = 140,
                difficulties = { { ratingClass = 2, rating = 9 } },
                subtitle_badge = "locked",
            },
        }))
        assert(#_G.created_events == 2 and _G.created_events[2].generation == 2)
        assert(not ark.object.inspect(h1).valid and ark.object.inspect(h1).state == "invalidated")
        assert(ark.song_select.get_visible_songs("e2e_pack")[1].display_title == "[LOCKED] Clean Title")
        local ok_launch_locked, err_locked = ark.play.launch("e2e_song", 2)
        assert(not ok_launch_locked and err_locked:find("Locked by subtitle_badge"))
    )LUA"));

    // Cross-mod field conflict is rejected and recorded in diagnostics
    ARK_CHECK(fx.run_lua(lua, "mod.field_clash", R"LUA(
        local ok, ferr = ark.parser.register_field("song", "subtitle_badge", { type = "string" })
        assert(not ok and ferr:find("already registered"))

        local diag = ark.parser.get_diagnostics()
        assert(#diag.conflicts >= 1)
        local saw_unused, saw_consumed = false, false
        for _, u in ipairs(diag.unconsumed_fields) do
            if u.key == "unused_meta" then saw_unused = true end
            if u.key == "subtitle_badge" then saw_consumed = true end
        end
        assert(saw_unused and not saw_consumed)
        assert(#diag.unmet_types == 1 and diag.unmet_types[1].name == "custom_shader_fx")
        local saw_rb, saw_crash = false, false
        for _, f in ipairs(diag.failures) do
            if f.code == "after_parse_revalidation_failed" then saw_rb = true end
            if f.code == "field_apply_error" and f.message:find("simulated consumer crash") then saw_crash = true end
        end
        assert(saw_rb and saw_crash)
    )LUA"));

    // Unload mod.field_e2e -> all hooks/appliers cleaned up, SongSelect reverts cleanly to base title!
    fx.parser_ext.unregister_mod("mod.field_e2e");
    const auto vis_after = fx.song_select.get_visible_songs("e2e_pack");
    ARK_CHECK(vis_after.size() == 1);
    ARK_CHECK(vis_after[0].display_title == "Clean Title");
    std::string launch_err;
    ARK_CHECK(fx.song_select.launch_song("e2e_song", 2, 0, &launch_err));
}

// -----------------------------------------------------------------------------
// Test 5: Lua high-level stdlib wrapper (`ark_stdlib.parser_kit`) end-to-end
// -----------------------------------------------------------------------------
void test_parser_kit_stdlib_end_to_end() {
    ParserTestFixture fx;
    TestLuaHost lua(fx.make_bindings());
    lua.set_mod_capabilities("mod.pkit", ARK_CAP_CUSTOM_CHART | ARK_CAP_SONG_SELECT);

    std::string err;
    ARK_CHECK(lua.execute_script("mod.pkit", 0, R"LUA(
        local pk = require("ark_stdlib.parser_kit")
        local st, detail = pk.supports_layer("song", "parse")
        assert(st == "supported" and type(detail) == "string")
        local jst = pk.supports_layer("aff", "judgement")
        assert(jst == "unsupported")

        -- Register pack via live catalog first
        assert(ark.catalog.hot_register_pack({
            pack_id = "kit_pack",
            pack_json = ark.json.encode({ id = "kit_pack", name_localized = { en = "Kit Pack" } }),
        }))

        local ext = assert(pk.define_extension({
            target = "song",
            fields = {
                { key = "kit_label", type = "string", default = "KIT" },
            },
            decoders = {
                {
                    format = "pipe",
                    priority = 10,
                    callback = function(raw)
                        local id, title, artist, label = raw:match("^([^|]+)|([^|]+)|([^|]+)|([^|]+)$")
                        if not id then return nil end
                        return pk.make_ir("song", id, {
                            id = id,
                            set = "kit_pack",
                            title_localized = { en = title },
                            artist = artist,
                            bpm = "128",
                            bpm_base = 128,
                            difficulties = { { ratingClass = 2, rating = 8 } },
                            kit_label = label,
                        }, { format = "pipe", mode_used = "replace" })
                    end,
                },
            },
            field_appliers = {
                {
                    key = "kit_label",
                    stage = "song_select_display",
                    callback = function(val, ctx)
                        return { title = "(" .. tostring(val) .. ") " .. ctx.display.title }
                    end,
                },
            },
        }))

        local pub = pk.parse_and_publish("song", "kit_song_1|Pipe Song|Pipe Artist|PRO", {
            format = "pipe",
            strict_refs = true,
        })
        assert(pub.ok and pub.state == "published")
        assert(ark.song_select.get_visible_songs("kit_pack")[1].display_title == "(PRO) Pipe Song")

        -- Single dispose() tears down decoder + field applier cleanly
        local removed = ext.dispose()
        assert(removed >= 2 and ext.is_disposed())
        assert(ark.song_select.get_visible_songs("kit_pack")[1].display_title == "Pipe Song")
    )LUA", &err));
}

} // namespace

ARK_REGISTER_TEST(audio_catalog, test_parser_four_modes_delegation_guards_and_replace_bypass);
ARK_REGISTER_TEST(audio_catalog, test_parser_unknown_segments_grammars_aff_hooks_and_errors);
ARK_REGISTER_TEST(audio_catalog, test_unified_ir_dual_formats_object_lifecycle_and_publish);
ARK_REGISTER_TEST(audio_catalog, test_custom_field_end_to_end_migration_consumers_fallback_and_unload);
ARK_REGISTER_TEST(audio_catalog, test_parser_kit_stdlib_end_to_end);

} // namespace ark::tests
