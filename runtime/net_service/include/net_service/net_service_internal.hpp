#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace ark::runtime::net_detail {

inline constexpr size_t kMaxHeaders = 64;

bool is_supported_method(std::string_view m) noexcept;
bool equals_ascii_ci(std::string_view a, std::string_view b) noexcept;
bool valid_path(std::string_view path, bool allow_percent_encoding) noexcept;
std::string normalize_prefix(std::string_view url);
std::string normalize_api_path_prefix(std::string_view prefix);
std::optional<unsigned> parse_major_game_version(std::string_view game_version) noexcept;

} // namespace ark::runtime::net_detail
