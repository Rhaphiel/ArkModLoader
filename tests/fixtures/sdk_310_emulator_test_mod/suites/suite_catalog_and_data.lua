-- Suite 2: P0 E1 (Catalog Transactions, Patch, Validation, Undo, ark_stdlib.data) + C1/C2 Unlocks
local M = {}

function M.build_boot_cases(env)
    return {
        {
            name = "e1_catalog_validation_cycle_and_pointer",
            fn = function()
                if not (ark.catalog and ark.catalog.validate_changes) then
                    env.skip("ark.catalog.validate_changes unavailable")
                end
                local rev = ark.catalog.get_revision()
                assert(type(rev) == "number", "get_revision did not return number")
                local res = assert(ark.catalog.validate_changes({
                    expected_revision = rev,
                    ops = {
                        {
                            op = "insert",
                            kind = "pack",
                            id = "_emu_cyc_a",
                            pack_json = { id = "_emu_cyc_a", name_localized = { en = "A" }, pack_parent = "_emu_cyc_b" },
                        },
                        {
                            op = "insert",
                            kind = "pack",
                            id = "_emu_cyc_b",
                            pack_json = { id = "_emu_cyc_b", name_localized = { en = "B" }, pack_parent = "_emu_cyc_a" },
                        },
                    },
                }))
                if res.ok == false and type(res.error) == "string" and res.error:find("unavailable", 1, true) then
                    env.skip("live_catalog unavailable on this runtime: " .. res.error)
                end
                assert(res.ok == false, "pack_parent cycle was NOT rejected!")
                assert(type(res.issues) == "table" and #res.issues >= 1, "missing structured validation issues")
                return string.format("rev=%d cycle_rejected issues=%d", rev, #res.issues)
            end,
        },
        {
            name = "e1_stdlib_data_schema_and_dry_validate",
            fn = function()
                local data = require("ark_stdlib.data")
                local ds = assert(data.open({ mode = "rw", owner = "ark.sdk_310_emulator_test" }))
                local song_schema = assert(data.schema("song"))
                local pack_schema = assert(data.schema("pack"))
                assert(type(song_schema.fields) == "table" and type(pack_schema.fields) == "table",
                    "data.schema missing fields")
                local tx = assert(ds:begin_transaction())
                assert(tx:insert("pack", {
                    id = "_emu_dry_pack",
                    pack_json = {
                        id = "_emu_dry_pack",
                        name_localized = { en = "Dry Validate Pack" },
                        description_localized = { en = "Dry validate only" },
                    },
                }))
                local vres = assert(tx:validate())
                tx:rollback()
                ds:close()
                if vres.ok == false and type(vres.error) == "string" and vres.error:find("unavailable", 1, true) then
                    env.skip("live_catalog unavailable on this runtime")
                end
                assert(vres.ok == true, "dry validate failed: " .. tostring(vres.error or (vres.issues and vres.issues[1] and vres.issues[1].message)))
                return string.format("schemas=song+pack dry_validate=ok rev=%d", ark.catalog.get_revision())
            end,
        },
        {
            name = "c1_c2_unlocks_difficulty_rule_and_remove",
            fn = function()
                if not (ark.unlocks and ark.unlocks.register_rule and ark.unlocks.remove_rule) then
                    env.skip("ark.unlocks rule APIs unavailable")
                end
                local rule_id = "emu_rule_diff2"
                local custom_song_id = "custom_emu_unlock_song"
                local rule_spec = {
                    id = rule_id,
                    song_id = custom_song_id,
                    rating_class = 2,
                    title = "Emulator Test Unlock",
                    hint = "Automated difficulty-scoped unlock verification",
                    condition_type = "manual",
                }
                local ok, rerr = ark.unlocks.register_rule(rule_spec)
                assert(ok == true, "register_rule failed: " .. tostring(rerr))
                -- Reset any flag persisted from a previous run so the test is idempotent
                assert(ark.unlocks.set_unlocked(rule_id, false) == true, "reset set_unlocked(false) failed")
                local ev_ftr = ark.unlocks.evaluate(custom_song_id, 2)
                local ev_pst = ark.unlocks.evaluate(custom_song_id, 0)
                assert(ev_ftr == false and ev_pst == true,
                    string.format("difficulty scoping mismatch ftr=%s pst=%s", tostring(ev_ftr), tostring(ev_pst)))
                assert(ark.unlocks.set_unlocked(rule_id, true) == true, "set_unlocked(true) failed")
                assert(ark.unlocks.evaluate(custom_song_id, 2) == true, "unlocked diff 2 still locked")
                assert(ark.unlocks.remove_rule(rule_id) == true, "remove_rule failed")
                -- C1 persistence check: re-registering retains saved unlock flag
                assert(ark.unlocks.register_rule(rule_spec) == true, "re-register failed")
                assert(ark.unlocks.evaluate(custom_song_id, 2) == true, "persisted unlock flag not retained after remove_rule")
                assert(ark.unlocks.set_unlocked(rule_id, false) == true, "cleanup set_unlocked(false) failed")
                assert(ark.unlocks.remove_rule(rule_id) == true, "cleanup remove_rule failed")
                return string.format("ftr=false->true->retained pst=%s removed=true", tostring(ev_pst))
            end,
        },
    }
end

function M.build_live_cases(env)
    return {
        {
            name = "e1_stdlib_data_live_transaction_patch_and_undo",
            fn = function()
                if not (ark.catalog and ark.catalog.apply_changes and ark.catalog.undo_changes) then
                    env.skip("ark.catalog transaction APIs unavailable")
                end
                local data = require("ark_stdlib.data")
                local ds = assert(data.open({ mode = "rw", owner = "ark.sdk_310_emulator_test" }))

                local pack_id = "custom_emu_pack_tx"
                local song_id = "custom_emu_song_tx"
                local tx1 = assert(ds:begin_transaction())
                assert(tx1:insert("pack", {
                    id = pack_id,
                    pack_json = {
                        id = pack_id,
                        name_localized = { en = "Emulator Test Pack" },
                        description_localized = { en = "Temporary live SongDatabase test pack" },
                    },
                }))
                assert(tx1:insert("song", {
                    id = song_id,
                    pack_id = pack_id,
                    song_json = {
                        id = song_id,
                        title_localized = { en = "Emu Song V1" },
                        artist = "Emu Artist",
                        bpm = "180",
                        bpm_base = 180,
                        set = pack_id,
                        side = 0,
                        custom_extra = { keep = true, remove_me = "bye", nullable = "orig" },
                        difficulties = {
                            { ratingClass = 0, chartDesigner = "EMU", jacketDesigner = "EMU", rating = 5 },
                        },
                    },
                }))
                local c1 = assert(tx1:commit())
                if not c1.ok then
                    ds:close()
                    env.skip("apply_changes declined on this runtime: " .. tostring(c1.error or (c1.issues and c1.issues[1] and c1.issues[1].message)))
                end

                local ok_rest, err_rest = pcall(function()
                    local tx2 = assert(ds:begin_transaction())
                    tx2:patch("song", song_id, {
                        title_localized = { en = "Emu Song V2" },
                        custom_extra = {
                            remove_me = data.DELETE,
                            nullable = data.NULL,
                        },
                    })
                    local c2 = assert(tx2:commit())
                    assert(c2.ok == true, "patch commit failed: " .. tostring(c2.error))

                    local raw = assert(ark.catalog.read_record_json("song", song_id), "read_record_json returned nil")
                    local rec = assert(ark.json.decode(raw))
                    assert(rec.title_localized.en == "Emu Song V2", "patch title mismatch")
                    assert(rec.custom_extra.keep == true, "unknown nested field lost")
                    assert(rec.custom_extra.remove_me == nil, "DELETE op did not remove field")

                    -- Undo patch, then undo insert so emulator SongDatabase stays 100% clean
                    local u1 = assert(ds:undo())
                    assert(u1.ok == true, "first undo failed: " .. tostring(u1.error))
                    local raw_u1 = assert(ark.catalog.read_record_json("song", song_id))
                    local rec_u1 = assert(ark.json.decode(raw_u1))
                    assert(rec_u1.title_localized.en == "Emu Song V1", "undo did not revert title")

                    local u2 = assert(ds:undo())
                    assert(u2.ok == true, "second undo failed: " .. tostring(u2.error))
                    assert(ark.catalog.read_record_json("song", song_id) == nil, "song remained after insert undo")
                end)

                if not ok_rest then
                    pcall(function() ds:undo() end)
                    pcall(function() ds:undo() end)
                    ds:close()
                    error(err_rest, 0)
                end
                ds:close()
                return "live_gl_insert+patch(DELETE/NULL)+undo_x2+cleanup ok"
            end,
        },
    }
end

return M
