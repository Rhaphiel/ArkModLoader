#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"
#include "lua_projection/text_asset.hpp"

#include "ark/core/fs_utf8.hpp"
#include "platform_bridge/platform_bridge_service.hpp"
#include "storage_service/mod_storage_port.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

namespace ark::runtime {
namespace {

namespace fs = std::filesystem;
using lua_bind::get_host;
using lua_bind::caller_mod_id;

int failed(lua_State* L, const char* message) {
    lua_pushnil(L);
    lua_pushstring(L, message);
    return 2;
}

std::string_view check_string(lua_State* L, int index) {
    size_t size = 0;
    const char* data = luaL_checklstring(L, index, &size);
    return {data, size};
}

bool within(const fs::path& root, const fs::path& target) {
    if (root.empty()) return false;
    return std::mismatch(root.begin(), root.end(), target.begin(), target.end()).first == root.end();
}

bool safe_import_path(std::string_view path) {
    return PlatformBridgeService::is_safe_relative_entry_path(path) &&
           !PlatformBridgeService::is_blocked_executable_filename(path);
}

fs::path resolve_import(const PlatformBridgeStatus& status, std::string_view owner,
                        std::string_view mod_files_root,
                        std::string_view directory, std::string_view relative) {
    if (directory.empty() || directory.find('\0') != std::string_view::npos) return {};
    if (!relative.empty() && !safe_import_path(relative)) return {};
    std::error_code ec;
    const auto base = fs::canonical(core::path_from_utf8(directory), ec);
    if (ec || !fs::is_directory(base, ec)) return {};
    const auto staging = status.staging_root.empty() ? fs::path{} : fs::canonical(core::path_from_utf8(status.staging_root), ec);
    ec.clear();
    fs::path store;
    if (!status.store_root.empty() && PlatformBridgeService::is_valid_store_token(owner)) {
        store = fs::canonical(core::path_from_utf8(status.store_root) / core::path_from_utf8(owner), ec);
    }
    ec.clear();
    fs::path mod_data;
    if (!mod_files_root.empty()) {
        mod_data = fs::canonical(core::path_from_utf8(mod_files_root), ec);
    }
    if (!within(staging, base) && !within(store, base) && !within(mod_data, base)) return {};
    if (relative.empty()) return base;
    const auto path = fs::canonical(base / core::path_from_utf8(relative), ec);
    return !ec && within(base, path) ? path : fs::path{};
}

std::string resolve_mod_files_root(LuaScriptHost* host, std::string_view owner) {
    if (!host) return {};
    if (auto* storage = host->service<IModStoragePort>()) {
        return storage->mod_files_root(owner);
    }
    return {};
}

uint16_t read_be16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>((static_cast<uint32_t>(p[0]) << 8) | static_cast<uint32_t>(p[1]));
}

uint32_t read_be32(const uint8_t* p) noexcept {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

uint32_t read_le32(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

struct MediaHeaderInfo {
    const char* format = "";
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t channels = 0;
    uint32_t sample_rate = 0;
};

bool validate_ogg_vorbis(const std::vector<uint8_t>& buf, MediaHeaderInfo& out) noexcept {
    if (buf.size() < 58u) return false;
    const uint8_t* p = buf.data();
    if (std::memcmp(p, "OggS", 4) != 0 || p[4] != 0u) return false;
    if ((p[5] & 0x02u) == 0u) return false; /* First page must carry BOS flag */
    const size_t num_seg = p[26];
    if (num_seg == 0u) return false;
    const size_t payload_off = 27u + num_seg;
    if (payload_off + 30u > buf.size()) return false;
    size_t page_payload = 0;
    for (size_t i = 0; i < num_seg; ++i) page_payload += p[27u + i];
    if (page_payload < 30u) return false;
    const uint8_t* v = p + payload_off;
    if (v[0] != 0x01u || std::memcmp(v + 1, "vorbis", 6) != 0) return false;
    const uint32_t ver = read_le32(v + 7);
    const uint8_t ch = v[11];
    const uint32_t rate = read_le32(v + 12);
    const uint8_t framing = v[29];
    if (ver != 0u || ch < 1u || ch > 8u || rate < 8000u || rate > 192000u || (framing & 1u) == 0u) {
        return false;
    }
    out.format = "ogg_vorbis";
    out.channels = ch;
    out.sample_rate = rate;
    return true;
}

bool validate_png(const std::vector<uint8_t>& buf, MediaHeaderInfo& out) noexcept {
    static constexpr uint8_t kPngSig[8] = {0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au};
    if (buf.size() < 29u) return false;
    const uint8_t* p = buf.data();
    if (std::memcmp(p, kPngSig, 8) != 0) return false;
    if (read_be32(p + 8) != 13u || std::memcmp(p + 12, "IHDR", 4) != 0) return false;
    const uint32_t w = read_be32(p + 16);
    const uint32_t h = read_be32(p + 20);
    const uint8_t bd = p[24];
    const uint8_t ct = p[25];
    const uint8_t comp = p[26];
    const uint8_t filt = p[27];
    const uint8_t interlace = p[28];
    const bool valid_bd = (bd == 1u || bd == 2u || bd == 4u || bd == 8u || bd == 16u);
    const bool valid_ct = (ct == 0u || ct == 2u || ct == 3u || ct == 4u || ct == 6u);
    if (w < 1u || w > 8192u || h < 1u || h > 8192u || !valid_bd || !valid_ct ||
        comp != 0u || filt != 0u || interlace > 1u) {
        return false;
    }
    out.format = "png";
    out.width = w;
    out.height = h;
    return true;
}

bool validate_jpeg(const std::vector<uint8_t>& buf, MediaHeaderInfo& out) noexcept {
    if (buf.size() < 4u) return false;
    const uint8_t* p = buf.data();
    if (p[0] != 0xFFu || p[1] != 0xD8u) return false;
    size_t pos = 2u;
    while (pos + 1u < buf.size()) {
        if (p[pos] != 0xFFu) return false;
        while (pos < buf.size() && p[pos] == 0xFFu) ++pos;
        if (pos >= buf.size()) return false;
        const uint8_t marker = p[pos++];
        if (marker == 0x00u || marker == 0x01u || (marker >= 0xD0u && marker <= 0xD8u)) continue;
        if (marker == 0xD9u || marker == 0xDAu) return false;
        if (pos + 2u > buf.size()) return false;
        const uint16_t seg_len = read_be16(p + pos);
        if (seg_len < 2u || pos + seg_len > buf.size()) return false;
        const bool is_sof = (marker >= 0xC0u && marker <= 0xCFu &&
                             marker != 0xC4u && marker != 0xC8u && marker != 0xCCu);
        if (is_sof) {
            if (seg_len < 8u) return false;
            const uint8_t prec = p[pos + 2u];
            const uint16_t h = read_be16(p + pos + 3u);
            const uint16_t w = read_be16(p + pos + 5u);
            const uint8_t comps = p[pos + 7u];
            if (prec < 8u || prec > 16u || w < 1u || w > 8192u || h < 1u || h > 8192u ||
                (comps != 1u && comps != 3u && comps != 4u)) {
                return false;
            }
            out.format = "jpeg";
            out.width = w;
            out.height = h;
            return true;
        }
        pos += seg_len;
    }
    return false;
}

bool validate_mp4(const std::vector<uint8_t>& buf, uint64_t file_size, MediaHeaderInfo& out) noexcept {
    if (buf.size() < 12u) return false;
    const uint8_t* p = buf.data();
    if (std::memcmp(p + 4, "ftyp", 4) != 0) return false;
    const uint32_t box_size = read_be32(p);
    if (box_size < 12u || box_size > file_size) return false;
    for (int i = 8; i < 12; ++i) {
        if (p[i] < 0x20u || p[i] > 0x7Eu) return false;
    }
    out.format = "mp4";
    return true;
}

} // namespace

int lua_platform_import_entries(lua_State* L) {
    const auto directory = check_string(L, 1);
    auto* host = get_host(L);
    if (!host || !host->service<PlatformBridgeService>() ||
        !host->has_capability(caller_mod_id(L), ARK_CAP_FILE_IMPORT)) {
        return failed(L, "Import requires file_import");
    }
    const auto owner = caller_mod_id(L);
    const auto root = resolve_import(host->service<PlatformBridgeService>()->status(),
                                     owner, resolve_mod_files_root(host, owner), directory, {});
    if (root.empty()) return failed(L, "Invalid import directory");

    std::error_code ec;
    lua_newtable(L);
    size_t count = 0;
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        const auto status = it->symlink_status(ec);
        if (ec) break;
        if (++count > 8192) return failed(L, "Import directory has too many entries");
        const auto name = core::path_to_generic_utf8(it->path().filename());
        if (!safe_import_path(name)) continue;
        const char* kind = fs::is_directory(status) ? "directory" : fs::is_regular_file(status) ? "file" : nullptr;
        if (!kind) continue;
        lua_pushlstring(L, name.data(), name.size());
        lua_pushstring(L, kind);
        lua_rawset(L, -3);
    }
    if (ec) return failed(L, "Cannot enumerate import directory");
    return 1;
}

int lua_platform_read_import_text(lua_State* L) {
    const auto directory = check_string(L, 1);
    const auto relative = check_string(L, 2);
    auto* host = get_host(L);
    if (!host || !host->service<PlatformBridgeService>() ||
        !host->has_capability(caller_mod_id(L), ARK_CAP_FILE_IMPORT)) {
        return failed(L, "Import requires file_import");
    }
    const auto owner = caller_mod_id(L);
    const auto path = resolve_import(host->service<PlatformBridgeService>()->status(),
                                     owner, resolve_mod_files_root(host, owner), directory, relative);
    const size_t limit = relative.ends_with(".aff") ? 16 * 1024 * 1024 : 2 * 1024 * 1024;
    return lua_bind::read_text_asset(L, path, limit, /*allow_empty=*/true);
}

int lua_platform_validate_import_media(lua_State* L) {
    const auto directory = check_string(L, 1);
    const auto relative = check_string(L, 2);
    const auto kind = check_string(L, 3);
    auto* host = get_host(L);
    if (!host || !host->service<PlatformBridgeService>() ||
        !host->has_capability(caller_mod_id(L), ARK_CAP_FILE_IMPORT)) {
        return failed(L, "Import requires file_import");
    }
    const auto owner = caller_mod_id(L);
    const auto path = resolve_import(host->service<PlatformBridgeService>()->status(),
                                     owner, resolve_mod_files_root(host, owner), directory, relative);
    std::error_code ec;
    if (path.empty() || !fs::is_regular_file(path, ec)) return failed(L, "Media file unavailable");
    const uint64_t size = fs::file_size(path, ec);
    if (ec || size == 0 || size > 256ull * 1024ull * 1024ull) {
        return failed(L, "Media file empty or exceeds size limit");
    }
    const size_t read_limit = (kind == "image") ? (512u * 1024u) : (64u * 1024u);
    const size_t to_read = static_cast<size_t>(std::min<uint64_t>(size, read_limit));
    std::vector<uint8_t> buf(to_read);
    std::ifstream in(path, std::ios::binary);
    if (!in || !in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(to_read))) {
        return failed(L, "Cannot read media header");
    }
    if (PlatformBridgeService::has_blocked_binary_magic(buf.data(), buf.size())) {
        return failed(L, "Blocked executable binary magic");
    }

