-- Suite 3: P0 E3 (Store Watcher, VFS Provenance & Scoped Invalidation, Theme + 6K/Judgeline Restore)
--          + Custom-Directory Diagnostics Log Export Verification
local M = {}

function M.build_boot_cases(env)
    return {
        {
            name = "e3_store_watch_confinement_dedupe_and_coalesced_diff",
            fn = function()
                if not (ark.platform and ark.platform.watch_store and ark.storage and ark.storage.data_dir) then
                    env.skip("watch_store or storage.data_dir unavailable")
                end
                local data_dir = ark.storage.data_dir()
                assert(type(data_dir) == "string" and #data_dir > 0, "empty mod data_dir")

                -- Reject escaping/outside path & cross-mod store namespace
                local bad1, e1 = ark.platform.watch_store({ path = "/etc" }, function() end)
                assert(bad1 == nil and type(e1) == "string", "outside path watch was not rejected!")
                local bad2, e2 = ark.platform.watch_store({ namespace = "other.mod.id" }, function() end)
                assert(bad2 == nil and type(e2) == "string", "cross-mod namespace watch was not rejected!")

                local events = {}
                local w1, werr1 = ark.platform.watch_store({
                    key = "emu_watch_key",
                    path = data_dir,
                    poll_interval_ms = 5000,
                }, function(ev)
                    events[#events + 1] = ev
                end)
                assert(type(w1) == "number" and w1 > 0, "watch_store failed: " .. tostring(werr1))

                -- Hot-reload dedupe: same key replaces previous watch cleanly
                local w2, werr2 = ark.platform.watch_store({
                    key = "emu_watch_key",
                    path = data_dir,
                    poll_interval_ms = 5000,
                }, function(ev)
                    events[#events + 1] = ev
                end)
                assert(type(w2) == "number" and w2 ~= w1, "watch_store dedupe failed: " .. tostring(werr2))

                assert(ark.storage.write_file("emu_watch_probe.txt", "hello-watch-v1"))
                local changed = ark.platform.poll_store_watches(w2)
                assert(type(changed) == "number" and changed >= 1,
                    "poll_store_watches did not detect added file: " .. tostring(changed))

                assert(ark.storage.delete_file("emu_watch_probe.txt"))
                assert(ark.platform.unwatch_store(w2) == true, "unwatch_store failed")
                assert(ark.platform.unwatch_store(w2) == false, "duplicate unwatch_store should return false")
                return string.format("confinement=ok dedupe=%d->%d changed=%d", w1, w2, changed)
            end,
        },
        {
            name = "e3_vfs_describe_asset_and_scoped_invalidation",
            fn = function()
                local data_dir = ark.storage.data_dir()
                assert(type(data_dir) == "string" and #data_dir > 0)
                assert(ark.storage.write_file("emu_cover.png", "PNG-V1-BYTES"))
                local cover_path = data_dir .. "/emu_cover.png"

                assert(ark.vfs.mount_file_scoped("emu_covers", "img/packs/_emu_test_pack.png", cover_path))
                local d1 = assert(ark.vfs.describe_asset("img/packs/_emu_test_pack.png"))
                assert(d1.exists == true and d1.source == "exact_file", "describe_asset source mismatch")
                assert(d1.owned_by_caller == true and d1.authorized == true, "caller ownership mismatch")
                assert(d1.scope == "emu_covers", "scope mismatch: " .. tostring(d1.scope))
                assert(d1.size_bytes == 12, "size_bytes mismatch: " .. tostring(d1.size_bytes))

                -- Update file on disk and invalidate scope -> size updates and mount_generation advances
                assert(ark.storage.write_file("emu_cover.png", "PNG-V2-REFRESHED-CONTENT-BYTES"))
                local inv1 = assert(ark.vfs.invalidate_scope("emu_covers", { purge_textures = true }))
                assert(inv1.ok == true and inv1.mount_generation > d1.mount_generation)
                local d2 = assert(ark.vfs.describe_asset("img/packs/_emu_test_pack.png"))
                assert(d2.size_bytes > d1.size_bytes, "refreshed cover size not reflected")

                -- Unmount only our scope
                local inv2 = assert(ark.vfs.invalidate_scope("emu_covers", { unmount = true, purge_textures = true }))
                assert(inv2.ok == true and inv2.removed_entries >= 1)
                local d3 = assert(ark.vfs.describe_asset("img/packs/_emu_test_pack.png"))
                assert(d3.exists == false, "unmounted cover still resolved")
                ark.storage.delete_file("emu_cover.png")
                return string.format("size=%d->%d gen=%d->%d unmounted=ok",
                    d1.size_bytes, d2.size_bytes, d1.mount_generation, inv2.mount_generation)
            end,
        },
        {
            name = "e3_theme_restore_syncs_6k_tracks_and_judgeline",
            fn = function()
                local data_dir = ark.storage.data_dir()
                assert(type(data_dir) == "string" and #data_dir > 0)
                assert(ark.storage.write_file("emu_track.png", "TRACK4K"))
                assert(ark.storage.write_file("emu_track_l.png", "TRACK6KL"))
                assert(ark.storage.write_file("emu_track_r.png", "TRACK6KR"))
                assert(ark.storage.write_file("emu_jline.png", "JLINE"))

                local tid = "_emu_theme_6k_probe"
                if not ark.theme.register(tid, {
                    name = "Emulator 6K Probe",
                    assets = {
                        ["img/track.png"] = data_dir .. "/emu_track.png",
                        ["img/track_extra_l.png"] = data_dir .. "/emu_track_l.png",
                        ["img/track_extra_r.png"] = data_dir .. "/emu_track_r.png",
                        ["img/judgeline.png"] = data_dir .. "/emu_jline.png",
                    },
                }) then
                    ark.storage.delete_file("emu_track.png")
                    ark.storage.delete_file("emu_track_l.png")
                    ark.storage.delete_file("emu_track_r.png")
                    ark.storage.delete_file("emu_jline.png")
                    env.skip("i18n_theme service unavailable on this runtime")
                end
                assert(ark.theme.activate(tid))
                assert(ark.vfs.mount_file_scoped("emu_6k_scope", "img/track_judgeline.png", data_dir .. "/emu_jline.png"))

                assert(ark.vfs.describe_asset("img/track_extra_l.png").is_override == true)
                assert(ark.vfs.describe_asset("img/track_extra_r.png").is_override == true)
                assert(ark.vfs.describe_asset("img/judgeline.png").is_override == true)
                assert(ark.vfs.describe_asset("img/track_judgeline.png").is_override == true)

                local rep = assert(ark.theme.restore({ scopes = { "emu_6k_scope" } }))
                assert(rep.restored == true and rep.had_base_theme == true)
                assert(rep.cleared_vfs_entries >= 1)
                for _, item in ipairs(rep.synced_assets) do
                    assert(item.overridden == false, "asset remained overridden after restore: " .. tostring(item.path))
                end
                ark.theme.unregister(tid)
                ark.storage.delete_file("emu_track.png")
                ark.storage.delete_file("emu_track_l.png")
                ark.storage.delete_file("emu_track_r.png")
                ark.storage.delete_file("emu_jline.png")
                return string.format("synced=%d tex_purged=%s", #rep.synced_assets, tostring(rep.texture_cache_purged))
            end,
        },
        {
            name = "log_export_custom_directory_and_picker_surface",
            fn = function()
                assert(type(ark.platform.export_file_to_directory) == "function",
                    "ark.platform.export_file_to_directory missing")
                if not ark.diagnostics then
                    env.skip("ark.diagnostics first-party extension not loaded in this build")
                end
                assert(type(ark.diagnostics.export_logs) == "function", "diagnostics.export_logs missing")
                assert(type(ark.diagnostics.set_export_dir) == "function", "diagnostics.set_export_dir missing")
                assert(type(ark.diagnostics.get_export_dir) == "function", "diagnostics.get_export_dir missing")
                assert(type(ark.diagnostics.export_logs_to_picked_dir) == "function",
                    "diagnostics.export_logs_to_picked_dir missing")

                local target_dir = env.custom_export_dir
                if type(target_dir) ~= "string" or target_dir == "" then
                    local dd = ark.storage.data_dir()
                    assert(type(dd) == "string" and #dd > 0)
                    target_dir = dd .. "/custom_diag_exports"
                end

                local prev_dir = ark.diagnostics.get_export_dir()
                local ok_rec = ark.diagnostics.record("emu_suite", "EMULATOR_CUSTOM_DIR_EXPORT_OK")
                assert(ok_rec == true, "diagnostics.record failed")

                local ok_set, set_err = ark.diagnostics.set_export_dir(target_dir)
                assert(ok_set == true, "diagnostics.set_export_dir failed: " .. tostring(set_err))
                assert(ark.diagnostics.get_export_dir() == target_dir, "get_export_dir mismatch")

                local ok_exp, exp_path, notice = ark.diagnostics.export_logs()
                ark.diagnostics.set_export_dir(prev_dir or "")
                assert(ok_exp == true, "diagnostics.export_logs failed: " .. tostring(notice))
                assert(type(exp_path) == "string" and #exp_path > 0, "empty exported log path")
                local norm_target = target_dir:gsub("\\", "/")
                local norm_exp = exp_path:gsub("\\", "/")
                assert(norm_exp:find(norm_target, 1, true) ~= nil,
                    "exported log did not land in custom dir: " .. norm_exp)
                return string.format("exported=%s", norm_exp)
            end,
        },
    }
end

return M
