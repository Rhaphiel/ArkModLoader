#pragma once

#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>

#include "support/test_assert.hpp"

namespace ark::tests::files {

namespace fs = std::filesystem;

inline fs::path make_temp_dir(const char* prefix) {
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto dir = fs::temp_directory_path() / (std::string(prefix) + "_" + std::to_string(now));
    if (!fs::create_directory(dir)) throw std::runtime_error("Test directory already exists");
    return dir;
}

inline void write_text_file(const fs::path& p, const std::string& content) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
    ARK_CHECK(ofs.is_open());
    ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
    ARK_CHECK(ofs.good());
}

inline std::string read_text_file(const fs::path& p) {
    std::ifstream ifs(p, std::ios::binary);
    if (!ifs.is_open()) return {};
    std::ostringstream ss;
    ss << ifs.rdbuf();
    return ss.str();
}

} // namespace ark::tests::files
