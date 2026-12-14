-- Suite 1: Core AFF / Text Edits / Chart Pipeline + P0 E2 (Parser Replacement, Unified IR, Managed Objects)
local M = {}

function M.build_boot_cases(env)
    return {
        {
            name = "core_namespaces_and_stdlib",
            fn = function()
                local required = {
                    "vfs", "catalog", "aff", "unlocks", "song_select", "play",
                    "chart_pipeline", "platform", "storage", "theme", "i18n",
                    "parser", "object", "json", "registry", "events", "game", "audio",
                }
                for _, ns in ipairs(required) do
                    assert(type(ark[ns]) == "table", "missing ark." .. ns)
                end
                local text_edits = require("ark_stdlib.text_edits")
                local data_lib = require("ark_stdlib.data")
                local parser_kit = require("ark_stdlib.parser_kit")
                assert(type(text_edits.apply) == "function", "ark_stdlib.text_edits.apply missing")
                assert(type(data_lib.open) == "function", "ark_stdlib.data.open missing")
                assert(type(parser_kit.define_extension) == "function", "ark_stdlib.parser_kit.define_extension missing")
                return string.format("namespaces=%d stdlib=3/3", #required)
            end,
        },
        {
            name = "a1_a4_aff_parse_and_text_edits",
            fn = function()
                local text_edits = require("ark_stdlib.text_edits")
                local sample = "AudioOffset:10\r\nX-Custom:alpha\r\n-\r\ntiming(0,150.00,4.00);\r\n(1000,1);\r\narc(2000,2600,0.00,1.00,s,1.00,0.50,2,none,designant)[arctap(2300)];\r\n"
                local doc = assert(ark.aff.parse(sample), "ark.aff.parse returned nil")
                assert(type(doc.warnings) == "table", "missing doc.warnings")
                assert(type(doc.events) == "table" and #doc.events >= 3, "missing parsed events")
                local note = doc.events[2]
                assert(type(note.source_start) == "number" and type(note.source_end) == "number",
                    "missing source_start/source_end byte offsets")
                local edited, err = text_edits.apply(sample, {
                    { range = note, text = "(1000,2);" },
                })
                assert(type(edited) == "string", "text_edits.apply failed: " .. tostring(err))
                assert(edited:find("X-Custom:alpha\r\n", 1, true), "CRLF or custom header lost")
                assert(edited:find("(1000,2);", 1, true), "targeted edit not applied")
                assert(edited:find("designant", 1, true), "untouched designant arc lost")
                local out = assert(ark.aff.serialize(doc))
                assert(out:find("designant", 1, true), "serialize lost designant arctype")
                return string.format("events=%d byte_edit=ok", #doc.events)
            end,
        },
        {
            name = "a2_chart_pipeline_honest_status",
            fn = function()
                local st = assert(ark.chart_pipeline.status())
                assert(type(st.aff_parse_hooked) == "boolean", "missing aff_parse_hooked")
                assert(type(st.ast_parse_hooked) == "boolean", "missing ast_parse_hooked")
                assert(type(st.arc_mesh_hooked) == "boolean", "missing arc_mesh_hooked")
                assert(type(st.arc_material_hooked) == "boolean", "missing arc_material_hooked")
                return string.format("aff=%s ast=%s mesh=%s mat=%s",
                    tostring(st.aff_parse_hooked), tostring(st.ast_parse_hooked),
                    tostring(st.arc_mesh_hooked), tostring(st.arc_material_hooked))
            end,
        },
        {
            name = "e2a_parser_four_modes_replace_bypass_and_layers",
            fn = function()
                local parser_kit = require("ark_stdlib.parser_kit")
                local list = assert(ark.parser.list())
                assert(type(list.targets) == "table" and #list.targets >= 4, "expected >=4 parser targets")
                local desc = assert(ark.parser.describe("song"))
                assert(type(desc.layers) == "table" and #desc.layers >= 7, "missing 7-layer describe.layers")
                for _, layer in ipairs({ "lex", "parse", "compile_construct", "logic", "render", "judgement", "lifecycle" }) do
                    local st = parser_kit.supports_layer("song", layer)
                    assert(type(st) == "string" and #st > 0, "missing layer status: " .. layer)
                end

                local diag_before = assert(ark.parser.get_diagnostics())
                local native_before = tonumber((diag_before.native_parse_calls or {}).song or 0) or 0
                local bypass_before = tonumber((diag_before.replace_bypass_calls or {}).song or 0) or 0

                local rid, rerr = ark.parser.replace("song", function(input, ctx)
                    if not tostring(input or ""):match("^KV_SONG:") then
                        local nxt = ark.parser.call_next(ctx)
                        return nxt and nxt.ir or nil, nxt and nxt.error or "call_next failed"
                    end
                    local fields = {}
                    for k, v in tostring(input):gmatch("([%w_]+)=([^\r\n]+)") do
                        fields[k] = v
                    end
                    return parser_kit.make_ir("song", fields.id or "emu_kv_song", {
                        id = fields.id or "emu_kv_song",
                        title_localized = { en = fields.title or "KV Title" },
                        artist = fields.artist or "KV Artist",
                        bpm = fields.bpm or "180",
                        bpm_base = tonumber(fields.bpm) or 180,
                        set = "base",
                        side = 0,
                        difficulties = {
                            { ratingClass = 0, chartDesigner = "EMU", jacketDesigner = "EMU", rating = 5 },
                        },
                    }, { format = "kv_song", mode_used = "replace" })
                end, { priority = 90 })
                assert(type(rid) == "number" and rid > 0, "parser.replace failed: " .. tostring(rerr))

                local ok_run, pres = pcall(function()
                    return ark.parser.parse("song", "KV_SONG:\nid=emu_kv_1\ntitle=Emu Song\nartist=Tester\nbpm=175\n")
                end)
                ark.parser.restore(rid)
                assert(ok_run and type(pres) == "table" and pres.ok == true and type(pres.ir) == "table",
                    "replace parse failed: " .. tostring(ok_run and (pres and pres.error) or pres))
                local ir = pres.ir
                assert(ir.ir_version == 1 and ir.kind == "song" and ir.id == "emu_kv_1", "unexpected IR identity")

                local diag_after = assert(ark.parser.get_diagnostics())
                assert(((diag_after.native_parse_calls or {}).song or 0) == native_before,
                    "replace mode unexpectedly invoked native parser!")
                assert(((diag_after.replace_bypass_calls or {}).song or 0) > bypass_before,
                    "replace_bypass_calls did not increment")
                return string.format("layers=%d replace_bypass=%d native_delta=0",
                    #desc.layers, ((diag_after.replace_bypass_calls or {}).song or 0) - bypass_before)
            end,
        },
        {
            name = "e2b_e2c_object_lifecycle_and_parser_kit",
            fn = function()
                local parser_kit = require("ark_stdlib.parser_kit")
                local ext, eerr = parser_kit.define_extension({
                    target = "song",
                    fields = {
                        {
                            key = "emu_tag",
                            type = "string",
                            default = "default_tag",
                            scope = "song",
                            rename_from = "legacy_emu_tag",
                        },
                    },
                })
                assert(ext, "parser_kit.define_extension failed: " .. tostring(eerr))

                local ok_body, err_body = pcall(function()
                    local pres = assert(ark.parser.parse("song",
                        '{"id":"emu_obj_1","title_localized":{"en":"Obj"},"artist":"A","bpm":"160","bpm_base":160,"set":"base","side":0,"legacy_emu_tag":"migrated_v1","difficulties":[{"ratingClass":0,"chartDesigner":"D","jacketDesigner":"J","rating":4}]}'))
                    assert(pres.ok == true and type(pres.ir) == "table", "parse failed: " .. tostring(pres.error))
                    local ir = pres.ir
                    assert(ir.fields.emu_tag == "migrated_v1", "rename_from migration failed: " .. tostring(ir.fields.emu_tag))

                    local h, herr = ark.object.create("song", { id = ir.id, ir = ir })
                    assert(type(h) == "number" and h > 0, "object.create failed: " .. tostring(herr))
                    assert(ark.object.set_field(h, "emu_tag", "mutated_v2"))
                    assert(ark.object.get_field(h, "emu_tag") == "mutated_v2")
                    assert(ark.object.construct(h))
                    local val = assert(ark.object.validate(h))
                    assert(val.ok == true, "object.validate failed")
                    local info = assert(ark.object.inspect(h))
                    assert(info.state == "constructed" and info.valid == true)
                    assert(ark.object.release(h))
                    local after_rel = assert(ark.object.inspect(h))
                    assert(after_rel.valid == false, "released handle remained valid")
                end)

                ext:dispose()
                assert(ok_body, tostring(err_body))
                return "migration+object_lifecycle+dispose ok"
            end,
        },
    }
end

return M
