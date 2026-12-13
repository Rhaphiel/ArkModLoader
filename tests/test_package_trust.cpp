#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "anomaly_service/anomaly_service.hpp"
#include "anomaly_service/specialscene_manifest.hpp"
#include "ark/core/arm64_trampoline.hpp"
#include "ark/core/binding_profile.hpp"
#include "ark/core/crash_breadcrumb.hpp"
#include "ark/core/crc32.hpp"
#include "ark/core/crypto.hpp"
#include "ark/core/ios_debug_mode.hpp"
#include "ark/core/json.hpp"
#include "ark/core/loader.hpp"
#include "ark/core/native_hook_registry.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "ark/core/signature_resolver.hpp"
#include "ark/core/trampoline_slot_pool.hpp"
#include "ark/core/vfs.hpp"
#include "ark_abi_assertions.h"
#include "ark_api.h"
#include "ark_gameplay_api.h"
#include "ark_input_pipeline_api.h"
#include "ark_live_art_api.h"
#include "ark_modes_api.h"
#include "ark_partner_api.h"
#include "ark_replay_api.h"
#include "ark_runtime_services_api.h"
#include "ark_story_vn_api.h"
#include "ark_ui_tree_api.h"
#include "audio_service/audio_port.hpp"
#include "audio_service/fmod_audio_service.hpp"
#include "chart_pipeline/chart_compilation_service.hpp"
#include "chart_service/aff_document.hpp"
#include "chart_service/catalog_port.hpp"
#include "chart_service/live_catalog_service.hpp"
#include "cocos312/game_string.hpp"
#include "cocos312/node_abi.hpp"
#include "data/amod_package.hpp"
#include "data/atomic_document_store.hpp"
#include "data/private_native_dcl.hpp"
#include "data/zip_archive.hpp"
#include "extensions/first_party_extensions.hpp"
#include "game/platform_bindings.hpp"
#include "game/resolved_bindings.hpp"
#include "game/targets.hpp"
#include "game/views.hpp"
#include "game/views/gameplay_views.hpp"
#include "gameplay_service/gameplay_context.hpp"
#include "gameplay_service/gameplay_events.hpp"
#include "gameplay_service/gameplay_port.hpp"
#include "gameplay_service/gameplay_telemetry.hpp"
#include "graphics_service/graphics_media_service.hpp"
#include "history_service/history_service.hpp"
#include "host/gameplay_probe.hpp"
#include "host/kernel_modules.hpp"
#include "host/main_thread_dispatcher.hpp"
#include "host/module_manifests.generated.hpp"
#include "host/module_registry.hpp"
#include "host/runtime_host.hpp"
#include "host/scene_events.hpp"
#include "host/script_engine.hpp"
#include "host/service_locator.hpp"
#include "host/typed_event_bus.hpp"
#include "host/vfs_cache_port.hpp"
#include "i18n_theme_service/i18n_theme_service.hpp"
#include "input_pipeline/advanced_input_service.hpp"
#include "ipc_service/ipc_bridge_service.hpp"
#include "ipc_service/ipc_jsonrpc.hpp"
#include "lifecycle/director_tick_service.hpp"
#include "miniz.h"
#include "mod_discovery/hot_reload_manager.hpp"
#include "mod_discovery/mod_scanner.hpp"
#include "net_service/net_service.hpp"
#include "platform_bridge/platform_bridge_service.hpp"
#include "registry_service/registry_port.hpp"
#include "registry_service/registry_service.hpp"
#include "safety_service/crash_guard.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "script_host/bindings/lua_bindings.hpp"
#include "script_host/lua_script_host.hpp"
#include "song_select_service/song_select_port.hpp"
#include "storage_service/mod_storage_service.hpp"
#include "storage_service/settings_registry.hpp"
#include "support/test_assert.hpp"
#include "support/test_dso.hpp"
#include "support/test_elf.hpp"
#include "support/test_files.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_lua_host.hpp"
#include "support/test_nodes.hpp"
#include "support/test_runtime_config.hpp"
#include "ui_service/cocos_bridge.hpp"
#include "ui_service/native_menu_service.hpp"
#include "ui_service/scene_lifecycle_port.hpp"
#include "ui_service/scene_lifecycle_service.hpp"
#include "ui_service/touch_router_service.hpp"
#include "ui_service/tween_engine.hpp"
#include "ui_service/ui_bridge_port.hpp"
#include "vfs_service/vfs_hook_service.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#ifdef far
#undef far
#endif
#ifdef near
#undef near
#endif
#else
#include <sys/stat.h>
#endif

namespace ark::tests {

namespace {

namespace fs = std::filesystem;

bool write_stored_zip_archive(const fs::path& out_path,
                              const std::vector<std::pair<std::string, std::string>>& entries) {
    auto push_u16 = [](std::string& b, uint16_t v) {
        b.push_back(static_cast<char>(v & 0xFFu));
        b.push_back(static_cast<char>((v >> 8) & 0xFFu));
    };
    auto push_u32 = [](std::string& b, uint32_t v) {
        b.push_back(static_cast<char>(v & 0xFFu));
        b.push_back(static_cast<char>((v >> 8) & 0xFFu));
        b.push_back(static_cast<char>((v >> 16) & 0xFFu));
        b.push_back(static_cast<char>((v >> 24) & 0xFFu));
    };
    std::string body;
    std::string cd;
    for (const auto& [name, content] : entries) {
        const uint32_t off = static_cast<uint32_t>(body.size());
        const uint32_t crc = core::crc32_compute(
            reinterpret_cast<const uint8_t*>(content.data()), content.size());
        const uint32_t sz = static_cast<uint32_t>(content.size());
        const uint16_t nlen = static_cast<uint16_t>(name.size());
        push_u32(body, 0x04034b50u); push_u16(body, 20u); push_u16(body, 0u); push_u16(body, 0u);
        push_u16(body, 0u); push_u16(body, 0u); push_u32(body, crc); push_u32(body, sz);
        push_u32(body, sz); push_u16(body, nlen); push_u16(body, 0u);
        body.append(name); body.append(content);
        push_u32(cd, 0x02014b50u); push_u16(cd, 20u); push_u16(cd, 20u); push_u16(cd, 0u);
        push_u16(cd, 0u); push_u16(cd, 0u); push_u16(cd, 0u); push_u32(cd, crc);
        push_u32(cd, sz); push_u32(cd, sz); push_u16(cd, nlen); push_u16(cd, 0u);
        push_u16(cd, 0u); push_u16(cd, 0u); push_u16(cd, 0u); push_u32(cd, 0u); push_u32(cd, off);
        cd.append(name);
    }
    const uint32_t cd_off = static_cast<uint32_t>(body.size());
    const uint32_t cd_sz = static_cast<uint32_t>(cd.size());
    body.append(cd);
    push_u32(body, 0x06054b50u); push_u16(body, 0u); push_u16(body, 0u);
    push_u16(body, static_cast<uint16_t>(entries.size()));
    push_u16(body, static_cast<uint16_t>(entries.size()));
    push_u32(body, cd_sz); push_u32(body, cd_off); push_u16(body, 0u);
    std::ofstream ofs(out_path, std::ios::binary | std::ios::trunc);
    if (!ofs) return false;
    ofs.write(body.data(), static_cast<std::streamsize>(body.size()));
    return ofs.good();
}

struct Ed25519TestVec {
    const char* seed_hex;
    const char* pub_hex;
    const char* msg_hex;
    const char* sig_hex;
};

constexpr Ed25519TestVec kRfc8032Vectors[3] = {
    {
        "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",
        "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a",
        "",
        "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
        "5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b"
    },
    {
        "4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb",
        "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c",
        "72",
        "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da"
        "085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00"
    },
    {
        "c5aa8df43f9f837bedb7442f31dcb7b166d38535076f094b85ce3a2e0b4458f7",
        "fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025",
        "af82",
        "6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac"
        "18ff9b538d16f290ae67f760984dc6594a7c15e9716ed28dc027beceea1ec40a"
    },
};

bool build_signed_mod_amod(const fs::path& out_path,
                           const std::string& id,
                           const std::string& version,
                           const std::string& loader_api,
                           const std::string& key_id,
                           const std::string& publisher,
                           const uint8_t seed[32],
                           const std::vector<std::pair<std::string, std::string>>& payload_files,
                           const std::vector<std::string>& perms,
                           const std::string& tamper_file = {}) {
    using namespace ark::core;
    using namespace ark::core::crypto;
    using namespace ark::runtime::data;
    uint8_t pk[32]{};
    ed25519_public_key(pk, seed);
    const std::string pub_hex = hex_encode(pk, sizeof(pk));

    json::JsonObject files_obj;
    for (const auto& [rel, content] : payload_files) {
        json::JsonObject fi;
        fi.emplace_back("size", json::JsonVal{static_cast<double>(content.size())});
        fi.emplace_back("sha256", json::JsonVal{sha256_hex(content.data(), content.size())});
        files_obj.emplace_back(rel, json::JsonVal{std::move(fi)});
    }
    json::JsonArray perms_arr;
    for (const auto& p : perms) perms_arr.emplace_back(json::JsonVal{p});

    json::JsonObject pkg_obj;
    pkg_obj.emplace_back("amod_schema", json::JsonVal{1.0});
    pkg_obj.emplace_back("id", json::JsonVal{id});
    pkg_obj.emplace_back("name", json::JsonVal{id});
    pkg_obj.emplace_back("version", json::JsonVal{version});
    pkg_obj.emplace_back("loader_api", json::JsonVal{loader_api});
    pkg_obj.emplace_back("publisher", json::JsonVal{publisher});
    pkg_obj.emplace_back("key_id", json::JsonVal{key_id});
    pkg_obj.emplace_back("permissions", json::JsonVal{std::move(perms_arr)});
    pkg_obj.emplace_back("files", json::JsonVal{std::move(files_obj)});
    const std::string pkg_raw = json::serialize(json::JsonVal{std::move(pkg_obj)});

    std::string sign_msg;
    sign_msg.append(AmodPackageVerifier::kSignatureDomainPrefix);
    sign_msg.append(pkg_raw);
    uint8_t sig[64]{};
    ed25519_sign(sig, reinterpret_cast<const uint8_t*>(sign_msg.data()), sign_msg.size(), seed);

    json::JsonObject sig_obj;
    sig_obj.emplace_back("algorithm", json::JsonVal{std::string("ed25519")});
    sig_obj.emplace_back("key_id", json::JsonVal{key_id});
    sig_obj.emplace_back("public_key", json::JsonVal{pub_hex});
    sig_obj.emplace_back("package_sha256", json::JsonVal{sha256_hex(pkg_raw.data(), pkg_raw.size())});
    sig_obj.emplace_back("signature", json::JsonVal{hex_encode(sig, sizeof(sig))});
    const std::string sig_raw = json::serialize(json::JsonVal{std::move(sig_obj)});

    auto all_entries = payload_files;
    if (!tamper_file.empty()) {
        for (auto& [rel, content] : all_entries) {
            if (rel == tamper_file) content += "/*tamper*/";
        }
    }
    all_entries.emplace_back("AMOD-META/package.json", pkg_raw);
    all_entries.emplace_back("AMOD-META/signature.json", sig_raw);
    return write_stored_zip_archive(out_path, all_entries);
}

bool build_signed_profile_amod(const fs::path& out_path,
                               const std::string& pkg_id,
                               const std::string& version,
                               const std::string& loader_api,
                               const std::string& key_id,
                               const std::string& publisher,
                               const uint8_t seed[32],
                               const ark::runtime::data::AmodProfileTarget& target,
                               const std::vector<std::pair<std::string, std::string>>& payload_files,
                               const std::string& tamper_file = {}) {
    using namespace ark::core;
    using namespace ark::core::crypto;
    using namespace ark::runtime::data;
    uint8_t pk[32]{};
    ed25519_public_key(pk, seed);
    const std::string pub_hex = hex_encode(pk, sizeof(pk));

    json::JsonObject files_obj;
    for (const auto& [rel, content] : payload_files) {
        json::JsonObject fi;
        fi.emplace_back("size", json::JsonVal{static_cast<double>(content.size())});
        fi.emplace_back("sha256", json::JsonVal{sha256_hex(content.data(), content.size())});
        files_obj.emplace_back(rel, json::JsonVal{std::move(fi)});
    }
    json::JsonObject pt_obj;
    pt_obj.emplace_back("platform", json::JsonVal{target.platform});
    pt_obj.emplace_back("arch", json::JsonVal{target.arch});
    pt_obj.emplace_back("build_id", json::JsonVal{target.build_id});
    pt_obj.emplace_back("profile_id", json::JsonVal{target.profile_id});
    pt_obj.emplace_back("game_version", json::JsonVal{target.game_version});
    pt_obj.emplace_back("profile_file", json::JsonVal{target.profile_file});

    json::JsonObject pkg_obj;
    pkg_obj.emplace_back("amod_schema", json::JsonVal{1.0});
    pkg_obj.emplace_back("package_type", json::JsonVal{std::string("profile")});
    pkg_obj.emplace_back("id", json::JsonVal{pkg_id});
    pkg_obj.emplace_back("name", json::JsonVal{std::string("Profile ") + target.profile_id});
    pkg_obj.emplace_back("version", json::JsonVal{version});
    pkg_obj.emplace_back("loader_api", json::JsonVal{loader_api});
    pkg_obj.emplace_back("publisher", json::JsonVal{publisher});
    pkg_obj.emplace_back("key_id", json::JsonVal{key_id});
    pkg_obj.emplace_back("native_abi", json::JsonVal{target.arch});
    pkg_obj.emplace_back("permissions", json::JsonVal{json::JsonArray{}});
    pkg_obj.emplace_back("dependencies", json::JsonVal{json::JsonArray{}});
    pkg_obj.emplace_back("profile_target", json::JsonVal{std::move(pt_obj)});
    pkg_obj.emplace_back("files", json::JsonVal{std::move(files_obj)});
    const std::string pkg_raw = json::serialize(json::JsonVal{std::move(pkg_obj)});

    std::string sign_msg;
    sign_msg.append(AmodPackageVerifier::kSignatureDomainPrefix);
    sign_msg.append(pkg_raw);
    uint8_t sig[64]{};
    ed25519_sign(sig, reinterpret_cast<const uint8_t*>(sign_msg.data()), sign_msg.size(), seed);

    json::JsonObject sig_obj;
    sig_obj.emplace_back("algorithm", json::JsonVal{std::string("ed25519")});
    sig_obj.emplace_back("key_id", json::JsonVal{key_id});
    sig_obj.emplace_back("public_key", json::JsonVal{pub_hex});
    sig_obj.emplace_back("package_sha256", json::JsonVal{sha256_hex(pkg_raw.data(), pkg_raw.size())});
    sig_obj.emplace_back("signature", json::JsonVal{hex_encode(sig, sizeof(sig))});
    const std::string sig_raw = json::serialize(json::JsonVal{std::move(sig_obj)});

    auto all_entries = payload_files;
    if (!tamper_file.empty()) {
        for (auto& [rel, content] : all_entries) {
            if (rel == tamper_file) content[0] ^= 0x01;
        }
    }
    all_entries.emplace_back("AMOD-META/package.json", pkg_raw);
    all_entries.emplace_back("AMOD-META/signature.json", sig_raw);
    return write_stored_zip_archive(out_path, all_entries);
}

struct SignedProfileTestFixture {
    static constexpr std::string_view kFutureBuildId = "fedcba9876543210fedcba9876543210fedcba98";
    files::ScopedTempDir tmp;
    uint8_t profile_seed[32]{};
    uint8_t native_only_seed[32]{};
    uint8_t untrusted_seed[32]{};
    std::string profile_pub_hex;
    ark::runtime::data::AmodTrustStore trust;
    std::string future_prof_json;
    ark::runtime::data::AmodProfileTarget target;
    fs::path valid_amod;

