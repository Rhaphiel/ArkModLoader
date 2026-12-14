#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "ark/core/crypto.hpp"
#include "ark/core/json.hpp"
#include "ark/core/loader.hpp"
#include "ark_diagnostics_api.h"
#include "ark_platform_bridge_api.h"
#include "ark_runtime_services_api.h"
#include "ark_updater_api.h"
#include "data/package_repackager.hpp"
#include "extensions/first_party_extensions.hpp"
#include "host/main_thread_dispatcher.hpp"
#include "host/runtime_host.hpp"
#include "miniz.h"
#include "platform_bridge/platform_bridge_service.hpp"
#include "safety_service/crash_guard.hpp"
#include "script_host/lua_script_host.hpp"
#include "support/test_assert.hpp"
#include "support/test_dso.hpp"
#include "support/test_files.hpp"
#include "support/test_host_fixtures.hpp"

namespace ark::tests {
namespace {

namespace fs = std::filesystem;
using files::read_text_file;
using files::write_bytes_file;

template <typename Pred>
bool pump_until(runtime::RuntimeHost& host, Pred&& pred, int max_ms = 2500) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(max_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (host.main_thread()) {
            host.main_thread()->drain();
        }
        host.handle_director_frame(0.1f);
        if (pred()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (host.main_thread()) host.main_thread()->drain();
    return pred();
}

std::vector<uint8_t> build_synthetic_arm64_macho(bool with_code_sig, bool with_ark_data) {
    constexpr uint32_t kMhMagic64 = 0xFEEDFACFu;
    constexpr uint32_t kCpuTypeArm64 = 0x0100000Cu;
    constexpr uint32_t kMhExecute = 2u;
    constexpr uint32_t kLcSegment64 = 0x19u;
    constexpr uint32_t kLcCodeSignature = 0x1Du;

    auto append_u32 = [](std::vector<uint8_t>& b, uint32_t v) {
        const size_t o = b.size();
        b.resize(o + 4);
        std::memcpy(b.data() + o, &v, 4);
    };
    auto append_u64 = [](std::vector<uint8_t>& b, uint64_t v) {
        const size_t o = b.size();
        b.resize(o + 8);
        std::memcpy(b.data() + o, &v, 8);
    };
    auto make_seg64 = [&](const char* name, uint64_t vmaddr, uint64_t vmsize,
                          uint64_t fileoff, uint64_t filesize) {
        std::vector<uint8_t> seg(72, 0);
        uint32_t cmd = kLcSegment64;
        uint32_t cmdsize = 72;
        std::memcpy(seg.data() + 0, &cmd, 4);
        std::memcpy(seg.data() + 4, &cmdsize, 4);
        std::memcpy(seg.data() + 8, name, std::min<size_t>(16, std::strlen(name)));
        std::memcpy(seg.data() + 24, &vmaddr, 8);
        std::memcpy(seg.data() + 32, &vmsize, 8);
        std::memcpy(seg.data() + 40, &fileoff, 8);
        std::memcpy(seg.data() + 48, &filesize, 8);
        return seg;
    };

    const uint64_t linkedit_off = 0x4000;
    const uint64_t linkedit_payload = 0x200;
    const uint32_t sig_size = with_code_sig ? 0x100u : 0u;
    const uint64_t linkedit_size = linkedit_payload + sig_size;

    std::vector<uint8_t> cmds;
    const auto text_seg = make_seg64("__TEXT", 0x100000000ull, 0x4000, 0, 0x4000);
    cmds.insert(cmds.end(), text_seg.begin(), text_seg.end());
    uint32_t ncmds = 1;

    if (with_ark_data) {
        const auto ark_seg = make_seg64("__ARK_DATA", 0x100008000ull, 0x4000, 0, 0);
        cmds.insert(cmds.end(), ark_seg.begin(), ark_seg.end());
        ++ncmds;
    }

    const auto le_seg = make_seg64("__LINKEDIT", 0x100004000ull, 0x4000, linkedit_off, linkedit_size);
    cmds.insert(cmds.end(), le_seg.begin(), le_seg.end());
    ++ncmds;

    if (with_code_sig) {
        append_u32(cmds, kLcCodeSignature);
        append_u32(cmds, 16u);
        append_u32(cmds, static_cast<uint32_t>(linkedit_off + linkedit_payload));
        append_u32(cmds, sig_size);
        ++ncmds;
    }

    std::vector<uint8_t> img(static_cast<size_t>(linkedit_off + linkedit_size), 0);
    // mach_header_64 (32 bytes)
    std::vector<uint8_t> hdr;
    append_u32(hdr, kMhMagic64);
    append_u32(hdr, kCpuTypeArm64);
    append_u32(hdr, 0u);
    append_u32(hdr, kMhExecute);
    append_u32(hdr, ncmds);
    append_u32(hdr, static_cast<uint32_t>(cmds.size()));
    append_u32(hdr, 0u);
    append_u32(hdr, 0u);
    std::memcpy(img.data(), hdr.data(), hdr.size());
    std::memcpy(img.data() + 32, cmds.data(), cmds.size());
    // Distinct marker bytes inside __LINKEDIT payload and signature region
    for (size_t i = 0; i < linkedit_payload; ++i) {
        img[static_cast<size_t>(linkedit_off) + i] = static_cast<uint8_t>((i * 7u) & 0xFFu);
    }
    if (with_code_sig) {
        img[static_cast<size_t>(linkedit_off + linkedit_payload) + 0] = 0xFA;
        img[static_cast<size_t>(linkedit_off + linkedit_payload) + 1] = 0xDE;
        img[static_cast<size_t>(linkedit_off + linkedit_payload) + 2] = 0x0C;
        img[static_cast<size_t>(linkedit_off + linkedit_payload) + 3] = 0xC0;
    }
    (void)append_u64;
    return img;
}

} // namespace

void test_ops_extensions_survive_safe_mode() {
    using namespace runtime;

    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path root = fs::temp_directory_path() / ("ark-ops-safemode-" + std::to_string(stamp));
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "cache", ec);