    MediaHeaderInfo info{};
    bool ok = false;
    if (kind == "ogg") {
        ok = validate_ogg_vorbis(buf, info);
        if (!ok) return failed(L, "Invalid OGG Vorbis audio header");
    } else if (kind == "image") {
        ok = validate_png(buf, info) || validate_jpeg(buf, info);
        if (!ok) return failed(L, "Invalid PNG or JPEG image header");
    } else if (kind == "video") {
        ok = validate_mp4(buf, size, info);
        if (!ok) return failed(L, "Invalid MP4 video header");
    } else {
        return failed(L, "Unsupported media kind");
    }

    lua_newtable(L);
    lua_pushstring(L, info.format);                       lua_setfield(L, -2, "format");
    lua_pushinteger(L, static_cast<lua_Integer>(size));   lua_setfield(L, -2, "size");
    if (info.width > 0) {
        lua_pushinteger(L, static_cast<lua_Integer>(info.width));  lua_setfield(L, -2, "width");
        lua_pushinteger(L, static_cast<lua_Integer>(info.height)); lua_setfield(L, -2, "height");
    }
    if (info.channels > 0) {
        lua_pushinteger(L, static_cast<lua_Integer>(info.channels));    lua_setfield(L, -2, "channels");
        lua_pushinteger(L, static_cast<lua_Integer>(info.sample_rate)); lua_setfield(L, -2, "sample_rate");
    }
    return 1;
}