    explicit SignedProfileTestFixture(const char* prefix) : tmp(prefix) {
        using namespace ark::core;
        using namespace ark::core::crypto;
        using namespace ark::runtime::data;
        for (size_t i = 0; i < 32; ++i) {
            profile_seed[i] = static_cast<uint8_t>(0x31u + i);
            native_only_seed[i] = static_cast<uint8_t>(0x61u + i);
            untrusted_seed[i] = static_cast<uint8_t>(0x91u + i);
        }
        uint8_t profile_pk[32]{}, native_only_pk[32]{};
        ed25519_public_key(profile_pk, profile_seed);
        ed25519_public_key(native_only_pk, native_only_seed);
        profile_pub_hex = hex_encode(profile_pk, sizeof(profile_pk));
        const std::string native_only_pub_hex = hex_encode(native_only_pk, sizeof(native_only_pk));
        trust.add_key(AmodTrustedKey{"ark-profile-v1", "ark.official", profile_pub_hex, false, true});
        trust.add_key(AmodTrustedKey{"ark-native-only-v1", "ark.official", native_only_pub_hex, true, false});

        const BindingProfile* base_prof = BindingProfileLoader::baseline_profile();
        ARK_CHECK(base_prof != nullptr);
        BindingProfile future_prof = *base_prof;
        future_prof.profile_id = "android-arm64-fedcba98";
        future_prof.build_id = std::string(kFutureBuildId);
        future_prof.game_version = "7.4.0";
        future_prof_json = future_prof.to_json();

        target = AmodProfileTarget{
            "android-arm64",
            "arm64-v8a",
            std::string(kFutureBuildId),
            "android-arm64-fedcba98",
            "7.4.0",
            "profiles/android-arm64-fedcba98.profile.json",
        };
        valid_amod = tmp / "ark.profile.android-arm64-fedcba98-1.0.0.amod";
        ARK_CHECK(build_signed_profile_amod(
            valid_amod, "ark.profile.android-arm64-fedcba98", "1.0.0", "^1.0.0",
            "ark-profile-v1", "ark.official", profile_seed, target,
            {{target.profile_file, future_prof_json},
             {"profiles/android-arm64-fedcba98.facts.json", "{\"facts_schema\":1}"}}));
    }
};

} // namespace

void test_unified_json_and_hardened_zip() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    // 1. Unified core::json: UTF-8 BOM, UTF-16 surrogate pair, duplicate key last-wins, strict numbers
    std::string err;
    const std::string bom_doc = "\xEF\xBB\xBF" R"({"k": 1, "k": 2, "note": "\uD83C\uDFB5", "flt": 1.5, "neg": -42})";
    const auto parsed = json::parse(bom_doc, &err);
    ARK_CHECK(parsed.has_value() && parsed->is_obj());
    ARK_CHECK(parsed->find("k") && parsed->find("k")->is_int() && parsed->find("k")->as_int() == 2);
    ARK_CHECK(parsed->find("note") && parsed->find("note")->as_str() == "\xF0\x9F\x8E\xB5");
    ARK_CHECK(parsed->find("flt") && parsed->find("flt")->is_num() && !parsed->find("flt")->is_int());
    ARK_CHECK(parsed->find("neg") && parsed->find("neg")->is_int() && parsed->find("neg")->as_int() == -42);

    // Malformed numbers & trailing tokens rejected
    ARK_CHECK(!json::parse(R"({"a": 1.})", &err).has_value());
    ARK_CHECK(!json::parse(R"({"a": 1e})", &err).has_value());
    ARK_CHECK(!json::parse(R"({"a": 1} trailing)", &err).has_value());

    // ModScanner uses unified JSON and rejects non-integer manifest_version
    ARK_CHECK(!ModScanner::parse_manifest_json(R"({"id":"bad.mv","manifest_version":1.5})", "/tmp", &err).has_value());
    const auto valid_mod = ModScanner::parse_manifest_json(
        R"({"id":"ok.e3","name":"\uD83C\uDFB5 Mod","version":"1.0.0","manifest_version":2,"loader_api":"^1.0.0"})",
        "/tmp", &err);
    ARK_CHECK(valid_mod.has_value() && valid_mod->manifest.name == "\xF0\x9F\x8E\xB5 Mod");

    // 2. Hardened SecureZipExtractor: CRC-32 validation, uncompressed size verification & bomb caps
    const fs::path tmp = fs::temp_directory_path() / "ark_e3_zip_test";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);

    auto write_stored_zip = [](const fs::path& dst,
                               const std::string& entry_name,
                               const std::string& payload,
                               uint32_t override_crc,
                               bool use_override_crc,
                               uint32_t override_uncomp,
                               bool use_override_uncomp) {
        auto push_u16 = [](std::vector<uint8_t>& b, uint16_t v) {
            b.push_back(static_cast<uint8_t>(v & 0xFFu));
            b.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
        };
        auto push_u32 = [](std::vector<uint8_t>& b, uint32_t v) {
            b.push_back(static_cast<uint8_t>(v & 0xFFu));
            b.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
            b.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
            b.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
        };
        const uint32_t crc = use_override_crc
                                 ? override_crc
                                 : crc32_compute(reinterpret_cast<const uint8_t*>(payload.data()), payload.size());
        const uint32_t comp_sz = static_cast<uint32_t>(payload.size());
        const uint32_t uncomp_sz = use_override_uncomp ? override_uncomp : comp_sz;

        std::vector<uint8_t> buf;
        const uint32_t lfh_off = 0u;
        // Local File Header
        push_u32(buf, 0x04034b50u);
        push_u16(buf, 20u); push_u16(buf, 0u); push_u16(buf, 0u);
        push_u16(buf, 0u); push_u16(buf, 0u);
        push_u32(buf, crc); push_u32(buf, comp_sz); push_u32(buf, uncomp_sz);
        push_u16(buf, static_cast<uint16_t>(entry_name.size())); push_u16(buf, 0u);
        buf.insert(buf.end(), entry_name.begin(), entry_name.end());
        buf.insert(buf.end(), payload.begin(), payload.end());

        // Central Directory Header
        const uint32_t cd_off = static_cast<uint32_t>(buf.size());
        push_u32(buf, 0x02014b50u);
        push_u16(buf, 20u); push_u16(buf, 20u); push_u16(buf, 0u); push_u16(buf, 0u);
        push_u16(buf, 0u); push_u16(buf, 0u);
        push_u32(buf, crc); push_u32(buf, comp_sz); push_u32(buf, uncomp_sz);
        push_u16(buf, static_cast<uint16_t>(entry_name.size()));
        push_u16(buf, 0u); push_u16(buf, 0u); push_u16(buf, 0u); push_u16(buf, 0u);
        push_u32(buf, 0u); push_u32(buf, lfh_off);
        buf.insert(buf.end(), entry_name.begin(), entry_name.end());
        const uint32_t cd_sz = static_cast<uint32_t>(buf.size()) - cd_off;

        // EOCD
        push_u32(buf, 0x06054b50u);
        push_u16(buf, 0u); push_u16(buf, 0u);
        push_u16(buf, 1u); push_u16(buf, 1u);
        push_u32(buf, cd_sz); push_u32(buf, cd_off);
        push_u16(buf, 0u);

        std::ofstream ofs(dst, std::ios::binary | std::ios::trunc);
        ofs.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
    };

    const std::string body = "hello unified zip integrity check!";
    const fs::path ok_zip = tmp / "ok.zip";
    write_stored_zip(ok_zip, "sub/hello.txt", body, 0, false, 0, false);
    const auto ok_res = SecureZipExtractor::extract(ok_zip.string(), (tmp / "out_ok").string());
    ARK_CHECK(ok_res.ok && ok_res.file_count == 1u && ok_res.total_bytes == body.size());

    // Corrupted CRC-32 rejected & partial file cleaned up
    const fs::path bad_crc_zip = tmp / "bad_crc.zip";
    write_stored_zip(bad_crc_zip, "sub/bad.txt", body, 0xDEADBEEFu, true, 0, false);
    const auto crc_res = SecureZipExtractor::extract(bad_crc_zip.string(), (tmp / "out_crc").string());
    ARK_CHECK(!crc_res.ok && crc_res.error.find("CRC-32") != std::string::npos);
    ARK_CHECK(!fs::exists(tmp / "out_crc" / "sub" / "bad.txt"));

    // Uncompressed size mismatch rejected (miniz rejects STORED comp_size!=uncomp_size at CDH init)
    const fs::path bad_sz_zip = tmp / "bad_sz.zip";
    write_stored_zip(bad_sz_zip, "sub/sz.txt", body, 0, false, static_cast<uint32_t>(body.size() + 10), true);
    const auto sz_res = SecureZipExtractor::extract(bad_sz_zip.string(), (tmp / "out_sz").string());
    ARK_CHECK(!sz_res.ok &&
              (sz_res.error.find("size mismatch") != std::string::npos ||
               sz_res.error.find("invalid header") != std::string::npos ||
               sz_res.error.find("corrupted") != std::string::npos));
    ARK_CHECK(!fs::exists(tmp / "out_sz" / "sub" / "sz.txt"));

    // Entry byte ceiling (ZIP bomb guard) enforced
    ZipExtractOptions tight{};
    tight.max_entry_bytes = 8u;
    const auto bomb_res = SecureZipExtractor::extract(ok_zip.string(), (tmp / "out_bomb").string(), tight);
    ARK_CHECK(!bomb_res.ok && bomb_res.error.find("size limit") != std::string::npos);
    ARK_CHECK(!fs::exists(tmp / "out_bomb" / "sub" / "hello.txt"));

    fs::remove_all(tmp, ec);
}