    // Simulate 2 consecutive unattributed boot crashes so the next boot enters CrashGuard Safe Mode.
    {
        CrashGuard cg1((root / "cache").generic_string());
        (void)cg1.begin_boot();
    }
    {
        CrashGuard cg2((root / "cache").generic_string());
        (void)cg2.begin_boot();
    }

    RuntimeHostConfig cfg;
    configure_first_party_extensions(cfg);
    if (!cfg.open_first_party_extension) {
        cfg.open_first_party_extension = make_test_first_party_dso_opener();
    }
    cfg.platform = "host-test";
    cfg.base_files_dir = root.generic_string();
    cfg.auto_provision_builtin_manager = false;
    cfg.image = std::make_unique<DummyBinaryImage>();
    cfg.hook_backend = std::make_unique<NullHookBackend>();
    cfg.storage = std::make_unique<TempDirectoryStorage>(root);

    RuntimeHost host;
    const auto summary = host.start(std::move(cfg));
    ARK_CHECK(summary.error.empty() && host.is_started());
    ARK_CHECK(summary.safe_mode);

    // Non-ops first-party extensions must be degraded in Safe Mode, whereas ops extensions stay active!
    ARK_CHECK(summary.capability_graph.is_module_active("ark.diagnostics"));
    ARK_CHECK(summary.capability_graph.is_module_active("ark.updater"));
    if constexpr (ARK_EXT_PLAY) {
        ARK_CHECK(summary.capability_graph.is_module_degraded("ark.replay"));
        ARK_CHECK(summary.capability_graph.is_module_degraded("ark.modes"));
    }
    if constexpr (ARK_EXT_PRESENTATION) {
        ARK_CHECK(summary.capability_graph.is_module_degraded("ark.live_art"));
    }

    auto& bus = host.loader()->mod_bus();
    ArkModApiExport diag_exp{}, upd_exp{};
    ARK_CHECK(bus.import_native_api(ARK_DIAGNOSTICS_API_MOD_ID, ARK_DIAGNOSTICS_API_NAME,
                                    ARK_DIAGNOSTICS_API_VERSION, &diag_exp));
    ARK_CHECK(bus.import_native_api(ARK_UPDATER_API_MOD_ID, ARK_UPDATER_API_NAME,
                                    ARK_UPDATER_API_VERSION, &upd_exp));
    const auto* diag_api = static_cast<const ArkDiagnosticsAPI*>(diag_exp.api_table);
    const auto* upd_api = static_cast<const ArkUpdaterAPI*>(upd_exp.api_table);
    ARK_CHECK(diag_api && upd_api);

    ArkDiagnosticsStatus dst{};
    ARK_CHECK(diag_api->get_status(&dst));
    ARK_CHECK(dst.safe_mode == 1u);
    ARK_CHECK(dst.previous_crash_detected == 1u);

    ArkUpdaterStatus ust{};
    ARK_CHECK(upd_api->get_status(&ust));
    ARK_CHECK(ust.safe_mode == 1u);

    std::string lua_err;
    ARK_CHECK(host.lua_host()->execute_script("test.ops.safemode", 0, R"LUA(
        assert(type(ark.diagnostics) == "table")
        assert(type(ark.updater) == "table")
        local ds = ark.diagnostics.status()
        assert(ds.safe_mode == true)
        assert(ds.previous_crash_detected == true)
        local us = ark.updater.status()
        assert(us.safe_mode == true)
    )LUA", &lua_err));

    host.shutdown();

    // Even ops extensions respect explicit per-mod CrashGuard quarantine!
    {
        CrashGuard cg_q((root / "cache").generic_string());
        (void)cg_q.record_mod_error("ark.updater", "simulated updater crash", true);
    }
    {
        RuntimeHostConfig cfg2;
        configure_first_party_extensions(cfg2);
        if (!cfg2.open_first_party_extension) {
            cfg2.open_first_party_extension = make_test_first_party_dso_opener();
        }
        cfg2.platform = "host-test";
        cfg2.base_files_dir = root.generic_string();
        cfg2.auto_provision_builtin_manager = false;
        cfg2.image = std::make_unique<DummyBinaryImage>();
        cfg2.hook_backend = std::make_unique<NullHookBackend>();
        cfg2.storage = std::make_unique<TempDirectoryStorage>(root);

        RuntimeHost host2;
        const auto s2 = host2.start(std::move(cfg2));
        ARK_CHECK(s2.error.empty() && host2.is_started());
        ARK_CHECK(s2.capability_graph.is_module_active("ark.diagnostics"));
        ARK_CHECK(s2.capability_graph.is_module_degraded("ark.updater"));
        host2.shutdown();
    }

    fs::remove_all(root, ec);
}

void test_diagnostics_extension_export_and_chunked_upload() {
    using namespace runtime;

    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path root = fs::temp_directory_path() / ("ark-ops-diag-" + std::to_string(stamp));
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);

    std::mutex rx_mu;
    std::string received_payload;
    std::string last_auth_header;
    int upload_chunks = 0;
    bool fail_next_upload = true;

