#include "support/test_assert.hpp"
#include "support/test_files.hpp"
#include "support/test_lua_host.hpp"

#include <algorithm>
#include <cmath>

#include "ark/core/crypto.hpp"
#include "ark/core/json.hpp"
#include "ark/core/vfs.hpp"
#include "safety_service/crash_guard.hpp"
#include "storage_service/mod_storage_service.hpp"
#include "storage_service/settings_registry.hpp"
#include "data/atomic_document_store.hpp"
#include "data/private_native_dcl.hpp"
#include "data/zip_archive.hpp"
#include "mod_discovery/hot_reload_manager.hpp"

namespace ark::tests {
namespace {

namespace fs = std::filesystem;
using files::make_temp_dir;
using files::read_text_file;
using files::write_text_file;
using runtime::HotReloadConfig;
using runtime::HotReloadManager;
using runtime::SecureZipWriter;

HotReloadConfig backup_config(const fs::path& root) {
    HotReloadConfig cfg;
    cfg.base_files_dir = root.generic_string();
    cfg.mods_root_dir = (root / "mods").generic_string();
    cfg.state_file_path = (root / "mods_state.dat").generic_string();
    return cfg;
}

void seed_backup_files(const fs::path& root, const std::string& value) {
    write_text_file(root / "mods/demo.restore/mod.json",
                    R"({"id":"demo.restore","version":"1.0.0","entry_script":"main.lua"})");
    write_text_file(root / "mods/demo.restore/main.lua", "VALUE = '" + value + "'");
    write_text_file(root / "settings.cfg", "theme=" + value);
    write_text_file(root / "profiles/custom.json", value);
    write_text_file(root / "mods_state.dat", "demo.restore=1\n");
}

} // namespace

void test_restore_commit_failure_keeps_running_mod() {
    const auto tmp = make_temp_dir("ark_restore_commit");
    const auto live = tmp / "live";
    seed_backup_files(tmp / "source", "backup");
    write_text_file(tmp / "source/mod_data/score", "123");
    const auto archive = HotReloadManager(backup_config(tmp / "source")).export_full_backup();
    ARK_CHECK(archive.ok);
    seed_backup_files(live, "local");
    write_text_file(live / "profiles/local.json", "only local");
    write_text_file(live / "mods/.metadata", "hidden");
    write_text_file(live / "mods/ark.mod_manager/custom", "protected");

    TestLuaHost lua;
    auto cfg = backup_config(live);
    cfg.script_engine = &lua;
    int unloads = 0, refreshes = 0;
    cfg.on_mod_unload = [&](std::string_view) { ++unloads; };
    cfg.on_backup_restored = [&] { ++refreshes; };
    bool reject_commit = true, saw_swap = false;
    cfg.allow_install_journal_write = [&](std::string_view state) {
        if (state != "restore_committed") return true;
        saw_swap = read_text_file(live / "profiles/custom.json") == "backup";
        return !reject_commit;
    };
    HotReloadManager mgr(std::move(cfg));
    ARK_CHECK(mgr.load_initial_mods().loaded == 1);
    std::string error;
    ARK_CHECK(lua.execute_script("demo.restore", 0, "VALUE = 'in memory'", &error));
    const auto failed = mgr.restore_full_backup(archive.archive_path);
    ARK_CHECK(saw_swap && !failed.ok && !failed.error.empty());
    ARK_CHECK(failed.restored_files == 0 && failed.restored_mod_ids.empty());
    ARK_CHECK(unloads == 0 && refreshes == 0);
    ARK_CHECK(lua.execute_script("demo.restore", 0, "assert(VALUE == 'in memory')", &error));
    ARK_CHECK(read_text_file(live / "mods/demo.restore/main.lua") == "VALUE = 'local'");
    ARK_CHECK(read_text_file(live / "profiles/custom.json") == "local");
    ARK_CHECK(read_text_file(live / "settings.cfg") == "theme=local");
    ARK_CHECK(!fs::exists(live / "mod_data"));

    reject_commit = false;
    ARK_CHECK(mgr.restore_full_backup(archive.archive_path).ok);
    ARK_CHECK(unloads == 1 && refreshes == 1);
    ARK_CHECK(lua.execute_script("demo.restore", 0, "assert(VALUE == 'backup')", &error));
    ARK_CHECK(read_text_file(live / "mod_data/score") == "123");
    ARK_CHECK(read_text_file(live / "mods/.metadata") == "hidden");
    ARK_CHECK(read_text_file(live / "mods/ark.mod_manager/custom") == "protected");
    ARK_CHECK(read_text_file(live / "profiles/local.json") == "only local");
    fs::remove_all(tmp);
}

void test_restore_recovers_before_reading_toggles() {
    const auto tmp = make_temp_dir("ark_restore_recovery");
    const auto live = tmp / "live";
    const auto restart = tmp / "restart";
    seed_backup_files(tmp / "source", "backup");
    seed_backup_files(live, "local");
    write_text_file(live / "mods_state.dat", "demo.restore=0\n");
    const auto archive = HotReloadManager(backup_config(tmp / "source")).export_full_backup();
    ARK_CHECK(archive.ok);
    auto cfg = backup_config(live);
    cfg.allow_install_journal_write = [&](std::string_view state) {
        if (state != "restore_committed") return true;
        // Capture a real pending journal, then simulate an interruption in the last swap.
        fs::copy(live, restart, fs::copy_options::recursive);
        return true;
    };
    ARK_CHECK(HotReloadManager(std::move(cfg)).restore_full_backup(archive.archive_path).ok);
    const auto work = restart / ".ark_restore";
    fs::copy(restart, tmp / "committed", fs::copy_options::recursive);
    fs::rename(restart / "profiles", work / "pending/ready/profiles");
    const auto plan = work / "pending/plan.json";
    const auto original_plan = read_text_file(plan);
    write_text_file(plan, "{truncated");
    std::string error;
    ARK_CHECK(!HotReloadManager::recover_interrupted_restore(backup_config(restart), error));
    ARK_CHECK(!error.empty() && !fs::exists(restart / "profiles"));
    ARK_CHECK(read_text_file(work / "pending/old/profiles/custom.json") == "local");
    write_text_file(plan, original_plan);
    HotReloadManager recovered(backup_config(restart));
    ARK_CHECK(recovered.load_initial_mods().discovered == 1);
    ARK_CHECK(!recovered.list_mods().empty());
    ARK_CHECK(!recovered.list_mods().front().enabled);
    ARK_CHECK(read_text_file(restart / "profiles/custom.json") == "local");
    ARK_CHECK(read_text_file(restart / "settings.cfg") == "theme=local");
    ARK_CHECK(!fs::exists(work / "pending"));
    ARK_CHECK(HotReloadManager::recover_interrupted_restore(backup_config(restart), error));
    ARK_CHECK(read_text_file(restart / "mods/demo.restore/main.lua") == "VALUE = 'local'");

    const auto committed = tmp / "committed";
    fs::rename(committed / ".ark_restore/pending", committed / ".ark_restore/committed");
    ARK_CHECK(HotReloadManager::recover_interrupted_restore(backup_config(committed), error));
    ARK_CHECK(read_text_file(committed / "settings.cfg") == "theme=backup");
    ARK_CHECK(!fs::exists(committed / ".ark_restore/committed"));
    fs::remove_all(tmp);
}

void test_restore_rejects_incomplete_input_before_swap() {
    const auto tmp = make_temp_dir("ark_restore_preflight");
    const auto live = tmp / "live";
    seed_backup_files(tmp / "source", "backup");
    const auto archive = HotReloadManager(backup_config(tmp / "source")).export_full_backup();
    ARK_CHECK(archive.ok);
    write_text_file(live / "mods/live/marker", "keep");
    write_text_file(live / "settings.cfg/occupied", "keep");
    HotReloadManager mgr(backup_config(live));
    ARK_CHECK(!mgr.restore_full_backup(archive.archive_path).ok);
    ARK_CHECK(read_text_file(live / "settings.cfg/occupied") == "keep");
    fs::remove_all(live / "settings.cfg");
    const auto invalid = (tmp / "incomplete.zip").generic_string();
    const auto manifest = R"({"format":"ark_full_backup","schema_version":1,"mods":[],
        "has_settings":true,"has_mods_state":false,"has_mod_data":false,"has_profiles":false})";
    ARK_CHECK(SecureZipWriter::create_from_entries(invalid, {{"ARK_BACKUP_MANIFEST.json", {}, manifest, true}}).ok);
    ARK_CHECK(!mgr.restore_full_backup(invalid).ok);
    ARK_CHECK(read_text_file(live / "mods/live/marker") == "keep");
    ARK_CHECK(!fs::exists(live / "mods/demo.restore"));
    fs::remove_all(tmp);
}

