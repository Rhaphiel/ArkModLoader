#pragma once

#include "ark/core/utf8.hpp"
#include "script_host/bindings/lua_bind_common.hpp"

#include <filesystem>
#include <fstream>

namespace ark::runtime::lua_bind {

// Call only after the owning service has resolved and authorized the path.
inline int read_text_asset(lua_State* L, const std::filesystem::path& path, size_t limit, bool allow_empty) {
    const auto fail = [L](const char* reason) {
        lua_pushnil(L);
        lua_pushstring(L, reason);
        return 2;
    };
    std::error_code ec;
    if (path.empty() || !std::filesystem::is_regular_file(path, ec)) return fail("File unavailable");
    const auto size = std::filesystem::file_size(path, ec);
    if (ec || size > limit) return fail("Text asset exceeds size limit");

    std::ifstream in(path, std::ios::binary);
    std::string data(static_cast<size_t>(size), '\0');
    if (!in.read(data.data(), static_cast<std::streamsize>(size))) return fail("Invalid text asset");

    const bool little = data.starts_with("\xFF\xFE");
    if (little || data.starts_with("\xFE\xFF")) {
        auto decoded = core::utf16_text_to_utf8(std::string_view(data).substr(2), little, limit);
        if (!decoded) return fail("Invalid or oversized UTF-16 text asset");
        data = std::move(*decoded);
    }
    if ((!allow_empty && data.empty()) || data.find('\0') != std::string::npos) {
        return fail("Invalid text asset");
    }
    lua_pushlstring(L, data.data(), data.size());
    return 1;
}

} // namespace ark::runtime::lua_bind
