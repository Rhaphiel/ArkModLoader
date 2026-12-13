#include "host/builtin_mod_bundle.hpp"

#include "ark/core/fs_utf8.hpp"
#include "miniz.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>

namespace ark::runtime {
namespace {
namespace fs = std::filesystem;

bool decode(const builtin::File& file, std::string& out) {
    if (file.stored_size == file.raw_size) {
        out.assign(static_cast<const char*>(file.data), file.raw_size);
        return true;
    }
    out.resize(file.raw_size);
    mz_ulong size = static_cast<mz_ulong>(file.raw_size);
    const int rc = mz_uncompress(reinterpret_cast<unsigned char*>(out.data()), &size,
                                 static_cast<const unsigned char*>(file.data),
                                 static_cast<mz_ulong>(file.stored_size));
    return rc == MZ_OK && size == file.raw_size;
}

bool safe_cache_target(const fs::path& root, fs::path path) {
    for (;;) {
        std::error_code ec;
        if (fs::is_symlink(fs::symlink_status(path, ec))) return false;
        if (ec && ec != std::errc::no_such_file_or_directory) return false;
        if (path == root) return true;
        const auto parent = path.parent_path();
        if (parent.empty() || parent == path) return false;
        path = parent;
    }
}

bool matches(const fs::path& path, std::string_view data) {
    std::error_code ec;
    if (fs::file_size(path, ec) != data.size() || ec) return false;
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    std::array<char, 16 * 1024> buffer;
    while (!data.empty()) {
        const auto n = std::min(buffer.size(), data.size());
        if (!file.read(buffer.data(), static_cast<std::streamsize>(n)) ||
            data.substr(0, n) != std::string_view(buffer.data(), n)) return false;
        data.remove_prefix(n);
    }
    return true;
}

bool write_file(const fs::path& path, const std::string& data, bool read_only) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    if (ec) return false;
    if (!matches(path, data)) {
        if (read_only && fs::is_regular_file(path, ec)) {
            fs::permissions(path, fs::perms::owner_write, fs::perm_options::add, ec);
            if (ec) return false;
        }
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        file.write(data.data(), static_cast<std::streamsize>(data.size()));
        file.close();
        if (!file) return false;
    }
#if !defined(_WIN32)
    if (read_only) {
        fs::permissions(path, fs::perms::owner_read, fs::perm_options::replace, ec);
        if (ec) return false;
    }
#endif
    return true;
}
} // namespace

bool read_builtin_mod_file(std::string_view path, std::string& out) {
    for (const auto group : {builtin::files(), builtin::fonts()}) {
        for (const auto& file : group) {
            if (path == file.path) return decode(file, out);
        }
    }
    return false;
}

bool extract_builtin_mods(const std::string& target_mods_root_dir, bool overwrite_existing, bool assets_only) {
    if (target_mods_root_dir.empty()) return false;
    const auto root = core::path_from_utf8(target_mods_root_dir);
    if (assets_only && !safe_cache_target(root.parent_path(), root)) return false;
    std::error_code ec;
    fs::create_directories(root, ec);
    if (ec) return false;

    bool ok = true;
    std::string data;
    for (const auto group : {builtin::files(), builtin::fonts()}) {
        for (const auto& file : group) {
            if (assets_only && !std::string_view(file.path).starts_with("ark.mod_manager/assets/")) continue;
            const auto dst = root / core::path_from_utf8(file.path);
            if (assets_only && !safe_cache_target(root, dst)) {
                ok = false;
                continue;
            }
            if (!overwrite_existing && fs::exists(dst, ec)) continue;
            if (!decode(file, data) || !write_file(dst, data, assets_only)) ok = false;
        }
    }
    return ok;
}

} // namespace ark::runtime