void test_ed25519_vectors_and_signed_amod_verification() {
    using namespace ark::core;
    using namespace ark::core::crypto;
    using namespace ark::runtime::data;

    // 1. Official RFC 8032 §7.1 Ed25519 Test Vectors 1, 2, 3 (keygen + sign + verify + malleability)
    for (const auto& v : kRfc8032Vectors) {
        uint8_t seed[32]{};
        uint8_t pk[32]{};
        uint8_t sig[64]{};
        ARK_CHECK(hex_decode(v.seed_hex, seed, sizeof(seed)));
        ed25519_public_key(pk, seed);
        ARK_CHECK(hex_encode(pk, sizeof(pk)) == v.pub_hex);

        std::vector<uint8_t> msg(std::strlen(v.msg_hex) / 2);
        if (!msg.empty()) ARK_CHECK(hex_decode(v.msg_hex, msg.data(), msg.size()));
        ed25519_sign(sig, msg.data(), msg.size(), seed);
        ARK_CHECK(hex_encode(sig, sizeof(sig)) == v.sig_hex);
        ARK_CHECK(ed25519_verify(sig, msg.data(), msg.size(), pk));

        sig[0] ^= 0x01u;
        ARK_CHECK(!ed25519_verify(sig, msg.data(), msg.size(), pk));
        sig[0] ^= 0x01u;

        std::memset(sig + 32, 0xFF, 32);
        ARK_CHECK(!ed25519_verify(sig, msg.data(), msg.size(), pk));
    }

    files::ScopedTempDir tmp("ark_test_amod_verify");
    uint8_t official_seed[32]{}, official_pk[32]{}, untrusted_seed[32]{};
    ARK_CHECK(hex_decode(kRfc8032Vectors[0].seed_hex, official_seed, sizeof(official_seed)));
    ed25519_public_key(official_pk, official_seed);
    const std::string official_pk_hex = hex_encode(official_pk, sizeof(official_pk));
    ARK_CHECK(hex_decode(kRfc8032Vectors[1].seed_hex, untrusted_seed, sizeof(untrusted_seed)));

    AmodTrustStore trust;
    trust.add_key(AmodTrustedKey{"ark-official-v1", "ark.official", official_pk_hex, /*allow_native_code=*/true});

    // 2. Signed Lua .amod -> verify, tamper detection, loader_api mismatch
    const std::string lua_manifest =
        R"({"manifest_version":2,"id":"demo.signed_lua","name":"Signed Lua","version":"1.0.0",)"
        R"("loader_api":"^1.0.0","entry_script":"main.lua","permissions":["hud_overlay"]})";
    const fs::path lua_amod = tmp / "demo.signed_lua-1.0.0.amod";
    ARK_CHECK(build_signed_mod_amod(
        lua_amod, "demo.signed_lua", "1.0.0", "^1.0.0", "ark-official-v1", "ark.official", official_seed,
        {{"mod.json", lua_manifest}, {"main.lua", "local x = 42\n"}}, {"hud_overlay"}));

    const auto lua_ver = AmodPackageVerifier::verify_package(lua_amod, tmp / "stg_lua", &trust);
    ARK_CHECK(lua_ver.ok && lua_ver.signature_valid && lua_ver.signed_by_trusted_key &&
              !lua_ver.contains_native_binary && lua_ver.loader_api_compatible);

    const fs::path tampered_amod = tmp / "demo.tampered.amod";
    ARK_CHECK(build_signed_mod_amod(
        tampered_amod, "demo.signed_lua", "1.0.0", "^1.0.0", "ark-official-v1", "ark.official", official_seed,
        {{"mod.json", lua_manifest}, {"main.lua", "local x = 42\n"}}, {"hud_overlay"}, "main.lua"));
    ARK_CHECK(!AmodPackageVerifier::verify_package(tampered_amod, tmp / "stg_tam", &trust).ok);

    const std::string v2_manifest =
        R"({"manifest_version":2,"id":"demo.future","name":"Future","version":"1.0.0",)"
        R"("loader_api":"^2.0.0","entry_script":"main.lua","permissions":["hud_overlay"]})";
    const fs::path v2_amod = tmp / "demo.future.amod";
    ARK_CHECK(build_signed_mod_amod(
        v2_amod, "demo.future", "1.0.0", "^2.0.0", "ark-official-v1", "ark.official", official_seed,
        {{"mod.json", v2_manifest}, {"main.lua", "return true\n"}}, {"hud_overlay"}));
    ARK_CHECK(!AmodPackageVerifier::verify_package(v2_amod, tmp / "stg_v2", &trust).ok);

    // 3. First-party native shared library .amod (ELF magic .so): untrusted rejected, trusted allowed
    const std::string native_manifest =
        R"({"manifest_version":2,"id":"ark.replay_pkg","name":"Ark Replay Package","version":"1.0.0",)"
        R"("loader_api":"^1.0.0","entry_script":"libark_replay_ext.so","permissions":["hud_overlay","timeline_control"]})";
    const std::string fake_elf_so = std::string("\x7f""ELF\x02\x01\x01\x00", 8) + "ark_replay_payload";

    const fs::path untrusted_native = tmp / "untrusted_native.amod";
    ARK_CHECK(build_signed_mod_amod(
        untrusted_native, "ark.replay_pkg", "1.0.0", "^1.0.0", "random-untrusted", "stranger", untrusted_seed,
        {{"mod.json", native_manifest}, {"libark_replay_ext.so", fake_elf_so}},
        {"hud_overlay", "timeline_control"}));
    const auto un_res = AmodPackageVerifier::verify_package(untrusted_native, tmp / "stg_un", &trust);
    ARK_CHECK(!un_res.ok && un_res.signature_valid && !un_res.signed_by_trusted_key && un_res.contains_native_binary);

    const fs::path trusted_native = tmp / "ark.replay_pkg-1.0.0.amod";
    ARK_CHECK(build_signed_mod_amod(
        trusted_native, "ark.replay_pkg", "1.0.0", "^1.0.0", "ark-official-v1", "ark.official", official_seed,
        {{"mod.json", native_manifest}, {"libark_replay_ext.so", fake_elf_so}},
        {"hud_overlay", "timeline_control"}));
    const auto tn_res = AmodPackageVerifier::verify_package(trusted_native, tmp / "stg_tn", &trust);
    ARK_CHECK(tn_res.ok && tn_res.signature_valid && tn_res.signed_by_trusted_key && tn_res.contains_native_binary);
    ARK_CHECK(tn_res.high_risk_permissions.size() == 1 && tn_res.high_risk_permissions[0] == "timeline_control");
}

void test_amod_hot_reload_revocation_and_repository_index() {
    using namespace ark::core;
    using namespace ark::core::crypto;
    using namespace ark::runtime;
    using namespace ark::runtime::data;

    files::ScopedTempDir tmp("ark_test_amod_repo");
    std::error_code ec;
    fs::create_directories(tmp / "mods", ec);
    fs::create_directories(tmp / "import", ec);

    uint8_t official_seed[32]{}, official_pk[32]{}, untrusted_seed[32]{};
    ARK_CHECK(hex_decode(kRfc8032Vectors[0].seed_hex, official_seed, sizeof(official_seed)));
    ed25519_public_key(official_pk, official_seed);
    const std::string official_pk_hex = hex_encode(official_pk, sizeof(official_pk));
    ARK_CHECK(hex_decode(kRfc8032Vectors[1].seed_hex, untrusted_seed, sizeof(untrusted_seed)));

    AmodTrustStore trust;
    trust.add_key(AmodTrustedKey{"ark-official-v1", "ark.official", official_pk_hex, /*allow_native_code=*/true});

    const std::string lua_manifest =
        R"({"manifest_version":2,"id":"demo.signed_lua","name":"Signed Lua","version":"1.0.0",)"
        R"("loader_api":"^1.0.0","entry_script":"main.lua","permissions":["hud_overlay"]})";
    const fs::path lua_amod = tmp / "demo.signed_lua-1.0.0.amod";
    ARK_CHECK(build_signed_mod_amod(
        lua_amod, "demo.signed_lua", "1.0.0", "^1.0.0", "ark-official-v1", "ark.official", official_seed,
        {{"mod.json", lua_manifest}, {"main.lua", "local x = 42\n"}}, {"hud_overlay"}));

    const std::string native_manifest =
        R"({"manifest_version":2,"id":"ark.replay_pkg","name":"Ark Replay Package","version":"1.0.0",)"
        R"("loader_api":"^1.0.0","entry_script":"libark_replay_ext.so","permissions":["hud_overlay","timeline_control"]})";
    const std::string fake_elf_so = std::string("\x7f""ELF\x02\x01\x01\x00", 8) + "ark_replay_payload";
    const fs::path untrusted_native = tmp / "untrusted_native.amod";
    ARK_CHECK(build_signed_mod_amod(
        untrusted_native, "ark.replay_pkg", "1.0.0", "^1.0.0", "random-untrusted", "stranger", untrusted_seed,
        {{"mod.json", native_manifest}, {"libark_replay_ext.so", fake_elf_so}},
        {"hud_overlay", "timeline_control"}));

    // 1. HotReloadManager `.amod` import, Lua `ark.manager.verify_amod`, key rotation & revocation
    {
        HotReloadConfig hrc;
        hrc.base_files_dir = tmp.path().generic_string();
        hrc.mods_root_dir = (tmp / "mods").generic_string();
        hrc.import_dir = (tmp / "import").generic_string();
        hrc.state_file_path = (tmp / "mods_state.dat").generic_string();
        hrc.trusted_publishers.push_back(
            AmodTrustedPublisher{"ark-official-v1", "ark.official", official_pk_hex, true});
        HotReloadManager mgr(std::move(hrc));

        const auto bad_imp = mgr.import_mod_archive(untrusted_native.generic_string());
        ARK_CHECK(bad_imp.imported_count == 0 && !bad_imp.error.empty());

        const auto good_imp = mgr.import_mod_archive(lua_amod.generic_string());
        ARK_CHECK(good_imp.imported_count == 1 && good_imp.imported_ids[0] == "demo.signed_lua");
        ARK_CHECK(fs::is_regular_file(tmp / "mods" / "demo.signed_lua" / "main.lua"));
        ARK_CHECK(!fs::exists(tmp / "mods" / "demo.signed_lua" / "AMOD-META"));

        LuaScriptHost lua;
        lua_bind::register_root(lua);
        lua_bind::register_manager(lua);
        lua.set_manager_bindings(&mgr, nullptr);
        std::string lerr;
        const std::string escaped_path = lua_amod.generic_string();
        ARK_CHECK(lua.execute_script(
            "mod.checker", 10,
            "local r = ark.manager.verify_amod('" + escaped_path + "', true)\n"
            "assert(r.ok and r.signature_valid and r.signed_by_trusted_key and r.id == 'demo.signed_lua')\n",
            &lerr));

        const fs::path rotated = tmp / "rotated.amod";
        ARK_CHECK(build_signed_mod_amod(rotated, "demo.signed_lua", "1.0.0", "^1.0.0", "ark-official-v2",
            "ark.official", untrusted_seed, {{"mod.json", lua_manifest}, {"main.lua", "return 2\n"}}, {"hud_overlay"}));
        ARK_CHECK(data::atomic_write_file(tmp / "amod_trust.json",
            std::string(R"({"schema_version":1,"keys":[{"key_id":"ark-official-v2","publisher":"ark.official","public_key":")") +
            kRfc8032Vectors[1].pub_hex + R"("}]})"));
        ARK_CHECK(mgr.verify_amod_package(lua_amod.generic_string(), true).ok);
        ARK_CHECK(mgr.verify_amod_package(rotated.generic_string(), true).ok);
        const auto revoked = tmp / "amod_revocations.json";
        ARK_CHECK(data::atomic_write_file(revoked, R"({"schema_version":1,"key_ids":["ark-official-v1"],"public_keys":[]})"));
        const auto rejected = mgr.verify_amod_package(lua_amod.generic_string());
        ARK_CHECK(!rejected.ok && rejected.error.find("revoked") != std::string::npos);
        ARK_CHECK(mgr.verify_amod_package(rotated.generic_string(), true).ok);
        const fs::path relabeled = tmp / "relabeled.amod";
        ARK_CHECK(build_signed_mod_amod(relabeled, "demo.signed_lua", "1.0.0", "^1.0.0", "different-id",
            "ark.official", official_seed, {{"mod.json", lua_manifest}, {"main.lua", "return 1\n"}}, {"hud_overlay"}));
        ARK_CHECK(!mgr.verify_amod_package(relabeled.generic_string()).ok);
        ARK_CHECK(data::atomic_write_file(revoked, R"({"schema_version":99})"));
        ARK_CHECK(!mgr.verify_amod_package(rotated.generic_string()).ok);
    }

    // 2. Signed Repository Index v1: Ed25519 verification, dependency install plan & *.lowiro.com red line
    {
        ARK_CHECK(AmodRepositoryIndex::is_allowed_repository_url("https://mods.example.org/ark/index.json"));
        ARK_CHECK(!AmodRepositoryIndex::is_allowed_repository_url("https://arcapi.lowiro.com/mods/index.json"));
        ARK_CHECK(!AmodRepositoryIndex::is_allowed_repository_url("https://lowiro.com/pkg.amod"));

        const std::string dummy_sha(64, 'a');
        json::JsonObject dep_lib;
        dep_lib.emplace_back("id", json::JsonVal{std::string("demo.lib")});
        dep_lib.emplace_back("min_version", json::JsonVal{std::string("1.2.0")});
        json::JsonArray app_deps;
        app_deps.emplace_back(json::JsonVal{std::move(dep_lib)});

        auto make_pkg = [&](std::string id, std::string ver, std::string url, json::JsonArray deps) {
            json::JsonObject p;
            p.emplace_back("id", json::JsonVal{id});
            p.emplace_back("name", json::JsonVal{id});
            p.emplace_back("version", json::JsonVal{ver});
            p.emplace_back("loader_api", json::JsonVal{std::string("^1.0.0")});
            p.emplace_back("dependencies", json::JsonVal{std::move(deps)});
            p.emplace_back("download_url", json::JsonVal{url});
            p.emplace_back("sha256", json::JsonVal{dummy_sha});
            p.emplace_back("size_bytes", json::JsonVal{1024.0});
            return json::JsonVal{std::move(p)};
        };

        json::JsonArray pkgs;
        pkgs.emplace_back(make_pkg("demo.lib", "1.3.0", "https://mods.example.org/demo.lib-1.3.0.amod", {}));
        pkgs.emplace_back(make_pkg("demo.app", "1.0.0", "https://mods.example.org/demo.app-1.0.0.amod", std::move(app_deps)));

        json::JsonObject idx_obj;
        idx_obj.emplace_back("repo_schema", json::JsonVal{1.0});
        idx_obj.emplace_back("repository_id", json::JsonVal{std::string("ark.community")});
        idx_obj.emplace_back("name", json::JsonVal{std::string("Community Repo")});
        idx_obj.emplace_back("base_url", json::JsonVal{std::string("https://mods.example.org")});
        idx_obj.emplace_back("packages", json::JsonVal{std::move(pkgs)});
        const std::string body = json::serialize(json::JsonVal{idx_obj});

        std::string rmsg;
        rmsg.append(AmodPackageVerifier::kRepoIndexSignatureDomainPrefix);
        rmsg.append(body);
        uint8_t rsig[64]{};
        ed25519_sign(rsig, reinterpret_cast<const uint8_t*>(rmsg.data()), rmsg.size(), official_seed);

        json::JsonObject rsig_obj;
        rsig_obj.emplace_back("algorithm", json::JsonVal{std::string("ed25519")});
        rsig_obj.emplace_back("key_id", json::JsonVal{std::string("ark-official-v1")});
        rsig_obj.emplace_back("public_key", json::JsonVal{official_pk_hex});
        rsig_obj.emplace_back("signature", json::JsonVal{hex_encode(rsig, sizeof(rsig))});
        idx_obj.emplace_back("signature", json::JsonVal{std::move(rsig_obj)});
        const std::string signed_index_json = json::serialize(json::JsonVal{std::move(idx_obj)});

        const auto parsed = AmodRepositoryIndex::parse_and_verify(signed_index_json, &trust, true);
        ARK_CHECK(parsed.ok && parsed.signature_present && parsed.signature_verified);

        const auto plan = AmodRepositoryIndex::resolve_install_plan(parsed, "demo.app");
        ARK_CHECK(plan.ok && plan.packages_to_install.size() == 2);
        ARK_CHECK(plan.packages_to_install[0].id == "demo.lib");
        ARK_CHECK(plan.packages_to_install[1].id == "demo.app");

        const std::string evil_index =
            R"({"repo_schema":1,"repository_id":"bad","base_url":"https://arcapi.lowiro.com/repo","packages":[]})";
        ARK_CHECK(!AmodRepositoryIndex::parse_and_verify(evil_index, &trust, false).ok);
    }
}