void test_full_backup_and_restore_roundtrip() {
    using namespace ark::runtime;

    const fs::path tmp = make_temp_dir("ark_backup_restore");
    const fs::path cache_dir = tmp / "cache";
    const fs::path mods_dir = tmp / "mods";
    const fs::path import_dir = tmp / "import";
    const fs::path profiles_dir = tmp / "profiles";
    const fs::path mod_data_dir = tmp / "mod_data";
    const fs::path state_file = tmp / "mods_state.dat";
    const fs::path settings_file = tmp / "settings.cfg";
    fs::create_directories(cache_dir);
    fs::create_directories(mods_dir);
    fs::create_directories(profiles_dir);
    fs::create_directories(mod_data_dir);

    // Seed protected manager + 2 user mods (one enabled, one disabled)
    write_text_file(tmp / "system" / "ark.mod_manager" / "mod.json",
                    R"({"manifest_version":2,"id":"ark.mod_manager","name":"Mgr","version":"1.2.0","loader_api":"^1.0.0","priority":-1000,"entry_script":"main.lua"})");
    write_text_file(tmp / "system" / "ark.mod_manager" / "main.lua", "MGR_ALIVE = true\n");

    write_text_file(mods_dir / "demo.alpha" / "mod.json", R"({
        "manifest_version": 2,
        "id": "demo.alpha",
        "name": "Alpha Mod",
        "version": "1.0.0",
        "loader_api": "^1.0.0",
        "entry_script": "main.lua",
        "settings": {
            "gain": {"type": "float", "name": "Gain", "min": 0.0, "max": 2.0, "default": 1.0}
        }
    })");
    write_text_file(mods_dir / "demo.alpha" / "main.lua", "ALPHA_VAL = ark.settings.get_float('gain')\n");

    write_text_file(mods_dir / "demo.beta" / "mod.json", R"({
        "manifest_version": 2,
        "id": "demo.beta",
        "name": "Beta Mod",
        "version": "1.0.0",
        "loader_api": "^1.0.0",
        "enabled": false,
        "entry_script": "main.lua"
    })");
    write_text_file(mods_dir / "demo.beta" / "main.lua", "BETA_RAN = true\n");

    write_text_file(profiles_dir / "custom.profile.json", R"({"schema_version":2,"profile_id":"custom"})");

    core::VirtualFileSystem vfs;
    SettingsRegistry settings;
    settings.set_persistence_path(settings_file.string());
    ModStorageService storage(mod_data_dir.string());
    CrashGuard cg(cache_dir.string());

    TestLuaBindings lb;
    lb.settings = &settings;
    lb.storage = &storage;
    lb.crash_guard = &cg;
    TestLuaHost lua(lb);

    HotReloadConfig hrc;
    hrc.base_files_dir = tmp.string();
    hrc.mods_root_dir = mods_dir.string();
    hrc.system_mods_root_dir = (tmp / "system").string();
    hrc.import_dir = import_dir.string();
    hrc.profiles_dir = profiles_dir.string();
    hrc.state_file_path = state_file.string();
    hrc.on_mod_discovered = [&](const core::ModManifest& mf) {
        (void)settings.sync_declarative_mod_settings(mf);
    };
    hrc.on_mod_deleted = [&](std::string_view id) {
        settings.clear_declarative_mod_settings(id);
    };
    hrc.on_backup_restored = [&]() {
        (void)settings.reload_from_disk();
        storage.invalidate_cache();
    };
    hrc.vfs = &vfs;
    hrc.script_engine = &lua;
    hrc.crash_guard = &cg;

    HotReloadManager mgr(std::move(hrc));
    lua.set_manager_bindings(&mgr, &cg);

    ARK_CHECK(mgr.load_initial_mods().discovered == 3);
    ARK_CHECK(mgr.set_mod_enabled("demo.beta", false));
    ARK_CHECK(settings.set_mod_float("demo.alpha", "gain", 1.75f));
    ARK_CHECK(settings.save_to_file(settings_file.string()));
    ARK_CHECK(storage.set_string("demo.alpha", "theme", "aurora"));
    ARK_CHECK(storage.save_mod("demo.alpha"));

    // Export full backup
    const auto backup_res = mgr.export_full_backup();
    ARK_CHECK(backup_res.ok);
    ARK_CHECK(fs::is_regular_file(backup_res.archive_path));
    ARK_CHECK(backup_res.file_count >= 5);
    ARK_CHECK(std::find(backup_res.included_mods.begin(), backup_res.included_mods.end(), "demo.alpha") != backup_res.included_mods.end());
    ARK_CHECK(std::find(backup_res.included_mods.begin(), backup_res.included_mods.end(), "demo.beta") != backup_res.included_mods.end());
    ARK_CHECK(std::find(backup_res.included_mods.begin(), backup_res.included_mods.end(), "ark.mod_manager") == backup_res.included_mods.end());

    // Wipe & mutate live environment, plus place a custom marker inside protected ark.mod_manager
    write_text_file(tmp / "system" / "ark.mod_manager" / "user_custom.txt", "keep_me_intact");
    ARK_CHECK(mgr.delete_mod("demo.alpha"));
    ARK_CHECK(!fs::exists(mods_dir / "demo.alpha"));
    ARK_CHECK(!settings.has_mod_config("demo.alpha"));
    write_text_file(settings_file, "");
    std::error_code ec;
    fs::remove_all(mod_data_dir, ec);
    fs::remove_all(profiles_dir, ec);

    // Restore full backup & verify complete round-trip
    const auto restore_res = mgr.restore_full_backup(backup_res.archive_path);
    ARK_CHECK(restore_res.ok);
    ARK_CHECK(restore_res.restored_mods == 2);
    ARK_CHECK(fs::is_regular_file(tmp / "system" / "ark.mod_manager" / "user_custom.txt"));
    ARK_CHECK(read_text_file(tmp / "system" / "ark.mod_manager" / "user_custom.txt") == "keep_me_intact");
    ARK_CHECK(fs::is_regular_file(mods_dir / "demo.alpha" / "mod.json"));
    ARK_CHECK(fs::is_regular_file(mods_dir / "demo.beta" / "mod.json"));
    ARK_CHECK(fs::is_regular_file(profiles_dir / "custom.profile.json"));

    bool alpha_loaded = false, beta_enabled = true;
    for (const auto& m : mgr.list_mods()) {
        if (m.id == "demo.alpha") alpha_loaded = m.loaded;
        if (m.id == "demo.beta") beta_enabled = m.enabled;
    }
    ARK_CHECK(alpha_loaded);
    ARK_CHECK(!beta_enabled);

    const auto restored_gain = settings.get_mod_float("demo.alpha", "gain");
    ARK_CHECK(restored_gain.has_value() && std::fabs(*restored_gain - 1.75f) < 0.01f);
    const auto restored_theme = storage.get_string("demo.alpha", "theme");
    ARK_CHECK(restored_theme.has_value() && *restored_theme == "aurora");

    fs::remove_all(tmp, ec);
}