int lua_platform_ensure_import_dropzone(lua_State* L) {
    auto* host = get_host(L);
    if (!host || !host->service<PlatformBridgeService>() ||
        !host->has_capability(caller_mod_id(L), ARK_CAP_FILE_IMPORT)) {
        return failed(L, "Import requires file_import");
    }
    const auto status = host->service<PlatformBridgeService>()->status();
    if (status.staging_root.empty()) return failed(L, "Staging root unavailable");
    std::error_code ec;
    const auto dropzone = core::path_from_utf8(status.staging_root) / "dropzone";
    fs::create_directories(dropzone, ec);
    if (ec) return failed(L, "Cannot create import dropzone");
    const auto canonical = fs::canonical(dropzone, ec);
    if (ec) return failed(L, "Cannot resolve import dropzone");
    const auto str = core::path_to_generic_utf8(canonical);
    lua_pushlstring(L, str.data(), str.size());
    return 1;
}

int lua_platform_release_import_stage(lua_State* L) {
    const auto directory = check_string(L, 1);
    auto* host = get_host(L);
    if (!host || !host->service<PlatformBridgeService>() ||
        !host->has_capability(caller_mod_id(L), ARK_CAP_FILE_IMPORT)) {
        return failed(L, "Import requires file_import");
    }
    const auto status = host->service<PlatformBridgeService>()->status();
    const auto stage = resolve_import(status, caller_mod_id(L), {}, directory, {});
    std::error_code ec;
    const auto root = status.staging_root.empty() ? fs::path{} : fs::canonical(core::path_from_utf8(status.staging_root), ec);
    const auto stage_name = core::path_to_generic_utf8(stage.filename());
    if (ec || root.empty() || stage.empty() || stage.parent_path() != root ||
        (!stage_name.starts_with("tmp_") && !stage_name.starts_with("pick_"))) {
        return failed(L, "Invalid picker staging root");
    }
    fs::remove_all(stage, ec);
    if (ec) return failed(L, "Could not remove staging files");
    lua_pushboolean(L, true);
    return 1;
}

int lua_platform_verify_assets(lua_State* L) {
    const auto item = check_string(L, 1);
    auto* host = get_host(L);
    if (!host || !host->service<PlatformBridgeService>() ||
        !host->has_capability(caller_mod_id(L), ARK_CAP_FILE_IMPORT)) {
        return failed(L, "Asset verification requires file_import");
    }
    std::string error;
    if (!host->service<PlatformBridgeService>()->store_verify(caller_mod_id(L), item, &error)) {
        return failed(L, error.c_str());
    }
    lua_pushboolean(L, true);
    return 1;
}

#include "generated/idl_import_assets_lua_bind.generated.hpp"

namespace lua_bind {

void register_import_assets(ILuaBindingRegistrar& reg) {
    idl_register_import_assets(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