    RuntimeHostConfig cfg;
    configure_first_party_extensions(cfg);
    cfg.open_first_party_extension = make_test_first_party_dso_opener();
    cfg.platform = "host-test";
    cfg.base_files_dir = root.generic_string();
    cfg.auto_provision_builtin_manager = false;
    cfg.image = std::make_unique<DummyBinaryImage>();
    cfg.hook_backend = std::make_unique<NullHookBackend>();
    cfg.storage = std::make_unique<TempDirectoryStorage>(root);
    cfg.http_transport = [&](const std::string& url, const NetRequest& req) -> NetResponse {
        NetResponse resp{};
        if (req.method == "PUT" && url.find("/v1/reports/") != std::string::npos) {
            std::lock_guard lock(rx_mu);
            for (const auto& [k, v] : req.headers) {
                if (k == "Authorization") last_auth_header = v;
            }
            if (fail_next_upload) {
                fail_next_upload = false;
                resp.status = 503;
                resp.body = R"({"error":"temporary unavailable"})";
                return resp;
            }
            ++upload_chunks;
            const auto slash = url.rfind('/');
            const auto qpos = url.find('?', slash);
            const std::string rid = (qpos == std::string::npos)
                                        ? url.substr(slash + 1)
                                        : url.substr(slash + 1, qpos - slash - 1);
            uint64_t total = req.body.size();
            if (qpos != std::string::npos) {
                const auto spos = url.find("size=", qpos);
                if (spos != std::string::npos) {
                    total = std::strtoull(url.c_str() + spos + 5, nullptr, 10);
                }
            }
            received_payload.append(req.body);
            const uint64_t next_off = received_payload.size();
            const bool complete = (next_off >= total);
            resp.status = complete ? 200 : 201;
            resp.body = "{\"id\":\"" + rid + "\",\"next\":" + std::to_string(next_off) +
                        ",\"complete\":" + (complete ? "true" : "false") + "}";
            return resp;
        }
        resp.status = 404;
        return resp;
    };

    RuntimeHost host;
    const auto summary = host.start(std::move(cfg));
    ARK_CHECK(summary.error.empty() && host.is_started());

    // Attach mock platform callbacks for clipboard / share / directory export / platform diagnostics
    std::string clipboard_text;
    std::string shared_file;
    std::string alert_body;
    std::string picked_export_src;
    std::string picked_export_name;
    const fs::path custom_dir = root / "user_chosen_exports";
    const fs::path picked_dir = root / "saf_picked_exports";
    fs::create_directories(picked_dir, ec);
    auto* pb = host.service<PlatformBridgeService>();
    ARK_CHECK(pb != nullptr);
    PlatformBridgeService::JniDispatch disp;
    disp.copy_text_to_clipboard = [&](const std::string& t, std::string&) {
        clipboard_text = t;
        return true;
    };
    disp.share_file = [&](const std::string& p, const std::string&, const std::string&, std::string&) {
        shared_file = p;
        return true;
    };
    disp.show_alert = [&](uint64_t req_id, const std::string&, const std::string& msg, const std::string&) {
        alert_body = msg;
        pb->post_dialog_result(req_id, true, "");
    };
    disp.export_file_to_directory = [&](uint64_t req_id, const std::string& src_path,
                                        const std::string& suggested_name, const std::string&) {
        picked_export_src = src_path;
        picked_export_name = suggested_name;
        const fs::path dst = picked_dir / suggested_name;
        std::error_code copy_ec;
        fs::copy_file(src_path, dst, fs::copy_options::overwrite_existing, copy_ec);
        pb->post_picker_result(req_id, !copy_ec, copy_ec ? "" : dst.generic_string(),
                               copy_ec ? copy_ec.message() : "");
    };
    pb->bind_jni_dispatch(std::move(disp));

    // Record > 140 KiB so the 128 KiB chunked uploader exercises multi-chunk transfer!
    std::string big_payload(140 * 1024, 'A');
    big_payload += "\nTAIL_MARKER_OK\n";

    ArkModApiExport diag_exp{};
    ARK_CHECK(host.loader()->mod_bus().import_native_api(
        ARK_DIAGNOSTICS_API_MOD_ID, ARK_DIAGNOSTICS_API_NAME, ARK_DIAGNOSTICS_API_VERSION, &diag_exp));
    const auto* diag_api = static_cast<const ArkDiagnosticsAPI*>(diag_exp.api_table);
    ARK_CHECK(diag_api != nullptr);

    char err_buf[256]{};
    ARK_CHECK(diag_api->record_section("probe", big_payload.c_str(), err_buf, sizeof(err_buf)));

    // Export logs -> writes atomic file & copies path to clipboard / invokes share
    char exp_path[512]{};
    char notice[512]{};
    ARK_CHECK(diag_api->export_logs(exp_path, sizeof(exp_path), notice, sizeof(notice)));
    ARK_CHECK(fs::is_regular_file(exp_path));
    const std::string exported = read_text_file(exp_path);
    ARK_CHECK(exported.find("TAIL_MARKER_OK") != std::string::npos);
    ARK_CHECK(!clipboard_text.empty() || !shared_file.empty());

    // Custom export directory via C-ABI: explicit dest_dir & persisted set_export_dir/get_export_dir
    ARK_CHECK(ARK_API_HAS_FIELD(diag_api, ArkDiagnosticsAPI, export_logs_to_dir));
    ARK_CHECK(ARK_API_HAS_FIELD(diag_api, ArkDiagnosticsAPI, set_export_dir));
    ARK_CHECK(ARK_API_HAS_FIELD(diag_api, ArkDiagnosticsAPI, get_export_dir));
    char custom_exp_path[512]{};
    ARK_CHECK(diag_api->export_logs_to_dir(custom_dir.generic_string().c_str(),
                                           custom_exp_path, sizeof(custom_exp_path), notice, sizeof(notice)));
    ARK_CHECK(fs::is_regular_file(custom_exp_path));
    ARK_CHECK(fs::path(custom_exp_path).parent_path() == custom_dir);
    ARK_CHECK(read_text_file(custom_exp_path).find("TAIL_MARKER_OK") != std::string::npos);

