#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ark/core/native_hook_registry.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "ark/core/vfs.hpp"
#include "chart_service/catalog_service.hpp"
#include "chart_service/custom_chart_service.hpp"
#include "history_service/history_service.hpp"
#include "mod_discovery/hot_reload_manager.hpp"
#include "mod_discovery/mod_scanner.hpp"
#include "mod_discovery/reload_plan.hpp"
#include "script_host/lua_script_host.hpp"
#include "song_select_service/song_select_service.hpp"
#include "storage_service/mod_storage_service.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_nodes.hpp"
#include "ui_service/cocos_bridge.hpp"

namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using namespace ark::core;
using namespace ark::runtime;
using namespace ark::tests;

void write_file(const fs::path& p, std::string_view content) {
    fs::create_directories(p.parent_path());
    std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
    ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
    if (!ofs.good()) {
        throw std::runtime_error("Failed to write benchmark fixture: " + p.generic_string());
    }
}

size_t write_mod_fixture(const fs::path& root,
                         const std::string& id,
                         const std::string& version,
                         const std::string& extra_json,
                         const std::string& lua_code) {
    const fs::path dir = root / "mods" / id;
    const std::string manifest = "{\"id\":\"" + id + "\",\"version\":\"" + version +
                                 "\",\"entry_script\":\"main.lua\"" + extra_json + "}";
    write_file(dir / "mod.json", manifest);
    write_file(dir / "main.lua", lua_code);
    return manifest.size();
}

HotReloadConfig make_reload_config(const fs::path& base, LuaScriptHost& lua) {
    HotReloadConfig cfg{};
    cfg.base_files_dir = base.generic_string();
    cfg.mods_root_dir = (base / "mods").generic_string();
    cfg.state_file_path = (base / "mods_state.dat").generic_string();
    cfg.script_engine = &lua;
    return cfg;
}

double percentile(std::vector<double> samples, double q) {
    if (samples.empty()) return 0.0;
    std::sort(samples.begin(), samples.end());
    const double pos = q * static_cast<double>(samples.size() - 1);
    const size_t lo = static_cast<size_t>(pos);
    const size_t hi = std::min(samples.size() - 1, lo + 1);
    const double frac = pos - static_cast<double>(lo);
    return samples[lo] * (1.0 - frac) + samples[hi] * frac;
}

struct CountingLuaHost final : LuaScriptHost {
    size_t gc_calls = 0;
    void collect_garbage() override {
        ++gc_calls;
        LuaScriptHost::collect_garbage();
    }
};

// 1. Multi-VM single-mod reload benchmark (isolated per-run process mode for true peak memory)
int run_reload_bench(const fs::path& base,
                     const std::vector<int>& scales,
                     bool force_global_gc,
                     int warmup,
                     int iters) {
    std::cout << "\n=== Mod Lifecycle Reload Benchmark (gc=" << (force_global_gc ? "forced" : "current")
              << ", warmup=" << warmup << ", iters=" << iters << ") ===\n";
    std::cout << "| Mods | Target | Mode | Median (ms) | P95 (ms) | Live VM (B) | Peak VM (B) | Live VMs |\n";
    std::cout << "| ---: | :--- | :--- | ---: | ---: | ---: | ---: | ---: |\n";
    std::cout << std::fixed << std::setprecision(2);

    for (int n : scales) {
        const fs::path root = base / ("reload_" + std::to_string(n));
        for (int i = 0; i < n; ++i) {
            const std::string dep = (i > 0) ? R"(,"dependencies":{"mod.item0":"1.0.0"})" : "";
            (void)write_mod_fixture(
                root,
                "mod.item" + std::to_string(i),
                "1.0.0",
                dep,
                "items = {}; for i = 1, 1000 do items[i] = {i} end\n");
        }

        for (bool leaf : {true, false}) {
            const std::string target = "mod.item" + std::to_string(leaf ? (n - 1) : 0);
            CountingLuaHost lua;
            auto cfg = make_reload_config(root, lua);
            bool trigger_gc = false;
            cfg.purge_vfs_cache = [&]() {
                if (trigger_gc) {
                    lua.collect_garbage();
                    trigger_gc = false;
                }
            };
            HotReloadManager mgr(std::move(cfg));
            if (static_cast<int>(mgr.load_initial_mods().loaded) != n) {
                std::cerr << "Initial load mismatch for n=" << n << "\n";
                return 2;
            }

            std::vector<double> samples;
            samples.reserve(static_cast<size_t>(iters));
            const size_t expected_reloaded = leaf ? 1u : static_cast<size_t>(n);

            for (int r = 0; r < warmup + iters; ++r) {
                trigger_gc = force_global_gc;
                const size_t gc_before = lua.gc_calls;
                const auto t0 = Clock::now();
                const auto res = mgr.reload_mod(target);
                const double ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
                if (!res.ok || res.reloaded_ids.size() != expected_reloaded ||
                    static_cast<int>(lua.mod_env_count()) != n ||
                    (lua.gc_calls - gc_before) != static_cast<size_t>(force_global_gc ? 1 : 0)) {
                    std::cerr << "Reload verification failed for n=" << n << " target=" << target
                              << " err=" << res.error << "\n";
                    return 3;
                }
                if (r >= warmup) samples.push_back(ms);
            }

            std::cout << "| " << n << " | " << (leaf ? "leaf" : "root") << " | "
                      << (force_global_gc ? "forced" : "current") << " | "
                      << percentile(samples, 0.50) << " | "
                      << percentile(samples, 0.95) << " | "
                      << lua.vm_memory_bytes() << " | "
                      << lua.vm_peak_memory_bytes() << " | "
                      << lua.mod_env_count() << " |\n";
        }
    }
    return 0;
}