void test_signed_profile_amod_verification_and_repo_index() {
    using namespace ark::core;
    using namespace ark::core::crypto;
    using namespace ark::runtime::data;

    SignedProfileTestFixture fx("ark_m9_7_profile_verify");

    // 1. Fail-closed verification & security gates
    {
        const auto ok_res = AmodPackageVerifier::verify_package(fx.valid_amod, fx.tmp / "stg_ok", &fx.trust);
        ARK_CHECK(ok_res.ok && ok_res.signature_valid && ok_res.signed_by_trusted_key);
        ARK_CHECK(ok_res.metadata.package_type == AmodPackageType::Profile);
        ARK_CHECK(ok_res.metadata.profile_target &&
                  ok_res.metadata.profile_target->build_id == SignedProfileTestFixture::kFutureBuildId);

        ARK_CHECK(!AmodPackageVerifier::verify_package(fx.valid_amod, fx.tmp / "stg_notrust", nullptr).ok);

        const fs::path native_only_amod = fx.tmp / "native_only_key.amod";
        ARK_CHECK(build_signed_profile_amod(
            native_only_amod, "ark.profile.android-arm64-fedcba98", "1.0.0", "^1.0.0",
            "ark-native-only-v1", "ark.official", fx.native_only_seed, fx.target,
            {{fx.target.profile_file, fx.future_prof_json}}));
        ARK_CHECK(!AmodPackageVerifier::verify_package(native_only_amod, fx.tmp / "stg_nokey", &fx.trust).ok);

        const fs::path untrusted_amod = fx.tmp / "untrusted.amod";
        ARK_CHECK(build_signed_profile_amod(
            untrusted_amod, "ark.profile.android-arm64-fedcba98", "1.0.0", "^1.0.0",
            "rogue-1", "rogue", fx.untrusted_seed, fx.target,
            {{fx.target.profile_file, fx.future_prof_json}}));
        ARK_CHECK(!AmodPackageVerifier::verify_package(untrusted_amod, fx.tmp / "stg_rogue", &fx.trust).ok);

        const fs::path tampered_amod = fx.tmp / "tampered.amod";
        ARK_CHECK(build_signed_profile_amod(
            tampered_amod, "ark.profile.android-arm64-fedcba98", "1.0.0", "^1.0.0",
            "ark-profile-v1", "ark.official", fx.profile_seed, fx.target,
            {{fx.target.profile_file, fx.future_prof_json}}, fx.target.profile_file));
        ARK_CHECK(!AmodPackageVerifier::verify_package(tampered_amod, fx.tmp / "stg_tamper", &fx.trust).ok);

        const fs::path lua_sneak_amod = fx.tmp / "lua_sneak.amod";
        ARK_CHECK(build_signed_profile_amod(
            lua_sneak_amod, "ark.profile.android-arm64-fedcba98", "1.0.0", "^1.0.0",
            "ark-profile-v1", "ark.official", fx.profile_seed, fx.target,
            {{fx.target.profile_file, fx.future_prof_json}, {"sneak.lua", "return 1"}}));
        ARK_CHECK(!AmodPackageVerifier::verify_package(lua_sneak_amod, fx.tmp / "stg_lua", &fx.trust).ok);

        AmodProfileTarget spoofed = fx.target;
        spoofed.build_id = "1111111111111111111111111111111111111111";
        const fs::path spoof_amod = fx.tmp / "spoof.amod";
        ARK_CHECK(build_signed_profile_amod(
            spoof_amod, "ark.profile.android-arm64-fedcba98", "1.0.0", "^1.0.0",
            "ark-profile-v1", "ark.official", fx.profile_seed, spoofed,
            {{fx.target.profile_file, fx.future_prof_json}}));
        ARK_CHECK(!AmodPackageVerifier::verify_package(spoof_amod, fx.tmp / "stg_spoof", &fx.trust).ok);
    }

    // 2. Signed Repository Index v1 with mixed mod + profile packages, target routing & *.lowiro.com redline
    {
        auto make_profile_pkg_entry = [](const std::string& id, const std::string& ver,
                                         const std::string& bid, const std::string& pid,
                                         const std::string& url) {
            json::JsonObject pt;
            pt.emplace_back("platform", json::JsonVal{std::string("android-arm64")});
            pt.emplace_back("arch", json::JsonVal{std::string("arm64-v8a")});
            pt.emplace_back("build_id", json::JsonVal{bid});
            pt.emplace_back("profile_id", json::JsonVal{pid});
            pt.emplace_back("game_version", json::JsonVal{std::string("7.4.0")});
            json::JsonObject e;
            e.emplace_back("package_type", json::JsonVal{std::string("profile")});
            e.emplace_back("id", json::JsonVal{id});
            e.emplace_back("name", json::JsonVal{id});
            e.emplace_back("version", json::JsonVal{ver});
            e.emplace_back("loader_api", json::JsonVal{std::string("^1.0.0")});
            e.emplace_back("profile_target", json::JsonVal{std::move(pt)});
            e.emplace_back("publisher", json::JsonVal{std::string("ark.official")});
            e.emplace_back("key_id", json::JsonVal{std::string("ark-profile-v1")});
            e.emplace_back("download_url", json::JsonVal{url});
            e.emplace_back("sha256", json::JsonVal{std::string(64, 'a')});
            e.emplace_back("size_bytes", json::JsonVal{2048.0});
            return json::JsonVal{std::move(e)};
        };
        json::JsonArray pkgs;
        pkgs.push_back(make_profile_pkg_entry(
            "ark.profile.android-arm64-fedcba98", "1.0.0", std::string(SignedProfileTestFixture::kFutureBuildId),
            "android-arm64-fedcba98", "https://profiles.example.org/ark/fedcba98-1.0.0.amod"));
        pkgs.push_back(make_profile_pkg_entry(
            "ark.profile.android-arm64-fedcba98", "1.2.0", std::string(SignedProfileTestFixture::kFutureBuildId),
            "android-arm64-fedcba98", "https://profiles.example.org/ark/fedcba98-1.2.0.amod"));
        pkgs.push_back(make_profile_pkg_entry(
            "ark.profile.android-arm64-831159a0", "1.0.0",
            "831159a0f34cdb35295c9c190968ac75686ed23c", "android-arm64-831159a0",
            "https://profiles.example.org/ark/831159a0-1.0.0.amod"));

        json::JsonObject idx_obj;
        idx_obj.emplace_back("repo_schema", json::JsonVal{1.0});
        idx_obj.emplace_back("repository_id", json::JsonVal{std::string("ark.profiles")});
        idx_obj.emplace_back("name", json::JsonVal{std::string("Ark Binding Profiles")});
        idx_obj.emplace_back("base_url", json::JsonVal{std::string("https://profiles.example.org/ark")});
        idx_obj.emplace_back("packages", json::JsonVal{std::move(pkgs)});
        const std::string body = json::serialize(json::JsonVal{idx_obj});

        std::string msg;
        msg.append(AmodPackageVerifier::kRepoIndexSignatureDomainPrefix);
        msg.append(body);
        uint8_t sig[64]{};
        ed25519_sign(sig, reinterpret_cast<const uint8_t*>(msg.data()), msg.size(), fx.profile_seed);
        json::JsonObject sig_obj;
        sig_obj.emplace_back("algorithm", json::JsonVal{std::string("ed25519")});
        sig_obj.emplace_back("key_id", json::JsonVal{std::string("ark-profile-v1")});
        sig_obj.emplace_back("public_key", json::JsonVal{fx.profile_pub_hex});
        sig_obj.emplace_back("signature", json::JsonVal{hex_encode(sig, sizeof(sig))});
        idx_obj.emplace_back("signature", json::JsonVal{std::move(sig_obj)});

        const auto parsed_idx = AmodRepositoryIndex::parse_and_verify(
            json::serialize(json::JsonVal{std::move(idx_obj)}), &fx.trust, true);
        ARK_CHECK(parsed_idx.ok && parsed_idx.signature_verified && parsed_idx.packages.size() == 3u);

        const auto best = AmodRepositoryIndex::resolve_profile_package(
            parsed_idx, "android-arm64", "arm64-v8a", SignedProfileTestFixture::kFutureBuildId);
        ARK_CHECK(best.has_value());
        const SemVer expected_best_ver{1, 2, 0};
        ARK_CHECK(best->version == expected_best_ver);
        ARK_CHECK(best->download_url == "https://profiles.example.org/ark/fedcba98-1.2.0.amod");
        ARK_CHECK(!AmodRepositoryIndex::resolve_profile_package(
                       parsed_idx, "android-arm64", "arm64-v8a", "0000000000000000000000000000000000000000")
                       .has_value());

        json::JsonArray bad_pkgs;
        bad_pkgs.push_back(make_profile_pkg_entry(
            "ark.profile.bad", "1.0.0", std::string(SignedProfileTestFixture::kFutureBuildId),
            "android-arm64-fedcba98", "https://arcapi.lowiro.com/profiles/bad.amod"));
        json::JsonObject bad_idx;
        bad_idx.emplace_back("repo_schema", json::JsonVal{1.0});
        bad_idx.emplace_back("repository_id", json::JsonVal{std::string("bad")});
        bad_idx.emplace_back("base_url", json::JsonVal{std::string("https://profiles.example.org/ark")});
        bad_idx.emplace_back("packages", json::JsonVal{std::move(bad_pkgs)});
        ARK_CHECK(!AmodRepositoryIndex::parse_and_verify(
                       json::serialize(json::JsonVal{std::move(bad_idx)}), &fx.trust, false)
                       .ok);
    }
}