    ARK_CHECK(diag_api->set_export_dir(custom_dir.generic_string().c_str(), err_buf, sizeof(err_buf)));
    char saved_dir[512]{};
    ARK_CHECK(diag_api->get_export_dir(saved_dir, sizeof(saved_dir)));
    ARK_CHECK(std::string_view(saved_dir) == custom_dir.generic_string());
    char default_via_saved[512]{};
    ARK_CHECK(diag_api->export_logs(default_via_saved, sizeof(default_via_saved), notice, sizeof(notice)));
    ARK_CHECK(fs::is_regular_file(default_via_saved));
    ARK_CHECK(fs::path(default_via_saved).parent_path() == custom_dir);
    ARK_CHECK(diag_api->set_export_dir("", err_buf, sizeof(err_buf)));
    ARK_CHECK(diag_api->get_export_dir(saved_dir, sizeof(saved_dir)));
    ARK_CHECK(saved_dir[0] == '\0');

    // Interactive OS directory picker export via PlatformBridgeAPI::export_file_to_directory + Escape Hatch ZIP export
    const auto eh_res = host.execute_escape_hatch_action(EscapeHatchAction::ExportLogs);
    ARK_CHECK(eh_res.ok && fs::is_regular_file(eh_res.artifact_path));
    bool picker_done = false;
    bool picker_ok = false;
    std::string picker_out;
    const uint64_t exp_req = pb->export_file_to_directory(
        "ark.diagnostics", eh_res.artifact_path, "escape_hatch_logs.zip", "application/zip",
        [&](uint64_t, bool ok, const std::string& exported_loc, const std::string&) {
            picker_done = true;
            picker_ok = ok;
            picker_out = exported_loc;
        });
    ARK_CHECK(exp_req != 0);
    ARK_CHECK(pump_until(host, [&]() { return picker_done; }));
    ARK_CHECK(picker_ok && fs::is_regular_file(picker_out));
    ARK_CHECK(fs::path(picker_out).parent_path() == picked_dir);
    ARK_CHECK(fs::path(picker_out).filename() == "escape_hatch_logs.zip");

    // Lua ark.diagnostics.export_logs_to_picked_dir() triggers OS picker & updates last_export_path
    auto* sh = host.lua_host();
    ARK_CHECK(sh != nullptr);
    sh->set_mod_capabilities("diag_tester", ARK_CAP_PLATFORM_UI);
    std::string lua_err;
    ARK_CHECK(sh->execute_script(
        "diag_tester", 0,
        "local ok, note = ark.diagnostics.export_logs_to_picked_dir()\n"
        "assert(ok == true and type(note) == 'string')\n",
        &lua_err));
    ARK_CHECK(pump_until(host, [&]() {
        ArkDiagnosticsStatus st{};
        return diag_api->get_status(&st) &&
               std::string_view(st.last_export_path).find("saf_picked_exports") != std::string_view::npos;
    }));
    ARK_CHECK(alert_body.find("saf_picked_exports") != std::string::npos);

    // Official *.lowiro.com and non-HTTPS remote URLs must be rejected
    ARK_CHECK(!diag_api->configure_uploader("https://webapi.lowiro.com/diag", "tok", true, err_buf, sizeof(err_buf)));
    ARK_CHECK(!diag_api->configure_uploader("http://evil.example.org/diag", "tok", true, err_buf, sizeof(err_buf)));

    // Valid HTTPS receiver configuration + queue report + retry after initial 503 -> 2 chunks -> complete
    ARK_CHECK(diag_api->configure_uploader("https://diag.community.example", "secret-token-42", true,
                                           err_buf, sizeof(err_buf)));
    char report_id[64]{};
    ARK_CHECK(diag_api->queue_crash_report("unit_test_crash", report_id, sizeof(report_id),
                                           err_buf, sizeof(err_buf)));
    ARK_CHECK(std::strlen(report_id) == 32u);
    ARK_CHECK(diag_api->trigger_upload_now(err_buf, sizeof(err_buf)));

    // First attempt hits 503, then trigger_upload_now retries and completes across >= 2 chunks
    ARK_CHECK(pump_until(host, [&]() {
        ArkDiagnosticsStatus st{};
        return diag_api->get_status(&st) && st.upload_in_flight == 0 && st.pending_count == 1 &&
               std::string_view(st.upload_state).find("503") != std::string_view::npos;
    }));
    ARK_CHECK(diag_api->trigger_upload_now(err_buf, sizeof(err_buf)));
    ARK_CHECK(pump_until(host, [&]() {
        ArkDiagnosticsStatus st{};
        return diag_api->get_status(&st) && st.pending_count == 0 && st.upload_in_flight == 0;
    }));

    {
        std::lock_guard lock(rx_mu);
        ARK_CHECK(upload_chunks >= 2);
        ARK_CHECK(last_auth_header == "Bearer secret-token-42");
        ARK_CHECK(received_payload.find("TAIL_MARKER_OK") != std::string::npos);
    }

    host.shutdown();
    fs::remove_all(root, ec);
}

void test_updater_extension_ed25519_and_repackage_flow() {
    using namespace runtime;

    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path root = fs::temp_directory_path() / ("ark-ops-upd-" + std::to_string(stamp));
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);

    // Deterministic test Ed25519 keypair
    uint8_t seed[32]{};
    for (uint8_t i = 0; i < 32; ++i) seed[i] = static_cast<uint8_t>(0x31u + i);
    uint8_t pub[32]{};
    core::crypto::ed25519_public_key(pub, seed);
    const std::string pub_hex = core::crypto::hex_encode(pub, sizeof(pub));

    auto sign_manifest = [&](const std::string& raw_json) -> std::string {
        const std::string msg = "ARK-RELEASE-MANIFEST-V1\n" + raw_json;
        uint8_t sig[64]{};
        core::crypto::ed25519_sign(sig, reinterpret_cast<const uint8_t*>(msg.data()), msg.size(), seed);
        return core::crypto::hex_encode(sig, sizeof(sig));
    };

    std::string fake_so_bytes = "\x7f" "ELF-fake-arkloader-v9.9.9";
    fake_so_bytes.resize((16u << 20) + 1, '\0');
    const std::string fake_so_sha = core::crypto::sha256_hex(fake_so_bytes.data(), fake_so_bytes.size());