// 2. Large song catalog benchmark: direct get_visible_packs() vs legacy get_visible_songs("*", -1) aggregation
int run_catalog_bench(const fs::path& base, int warmup, int iters) {
    std::cout << "\n=== Large Catalog Pack Aggregation Benchmark (warmup=" << warmup
              << ", iters=" << iters << ") ===\n";
    std::cout << "| Songs | Packs | Filter | Direct p50 (us) | Direct p95 (us) | Legacy-Songs p50 (us) | Legacy-Songs p95 (us) | Speedup | Equiv |\n";
    std::cout << "| ---: | ---: | :--- | ---: | ---: | ---: | ---: | ---: | :---: |\n";
    std::cout << std::fixed << std::setprecision(1);

    struct Case {
        int songs;
        int packs;
        bool filtered;
    };
    const std::vector<Case> cases{
        {100, 10, false},
        {500, 25, false},
        {2000, 80, false},
        {2000, 80, true},
    };

    for (const auto& c : cases) {
        const fs::path sub = base / ("cat_" + std::to_string(c.songs) + "_" + (c.filtered ? "flt" : "all"));
        fs::create_directories(sub);

        std::ostringstream pack_json;
        pack_json << "{\"packs\":[";
        for (int p = 0; p < c.packs; ++p) {
            if (p > 0) pack_json << ",";
            pack_json << "{\"id\":\"pack_" << std::setw(3) << std::setfill('0') << p
                      << "\",\"name_localized\":{\"en\":\"Pack " << p << "\"}}";
        }
        pack_json << "]}";

        std::ostringstream song_json;
        song_json << "{\"songs\":[";
        for (int s = 0; s < c.songs; ++s) {
            if (s > 0) song_json << ",";
            // Leave the last 20% of packs empty under side=0 && min_rating=9 filter
            const int pack_idx = s % c.packs;
            const int side = (pack_idx >= (c.packs * 4) / 5) ? 1 : (s % 2);
            const int rating = 6 + (s % 6); // 6..11
            song_json << "{\"id\":\"song_" << std::setw(4) << std::setfill('0') << s
                      << "\",\"title_localized\":{\"en\":\"Track Title " << s
                      << "\"},\"artist\":\"Artist " << (s % 64)
                      << "\",\"bpm\":\"180\",\"bpm_base\":180,\"set\":\"pack_"
                      << std::setw(3) << std::setfill('0') << pack_idx
                      << "\",\"side\":" << side
                      << ",\"date\":" << (1500000000 + s * 100)
                      << ",\"difficulties\":[{\"ratingClass\":0,\"rating\":3},"
                         "{\"ratingClass\":1,\"rating\":6},"
                         "{\"ratingClass\":2,\"rating\":" << rating << "}]}";
        }
        song_json << "]}";

        const std::string pack_str = pack_json.str();
        const std::string song_str = song_json.str();

        VirtualFileSystem vfs;
        CustomChartService custom_charts(vfs, (sub / "cache").generic_string());
        ModStorageService storage((sub / "mod_data").generic_string());
        CatalogService catalog(&custom_charts, &storage);
        catalog.set_asset_reader([&](std::string_view path) -> std::optional<std::string> {
            if (path == "songs/packlist") return pack_str;
            if (path == "songs/songlist") return song_str;
            return std::nullopt;
        });
        if (!catalog.reload()) {
            std::cerr << "Catalog reload failed\n";
            return 4;
        }

        HistoryService history((sub / "history.dat").generic_string());
        for (int s = 0; s < c.songs; s += 2) {
            CompletedRunRecord rec;
            std::ostringstream sid;
            sid << "song_" << std::setw(4) << std::setfill('0') << s;
            std::ostringstream pid;
            pid << "pack_" << std::setw(3) << std::setfill('0') << (s % c.packs);
            rec.song_id = sid.str();
            rec.pack_id = pid.str();
            rec.difficulty = 2;
            rec.score = 9600000 + (s % 400000);
            rec.max_pure = 300;
            rec.pure = 100;
            rec.far = 5;
            rec.lost = 0;
            rec.hp = 90.0f;
            (void)history.record_run(rec, 0);
        }

        CocosBridge bridge(std::make_unique<MockNodeOps>());
        DummyBinaryImage img;
        RttiResolver resolver(img);
        NullHookBackend hook_backend;
        NativeHookRegistry hook_reg(&img, &hook_backend);
        SongSelectService svc(img, resolver, hook_reg, &bridge, &catalog, nullptr);
        svc.bind_history(&history);
        svc.set_sort(SongSortKey::Title, true);
        if (c.filtered) {
            SongSelectFilter flt;
            flt.side = 0;
            flt.min_rating = 9;
            svc.set_filter(flt);
        }

        auto legacy_packs = [&]() {
            const auto packs = catalog.list_packs();
            const auto songs = svc.get_visible_songs("*", -1);
            std::unordered_map<std::string, std::pair<size_t, size_t>> counts;
            for (const auto& sv : songs) {
                auto& entry = counts[sv.song.pack_id];
                ++entry.first;
                if (sv.best_lamp >= ClearLamp::EasyClear) ++entry.second;
            }
            std::vector<PackViewEntry> out;
            out.reserve(packs.size());
            for (const auto& p : packs) {
                PackViewEntry pe;
                pe.pack = p;
                if (auto it = counts.find(p.id); it != counts.end()) {
                    pe.visible_song_count = it->second.first;
                    pe.cleared_song_count = it->second.second;
                }
                out.push_back(std::move(pe));
            }
            return out;
        };

        // Verify strict output equivalence first
        const auto direct_ref = svc.get_visible_packs();
        const auto legacy_ref = legacy_packs();
        bool equiv = (direct_ref.size() == legacy_ref.size());
        for (size_t i = 0; equiv && i < direct_ref.size(); ++i) {
            equiv = (direct_ref[i].pack.id == legacy_ref[i].pack.id) &&
                    (direct_ref[i].visible_song_count == legacy_ref[i].visible_song_count) &&
                    (direct_ref[i].cleared_song_count == legacy_ref[i].cleared_song_count);
        }
        if (!equiv) {
            std::cerr << "Pack aggregation equivalence mismatch!\n";
            return 5;
        }

        std::vector<double> direct_us, legacy_us;
        direct_us.reserve(static_cast<size_t>(iters));
        legacy_us.reserve(static_cast<size_t>(iters));
        size_t sink = 0;
        for (int r = 0; r < warmup + iters; ++r) {
            const bool direct_first = (r % 2 == 0);
            auto measure_direct = [&]() {
                const auto t0 = Clock::now();
                const auto v = svc.get_visible_packs();
                const double us = std::chrono::duration<double, std::micro>(Clock::now() - t0).count();
                sink += v.size();
                if (r >= warmup) direct_us.push_back(us);
            };
            auto measure_legacy = [&]() {
                const auto t0 = Clock::now();
                const auto v = legacy_packs();
                const double us = std::chrono::duration<double, std::micro>(Clock::now() - t0).count();
                sink += v.size();
                if (r >= warmup) legacy_us.push_back(us);
            };
            if (direct_first) {
                measure_direct();
                measure_legacy();
            } else {
                measure_legacy();
                measure_direct();
            }
        }
        if (sink == 0) return 6;

        const double d_p50 = percentile(direct_us, 0.50);
        const double d_p95 = percentile(direct_us, 0.95);
        const double l_p50 = percentile(legacy_us, 0.50);
        const double l_p95 = percentile(legacy_us, 0.95);
        const double speedup = (d_p50 > 0.0) ? (l_p50 / d_p50) : 0.0;

        std::cout << "| " << c.songs << " | " << c.packs << " | "
                  << (c.filtered ? "side=0,r>=9" : "none") << " | "
                  << d_p50 << " | " << d_p95 << " | "
                  << l_p50 << " | " << l_p95 << " | "
                  << std::setprecision(2) << speedup << "x" << std::setprecision(1)
                  << " | PASS |\n";
    }
    return 0;
}