void test_signed_profile_amod_runtime_install_and_next_boot() {
    using namespace ark::core;
    using namespace ark::bindings;
    using namespace ark::runtime;
    using namespace ark::runtime::data;

    SignedProfileTestFixture fx("ark_m9_7_profile_e2e");
    const fs::path host_root = fx.tmp / "host_e2e";
    const fs::path profiles_dir = host_root / "profiles";
    std::error_code ec;
    fs::create_directories(profiles_dir, ec);

    // Before install: unrecognized future build_id is unmatched & fails verified_layout guard
    const auto before_load = BindingProfileLoader::load_for_target(
        "android-arm64", "arm64-v8a", SignedProfileTestFixture::kFutureBuildId, profiles_dir.generic_string());
    ARK_CHECK(!before_load.exact_build_match);
    ARK_CHECK(before_load.profile && before_load.profile->source == "unmatched");
    ARK_CHECK(!has_verified_game_profile(before_load.profile.get(), SignedProfileTestFixture::kFutureBuildId));

    // Boot RuntimeHost and install signed profile .amod through Lua ark.manager.install_profile()
    TestRuntimeConfigOptions opts;
    opts.platform = "android-arm64";
    opts.writable_vtable_hooks = false;
    auto cfg = make_test_runtime_config(host_root, std::move(opts));
    cfg.arch = "arm64-v8a";
    cfg.profiles_dir = profiles_dir.generic_string();
    RuntimeHost host;
    ARK_CHECK(host.start(std::move(cfg)).error.empty());
    host.hot_reload()->add_trusted_publisher(
        AmodTrustedPublisher{"ark-profile-v1", "ark.official", fx.profile_pub_hex, false, true});

    const auto mismatch = host.hot_reload()->install_profile_package(
        fx.valid_amod.generic_string(), "android-arm64", "arm64-v8a",
        "0000000000000000000000000000000000000000");
    ARK_CHECK(!mismatch.ok);
    ARK_CHECK(!fs::exists(profiles_dir / "android-arm64-fedcba98.profile.json"));

    std::string err;
    const std::string lua_script =
        "local p = " + json::serialize(json::JsonVal{fx.valid_amod.generic_string()}) + "\n"
        "local v = assert(ark.manager.verify_amod(p, true))\n"
        "assert(v.ok == true and v.package_type == 'profile')\n"
        "assert(v.target_profile_id == 'android-arm64-fedcba98')\n"
        "assert(v.target_build_id == 'fedcba9876543210fedcba9876543210fedcba98')\n"
        "local r = assert(ark.manager.install_profile(p, 'android-arm64', 'arm64-v8a', 'fedcba9876543210fedcba9876543210fedcba98'))\n"
        "assert(r.ok == true and r.requires_restart == true)\n"
        "assert(r.profile_id == 'android-arm64-fedcba98' and r.game_version == '7.4.0')\n";
    ARK_CHECK(host.lua_host()->execute_script("test.m9_7.lua", 10, lua_script, &err));
    if (!err.empty()) std::cerr << err << "\n";

    const auto ar = host.hot_reload()->import_mod_archive(fx.valid_amod.generic_string());
    ARK_CHECK(ar.error.empty() && ar.imported_count == 1u && ar.requires_restart &&
              ar.installed_profile_id == "android-arm64-fedcba98");

    host.shutdown();

    // Simulate next boot (without rebuilding loader): BindingProfileLoader now loads verified external profile!
    const auto after_load = BindingProfileLoader::load_for_target(
        "android-arm64", "arm64-v8a", SignedProfileTestFixture::kFutureBuildId, profiles_dir.generic_string());
    ARK_CHECK(after_load.exact_build_match && after_load.loaded_from_external);
    ARK_CHECK(after_load.profile && after_load.profile->source == "external");
    ARK_CHECK(after_load.profile->profile_id == "android-arm64-fedcba98");
    ARK_CHECK(has_verified_game_profile(after_load.profile.get(), SignedProfileTestFixture::kFutureBuildId));
    const auto rb_after = ResolvedBindings::from_profile(after_load.profile.get(), SignedProfileTestFixture::kFutureBuildId);
    ARK_CHECK(rb_after && rb_after->verified_layout);
}