    const std::string good_manifest =
        "{\n"
        "  \"manifest_schema\": 1,\n"
        "  \"channel\": \"stable\",\n"
        "  \"version\": \"9.9.9\",\n"
        "  \"version_code\": 90909,\n"
        "  \"requires_static_bridge_version\": 0,\n"
        "  \"notes\": \"Community update\",\n"
        "  \"artifacts\": [\n"
        "    {\n"
        "      \"id\": \"android.libarkloader\",\n"
        "      \"platform\": \"android\",\n"
        "      \"arch\": \"arm64-v8a\",\n"
        "      \"layer\": \"native_apk\",\n"
        "      \"target_path\": \"lib/arm64-v8a/libarkloader.so\",\n"
        "      \"url\": \"https://releases.community.example/v9.9.9/libarkloader.so\",\n"
        "      \"sha256\": \"" + fake_so_sha + "\",\n"
        "      \"size\": " + std::to_string(fake_so_bytes.size()) + ",\n"
        "      \"align\": 16384\n"
        "    }\n"
        "  ]\n"
        "}\n";
    const std::string good_sig = sign_manifest(good_manifest);

    const std::string old_manifest =
        "{\n"
        "  \"manifest_schema\": 1,\n"
        "  \"channel\": \"stable\",\n"
        "  \"version\": \"0.1.0\",\n"
        "  \"version_code\": 100,\n"
        "  \"artifacts\": []\n"
        "}\n";
    const std::string old_sig = sign_manifest(old_manifest);

    RuntimeHostConfig cfg;
    configure_first_party_extensions(cfg);
    cfg.open_first_party_extension = make_test_first_party_dso_opener();
    cfg.platform = "host-test";
    cfg.base_files_dir = root.generic_string();
    cfg.auto_provision_builtin_manager = false;
    cfg.image = std::make_unique<DummyBinaryImage>();
    cfg.hook_backend = std::make_unique<NullHookBackend>();
    cfg.storage = std::make_unique<TempDirectoryStorage>(root);
    cfg.http_transport = [&](const std::string& url, const NetRequest& request) -> NetResponse {
        NetResponse resp{};
        if (url.ends_with("/release-manifest.json")) {
            resp.status = 200;
            resp.body = good_manifest;
        } else if (url.ends_with("/release-manifest.json.sig")) {
            resp.status = 200;
            resp.body = good_sig + "\n";
        } else if (url.ends_with("/libarkloader.so")) {
            resp.status = 200;
            // Simulate an older transport that needs an explicit cap for this artifact.
            if (request.max_body_bytes < fake_so_bytes.size()) {
                resp.error = "HTTP download exceeds size limit";
            } else {
                resp.body = fake_so_bytes;
            }
        } else {
            resp.status = 404;
        }
        return resp;
    };

    RuntimeHost host;
    const auto summary = host.start(std::move(cfg));
    ARK_CHECK(summary.error.empty() && host.is_started());

    // Mock Android host app info & repackager callback on PlatformBridgeService
    std::string captured_repack_spec;
    auto* pb = host.service<PlatformBridgeService>();
    ARK_CHECK(pb != nullptr);
    PlatformBridgeService::JniDispatch disp;
    disp.get_host_app_info = [](ArkHostAppInfo& info) {
        auto cp = [](char* d, size_t cap, std::string_view s) {
            const size_t n = std::min(s.size(), cap - 1);
            std::memcpy(d, s.data(), n);
            d[n] = '\0';
        };
        cp(info.platform, sizeof(info.platform), "android");
        cp(info.arch, sizeof(info.arch), "arm64-v8a");
        cp(info.package_id, sizeof(info.package_id), "gem.arc.aml");
        cp(info.source_path, sizeof(info.source_path), "/data/app/base.apk");
        info.can_request_package_installs = 1;
        return true;
    };
    disp.repackage_and_install_update = [&](uint64_t req_id, const std::string& spec_json) {
        captured_repack_spec = spec_json;
        pb->post_update_progress(req_id, 50, "Repacking APK");
        pb->post_update_result(req_id, true, (root / "out.apk").generic_string(), "Installer launched");
    };
    pb->bind_jni_dispatch(std::move(disp));

    // Re-query host app info by reloading updater or verifying via C-ABI directly
    // Note: Updater caches host_info_ at initialize(); let's check both C-ABI guardrails AND a fresh host start
    ArkModApiExport upd_exp{};
    ARK_CHECK(host.loader()->mod_bus().import_native_api(
        ARK_UPDATER_API_MOD_ID, ARK_UPDATER_API_NAME, ARK_UPDATER_API_VERSION, &upd_exp));
    const auto* upd_api = static_cast<const ArkUpdaterAPI*>(upd_exp.api_table);
    ARK_CHECK(upd_api != nullptr);

    char err_buf[256]{};
    // 1. Official *.lowiro.com URL and malformed Ed25519 pubkey must be rejected
    ARK_CHECK(!upd_api->configure("https://webapi.lowiro.com/release-manifest.json", pub_hex.c_str(), "", "share",
                                  err_buf, sizeof(err_buf)));
    ARK_CHECK(!upd_api->configure("https://releases.community.example/release-manifest.json", "not-hex", "", "share",
                                  err_buf, sizeof(err_buf)));

    // 2. Valid configuration succeeds
    ARK_CHECK(upd_api->configure("https://releases.community.example/release-manifest.json", pub_hex.c_str(), "", "share",
                                 err_buf, sizeof(err_buf)));

    // 3. Tampered manifest fails Ed25519 verification (fail-closed)
    std::string tampered = good_manifest;
    tampered.replace(tampered.find("9.9.9"), 5, "9.9.8");
    ARK_CHECK(!upd_api->verify_manifest_blob(tampered.data(), tampered.size(), good_sig.c_str(),
                                             err_buf, sizeof(err_buf)));

