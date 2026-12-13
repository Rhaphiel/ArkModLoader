#pragma once

#include <cstddef>
#include <span>
#include <string>
#include <string_view>

namespace ark::runtime {

bool read_builtin_mod_file(std::string_view path, std::string& out);
bool extract_builtin_mods(const std::string& target_mods_root_dir,
                          bool overwrite_existing = false, bool assets_only = false);

namespace builtin {

// A smaller stored size indicates zlib data. Other files are stored verbatim.
struct File {
    const char* path;
    const void* data;
    std::size_t stored_size;
    std::size_t raw_size;
};

std::span<const File> files() noexcept;
std::span<const File> fonts() noexcept;

} // namespace builtin
} // namespace ark::runtime