void test_monocypher_and_miniz_trust_chain() {
    using namespace ark::core;
    using namespace ark::core::crypto;
    using namespace ark::runtime;
    using namespace ark::runtime::data;

    // 1. Monocypher 4.0.3 SHA-512 known-answer vectors (RFC 6234 / FIPS 180-4) + streaming parity
    {
        const auto empty_h = sha512_bytes("", 0);
        ARK_CHECK(hex_encode(empty_h.data(), empty_h.size()) ==
                  "cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce"
                  "47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e");

        const auto abc_h = sha512_bytes("abc", 3);
        const std::string abc_expected =
            "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
            "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f";
        ARK_CHECK(hex_encode(abc_h.data(), abc_h.size()) == abc_expected);

        Sha512 stream;
        stream.update(reinterpret_cast<const uint8_t*>("a"), 1);
        stream.update(reinterpret_cast<const uint8_t*>("bc"), 2);
        const auto stream_h = stream.final_bytes();
        ARK_CHECK(hex_encode(stream_h.data(), stream_h.size()) == abc_expected);
    }

    // 2. Monocypher 4.0.3 RFC 8032 §7.1 Ed25519 Test Vectors 1..3 + non-canonical S malleability reject
    struct EdVec {
        const char* seed_hex;
        const char* pub_hex;
        const char* msg_hex;
        const char* sig_hex;
    };
    const EdVec vectors[] = {
        {
            "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",
            "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a",
            "",
            "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
            "5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b",
        },
        {
            "4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb",
            "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c",
            "72",
            "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da"
            "085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00",
        },
        {
            "c5aa8df43f9f837bedb7442f31dcb7b166d38535076f094b85ce3a2e0b4458f7",
            "fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025",
            "af82",
            "6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac"
            "18ff9b538d16f290ae67f760984dc6594a7c15e9716ed28dc027beceea1ec40a",
        },
    };
    for (const auto& v : vectors) {
        uint8_t seed[32]{};
        uint8_t expected_pk[32]{};
        uint8_t derived_pk[32]{};
        uint8_t sig[64]{};
        ARK_CHECK(hex_decode(v.seed_hex, seed, sizeof(seed)));
        ARK_CHECK(hex_decode(v.pub_hex, expected_pk, sizeof(expected_pk)));
        std::vector<uint8_t> msg(std::strlen(v.msg_hex) / 2u);
        if (!msg.empty()) ARK_CHECK(hex_decode(v.msg_hex, msg.data(), msg.size()));

        // Verify seed buffer is NOT mutated/wiped by our wrapper even though Monocypher wipes its local copy!
        uint8_t seed_orig[32]{};
        std::memcpy(seed_orig, seed, sizeof(seed));
        ed25519_public_key(derived_pk, seed);
        ARK_CHECK(std::memcmp(seed, seed_orig, sizeof(seed)) == 0);
        ARK_CHECK(std::memcmp(derived_pk, expected_pk, sizeof(expected_pk)) == 0);

        ed25519_sign(sig, msg.data(), msg.size(), seed);
        ARK_CHECK(std::memcmp(seed, seed_orig, sizeof(seed)) == 0);
        ARK_CHECK(hex_encode(sig, sizeof(sig)) == v.sig_hex);
        ARK_CHECK(ed25519_verify(sig, msg.data(), msg.size(), expected_pk));

        // 1-bit tamper must fail
        uint8_t bad_sig[64]{};
        std::memcpy(bad_sig, sig, sizeof(sig));
        bad_sig[0] ^= 0x01u;
        ARK_CHECK(!ed25519_verify(bad_sig, msg.data(), msg.size(), expected_pk));

        // Non-canonical S >= L malleability check (add curve order L to S) must fail!
        static constexpr uint8_t kOrderL[32] = {
            0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58,
            0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10,
        };
        uint8_t malleable[64]{};
        std::memcpy(malleable, sig, sizeof(sig));
        uint16_t carry = 0;
        for (int i = 0; i < 32; ++i) {
            const uint16_t sum = static_cast<uint16_t>(malleable[32 + i]) + kOrderL[i] + carry;
            malleable[32 + i] = static_cast<uint8_t>(sum & 0xFFu);
            carry = sum >> 8;
        }
        if (carry == 0) {
            ARK_CHECK(!ed25519_verify(malleable, msg.data(), msg.size(), expected_pk));
        }
    }

    // 3. miniz 3.1.2 unconditional DEFLATE support (even on Windows MSVC!) + security enforcement
    ARK_CHECK(SecureZipExtractor::has_zlib_deflate());

    const auto now_ns = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path tmp = fs::temp_directory_path() / ("ark_m9_9_miniz_" + std::to_string(now_ns));
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);

    auto write_deflate_zip = [](const fs::path& dst,
                                const std::vector<std::pair<std::string, std::string>>& entries) -> bool {
        mz_zip_archive zw{};
        if (!mz_zip_writer_init_heap(&zw, 0, 0)) return false;
        bool ok = true;
        for (const auto& [name, body] : entries) {
            if (!mz_zip_writer_add_mem(&zw, name.c_str(), body.data(), body.size(), MZ_BEST_COMPRESSION)) {
                ok = false;
                break;
            }
        }
        void* buf = nullptr;
        size_t sz = 0;
        if (ok && !mz_zip_writer_finalize_heap_archive(&zw, &buf, &sz)) ok = false;
        mz_zip_writer_end(&zw);
        if (ok && buf) {
            std::ofstream ofs(dst, std::ios::binary | std::ios::trunc);
            ofs.write(static_cast<const char*>(buf), static_cast<std::streamsize>(sz));
            ok = ofs.good();
        }
        if (buf) mz_free(buf);
        return ok;
    };

    // 3a. Valid multi-file DEFLATE ZIP extracts with exact bytes
    {
        const std::string big_text(32768, 'A');
        const fs::path ok_zip = tmp / "valid_deflate.zip";
        ARK_CHECK(write_deflate_zip(ok_zip, {{"dir/hello.txt", "Hello miniz DEFLATE!"}, {"dir/big.txt", big_text}}));
        // Confirm real DEFLATE compression actually occurred (file much smaller than 32 KiB)
        ARK_CHECK(fs::file_size(ok_zip) < 2048u);

        const fs::path out_dir = tmp / "out_valid";
        const auto res = SecureZipExtractor::extract(ok_zip.string(), out_dir.string());
        ARK_CHECK(res.ok && res.file_count == 2u && res.total_bytes == big_text.size() + 20u);
        std::ifstream ifs(out_dir / "dir" / "big.txt", std::ios::binary);
        const std::string extracted((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        ARK_CHECK(extracted == big_text);
    }

    // 3b. DEFLATE ZIP bomb (1 MiB zeros -> ~1.5 KiB compressed) aborted mid-stream & partial file deleted!
    {
        const std::string bomb_payload(1024u * 1024u, '\0');
        const fs::path bomb_zip = tmp / "bomb_deflate.zip";
        ARK_CHECK(write_deflate_zip(bomb_zip, {{"bomb.bin", bomb_payload}}));
        ARK_CHECK(fs::file_size(bomb_zip) < 4096u);

        ZipExtractOptions tight;
        tight.max_entry_bytes = 4096u;
        const fs::path out_bomb = tmp / "out_bomb";
        const auto res = SecureZipExtractor::extract(bomb_zip.string(), out_bomb.string(), tight);
        ARK_CHECK(!res.ok && res.error.find("size limit") != std::string::npos);
        ARK_CHECK(!fs::exists(out_bomb / "bomb.bin"));
    }

    // 3c. DEFLATE-compressed ELF and DEX magic payloads blocked mid-stream
    {
        const fs::path elf_zip = tmp / "elf_deflate.zip";
        std::string elf_bytes = "\x7F" "ELF" + std::string(128, '\x00');
        ARK_CHECK(write_deflate_zip(elf_zip, {{"sneaky.dat", elf_bytes}}));
        const auto elf_res = SecureZipExtractor::extract(elf_zip.string(), (tmp / "out_elf").string());
        ARK_CHECK(!elf_res.ok && elf_res.error.find("Blocked executable binary payload") != std::string::npos);
        ARK_CHECK(!fs::exists(tmp / "out_elf" / "sneaky.dat"));

        const fs::path dex_zip = tmp / "dex_deflate.zip";
        std::string dex_bytes = "dex\n035" + std::string(128, '\x00');
        ARK_CHECK(write_deflate_zip(dex_zip, {{"classes.dat", dex_bytes}}));
        const auto dex_res = SecureZipExtractor::extract(dex_zip.string(), (tmp / "out_dex").string());
        ARK_CHECK(!dex_res.ok && dex_res.error.find("Blocked executable binary payload") != std::string::npos);
        ARK_CHECK(!fs::exists(tmp / "out_dex" / "classes.dat"));
    }

    // 3d. DEFLATE ZIP with corrupted CRC-32 rejected cleanly and deletes output
    {
        const fs::path crc_zip = tmp / "bad_crc_deflate.zip";
        ARK_CHECK(write_deflate_zip(crc_zip, {{"payload.txt", "integrity check payload for miniz CRC"}}));
        // Flip CRC-32 byte in local header (offset +14) and central directory entry
        std::ifstream ifs(crc_zip, std::ios::binary);
        std::string raw((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        ifs.close();
        ARK_CHECK(raw.size() > 30u);
        raw[14] = static_cast<char>(static_cast<uint8_t>(raw[14]) ^ 0xFFu);
        const size_t cd_pos = raw.find("PK\x01\x02");
        ARK_CHECK(cd_pos != std::string::npos && cd_pos + 16 < raw.size());
        raw[cd_pos + 16] = static_cast<char>(static_cast<uint8_t>(raw[cd_pos + 16]) ^ 0xFFu);
        std::ofstream ofs(crc_zip, std::ios::binary | std::ios::trunc);
        ofs.write(raw.data(), static_cast<std::streamsize>(raw.size()));
        ofs.close();

        const fs::path out_crc = tmp / "out_crc";
        const auto crc_res = SecureZipExtractor::extract(crc_zip.string(), out_crc.string());
        ARK_CHECK(!crc_res.ok && crc_res.error.find("CRC-32") != std::string::npos);
        ARK_CHECK(!fs::exists(out_crc / "payload.txt"));
    }

    // 4. End-to-end DEFLATE-compressed signed `.amod` verified via Monocypher + miniz together!
    {
        uint8_t seed[32]{};
        for (size_t i = 0; i < 32; ++i) seed[i] = static_cast<uint8_t>(0x31u + i);
        uint8_t pk[32]{};
        ed25519_public_key(pk, seed);
        const std::string pub_hex = hex_encode(pk, sizeof(pk));

        const std::string mod_json =
            R"({"manifest_version":2,"id":"demo.m9_9_deflate","name":"Deflate Mod","version":"1.0.0","loader_api":"^1.0.0","entry_script":"main.lua","permissions":[]})";
        const std::string main_lua = "return 'hello from deflate amod'\n";

        json::JsonObject files_obj;
        auto add_file_meta = [&](const std::string& rel, const std::string& body) {
            json::JsonObject f;
            f.emplace_back("size", json::JsonVal{static_cast<double>(body.size())});
            f.emplace_back("sha256", json::JsonVal{sha256_hex(body.data(), body.size())});
            files_obj.emplace_back(rel, json::JsonVal{std::move(f)});
        };
        add_file_meta("main.lua", main_lua);
        add_file_meta("mod.json", mod_json);

        json::JsonObject pkg_obj;
        pkg_obj.emplace_back("amod_schema", json::JsonVal{1.0});
        pkg_obj.emplace_back("package_type", json::JsonVal{std::string("mod")});
        pkg_obj.emplace_back("id", json::JsonVal{std::string("demo.m9_9_deflate")});
        pkg_obj.emplace_back("version", json::JsonVal{std::string("1.0.0")});
        pkg_obj.emplace_back("loader_api", json::JsonVal{std::string("^1.0.0")});
        pkg_obj.emplace_back("publisher", json::JsonVal{std::string("ark.test")});
        pkg_obj.emplace_back("files", json::JsonVal{std::move(files_obj)});
        const std::string pkg_json = json::serialize(json::JsonVal{std::move(pkg_obj)});

        const std::string sig_msg = std::string(AmodPackageVerifier::kSignatureDomainPrefix) + pkg_json;
        uint8_t sig[64]{};
        ed25519_sign(sig, reinterpret_cast<const uint8_t*>(sig_msg.data()), sig_msg.size(), seed);

        json::JsonObject sig_obj;
        sig_obj.emplace_back("algorithm", json::JsonVal{std::string("ed25519")});
        sig_obj.emplace_back("key_id", json::JsonVal{std::string("m9_9-key")});
        sig_obj.emplace_back("public_key", json::JsonVal{pub_hex});
        sig_obj.emplace_back("package_sha256", json::JsonVal{sha256_hex(pkg_json.data(), pkg_json.size())});
        sig_obj.emplace_back("signature", json::JsonVal{hex_encode(sig, sizeof(sig))});
        const std::string sig_json = json::serialize(json::JsonVal{std::move(sig_obj)});

        const fs::path amod_path = tmp / "demo_deflate.amod";
        ARK_CHECK(write_deflate_zip(amod_path, {
            {"AMOD-META/package.json", pkg_json},
            {"AMOD-META/signature.json", sig_json},
            {"mod.json", mod_json},
            {"main.lua", main_lua},
        }));

        AmodTrustStore trust;
        trust.add_key(AmodTrustedKey{"m9_9-key", "ark.test", pub_hex, false, false});
        AmodVerifyOptions vopts;
        vopts.require_trusted_signature = true;
        const auto vres = AmodPackageVerifier::verify_package(
            amod_path, tmp / "amod_stage", &trust, vopts);
        ARK_CHECK(vres.ok && vres.signature_valid && vres.signed_by_trusted_key);
        ARK_CHECK(vres.metadata.id == "demo.m9_9_deflate");
    }

    fs::remove_all(tmp, ec);
}

void test_untrusted_input_parser_hardening_and_fuzz_corpora() {
    using namespace ark::core;
    using namespace ark::runtime;
    using namespace ark::runtime::data;
    namespace fs = std::filesystem;

    // 1. Strict RFC 8259 JSON hardening (control chars, escapes, surrogates, leading zeros, budgets)
    std::string err;
    const std::string_view bad_cases[] = {
        "{\"a\":\"raw\nnewline\"}",
        "{\"a\":\"raw\t\"}",
        "{\"a\":\"\x01\"}",
        "{\"a\":\"\\x41\"}",
        "{\"a\":\"\\q\"}",
        "{\"a\":\"\\uD800\"}",
        "{\"a\":\"\\uD800abc\"}",
        "{\"a\":\"\\uD800\\u0041\"}",
        "{\"a\":\"\\uDC00\"}",
        "{\"a\":01}",
        "{\"a\":-00}",
        "{\"a\":-01.5}",
    };
    for (std::string_view bad_json : bad_cases) {
        ARK_CHECK(!json::parse(bad_json, &err).has_value());
    }

    // Valid edge cases still parse and round-trip cleanly
    const std::string_view valid_edge_src =
        "{\"z\":0,\"nz\":-0,\"f\":0.5,\"nf\":-0.25,\"s\":\"\\uD83C\\uDFB5\",\"e\":\"\\/\\\"\\b\\f\\n\\r\\t\"}";
    const auto valid_edge = json::parse(valid_edge_src, &err);
    ARK_CHECK(valid_edge.has_value());
    const std::string wire = json::serialize(*valid_edge);
    ARK_CHECK(json::parse(wire, &err).has_value());

    // Deep nesting (>64) & overly long number tokens rejected cleanly without stack overflow
    std::string deep(80, '[');
    deep.append(80, ']');
    ARK_CHECK(!json::parse(deep, &err).has_value());
    std::string huge_num = "1" + std::string(600, '0');
    ARK_CHECK(!json::parse(huge_num, &err).has_value());

    // 2. AFF hardening: non-finite / extreme floats & camera integer overflow must not trigger UB
    {
        const std::string hostile_aff =
            "AudioOffset:99999999999999999999\n"
            "TimingPointDensityFactor:nan\n"
            "-\n"
            "timing(0,inf,nan);\n"
            "(100,1e38);\n"
            "(200,-1e38);\n"
            "(300,nan);\n"
            "camera(2147483640,1e38,-1e38,nan,inf,-inf,0.0,l,2147483640);\n"
            "camera(-2147483640,0,0,0,0,0,0,l,-2147483640);\n"
            "arc(0,1000,0,1,s,0,1,0,none,true)[arctap(100),arctap(999999999999)];\n"
            "unmatched)))(((\n";
        std::vector<std::string> warnings;
        const auto doc = AffDocument::parse(hostile_aff, &warnings);
        const auto st = doc.compute_stats();
        ARK_CHECK(st.tap_count == 3u && st.camera_count == 2u && st.skyline_count == 1u);
        const std::string out = doc.serialize();
        ARK_CHECK(!out.empty());
        ARK_CHECK(out.find("nan") == std::string::npos && out.find("inf") == std::string::npos);
        const auto reparsed = AffDocument::parse(out, nullptr);
        ARK_CHECK(reparsed.events.size() == doc.events.size());
    }

    // 3. Replay all checked-in libFuzzer seed corpora across all 6 parsers
    auto read_all = [](const fs::path& p) -> std::string {
        std::ifstream ifs(p, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    };

    const fs::path corpus_root = fs::path("tests") / "fuzz" / "corpus";
    ARK_CHECK(fs::is_directory(corpus_root));

    size_t replayed_files = 0;
    for (const auto& entry : fs::directory_iterator(corpus_root / "json")) {
        if (!entry.is_regular_file()) continue;
        ++replayed_files;
        const auto parsed = json::parse(read_all(entry.path()), &err);
        ARK_CHECK(parsed.has_value());
        ARK_CHECK(json::parse(json::serialize(*parsed), &err).has_value());
    }
    for (const auto& entry : fs::directory_iterator(corpus_root / "manifest")) {
        if (!entry.is_regular_file()) continue;
        ++replayed_files;
        const auto parsed = ModScanner::parse_manifest_json(read_all(entry.path()), "/fuzz/mod", &err);
        ARK_CHECK(parsed.has_value());
    }
    for (const auto& entry : fs::directory_iterator(corpus_root / "binding_profile")) {
        if (!entry.is_regular_file()) continue;
        ++replayed_files;
        const auto parsed = BindingProfile::parse_json(read_all(entry.path()), &err);
        ARK_CHECK(parsed.has_value());
        ARK_CHECK(BindingProfile::parse_json(parsed->to_json(), &err).has_value());
    }
    for (const auto& entry : fs::directory_iterator(corpus_root / "aff")) {
        if (!entry.is_regular_file()) continue;
        ++replayed_files;
        const auto doc = AffDocument::parse(read_all(entry.path()), nullptr);
        ARK_CHECK(doc.compute_stats().tap_count >= 1u);
        ARK_CHECK(!doc.serialize().empty());
    }
    {
        IpcJsonRpcRouter router;
        router.set_session_token("ark-fuzz-pairing-token-0123456789abcdef");
        router.set_developer_mode(true);
        router.authorize_dev_mod_scope("demo.fuzz");
        for (const auto& entry : fs::directory_iterator(corpus_root / "ipc_jsonrpc")) {
            if (!entry.is_regular_file()) continue;
            ++replayed_files;
            const std::string reply = router.process_request_json(1u, read_all(entry.path()));
            ARK_CHECK(!reply.empty() && json::parse(reply, &err).has_value());
        }
    }
    {
        const fs::path tmp = fs::temp_directory_path() / "ark_m108_corpus_amod";
        std::error_code ec;
        fs::remove_all(tmp, ec);
        fs::create_directories(tmp, ec);
        for (const auto& entry : fs::directory_iterator(corpus_root / "amod_zip")) {
            if (!entry.is_regular_file()) continue;
            ++replayed_files;
            const std::string raw = read_all(entry.path());
            if (!raw.empty() && raw[0] == '{') {
                const auto idx = AmodRepositoryIndex::parse_and_verify(raw);
                ARK_CHECK(idx.ok);
            } else {
                ZipExtractOptions zopts;
                zopts.max_entries = 32u;
                zopts.max_entry_bytes = 65536u;
                zopts.max_total_bytes = 262144u;
                (void)SecureZipExtractor::extract(entry.path().string(), (tmp / "zip").string(), zopts);
                AmodVerifyOptions vopts;
                vopts.max_archive_bytes = 262144u;
                (void)AmodPackageVerifier::verify_package(entry.path(), tmp / "amod", nullptr, vopts);
            }
        }
        fs::remove_all(tmp, ec);
    }
    ARK_CHECK(replayed_files >= 10u);
}

void test_android_readonly_0400_private_dcl_pipeline() {
    namespace fs = std::filesystem;
    using namespace ark::core;
    using namespace ark::core::crypto;
    using namespace ark::runtime;
    using namespace ark::runtime::data;

    auto make_synth_elf64_aarch64_dso = [](uint8_t salt) {
        std::string buf(256, '\0');
        buf[0] = 0x7f;
        buf[1] = 'E';
        buf[2] = 'L';
        buf[3] = 'F';
        buf[4] = 2; // ELFCLASS64
        buf[5] = 1; // ELFDATA2LSB
        buf[6] = 1; // EV_CURRENT
        const uint16_t e_type = 3;      // ET_DYN
        const uint16_t e_machine = 183; // EM_AARCH64
        std::memcpy(buf.data() + 16, &e_type, sizeof(e_type));
        std::memcpy(buf.data() + 18, &e_machine, sizeof(e_machine));
        buf[128] = static_cast<char>(salt);
        return buf;
    };

    auto build_signed_native_amod = [&](const fs::path& out_path,
                                        const std::string& mod_id,
                                        const std::string& version,
                                        const std::string& native_abi,
                                        const std::string& key_id,
                                        const std::string& publisher,
                                        const uint8_t seed[32],
                                        const std::string& so_name,
                                        const std::string& so_bytes) -> bool {
        uint8_t pk[32]{};
        ed25519_public_key(pk, seed);
        const std::string pub_hex = hex_encode(pk, sizeof(pk));

        const std::string mod_json =
            "{\"manifest_version\":2,\"id\":\"" + mod_id + "\",\"name\":\"Signed Native DCL\","
            "\"version\":\"" + version + "\",\"loader_api\":\"^1.2.0\","
            "\"native_entry\":\"" + so_name + "\",\"permissions\":[]}";
        const std::vector<std::pair<std::string, std::string>> payload{
            {"mod.json", mod_json},
            {so_name, so_bytes},
        };

        json::JsonObject files_obj;
        for (const auto& [rel, content] : payload) {
            json::JsonObject fi;
            fi.emplace_back("size", json::JsonVal{static_cast<double>(content.size())});
            fi.emplace_back("sha256", json::JsonVal{sha256_hex(content.data(), content.size())});
            files_obj.emplace_back(rel, json::JsonVal{std::move(fi)});
        }

        json::JsonObject pkg_obj;
        pkg_obj.emplace_back("amod_schema", json::JsonVal{1.0});
        pkg_obj.emplace_back("package_type", json::JsonVal{std::string("mod")});
        pkg_obj.emplace_back("id", json::JsonVal{mod_id});
        pkg_obj.emplace_back("name", json::JsonVal{std::string("Signed Native DCL")});
        pkg_obj.emplace_back("version", json::JsonVal{version});
        pkg_obj.emplace_back("loader_api", json::JsonVal{std::string("^1.2.0")});
        pkg_obj.emplace_back("publisher", json::JsonVal{publisher});
        pkg_obj.emplace_back("key_id", json::JsonVal{key_id});
        pkg_obj.emplace_back("native_abi", json::JsonVal{native_abi});
        pkg_obj.emplace_back("permissions", json::JsonVal{json::JsonArray{}});
        pkg_obj.emplace_back("dependencies", json::JsonVal{json::JsonArray{}});
        pkg_obj.emplace_back("files", json::JsonVal{std::move(files_obj)});
        const std::string pkg_raw = json::serialize(json::JsonVal{std::move(pkg_obj)});

        std::string sign_msg;
        sign_msg.append(AmodPackageVerifier::kSignatureDomainPrefix);
        sign_msg.append(pkg_raw);
        uint8_t sig[64]{};
        ed25519_sign(sig, reinterpret_cast<const uint8_t*>(sign_msg.data()), sign_msg.size(), seed);

        json::JsonObject sig_obj;
        sig_obj.emplace_back("algorithm", json::JsonVal{std::string("ed25519")});
        sig_obj.emplace_back("key_id", json::JsonVal{key_id});
        sig_obj.emplace_back("public_key", json::JsonVal{pub_hex});
        sig_obj.emplace_back("package_sha256", json::JsonVal{sha256_hex(pkg_raw.data(), pkg_raw.size())});
        sig_obj.emplace_back("signature", json::JsonVal{hex_encode(sig, sizeof(sig))});
        const std::string sig_raw = json::serialize(json::JsonVal{std::move(sig_obj)});

        auto entries = payload;
        entries.emplace_back("AMOD-META/package.json", pkg_raw);
        entries.emplace_back("AMOD-META/signature.json", sig_raw);
        return write_stored_zip_archive(out_path, entries);
    };

    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path tmp = fs::temp_directory_path() / ("ark_wp300_private_dcl_" + std::to_string(stamp));
    struct Cleanup {
        fs::path root;
        ~Cleanup() {
            std::error_code ec;
#if defined(_WIN32)
            for (const auto& entry : fs::recursive_directory_iterator(root, ec)) {
                (void)SetFileAttributesW(entry.path().c_str(), FILE_ATTRIBUTE_NORMAL);
            }
#else
            for (const auto& entry : fs::recursive_directory_iterator(root, ec)) {
                (void)::chmod(entry.path().c_str(), 0700);
            }
#endif
            fs::remove_all(root, ec);
        }
    } cleanup{tmp};

    const fs::path base_dir = tmp / "external";
    const fs::path priv_dir = tmp / "internal_files";
    const fs::path mods_dir = base_dir / "mods";
    const fs::path state_file = base_dir / "mods_state.dat";
    fs::create_directories(mods_dir);
    fs::create_directories(priv_dir);

    uint8_t native_seed[32]{};
    for (size_t i = 0; i < 32; ++i) native_seed[i] = static_cast<uint8_t>(0x41u + i);
    uint8_t native_pk[32]{};
    ed25519_public_key(native_pk, native_seed);
    const std::string native_pub_hex = hex_encode(native_pk, sizeof(native_pk));
    const AmodTrustedPublisher trusted_pub{"ark-dcl-v1", "ark.verified", native_pub_hex, true, false};

    const std::string so_bytes = make_synth_elf64_aarch64_dso(0x5au);
    const std::string so_sha = sha256_hex(so_bytes.data(), so_bytes.size());
    const fs::path signed_amod = tmp / "demo.dcl_native-1.0.0.amod";
    ARK_CHECK(build_signed_native_amod(
        signed_amod, "demo.dcl_native", "1.0.0", "arm64-v8a",
        trusted_pub.key_id, trusted_pub.publisher, native_seed, "libdemo_dcl.so", so_bytes));

    auto make_cfg = [&](int& dcl_calls, std::string& last_staged_path, std::string& last_sha) {
        HotReloadConfig cfg;
        cfg.platform = "android-arm64";
        cfg.base_files_dir = base_dir.generic_string();
        cfg.private_files_dir = priv_dir.generic_string();
        cfg.native_abi = "arm64-v8a";
        cfg.supports_private_native_dcl = true;
        cfg.mods_root_dir = mods_dir.generic_string();
        cfg.import_dir = (base_dir / "import").generic_string();
        cfg.state_file_path = state_file.generic_string();
        cfg.trusted_publishers.push_back(trusted_pub);
        cfg.load_native_mod = [](const ModManifest&, std::string& err) {
            err = "Not packaged inside APK lib/arm64-v8a/";
            return false;
        };
        cfg.load_private_dcl_native_mod = [&](const ModManifest&, std::string_view staged,
                                              std::string_view sha, std::string& err) {
            ++dcl_calls;
            last_staged_path = std::string(staged);
            last_sha = std::string(sha);
            return PrivateNativeDclStore::verify_readonly_dcl_file(
                fs::path(staged), PrivateNativeDclStore::native_cache_dir(priv_dir), sha, &err);
        };
        return cfg;
    };

    // 1. Import signed native .amod & verify fail-closed default (allow_unbundled_native_extensions == false)
    {
        int dcl_calls = 0;
        std::string staged_path, staged_sha;
        HotReloadManager mgr(make_cfg(dcl_calls, staged_path, staged_sha));
        mgr.load_initial_mods();
        ARK_CHECK(!mgr.allow_unbundled_native_extensions());

        const auto imp = mgr.import_mod_archive(signed_amod.generic_string());
        ARK_CHECK(imp.imported_count == 1 && imp.requires_restart && imp.error.empty());
        ARK_CHECK(PrivateNativeDclStore::has_attestation(priv_dir, "demo.dcl_native"));
    }

    // 2. Cold boot while opt-in is still disabled -> DCL MUST NOT run, mod awaits opt-in without permanent quarantine
    {
        int dcl_calls = 0;
        std::string staged_path, staged_sha;
        HotReloadManager mgr(make_cfg(dcl_calls, staged_path, staged_sha));
        mgr.load_initial_mods();
        ARK_CHECK(dcl_calls == 0);
        bool found = false;
        for (const auto& m : mgr.list_mods()) {
            if (m.id == "demo.dcl_native") {
                found = true;
                ARK_CHECK(!m.loaded && !m.quarantined && m.requires_restart);
                ARK_CHECK(m.last_error.find("Allow unbundled signed native extensions") != std::string::npos);
            }
        }
        ARK_CHECK(found);

        // User explicitly enables high-risk opt-in -> persisted atomically in mods_state.dat
        std::string err;
        ARK_CHECK(mgr.set_allow_unbundled_native_extensions(true, &err));
        ARK_CHECK(mgr.allow_unbundled_native_extensions());
    }

    // 3. Cold boot after explicit opt-in -> verifies Ed25519 + SHA-256, stages 0400 in native_cache/<sha256>.so & loads
    std::string cached_so_path;
    {
        int dcl_calls = 0;
        std::string staged_path, staged_sha;
        HotReloadManager mgr(make_cfg(dcl_calls, staged_path, staged_sha));
        mgr.load_initial_mods();
        ARK_CHECK(mgr.allow_unbundled_native_extensions());
        ARK_CHECK(dcl_calls == 1);
        ARK_CHECK(staged_sha == so_sha);
        cached_so_path = staged_path;

        const fs::path expected_path =
            PrivateNativeDclStore::native_cache_dir(priv_dir) / (so_sha + ".so");
        ARK_CHECK(fs::weakly_canonical(fs::path(staged_path)) == fs::weakly_canonical(expected_path));

#if defined(_WIN32)
        const DWORD attrs = GetFileAttributesW(expected_path.c_str());
        ARK_CHECK(attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY) != 0);
#else
        struct stat st{};
        ARK_CHECK(::lstat(expected_path.c_str(), &st) == 0);
        ARK_CHECK(S_ISREG(st.st_mode));
        ARK_CHECK((st.st_mode & 0777u) == 0400u);
#endif

        const auto sec = mgr.platform_security_status();
        ARK_CHECK(sec.private_dcl_available && sec.allow_unbundled_native_extensions &&
                  sec.staged_dcl_count == 1u);

        // Diagnostic ZIP v2 exports platform_security.json
        const fs::path diag_zip = tmp / "diag_dcl.zip";
        const auto diag = mgr.export_boot_and_crash_logs(diag_zip.generic_string());
        ARK_CHECK(diag.ok);
        const auto sec_entries = SecureZipExtractor::read_matching_entries(
            diag_zip.generic_string(), "", "platform_security.json");
        ARK_CHECK(sec_entries.size() == 1u &&
                  sec_entries.front().second.find("\"allow_unbundled_native_extensions\":true") != std::string::npos);

        // Export backup while opt-in is enabled (used for non-escalation test below)
        const fs::path backup_zip = tmp / "backup_with_dcl_on.zip";
        ARK_CHECK(mgr.export_full_backup(backup_zip.generic_string()).ok);
    }

    // 4. Negative security test: writable permissions on cached <sha256>.so MUST fail verify_readonly_dcl_file
    {
        const fs::path cached(cached_so_path);
#if defined(_WIN32)
        ARK_CHECK(SetFileAttributesW(cached.c_str(), FILE_ATTRIBUTE_NORMAL) != 0);
#else
        ARK_CHECK(::chmod(cached.c_str(), 0600) == 0);
#endif
        std::string v_err;
        ARK_CHECK(!PrivateNativeDclStore::verify_readonly_dcl_file(
            cached, PrivateNativeDclStore::native_cache_dir(priv_dir), so_sha, &v_err));
        ARK_CHECK(!v_err.empty());
        // Remove tampered-mode cache entry so staging re-reads source for subsequent tests
        std::error_code rm_ec;
        fs::remove(cached, rm_ec);
    }

    // 5. Negative security test: revoked signing key in amod_revocations.json MUST block private DCL
    {
        const fs::path rev_path = base_dir / "amod_revocations.json";
        std::ofstream(rev_path) << R"({"revoked_key_ids":["ark-dcl-v1"]})";
        int dcl_calls = 0;
        std::string staged_path, staged_sha;
        HotReloadManager mgr(make_cfg(dcl_calls, staged_path, staged_sha));
        mgr.load_initial_mods();
        ARK_CHECK(dcl_calls == 0);
        std::error_code rm_ec;
        fs::remove(rev_path, rm_ec);
    }

    // 6. Negative security test: tampered lib*.so on external mods/ MUST fail SHA-256 verification
    {
        const fs::path installed_so = mods_dir / "demo.dcl_native" / "libdemo_dcl.so";
        std::string tampered = so_bytes;
        tampered[200] ^= 0x7fu;
        std::ofstream(installed_so, std::ios::binary | std::ios::trunc)
            .write(tampered.data(), static_cast<std::streamsize>(tampered.size()));
        int dcl_calls = 0;
        std::string staged_path, staged_sha;
        HotReloadManager mgr(make_cfg(dcl_calls, staged_path, staged_sha));
        mgr.load_initial_mods();
        ARK_CHECK(dcl_calls == 0);
    }

    // 7. Negative security test: unsigned .zip native mod has no attestation -> rejected;
    //    and non-ELF64 AArch64 signed payload rejected when targeting arm64-v8a
    {
        const fs::path bad_elf_amod = tmp / "demo.bad_elf-1.0.0.amod";
        ARK_CHECK(build_signed_native_amod(
            bad_elf_amod, "demo.bad_elf", "1.0.0", "arm64-v8a",
            trusted_pub.key_id, trusted_pub.publisher, native_seed, "libbad_elf.so",
            "NOT_AN_ELF_BINARY_PAYLOAD_0123456789012345678901234567890123456789"));
        int dcl_calls = 0;
        std::string staged_path, staged_sha;
        HotReloadManager mgr(make_cfg(dcl_calls, staged_path, staged_sha));
        ARK_CHECK(mgr.import_mod_archive(bad_elf_amod.generic_string()).imported_count == 1);

        HotReloadManager boot_mgr(make_cfg(dcl_calls, staged_path, staged_sha));
        boot_mgr.load_initial_mods();
        ARK_CHECK(dcl_calls == 0);

        // Backup restore must NOT silently escalate allow_unbundled_native_extensions from false -> true
        // and must clear stale native DCL attestations for restored mods.
        ARK_CHECK(boot_mgr.set_allow_unbundled_native_extensions(false));
        ARK_CHECK(!boot_mgr.allow_unbundled_native_extensions());
        const auto restored = boot_mgr.restore_full_backup((tmp / "backup_with_dcl_on.zip").generic_string());
        ARK_CHECK(restored.ok);
        ARK_CHECK(!boot_mgr.allow_unbundled_native_extensions());
        ARK_CHECK(!PrivateNativeDclStore::has_attestation(priv_dir, "demo.dcl_native"));
    }
}

void test_ios_cs_debugged_adaptive_policy() {
    using namespace ark::core;
    using namespace ark::runtime;

    // 1. Stock non-JB iOS without AOT bridge -> WxVTableOnly (strictly fail-closed, zero dynamic code writes)
    {
        const IosCodeSignProbeResult stock{true, kCsFlagValid | kCsFlagHard | kCsFlagKill};
        ARK_CHECK(stock.cs_valid());
        ARK_CHECK(!stock.cs_debugged());
        const auto pol = IosAdaptivePolicy::evaluate(stock, /*aot_static_bridge_bound=*/false);
        ARK_CHECK(pol.mode == IosExecutionMode::WxVTableOnly);
        ARK_CHECK(ios_execution_mode_name(pol.mode) == "wx-vtable-only");
        ARK_CHECK(!pol.cs_debugged);
        ARK_CHECK(!pol.aot_static_bridge);
        ARK_CHECK(!pol.allow_dynamic_wx_inline_fallback);
        ARK_CHECK(!pol.allow_dynamic_wx_code_words);
        ARK_CHECK(pol.wasm_pure_interpreter_only);
    }

    // 2. Stock non-JB iOS with AOT Static Bridge -> WxStaticBridge (AOT-only, zero runtime code writes)
    {
        const IosCodeSignProbeResult stock{true, kCsFlagValid | kCsFlagHard | kCsFlagKill};
        const auto pol = IosAdaptivePolicy::evaluate(stock, /*aot_static_bridge_bound=*/true);
        ARK_CHECK(pol.mode == IosExecutionMode::WxStaticBridge);
        ARK_CHECK(ios_execution_mode_name(pol.mode) == "wx-static-bridge");
        ARK_CHECK(!pol.cs_debugged);
        ARK_CHECK(pol.aot_static_bridge);
        ARK_CHECK(!pol.allow_dynamic_wx_inline_fallback);
        ARK_CHECK(!pol.allow_dynamic_wx_code_words);
        ARK_CHECK(pol.wasm_pure_interpreter_only);
    }

    // 3. SideStore JIT / StikDebug / LiveContainer (CS_DEBUGGED) + AOT Static Bridge -> CsDebuggedHybrid
    {
        const IosCodeSignProbeResult dbg{true, kCsFlagValid | kCsFlagDynamicValid | kCsFlagDebugged};
        ARK_CHECK(dbg.cs_valid());
        ARK_CHECK(dbg.cs_debugged());
        const auto pol = IosAdaptivePolicy::evaluate(dbg, /*aot_static_bridge_bound=*/true);
        ARK_CHECK(pol.mode == IosExecutionMode::CsDebuggedHybrid);
        ARK_CHECK(ios_execution_mode_name(pol.mode) == "cs-debugged-hybrid");
        ARK_CHECK(pol.cs_debugged);
        ARK_CHECK(pol.cs_flags == dbg.cs_flags);
        ARK_CHECK(pol.aot_static_bridge);
        ARK_CHECK(pol.allow_dynamic_wx_inline_fallback);
        ARK_CHECK(pol.allow_dynamic_wx_code_words);
        ARK_CHECK(pol.wasm_pure_interpreter_only);
    }

    // 4. CS_DEBUGGED without AOT Static Bridge -> CsDebuggedDynamic
    {
        const IosCodeSignProbeResult dbg{true, kCsFlagDebugged};
        const auto pol = IosAdaptivePolicy::evaluate(dbg, /*aot_static_bridge_bound=*/false);
        ARK_CHECK(pol.mode == IosExecutionMode::CsDebuggedDynamic);
        ARK_CHECK(ios_execution_mode_name(pol.mode) == "cs-debugged-dynamic");
        ARK_CHECK(pol.cs_debugged);
        ARK_CHECK(!pol.aot_static_bridge);
        ARK_CHECK(pol.allow_dynamic_wx_inline_fallback);
        ARK_CHECK(pol.allow_dynamic_wx_code_words);
        ARK_CHECK(pol.wasm_pure_interpreter_only);
    }

    // 5. Failed csops probe MUST strictly fail-closed even if cs_flags held stale bits
    {
        const IosCodeSignProbeResult failed{false, kCsFlagDebugged | kCsFlagValid};
        ARK_CHECK(!failed.cs_debugged());
        ARK_CHECK(!failed.cs_valid());
        const auto pol = IosAdaptivePolicy::evaluate(failed, /*aot_static_bridge_bound=*/true);
        ARK_CHECK(pol.mode == IosExecutionMode::WxStaticBridge);
        ARK_CHECK(!pol.probe_succeeded);
        ARK_CHECK(!pol.cs_debugged);
        ARK_CHECK(pol.cs_flags == 0u);
        ARK_CHECK(!pol.allow_dynamic_wx_inline_fallback);
        ARK_CHECK(!pol.allow_dynamic_wx_code_words);
    }

    // 6. Explicit adaptive-dynamic disable override keeps WxStaticBridge even under CS_DEBUGGED
    {
        const IosCodeSignProbeResult dbg{true, kCsFlagValid | kCsFlagDebugged};
        const auto pol = IosAdaptivePolicy::evaluate(dbg, /*aot_static_bridge_bound=*/true,
                                                     /*allow_adaptive_dynamic=*/false);
        ARK_CHECK(pol.mode == IosExecutionMode::WxStaticBridge);
        ARK_CHECK(pol.cs_debugged);
        ARK_CHECK(!pol.allow_dynamic_wx_inline_fallback);
        ARK_CHECK(!pol.allow_dynamic_wx_code_words);
    }

    // 7. End-to-end HotReloadManager security status & diagnostic ZIP v2 export for iOS modes
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path tmp = fs::temp_directory_path() / ("ark_wp300_ios_csdbg_" + std::to_string(stamp));
    struct Cleanup {
        fs::path root;
        ~Cleanup() {
            std::error_code ec;
            fs::remove_all(root, ec);
        }
    } cleanup{tmp};
    fs::create_directories(tmp / "mods");

    auto run_ios_diag = [&](const IosCodeSignProbeResult& probe, bool aot_bound,
                            std::string_view expected_mode, bool expected_dbg) {
        const auto pol = IosAdaptivePolicy::evaluate(probe, aot_bound);
        HotReloadConfig cfg;
        cfg.platform = "ios-arm64";
        cfg.native_abi = "arm64";
        cfg.supports_private_native_dcl = false;
        cfg.base_files_dir = tmp.generic_string();
        cfg.mods_root_dir = (tmp / "mods").generic_string();
        cfg.state_file_path = (tmp / "mods_state.dat").generic_string();
        cfg.query_platform_security = [pol]() {
            PlatformSecurityStatus st{};
            st.platform = "ios-arm64";
            st.native_abi = "arm64";
            st.private_dcl_available = false;
            st.aot_static_bridge = pol.aot_static_bridge;
            st.ios_cs_debugged = pol.cs_debugged;
            st.ios_cs_flags = pol.cs_flags;
            st.ios_execution_mode = std::string(ios_execution_mode_name(pol.mode));
            return st;
        };
        HotReloadManager mgr(std::move(cfg));
        const auto sec = mgr.platform_security_status();
        ARK_CHECK(sec.platform == "ios-arm64");
        ARK_CHECK(!sec.private_dcl_available);
        ARK_CHECK(sec.aot_static_bridge == aot_bound);
        ARK_CHECK(sec.ios_cs_debugged == expected_dbg);
        ARK_CHECK(sec.ios_execution_mode == expected_mode);

        const fs::path diag_zip = tmp / (std::string("diag_") + std::string(expected_mode) + ".zip");
        const auto diag = mgr.export_boot_and_crash_logs(diag_zip.generic_string());
        ARK_CHECK(diag.ok);
        const auto entries = SecureZipExtractor::read_matching_entries(
            diag_zip.generic_string(), "", "platform_security.json");
        ARK_CHECK(entries.size() == 1u);
        const auto parsed = json::parse(entries.front().second);
        ARK_CHECK(parsed && parsed->is_obj());
        ARK_CHECK(parsed->find("ios_execution_mode") &&
                  parsed->find("ios_execution_mode")->as_str() == expected_mode);
        ARK_CHECK(parsed->find("ios_cs_debugged") &&
                  parsed->find("ios_cs_debugged")->as_bool() == expected_dbg);
        ARK_CHECK(parsed->find("private_dcl_available") &&
                  !parsed->find("private_dcl_available")->as_bool());
    };

    run_ios_diag({true, kCsFlagValid | kCsFlagHard}, true, "wx-static-bridge", false);
    run_ios_diag({true, kCsFlagValid | kCsFlagDebugged}, true, "cs-debugged-hybrid", true);
}

ARK_REGISTER_TEST(package_trust, test_unified_json_and_hardened_zip);
ARK_REGISTER_TEST(package_trust, test_ed25519_vectors_and_signed_amod_verification);
ARK_REGISTER_TEST(package_trust, test_amod_hot_reload_revocation_and_repository_index);
ARK_REGISTER_TEST(package_trust, test_signed_profile_amod_verification_and_repo_index);
ARK_REGISTER_TEST(package_trust, test_signed_profile_amod_runtime_install_and_next_boot);
ARK_REGISTER_TEST(package_trust, test_monocypher_and_miniz_trust_chain);
ARK_REGISTER_TEST(package_trust, test_untrusted_input_parser_hardening_and_fuzz_corpora);
ARK_REGISTER_TEST(package_trust, test_android_readonly_0400_private_dcl_pipeline);
ARK_REGISTER_TEST(package_trust, test_ios_cs_debugged_adaptive_policy);

} // namespace ark::tests