    // 4. Anti-downgrade guard blocks older version_code when allow_downgrade == false
    ARK_CHECK(upd_api->verify_manifest_blob(old_manifest.data(), old_manifest.size(), old_sig.c_str(),
                                            err_buf, sizeof(err_buf)));
    ARK_CHECK(!upd_api->apply_update(false, err_buf, sizeof(err_buf)));
    ARK_CHECK(std::string_view(err_buf).find("downgrade") != std::string_view::npos);

    // 5. Async check_for_updates fetches manifest + .sig over NetService and verifies Ed25519
    ARK_CHECK(upd_api->check_for_updates(err_buf, sizeof(err_buf)));
    ARK_CHECK(pump_until(host, [&]() {
        ArkUpdaterStatus st{};
        return upd_api->get_status(&st) && st.busy == 0 && st.update_available == 1u;
    }));

    // Stage a platform="any" native_apk artifact via signed manifest so it matches host!
    const std::string any_manifest =
        "{\n"
        "  \"manifest_schema\": 1,\n"
        "  \"channel\": \"stable\",\n"
        "  \"version\": \"9.9.9\",\n"
        "  \"version_code\": 90909,\n"
        "  \"artifacts\": [\n"
        "    {\n"
        "      \"id\": \"any.libarkloader\",\n"
        "      \"platform\": \"any\",\n"
        "      \"arch\": \"any\",\n"
        "      \"layer\": \"native_apk\",\n"
        "      \"target_path\": \"lib/arm64-v8a/libarkloader.so\",\n"
        "      \"url\": \"https://releases.community.example/v9.9.9/libarkloader.so\",\n"
        "      \"sha256\": \"" + fake_so_sha + "\",\n"
        "      \"size\": " + std::to_string(fake_so_bytes.size()) + ",\n"
        "      \"align\": 16384\n"
        "    }\n"
        "  ]\n"
        "}\n";
    const std::string any_sig = sign_manifest(any_manifest);
    ARK_CHECK(upd_api->verify_manifest_blob(any_manifest.data(), any_manifest.size(), any_sig.c_str(),
                                            err_buf, sizeof(err_buf)));
    ArkUpdaterStatus ust{};
    ARK_CHECK(upd_api->get_status(&ust));
    ARK_CHECK(ust.update_available == 1u);
    ARK_CHECK(ust.requires_native_repack == 1u);
    ARK_CHECK(ust.available_version_code == 90909u);

    // 6. apply_update downloads verified artifact, checks SHA-256, and dispatches repackage_and_install_update
    ARK_CHECK(upd_api->apply_update(false, err_buf, sizeof(err_buf)));
    // Hashing and staging the >16 MiB fixture can outlast a normal callback
    // under sanitizers. Stop on either terminal state, including an error.
    constexpr int kStagingTimeoutMs = 15000;
    const bool finished = pump_until(host, [&]() {
        return upd_api->get_status(&ust) && !ust.busy;
    }, kStagingTimeoutMs);
    if (!finished || std::string_view(ust.state) != "completed") {
        std::cerr << (finished ? "Update failed" : "Update timed out")
                  << " (" << ust.state << ", " << ust.progress_percent << "%) " << ust.last_message << '\n';
    }
    ARK_CHECK(finished && std::string_view(ust.state) == "completed");
    ARK_CHECK(captured_repack_spec.find("lib/arm64-v8a/libarkloader.so") != std::string::npos);
    ARK_CHECK(captured_repack_spec.find("16384") != std::string::npos);

    auto oversized_manifest = any_manifest;
    const auto size_field = std::string("\"size\": ") + std::to_string(fake_so_bytes.size());
    oversized_manifest.replace(oversized_manifest.find(size_field), size_field.size(),
                               "\"size\": " + std::to_string((128u << 20) + 1));
    const auto oversized_sig = sign_manifest(oversized_manifest);
    ARK_CHECK(!upd_api->verify_manifest_blob(oversized_manifest.data(), oversized_manifest.size(), oversized_sig.c_str(),
                                             err_buf, sizeof(err_buf)));
    ARK_CHECK(std::string_view(err_buf).find("download size limit") != std::string_view::npos);

    host.shutdown();
    fs::remove_all(root, ec);
}