void test_export_failure_preserves_existing_archive_and_classifies_entries() {
    using namespace ark::runtime;
    const auto tmp = make_temp_dir("ark_backup_export_checked");
    const auto root = tmp / "root";
    write_text_file(root / "mods/demo.ok/mod.json",
                    R"({"id":"demo.ok","version":"1.0.0","entry_script":"main.lua"})");
    write_text_file(root / "mods/demo.ok/main.lua", "OK = true\n");
    write_text_file(root / "mods/demo.ok/native.so", "not-archived");
    write_text_file(root / "mods/.hidden/secret.txt", "skip");
    write_text_file(root / "mods/ark.mod_manager/main.lua", "protected");
    fs::create_directories(root / "empty_dir");

    std::vector<ZipWriteEntry> collected_entries;
    const auto mod_col = SecureZipWriter::collect_directory_entries_checked(
        root / "mods", "mods", collected_entries,
        [](std::string_view rel) {
            return !rel.starts_with(".") && !rel.starts_with("ark.mod_manager") && !rel.ends_with(".so");
        });
    ARK_CHECK(mod_col.ok);
    ARK_CHECK(mod_col.collected_files == 2u);
    ARK_CHECK(mod_col.excluded_entries == 3u);
    ARK_CHECK(mod_col.errors.empty());

    std::vector<ZipWriteEntry> empty_entries;
    const auto empty_col = SecureZipWriter::collect_directory_entries_checked(
        root / "empty_dir", "empty", empty_entries);
    ARK_CHECK(empty_col.ok && empty_col.collected_files == 0u && empty_col.empty_directories == 1u);

    // Pre-existing archive must be preserved byte-for-byte when export fails on invalid required source
    const fs::path dest_zip = tmp / "existing_backup.zip";
    write_text_file(dest_zip, "SENTINEL_PREVIOUS_BACKUP");
    fs::create_directories(root / "settings.cfg"); // Directory where regular file is expected

    HotReloadManager mgr(backup_config(root));
    const auto failed_export = mgr.export_full_backup(dest_zip.generic_string());
    ARK_CHECK(!failed_export.ok && !failed_export.error.empty());
    ARK_CHECK(read_text_file(dest_zip) == "SENTINEL_PREVIOUS_BACKUP");

    // Direct create_from_entries with a missing source file must fail, clean tmp files, and keep dest_zip
    const auto missing_res = SecureZipWriter::create_from_entries(
        dest_zip.generic_string(),
        {ZipWriteEntry{"mods/ghost.txt", tmp / "does_not_exist.txt", {}, false}});
    ARK_CHECK(!missing_res.ok && !missing_res.error.empty());
    ARK_CHECK(read_text_file(dest_zip) == "SENTINEL_PREVIOUS_BACKUP");
    for (const auto& entry : fs::directory_iterator(tmp)) {
        ARK_CHECK(entry.path().filename().generic_string().find(".tmp.") == std::string::npos);
    }

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

void test_backup_v2_integrity_and_tamper_rejection() {
    using namespace ark::runtime;
    const auto tmp = make_temp_dir("ark_backup_v2");
    const auto source = tmp / "source";
    const auto live = tmp / "live";
    seed_backup_files(source, "v2_good");
    write_text_file(source / "mod_data/demo.restore.dat", "saved_payload");
    seed_backup_files(live, "live_keep");

    const auto v1_zip = tmp / "backup_v1.zip";
    const auto v2_zip = tmp / "backup_v2.zip";
    HotReloadManager src_mgr(backup_config(source));
    const auto v1_res = src_mgr.export_full_backup(v1_zip.generic_string()); // default v1
    const auto v2_res = src_mgr.export_full_backup(v2_zip.generic_string(), 2u);
    ARK_CHECK(v1_res.ok && v2_res.ok);

    // Inspect v1 and v2 manifests
    const auto v1_mf_entries = SecureZipExtractor::read_matching_entries(
        v1_zip.generic_string(), "ARK_BACKUP_MANIFEST", ".json");
    const auto v2_mf_entries = SecureZipExtractor::read_matching_entries(
        v2_zip.generic_string(), "ARK_BACKUP_MANIFEST", ".json");
    ARK_CHECK(v1_mf_entries.size() == 1u && v2_mf_entries.size() == 1u);
    const auto v1_mf = core::json::parse(v1_mf_entries[0].second);
    const auto v2_mf = core::json::parse(v2_mf_entries[0].second);
    ARK_CHECK(v1_mf && v1_mf->find("schema_version")->as_num() == 1.0);
    ARK_CHECK(v2_mf && v2_mf->find("schema_version")->as_num() == 2.0);
    const auto* files_arr = v2_mf->find("files");
    ARK_CHECK(files_arr && files_arr->is_arr() && files_arr->as_arr()->size() >= 5u);

    TestLuaHost lua;
    auto live_cfg = backup_config(live);
    live_cfg.script_engine = &lua;
    HotReloadManager live_mgr(std::move(live_cfg));
    ARK_CHECK(live_mgr.load_initial_mods().loaded == 1);
    std::string err;
    ARK_CHECK(lua.execute_script("demo.restore", 0, "LIVE_MEM = 'intact'", &err));

    // Extract original v2 entries to craft tampered variants
    const auto unpacked = tmp / "unpacked";
    ARK_CHECK(SecureZipExtractor::extract(v2_zip.generic_string(), unpacked.generic_string()).ok);
    auto repack_from = [&](const fs::path& dir, const fs::path& out_zip) {
        std::vector<ZipWriteEntry> entries;
        const auto col = SecureZipWriter::collect_directory_entries_checked(dir, "", entries);
        ARK_CHECK(col.ok);
        ARK_CHECK(SecureZipWriter::create_from_entries(out_zip.generic_string(), entries).ok);
    };

    auto assert_live_untouched = [&]() {
        ARK_CHECK(read_text_file(live / "mods/demo.restore/main.lua") == "VALUE = 'live_keep'");
        ARK_CHECK(read_text_file(live / "settings.cfg") == "theme=live_keep");
        ARK_CHECK(lua.execute_script("demo.restore", 0, "assert(LIVE_MEM == 'intact')", &err));
    };

    // 1. Tampered file content (same byte length, wrong SHA-256)
    {
        const auto bad_dir = tmp / "bad_hash";
        fs::copy(unpacked, bad_dir, fs::copy_options::recursive);
        write_text_file(bad_dir / "mods/demo.restore/main.lua", "VALUE = 'v2_evil'");
        const auto bad_zip = tmp / "bad_hash.zip";
        repack_from(bad_dir, bad_zip);
        const auto r = live_mgr.restore_full_backup(bad_zip.generic_string());
        ARK_CHECK(!r.ok && r.error.find("SHA-256") != std::string::npos);
        assert_live_untouched();
    }

    // 2. Missing declared file
    {
        const auto bad_dir = tmp / "bad_missing";
        fs::copy(unpacked, bad_dir, fs::copy_options::recursive);
        fs::remove(bad_dir / "profiles/custom.json");
        const auto bad_zip = tmp / "bad_missing.zip";
        repack_from(bad_dir, bad_zip);
        const auto r = live_mgr.restore_full_backup(bad_zip.generic_string());
        ARK_CHECK(!r.ok && r.error.find("missing") != std::string::npos);
        assert_live_untouched();
    }

    // 3. Undeclared extra file
    {
        const auto bad_dir = tmp / "bad_extra";
        fs::copy(unpacked, bad_dir, fs::copy_options::recursive);
        write_text_file(bad_dir / "mods/rogue.mod/main.lua", "ROGUE = true\n");
        const auto bad_zip = tmp / "bad_extra.zip";
        repack_from(bad_dir, bad_zip);
        const auto r = live_mgr.restore_full_backup(bad_zip.generic_string());
        ARK_CHECK(!r.ok && r.error.find("undeclared") != std::string::npos);
        assert_live_untouched();
    }

    // 4. Unsupported future schema_version
    {
        const auto bad_dir = tmp / "bad_future";
        fs::copy(unpacked, bad_dir, fs::copy_options::recursive);
        auto mf_copy = *v2_mf;
        *mf_copy.find_mut("schema_version") = core::json::JsonVal{99.0};
        write_text_file(bad_dir / "ARK_BACKUP_MANIFEST.json", core::json::serialize(mf_copy));
        const auto bad_zip = tmp / "bad_future.zip";
        repack_from(bad_dir, bad_zip);
        const auto r = live_mgr.restore_full_backup(bad_zip.generic_string());
        ARK_CHECK(!r.ok &&
                  r.error.find("schema_version 99") != std::string::npos &&
                  r.error.find("supported: 1..2") != std::string::npos);
        assert_live_untouched();
    }

    // 5. Valid v2 restores cleanly
    const auto ok_v2 = live_mgr.restore_full_backup(v2_zip.generic_string());
    ARK_CHECK(ok_v2.ok && ok_v2.restored_mods == 1u);
    ARK_CHECK(lua.execute_script("demo.restore", 0, "assert(VALUE == 'v2_good')", &err));
    ARK_CHECK(read_text_file(live / "mod_data/demo.restore.dat") == "saved_payload");

    // 6. v1 compatibility still restores cleanly on the v2-capable reader
    seed_backup_files(source, "v1_compat");
    const auto v1_compat_zip = tmp / "backup_v1_compat.zip";
    ARK_CHECK(src_mgr.export_full_backup(v1_compat_zip.generic_string(), 1u).ok);
    const auto ok_v1 = live_mgr.restore_full_backup(v1_compat_zip.generic_string());
    ARK_CHECK(ok_v1.ok);
    ARK_CHECK(lua.execute_script("demo.restore", 0, "assert(VALUE == 'v1_compat')", &err));

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

void test_backup_write_pause_flush_and_settings_reset() {
    using namespace ark::runtime;
    const auto tmp = make_temp_dir("ark_backup_pause");
    const auto mods_dir = tmp / "mods";
    const auto settings_file = tmp / "settings.cfg";
    const auto mod_data_dir = tmp / "mod_data";

    write_text_file(mods_dir / "demo.alpha/mod.json", R"({
        "manifest_version": 2,
        "id": "demo.alpha",
        "name": "Alpha",
        "version": "1.0.0",
        "loader_api": "^1.0.0",
        "entry_script": "main.lua",
        "settings": {
            "gain": {"type": "float", "name": "Gain", "min": 0.0, "max": 2.0, "default": 1.0},
            "extra_flag": {"type": "bool", "name": "Extra", "default": false}
        }
    })");
    write_text_file(mods_dir / "demo.alpha/main.lua", R"LUA(
        BOOT_SAVE_OK = ark.storage.set("boot_probe", "written_on_reload")
        ark.storage.save()
    )LUA");

    SettingsRegistry settings;
    settings.set_persistence_path(settings_file.generic_string());
    ModStorageService storage(mod_data_dir.generic_string());

    TestLuaBindings lb;
    lb.settings = &settings;
    lb.storage = &storage;
    TestLuaHost lua(lb);

    bool reject_commit = false;
    bool saw_paused_during_commit = false;
    bool concurrent_write_blocked = false;

    auto cfg = backup_config(tmp);
    cfg.script_engine = &lua;
    cfg.on_mod_discovered = [&](const core::ModManifest& mf) {
        (void)settings.sync_declarative_mod_settings(mf);
    };
    cfg.on_backup_prepare = [&]() -> bool {
        return settings.save_persisted() && storage.save_all();
    };
    cfg.set_backup_writes_paused = [&](bool paused) {
        settings.set_writes_paused(paused);
        storage.set_writes_paused(paused);
    };
    cfg.on_backup_restored = [&]() {
        (void)settings.reload_from_disk();
        storage.invalidate_cache();
    };
    cfg.allow_install_journal_write = [&](std::string_view state) {
        if (state != "restore_committed") return true;
        saw_paused_during_commit = settings.writes_paused() && storage.writes_paused();
        const bool s_ok = settings.set_mod_float("demo.alpha", "gain", 0.1f);
        const bool k_ok = storage.set_string("demo.alpha", "race", "nope");
        std::string ferr;
        const bool f_ok = storage.write_file("demo.alpha", "race.txt", "nope", &ferr);
        concurrent_write_blocked = (!s_ok && !k_ok && !f_ok && !ferr.empty());
        return !reject_commit;
    };

    HotReloadManager mgr(std::move(cfg));
    ARK_CHECK(mgr.load_initial_mods().loaded == 1);

    // Dirty in-memory storage (NOT saved explicitly) + gain=1.75 (extra_flag still default=0)
    ARK_CHECK(settings.set_mod_float("demo.alpha", "gain", 1.75f));
    ARK_CHECK(storage.set_string("demo.alpha", "dirty_key", "flushed_by_export"));

    const auto backup_zip = tmp / "pause_v2.zip";
    const auto exp = mgr.export_full_backup(backup_zip.generic_string(), 2u);
    ARK_CHECK(exp.ok);
    ARK_CHECK(!settings.writes_paused() && !storage.writes_paused());

    // Mutate live settings & storage after backup (including extra_flag=1 which was absent in backup)
    ARK_CHECK(settings.set_mod_float("demo.alpha", "gain", 0.25f));
    ARK_CHECK(settings.set_mod_option("demo.alpha", "extra_flag", 1));
    ARK_CHECK(storage.set_string("demo.alpha", "dirty_key", "mutated_after"));
    ARK_CHECK(storage.save_mod("demo.alpha"));

    // 1. Failed restore must pause writes during commit and automatically resume writes on failure
    reject_commit = true;
    const auto failed = mgr.restore_full_backup(backup_zip.generic_string());
    ARK_CHECK(!failed.ok);
    ARK_CHECK(saw_paused_during_commit && concurrent_write_blocked);
    ARK_CHECK(!settings.writes_paused() && !storage.writes_paused());
    // Writes work again after failure
    ARK_CHECK(storage.set_string("demo.alpha", "after_fail", "ok"));

    // 2. Successful restore resumes writes BEFORE script reload and resets unpersisted setting overrides
    reject_commit = false;
    saw_paused_during_commit = false;
    concurrent_write_blocked = false;
    const auto restored = mgr.restore_full_backup(backup_zip.generic_string());
    ARK_CHECK(restored.ok);
    ARK_CHECK(saw_paused_during_commit && concurrent_write_blocked);
    ARK_CHECK(!settings.writes_paused() && !storage.writes_paused());

    const auto gain = settings.get_mod_float("demo.alpha", "gain");
    const auto extra_flag = settings.get_mod_option("demo.alpha", "extra_flag");
    ARK_CHECK(gain && std::fabs(*gain - 1.75f) < 0.01f);
    ARK_CHECK(extra_flag && *extra_flag == 0);
    ARK_CHECK(storage.get_string("demo.alpha", "dirty_key") == std::optional<std::string>{"flushed_by_export"});
    ARK_CHECK(storage.get_string("demo.alpha", "boot_probe") == std::optional<std::string>{"written_on_reload"});
    std::string lua_err;
    ARK_CHECK(lua.execute_script("demo.alpha", 0, "assert(BOOT_SAVE_OK == true)", &lua_err));

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

void test_backup_upgrade_rollback_future_doc_and_attestation_drill() {
    using namespace ark::runtime;
    const auto tmp = make_temp_dir("ark_backup_migration_drill");
    const auto old_dev = tmp / "device_2_9";
    const auto new_dev = tmp / "device_2_12";
    const auto rollback_dev = tmp / "device_rollback";
    const auto new_priv = tmp / "device_2_12_private";

    // 1. Source host (simulating 2.8.x legacy v1): has allow_unbundled_native_extensions=true in mods_state.dat,
    //    persisted declarative settings, and a Lua mod. Export a v1 backup.
    write_text_file(old_dev / "mods/demo.migrate/mod.json", R"({
        "manifest_version": 2,
        "id": "demo.migrate",
        "name": "Migrate",
        "version": "1.0.0",
        "loader_api": "^1.0.0",
        "entry_script": "main.lua",
        "settings": {
            "theme": {"type": "enum", "name": "Theme", "options": ["light", "dark"], "default": 0}
        }
    })");
    write_text_file(old_dev / "mods/demo.migrate/main.lua", "MIGRATE_VER = 'from_2_9'\n");
    write_text_file(old_dev / "mod_data/demo.migrate.dat", "kv_from_2_9");
    {
        SettingsRegistry old_settings;
        old_settings.set_persistence_path((old_dev / "settings.cfg").generic_string());
        auto old_cfg = backup_config(old_dev);
        old_cfg.on_mod_discovered = [&](const core::ModManifest& mf) {
            (void)old_settings.sync_declarative_mod_settings(mf);
        };
        HotReloadManager old_mgr(std::move(old_cfg));
        ARK_CHECK(old_mgr.load_initial_mods().discovered == 1);
        ARK_CHECK(old_settings.set_mod_option("demo.migrate", "theme", 1));
        ARK_CHECK(old_settings.save_persisted());
        core::json::JsonObject state_payload;
        state_payload.emplace_back("allow_unbundled_native_extensions", core::json::JsonVal{true});
        state_payload.emplace_back("toggles", core::json::JsonVal{core::json::JsonObject{}});
        ARK_CHECK(data::save_versioned_document(old_dev / "mods_state.dat", "mods_state", 1u,
                                                core::json::JsonVal{std::move(state_payload)}));
        const auto exp_v1 = old_mgr.export_full_backup((tmp / "from_2_9_v1.zip").generic_string(), 1u);
        ARK_CHECK(exp_v1.ok);
    }
    const auto v1_from_2_9 = tmp / "from_2_9_v1.zip";

    // 2. Target host (2.9.0-beta, clean device without native opt-in, plus stale private attestation):
    //    Restore v1 backup and verify:
    //    - Cross-device allow_unbundled_native_extensions=true is sanitized to false on disk
    //    - Stale native attestation for restored mod is cleared
    //    - Mods, settings, and mod_data migrate cleanly and survive a fresh restart
    write_text_file(new_dev / "mods/demo.existing/mod.json",
                    R"({"manifest_version":2,"id":"demo.existing","name":"Existing","version":"1.0.0","loader_api":"^1.0.0","entry_script":"main.lua"})");
    write_text_file(new_dev / "mods/demo.existing/main.lua", "EXISTING_LIVE = true\n");
    ARK_CHECK(data::PrivateNativeDclStore::record_attestation(
        new_priv, "demo.migrate", "{\"id\":\"demo.migrate\"}", "{\"sig\":\"stale\"}"));
    ARK_CHECK(data::PrivateNativeDclStore::has_attestation(new_priv, "demo.migrate"));

    TestLuaBindings new_lb;
    TestLuaHost new_lua(new_lb);
    SettingsRegistry new_settings;
    new_settings.set_persistence_path((new_dev / "settings.cfg").generic_string());

    auto new_cfg = backup_config(new_dev);
    new_cfg.private_files_dir = new_priv.generic_string();
    new_cfg.script_engine = &new_lua;
    new_cfg.on_mod_discovered = [&](const core::ModManifest& mf) {
        (void)new_settings.sync_declarative_mod_settings(mf);
    };
    new_cfg.on_backup_restored = [&]() { (void)new_settings.reload_from_disk(); };
    HotReloadManager new_mgr(std::move(new_cfg));
    ARK_CHECK(new_mgr.load_initial_mods().loaded == 1);

    const auto migrated = new_mgr.restore_full_backup(v1_from_2_9.generic_string());
    ARK_CHECK(migrated.ok && migrated.restored_mods == 1u);
    ARK_CHECK(!new_mgr.allow_unbundled_native_extensions());
    ARK_CHECK(!data::PrivateNativeDclStore::has_attestation(new_priv, "demo.migrate"));
    ARK_CHECK(new_settings.get_mod_option("demo.migrate", "theme") == std::optional<int32_t>{1});
    ARK_CHECK(read_text_file(new_dev / "mod_data/demo.migrate.dat") == "kv_from_2_9");
    std::string err;
    ARK_CHECK(new_lua.execute_script("demo.migrate", 0, "assert(MIGRATE_VER == 'from_2_9')", &err));

    // Verify persisted mods_state.dat itself has allow_unbundled_native_extensions == false
    const auto sanitized_state = data::load_versioned_document(new_dev / "mods_state.dat", "mods_state", 1u);
    ARK_CHECK(sanitized_state.ok() && sanitized_state.payload.is_obj());
    const auto* allow_flag = sanitized_state.payload.find("allow_unbundled_native_extensions");
    ARK_CHECK(allow_flag && allow_flag->is_bool() && !allow_flag->as_bool());

    // 3. Future inner versioned document (settings.cfg with schema_version=2) must be rejected
    //    with explicit version diagnostic while preserving original live files & VM untouched!
    {
        const auto future_stage = tmp / "future_doc_stage";
        ARK_CHECK(SecureZipExtractor::extract(v1_from_2_9.generic_string(), future_stage.generic_string()).ok);
        core::json::JsonObject future_settings;
        future_settings.emplace_back("global", core::json::JsonVal{core::json::JsonObject{}});
        ARK_CHECK(data::save_versioned_document(future_stage / "config/settings.cfg", "settings", 2u,
                                                core::json::JsonVal{std::move(future_settings)}));
        std::vector<runtime::ZipWriteEntry> entries;
        ARK_CHECK(SecureZipWriter::collect_directory_entries_checked(future_stage, "", entries).ok);
        const auto future_doc_zip = tmp / "future_doc_v1.zip";
        ARK_CHECK(SecureZipWriter::create_from_entries(future_doc_zip.generic_string(), entries).ok);

        const auto rejected = new_mgr.restore_full_backup(future_doc_zip.generic_string());
        ARK_CHECK(!rejected.ok);
        ARK_CHECK(rejected.error.find("config/settings.cfg") != std::string::npos);
        ARK_CHECK(rejected.error.find("exceeds supported version 1") != std::string::npos);
        ARK_CHECK(new_settings.get_mod_option("demo.migrate", "theme") == std::optional<int32_t>{1});
        ARK_CHECK(new_lua.execute_script("demo.migrate", 0, "assert(MIGRATE_VER == 'from_2_9')", &err));
    }

    // 4. Upgrade to v2 snapshot, then export v1 rollback snapshot and restore on rollback host + repeat cold boot
    const auto v2_snap = tmp / "upgraded_v2.zip";
    ARK_CHECK(new_mgr.export_full_backup(v2_snap.generic_string(), 2u).ok);
    const auto v1_rollback = tmp / "rollback_v1.zip";
    ARK_CHECK(new_mgr.export_full_backup(v1_rollback.generic_string(), 1u).ok);

    TestLuaBindings rb_lb;
    TestLuaHost rb_lua(rb_lb);
    SettingsRegistry rb_settings;
    rb_settings.set_persistence_path((rollback_dev / "settings.cfg").generic_string());
    auto rb_cfg = backup_config(rollback_dev);
    rb_cfg.script_engine = &rb_lua;
    rb_cfg.on_mod_discovered = [&](const core::ModManifest& mf) {
        (void)rb_settings.sync_declarative_mod_settings(mf);
    };
    rb_cfg.on_backup_restored = [&]() { (void)rb_settings.reload_from_disk(); };
    HotReloadManager rb_mgr(std::move(rb_cfg));
    ARK_CHECK(rb_mgr.restore_full_backup(v1_rollback.generic_string()).ok);
    ARK_CHECK(rb_settings.get_mod_option("demo.migrate", "theme") == std::optional<int32_t>{1});
    ARK_CHECK(read_text_file(rollback_dev / "mod_data/demo.migrate.dat") == "kv_from_2_9");

    // Repeat cold boot on rollback_dev verifies persisted files survive restart cleanly
    TestLuaBindings reboot_lb;
    TestLuaHost reboot_lua(reboot_lb);
    auto reboot_cfg = backup_config(rollback_dev);
    reboot_cfg.script_engine = &reboot_lua;
    HotReloadManager reboot_mgr(std::move(reboot_cfg));
    ARK_CHECK(reboot_mgr.load_initial_mods().loaded == 1);
    ARK_CHECK(!reboot_mgr.allow_unbundled_native_extensions());
    ARK_CHECK(reboot_lua.execute_script("demo.migrate", 0, "assert(MIGRATE_VER == 'from_2_9')", &err));

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

ARK_REGISTER_TEST(backup_restore, test_full_backup_and_restore_roundtrip);
ARK_REGISTER_TEST(backup_restore, test_restore_commit_failure_keeps_running_mod);
ARK_REGISTER_TEST(backup_restore, test_restore_recovers_before_reading_toggles);
ARK_REGISTER_TEST(backup_restore, test_restore_rejects_incomplete_input_before_swap);
ARK_REGISTER_TEST(backup_restore, test_export_failure_preserves_existing_archive_and_classifies_entries);
ARK_REGISTER_TEST(backup_restore, test_backup_v2_integrity_and_tamper_rejection);
ARK_REGISTER_TEST(backup_restore, test_backup_write_pause_flush_and_settings_reset);
ARK_REGISTER_TEST(backup_restore, test_backup_upgrade_rollback_future_doc_and_attestation_drill);

} // namespace ark::tests
