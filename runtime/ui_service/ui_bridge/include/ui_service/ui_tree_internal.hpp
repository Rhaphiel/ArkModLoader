#pragma once

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "cocos312/game_string.hpp"

namespace ark::runtime::ui_tree_detail {

inline std::string read_game_str(const void* gs_ptr) {
    if (!gs_ptr) return {};
    bindings::GameStdString gs{};
    std::memcpy(&gs, gs_ptr, sizeof(gs));
    const std::string_view sv = gs.view();
    if (sv.size() > 4096) return {};
    return std::string(sv);
}

inline void copy_cstr(char* dst, size_t cap, std::string_view src) noexcept {
    if (!dst || cap == 0) return;
    const size_t n = std::min(src.size(), cap - 1);
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

inline bool icontains(std::string_view haystack, std::string_view needle) noexcept {
    if (needle.empty()) return true;
    if (needle.size() > haystack.size()) return false;
    for (size_t i = 0; i + needle.size() <= haystack.size(); ++i) {
        bool ok = true;
        for (size_t j = 0; j < needle.size(); ++j) {
            if (std::tolower(static_cast<unsigned char>(haystack[i + j])) !=
                std::tolower(static_cast<unsigned char>(needle[j]))) {
                ok = false;
                break;
            }
        }
        if (ok) return true;
    }
    return false;
}

const std::vector<void*>& active_csb_roots() noexcept;

} // namespace ark::runtime::ui_tree_detail