void test_ios_ipa_repackager_and_macho_sig_strip() {
    using namespace runtime::data;

    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path root = fs::temp_directory_path() / ("ark-ios-repack-" + std::to_string(stamp));
    std::error_code ec;
    fs::remove_all(root, ec);

    // 1. Unit-test strip_macho_code_signature & macho_has_static_bridge
    auto macho = build_synthetic_arm64_macho(/*with_code_sig=*/true, /*with_ark_data=*/true);
    ARK_CHECK(macho_has_static_bridge(macho.data(), macho.size()));
    const size_t orig_size = macho.size();
    std::string err;
    ARK_CHECK(strip_macho_code_signature(macho, &err));
    ARK_CHECK(macho.size() == orig_size - 0x100u);
    // Second strip is a safe no-op
    ARK_CHECK(strip_macho_code_signature(macho, &err));
    ARK_CHECK(macho.size() == orig_size - 0x100u);

    // 2. Full .app bundle -> unsigned .ipa streaming repackage
    const fs::path app_dir = root / "Arc-mobile.app";
    const auto signed_exe = build_synthetic_arm64_macho(/*with_code_sig=*/true, /*with_ark_data=*/false);
    write_bytes_file(app_dir / "Arc-mobile", signed_exe.data(), signed_exe.size());
    const std::string orig_plist = "<plist><dict><key>CFBundleIdentifier</key><string>moe.aml.arc.TEAMID</string></dict></plist>";
    write_bytes_file(app_dir / "Info.plist", orig_plist.data(), orig_plist.size());
    const std::string stale_sig = "stale-code-resources";
    write_bytes_file(app_dir / "_CodeSignature" / "CodeResources", stale_sig.data(), stale_sig.size());
    const std::string old_loader = "OLD-LOADER-DYLIB";
    write_bytes_file(app_dir / "Frameworks" / "libarkloader.dylib", old_loader.data(), old_loader.size());
    const std::string asset_bytes = "chart-asset-payload";
    write_bytes_file(app_dir / "songs" / "test" / "0.aff", asset_bytes.data(), asset_bytes.size());

    const fs::path new_loader_file = root / "new_libarkloader.dylib";
    const fs::path new_upd_file = root / "new_libark_updater_ext.dylib";
    const std::string new_loader = "NEW-LOADER-DYLIB-V2";
    const std::string new_upd = "NEW-UPDATER-EXT-DYLIB-V2";
    write_bytes_file(new_loader_file, new_loader.data(), new_loader.size());
    write_bytes_file(new_upd_file, new_upd.data(), new_upd.size());

    const std::string normalized_plist = "<plist><dict><key>CFBundleIdentifier</key><string>moe.aml.arc</string></dict></plist>";
    IosIpaRepackageRequest req;
    req.bundle_dir = app_dir.generic_string();
    req.app_dir_name = "Arc-mobile.app";
    req.executable_name = "Arc-mobile";
    req.output_ipa_path = (root / "ArkModLoader-Update.ipa").generic_string();
    req.replacements["Frameworks/libarkloader.dylib"] = new_loader_file.generic_string();
    req.replacements["Frameworks/libark_updater_ext.dylib"] = new_upd_file.generic_string();
    req.info_plist_override.assign(normalized_plist.begin(), normalized_plist.end());
    req.strip_code_signature = true;

    uint32_t last_pct = 0;
    const auto res = repackage_ios_app_bundle_to_ipa(req, [&](uint32_t pct, const std::string&) {
        ARK_CHECK(pct >= last_pct);
        last_pct = pct;
    });
    ARK_CHECK(res.ok);
    ARK_CHECK(res.files_replaced == 2u);
    ARK_CHECK(res.entries_stripped >= 1u);
    ARK_CHECK(fs::is_regular_file(req.output_ipa_path));

    // Inspect resulting .ipa ZIP using miniz
    const std::string ipa_bytes = read_text_file(req.output_ipa_path);
    mz_zip_archive zip{};
    ARK_CHECK(mz_zip_reader_init_mem(&zip, ipa_bytes.data(), ipa_bytes.size(), 0) == MZ_TRUE);

    auto read_entry = [&](const char* name, mz_zip_archive_file_stat* out_st = nullptr) -> std::string {
        const int idx = mz_zip_reader_locate_file(&zip, name, nullptr, 0);
        if (idx < 0) throw std::runtime_error(std::string("Missing ZIP entry: ") + name);
        mz_zip_archive_file_stat st{};
        if (mz_zip_reader_file_stat(&zip, static_cast<mz_uint>(idx), &st) != MZ_TRUE) {
            throw std::runtime_error(std::string("mz_zip_reader_file_stat failed: ") + name);
        }
        if (out_st) *out_st = st;
        size_t sz = 0;
        void* buf = mz_zip_reader_extract_to_heap(&zip, static_cast<mz_uint>(idx), &sz, 0);
        if (!buf) throw std::runtime_error(std::string("mz_zip_reader_extract_to_heap failed: ") + name);
        std::string s(static_cast<const char*>(buf), sz);
        mz_free(buf);
        return s;
    };

    // _CodeSignature must be stripped
    ARK_CHECK(mz_zip_reader_locate_file(&zip, "Payload/Arc-mobile.app/_CodeSignature/CodeResources", nullptr, 0) < 0);

    // Main executable must have signature stripped AND UNIX 0100755 permissions preserved
    mz_zip_archive_file_stat exe_st{};
    const std::string out_exe = read_entry("Payload/Arc-mobile.app/Arc-mobile", &exe_st);
    ARK_CHECK(out_exe.size() == signed_exe.size() - 0x100u);
    ARK_CHECK(((exe_st.m_external_attr >> 16) & 0xFFFFu) == 0100755u);

    // Replaced & newly added Frameworks/*.dylib must match exact payload bytes
    ARK_CHECK(read_entry("Payload/Arc-mobile.app/Frameworks/libarkloader.dylib") == new_loader);
    ARK_CHECK(read_entry("Payload/Arc-mobile.app/Frameworks/libark_updater_ext.dylib") == new_upd);
    ARK_CHECK(read_entry("Payload/Arc-mobile.app/Info.plist") == normalized_plist);
    ARK_CHECK(read_entry("Payload/Arc-mobile.app/songs/test/0.aff") == asset_bytes);

    mz_zip_reader_end(&zip);
    fs::remove_all(root, ec);
}

