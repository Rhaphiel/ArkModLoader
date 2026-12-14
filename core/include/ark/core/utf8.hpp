#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace ark::core {

inline void append_utf8(std::string& out, uint32_t cp) {
    if (cp < 0x80u) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800u) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp < 0x10000u) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

// Decode text only. The input excludes the BOM; reject NUL and isolated surrogates.
inline std::optional<std::string> utf16_text_to_utf8(std::string_view bytes, bool little_endian, size_t limit) {
    if (bytes.size() % 2 != 0) return std::nullopt;
    const auto unit = [&](size_t i) -> uint32_t {
        const auto lo = static_cast<uint8_t>(bytes[i + (little_endian ? 0 : 1)]);
        const auto hi = static_cast<uint8_t>(bytes[i + (little_endian ? 1 : 0)]);
        return (static_cast<uint32_t>(hi) << 8) | lo;
    };
    std::string out;
    out.reserve(bytes.size() / 2);
    for (size_t i = 0; i < bytes.size(); i += 2) {
        uint32_t cp = unit(i);
        if (cp == 0 || (cp >= 0xDC00 && cp <= 0xDFFF)) return std::nullopt;
        if (cp >= 0xD800 && cp <= 0xDBFF) {
            i += 2;
            if (i == bytes.size()) return std::nullopt;
            const uint32_t low = unit(i);
            if (low < 0xDC00 || low > 0xDFFF) return std::nullopt;
            cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
        }
        append_utf8(out, cp);
        if (out.size() > limit) return std::nullopt;
    }
    return out;
}

} // namespace ark::core