// 3. Mod discovery disk scan + pure snapshot reload-plan benchmark
int run_scan_bench(const fs::path& base, const std::vector<int>& scales, int warmup, int iters) {
    std::cout << "\n=== Mod Discovery Scan & Reload Plan Benchmark (warmup=" << warmup
              << ", iters=" << iters << ") ===\n";
    std::cout << "| Mods | Manifest Bytes | Scan p50 (ms) | Scan p95 (ms) | Plan-Leaf p50 (us) | Plan-Root p50 (us) |\n";
    std::cout << "| ---: | ---: | ---: | ---: | ---: | ---: |\n";
    std::cout << std::fixed << std::setprecision(2);

    for (int n : scales) {
        const fs::path root = base / ("scan_" + std::to_string(n));
        size_t total_manifest_bytes = 0;
        for (int i = 0; i < n; ++i) {
            const std::string dep = (i > 0) ? R"(,"dependencies":{"mod.item0":"1.0.0"})" : "";
            total_manifest_bytes += write_mod_fixture(
                root, "mod.item" + std::to_string(i), "1.0.0", dep, "ok = true\n");
        }

        const std::string mods_dir = (root / "mods").generic_string();
        std::vector<double> scan_ms;
        scan_ms.reserve(static_cast<size_t>(iters));
        std::vector<ModManifest> latest_scan;
        for (int r = 0; r < warmup + iters; ++r) {
            const auto t0 = Clock::now();
            latest_scan = ModScanner::scan_directory(mods_dir, nullptr, true);
            const double ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
            if (static_cast<int>(latest_scan.size()) != n) return 7;
            if (r >= warmup) scan_ms.push_back(ms);
        }

        // Pure snapshot reload plan benchmark (zero disk I/O)
        hot_reload_detail::ManifestMap known;
        std::vector<std::string> mounted;
        for (const auto& m : latest_scan) {
            mounted.push_back(m.id);
            known.emplace(m.id, m);
        }
        const auto running = hot_reload_detail::snapshot_running(mounted, known, {});
        hot_reload_detail::ReloadCandidates candidates;
        candidates.disk = known;
        candidates.loader_api = ModManifest::current_loader_api_version();

        const std::string leaf_id = "mod.item" + std::to_string(n - 1);
        std::vector<double> leaf_us, root_us;
        leaf_us.reserve(static_cast<size_t>(iters));
        root_us.reserve(static_cast<size_t>(iters));
        for (int r = 0; r < warmup + iters; ++r) {
            const auto t0 = Clock::now();
            const auto pl = hot_reload_detail::plan_reload(leaf_id, running, candidates);
            const double lu = std::chrono::duration<double, std::micro>(Clock::now() - t0).count();
            const auto t1 = Clock::now();
            const auto pr = hot_reload_detail::plan_reload("mod.item0", running, candidates);
            const double ru = std::chrono::duration<double, std::micro>(Clock::now() - t1).count();
            if (pl.stop.size() != 1u || static_cast<int>(pr.stop.size()) != n) return 8;
            if (r >= warmup) {
                leaf_us.push_back(lu);
                root_us.push_back(ru);
            }
        }

        std::cout << "| " << n << " | " << total_manifest_bytes << " | "
                  << percentile(scan_ms, 0.50) << " | " << percentile(scan_ms, 0.95) << " | "
                  << percentile(leaf_us, 0.50) << " | " << percentile(root_us, 0.50) << " |\n";
    }
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    std::string section = "all";
    bool force_gc = false;
    int warmup = 10;
    int iters = 30;
    std::vector<int> scales{1, 10, 50};

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--section" && i + 1 < argc) {
            section = argv[++i];
        } else if (arg == "--gc" && i + 1 < argc) {
            force_gc = (std::string_view(argv[++i]) == "forced");
        } else if (arg == "--warmup" && i + 1 < argc) {
            warmup = std::max(0, std::stoi(argv[++i]));
        } else if (arg == "--iters" && i + 1 < argc) {
            iters = std::max(1, std::stoi(argv[++i]));
        }
    }

    const fs::path base = fs::temp_directory_path() /
                          ("ark_bench_lifecycle_" + std::to_string(Clock::now().time_since_epoch().count()));
    std::error_code ec;
    fs::remove_all(base, ec);
    fs::create_directories(base, ec);

    int rc = 0;
    try {
        if (section == "all" || section == "reload") {
            rc = run_reload_bench(base, scales, force_gc, warmup, iters);
        }
        if (rc == 0 && (section == "all" || section == "catalog")) {
            rc = run_catalog_bench(base, warmup, iters);
        }
        if (rc == 0 && (section == "all" || section == "scan")) {
            rc = run_scan_bench(base, scales, warmup, iters);
        }
    } catch (const std::exception& ex) {
        std::cerr << "Benchmark error: " << ex.what() << "\n";
        rc = 1;
    }

    fs::remove_all(base, ec);
    return rc;
}