void test_runtime_unaffected_without_ops_extensions() {
    using namespace runtime;

    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path root = fs::temp_directory_path() / ("ark-ops-absent-" + std::to_string(stamp));
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);

    // 1. Even when configured with all first-party extensions, if libark_diagnostics_ext and
    //    libark_updater_ext are NOT packaged/installed, RuntimeHost and all other modules &
    //    extensions must boot and run 100% cleanly without error.
    auto real_opener = make_test_first_party_dso_opener();
    RuntimeHostConfig cfg;
    configure_first_party_extensions(cfg);
    cfg.open_first_party_extension = [&](const core::ModManifest& mf,
                                         LoadedFirstPartyExtension& out,
                                         std::string& err) -> bool {
        if (mf.extension_group == "ops") {
            err = "optional ops extension not packaged";
            return false;
        }
        return real_opener(mf, out, err);
    };
    cfg.platform = "host-test";
    cfg.base_files_dir = root.generic_string();
    cfg.auto_provision_builtin_manager = false;
    cfg.image = std::make_unique<DummyBinaryImage>();
    cfg.hook_backend = std::make_unique<NullHookBackend>();
    cfg.storage = std::make_unique<TempDirectoryStorage>(root);

    RuntimeHost host;
    const auto summary = host.start(std::move(cfg));
    ARK_CHECK(summary.error.empty() && host.is_started());
    ARK_CHECK(!summary.safe_mode);
    ARK_CHECK(summary.capability_graph.is_module_degraded("ark.diagnostics"));
    ARK_CHECK(summary.capability_graph.is_module_degraded("ark.updater"));

    // All non-ops kernel modules & extensions stay fully active!
    ARK_CHECK(summary.capability_graph.is_module_active("gameplay"));
    ARK_CHECK(summary.capability_graph.is_module_active("net"));
    ARK_CHECK(summary.capability_graph.is_module_active("platform_bridge"));
    if constexpr (ARK_EXT_PRESENTATION) {
        ARK_CHECK(summary.capability_graph.is_module_active("ark.live_art"));
        ARK_CHECK(summary.capability_graph.is_module_active("ark.story"));
    }
    if constexpr (ARK_EXT_PLAY) {
        ARK_CHECK(summary.capability_graph.is_module_active("ark.modes"));
        ARK_CHECK(summary.capability_graph.is_module_active("ark.replay"));
    }

    auto& bus = host.loader()->mod_bus();
    ArkModApiExport exp{};
    ARK_CHECK(!bus.import_native_api(ARK_DIAGNOSTICS_API_MOD_ID, ARK_DIAGNOSTICS_API_NAME, 0, &exp));
    ARK_CHECK(!bus.import_native_api(ARK_UPDATER_API_MOD_ID, ARK_UPDATER_API_NAME, 0, &exp));

    std::string lua_err;
    ARK_CHECK(host.lua_host()->execute_script("test.ops.absent", 0, R"LUA(
        assert(ark.diagnostics == nil)
        assert(ark.updater == nil)
        assert(type(ark.net) == "table")
        assert(type(ark.platform) == "table")
        assert(type(ark.ui.tree) == "table")
    )LUA", &lua_err));

    host.shutdown();
    fs::remove_all(root, ec);
}

void test_emulator_test_mod_boot_suites_pass_on_host() {
    using namespace runtime;

    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path root = fs::temp_directory_path() / ("ark-emu-mod-host-" + std::to_string(stamp));
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "mods", ec);

    const fs::path src_mod = fs::path(__FILE__).parent_path() / "fixtures" / "sdk_310_emulator_test_mod";
    ARK_CHECK(fs::is_regular_file(src_mod / "mod.json") && fs::is_regular_file(src_mod / "main.lua"));
    const fs::path dst_mod = root / "mods" / "ark.sdk_310_emulator_test";
    fs::copy(src_mod, dst_mod, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
    ARK_CHECK(!ec);

    // Enable the automated emulator test mod and grant its file_import (1<<13 = 8192) consent
    {
        std::ofstream st(root / "mods_state.dat", std::ios::binary | std::ios::trunc);
        st << "ark.sdk_310_emulator_test=1\n";
        st << "consent:ark.sdk_310_emulator_test=8192\n";
    }

    RuntimeHostConfig cfg;
    configure_first_party_extensions(cfg);
    cfg.open_first_party_extension = make_test_first_party_dso_opener();
    cfg.platform = "host-test";
    cfg.base_files_dir = root.generic_string();
    cfg.auto_provision_builtin_manager = false;
    cfg.image = std::make_unique<DummyBinaryImage>();
    cfg.hook_backend = std::make_unique<NullHookBackend>();
    cfg.storage = std::make_unique<TempDirectoryStorage>(root);

    RuntimeHost host;
    const auto summary = host.start(std::move(cfg));
    ARK_CHECK(summary.error.empty() && host.is_started());

    const fs::path report_file =
        root / "mod_data" / "ark.sdk_310_emulator_test" / "files" / "last_emulator_report.json";
    if (!fs::is_regular_file(report_file)) {
        std::cerr << "[test_emulator_test_mod_boot_suites_pass_on_host] missing report_file; discovered="
                  << summary.reload.discovered << " loaded=" << summary.reload.loaded
                  << " quarantined=" << summary.reload.quarantined << "\n";
    }
    ARK_CHECK(fs::is_regular_file(report_file));
    const std::string raw = read_text_file(report_file);
    auto parsed = core::json::parse(raw);
    ARK_CHECK(parsed && parsed->is_obj());
    const auto* totals = parsed->find("totals");
    ARK_CHECK(totals && totals->is_obj());
    const int passed = static_cast<int>(totals->find("passed") ? totals->find("passed")->as_num(0) : 0);
    const int failed = static_cast<int>(totals->find("failed") ? totals->find("failed")->as_num(0) : -1);
    if (failed != 0) {
        std::cerr << "[test_emulator_test_mod_boot_suites_pass_on_host] report=" << raw << "\n";
    }
    ARK_CHECK(failed == 0);
    ARK_CHECK(passed >= 8);

    host.shutdown();
    fs::remove_all(root, ec);
}

ARK_REGISTER_TEST(ops_extensions, test_emulator_test_mod_boot_suites_pass_on_host);
ARK_REGISTER_TEST(ops_extensions, test_runtime_unaffected_without_ops_extensions);
ARK_REGISTER_TEST(ops_extensions, test_ops_extensions_survive_safe_mode);
ARK_REGISTER_TEST(ops_extensions, test_diagnostics_extension_export_and_chunked_upload);
ARK_REGISTER_TEST(ops_extensions, test_updater_extension_ed25519_and_repackage_flow);
ARK_REGISTER_TEST(ops_extensions, test_ios_ipa_repackager_and_macho_sig_strip);

} // namespace ark::tests
