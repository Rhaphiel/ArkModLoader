#pragma once

#include "ark/core/utf8.hpp"

#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace ark::core::json {

/**
 * Unified zero-dependency RFC 8259 UTF-8 JSON DOM, parser & serializer shared
 * across `core/` and `runtime/`.
 */
struct JsonVal;
using JsonArray = std::vector<JsonVal>;
using JsonObject = std::vector<std::pair<std::string, JsonVal>>;

struct JsonVal {
    std::variant<std::nullptr_t, bool, double, std::string, JsonArray, JsonObject> v{nullptr};
    bool has_exact_i64 = false;
    int64_t exact_i64 = 0;

    [[nodiscard]] bool is_null() const noexcept { return std::holds_alternative<std::nullptr_t>(v); }
    [[nodiscard]] bool is_bool() const noexcept { return std::holds_alternative<bool>(v); }
    [[nodiscard]] bool is_num() const noexcept { return std::holds_alternative<double>(v); }
    [[nodiscard]] bool is_str() const noexcept { return std::holds_alternative<std::string>(v); }
    [[nodiscard]] bool is_arr() const noexcept { return std::holds_alternative<JsonArray>(v); }
    [[nodiscard]] bool is_obj() const noexcept { return std::holds_alternative<JsonObject>(v); }

    [[nodiscard]] bool is_int() const noexcept {
        if (has_exact_i64 && is_num()) return true;
        if (const auto* d = std::get_if<double>(&v)) {
            return std::isfinite(*d) && std::trunc(*d) == *d &&
                   *d >= -9007199254740992.0 && *d <= 9007199254740992.0;
        }
        return false;
    }

    [[nodiscard]] bool as_exact_i64(int64_t& out) const noexcept {
        if (!is_num()) return false;
        if (has_exact_i64) {
            out = exact_i64;
            return true;
        }
        if (const auto* d = std::get_if<double>(&v)) {
            if (std::isfinite(*d) && std::trunc(*d) == *d &&
                *d >= -9007199254740992.0 && *d <= 9007199254740992.0) {
                out = static_cast<int64_t>(*d);
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] std::string as_str(std::string_view fallback = {}) const {
        if (const auto* s = std::get_if<std::string>(&v)) return *s;
        return std::string(fallback);
    }

    [[nodiscard]] double as_num(double fallback = 0.0) const noexcept {
        if (const auto* d = std::get_if<double>(&v)) return *d;
        return fallback;
    }

    [[nodiscard]] int64_t as_int(int64_t fallback = 0) const noexcept {
        if (has_exact_i64 && is_num()) return exact_i64;
        if (const auto* d = std::get_if<double>(&v)) {
            if (std::isfinite(*d) &&
                *d >= static_cast<double>(std::numeric_limits<int64_t>::min()) &&
                *d <= 9007199254740992.0) {
                return static_cast<int64_t>(*d);
            }
        }
        return fallback;
    }

    [[nodiscard]] bool as_bool(bool fallback = false) const noexcept {
        if (const auto* b = std::get_if<bool>(&v)) return *b;
        return fallback;
    }

    [[nodiscard]] const JsonArray* as_arr() const noexcept { return std::get_if<JsonArray>(&v); }
    [[nodiscard]] const JsonObject* as_obj() const noexcept { return std::get_if<JsonObject>(&v); }

    /* Last-wins lookup matching RFC 8259 / JS object semantics while preserving field order. */
    [[nodiscard]] const JsonVal* find(std::string_view k) const noexcept {
        const auto* obj = std::get_if<JsonObject>(&v);
        if (!obj) return nullptr;
        for (auto it = obj->rbegin(); it != obj->rend(); ++it) {
            if (it->first == k) return &it->second;
        }
        return nullptr;
    }

    [[nodiscard]] JsonVal* find_mut(std::string_view k) noexcept {
        auto* obj = std::get_if<JsonObject>(&v);
        if (!obj) return nullptr;
        for (auto it = obj->rbegin(); it != obj->rend(); ++it) {
            if (it->first == k) return &it->second;
        }
        return nullptr;
    }
};

inline void serialize_string(std::string_view s, std::string& out) {
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20u) {
                    static constexpr char kHex[] = "0123456789abcdef";
                    out += "\\u00";
                    out.push_back(kHex[(c >> 4) & 0x0Fu]);
                    out.push_back(kHex[c & 0x0Fu]);
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
}

inline void serialize(const JsonVal& val, std::string& out) {
    if (std::holds_alternative<std::nullptr_t>(val.v)) {
        out += "null";
    } else if (const auto* b = std::get_if<bool>(&val.v)) {
        out += (*b ? "true" : "false");
    } else if (const auto* d = std::get_if<double>(&val.v)) {
        if (val.has_exact_i64) {
            out += std::to_string(val.exact_i64);
        } else if (!std::isfinite(*d)) {
            out += "0";
        } else if (std::trunc(*d) == *d && *d >= -9007199254740992.0 && *d <= 9007199254740992.0) {
            out += std::to_string(static_cast<int64_t>(*d));
        } else {
            char buf[64]{};
            const double normalized = (*d == 0.0) ? 0.0 : *d;
            std::snprintf(buf, sizeof(buf), "%.17g", normalized);
            for (char* p = buf; *p != '\0'; ++p) {
                if (*p == ',') *p = '.';
            }
            out += buf;
        }
    } else if (const auto* s = std::get_if<std::string>(&val.v)) {
        serialize_string(*s, out);
    } else if (const auto* arr = std::get_if<JsonArray>(&val.v)) {
        out.push_back('[');
        for (size_t i = 0; i < arr->size(); ++i) {
            if (i > 0) out.push_back(',');
            serialize((*arr)[i], out);
        }
        out.push_back(']');
    } else if (const auto* obj = std::get_if<JsonObject>(&val.v)) {
        out.push_back('{');
        for (size_t i = 0; i < obj->size(); ++i) {
            if (i > 0) out.push_back(',');
            serialize_string((*obj)[i].first, out);
            out.push_back(':');
            serialize((*obj)[i].second, out);
        }
        out.push_back('}');
    }
}

inline std::string serialize(const JsonVal& val) {
    std::string out;
    out.reserve(256);
    serialize(val, out);
    return out;
}

class MiniJsonParser {
public:
    explicit MiniJsonParser(std::string_view src) : s_(src) {
        if (s_.size() >= 3 &&
            static_cast<unsigned char>(s_[0]) == 0xEF &&
            static_cast<unsigned char>(s_[1]) == 0xBB &&
            static_cast<unsigned char>(s_[2]) == 0xBF) {
            pos_ = 3;
        }
    }

    bool parse(JsonVal& out, std::string* err = nullptr) {
        if (s_.size() > kMaxInputBytes) {
            if (err) *err = "JSON input exceeds maximum allowed byte size";
            return false;
        }
        value_count_ = 0;
        skip_ws();
        if (!parse_value(out, 0, err)) return false;
        skip_ws();
        if (pos_ != s_.size()) {
            if (err) *err = "Trailing characters after JSON document";
            return false;
        }
        return true;
    }

private:
    static constexpr int kMaxDepth = 64;
    static constexpr size_t kMaxInputBytes = 16u * 1024u * 1024u;
    static constexpr size_t kMaxValues = 250000u;
    static constexpr size_t kMaxStringBytes = 4u * 1024u * 1024u;
    static constexpr size_t kMaxNumberChars = 512u;
    std::string_view s_;
    size_t pos_ = 0;
    size_t value_count_ = 0;

    void skip_ws() noexcept {
        while (pos_ < s_.size()) {
            const unsigned char c = static_cast<unsigned char>(s_[pos_]);
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') ++pos_;
            else break;
        }
    }

    bool parse_hex4(uint32_t& out) noexcept {
        if (pos_ + 4 > s_.size()) return false;
        uint32_t cp = 0;
        for (int i = 0; i < 4; ++i) {
            const char h = s_[pos_++];
            cp <<= 4;
            if (h >= '0' && h <= '9') cp |= static_cast<uint32_t>(h - '0');
            else if (h >= 'a' && h <= 'f') cp |= static_cast<uint32_t>(h - 'a' + 10);
            else if (h >= 'A' && h <= 'F') cp |= static_cast<uint32_t>(h - 'A' + 10);
            else return false;
        }
        out = cp;
        return true;
    }

    bool parse_value(JsonVal& out, int depth, std::string* err) {
        if (depth > kMaxDepth) {
            if (err) *err = "JSON nesting depth exceeded";
            return false;
        }
        if (++value_count_ > kMaxValues) {
            if (err) *err = "JSON value count limit exceeded";
            return false;
        }
        skip_ws();
        if (pos_ >= s_.size()) {
            if (err) *err = "Unexpected end of JSON";
            return false;
        }
        const char c = s_[pos_];
        if (c == '{') return parse_object(out, depth + 1, err);
        if (c == '[') return parse_array(out, depth + 1, err);
        if (c == '"') {
            std::string str;
            if (!parse_string(str, err)) return false;
            out.v = std::move(str);
            return true;
        }
        if (c == 't' && s_.substr(pos_, 4) == "true") {
            pos_ += 4;
            out.v = true;
            return true;
        }
        if (c == 'f' && s_.substr(pos_, 5) == "false") {
            pos_ += 5;
            out.v = false;
            return true;
        }
        if (c == 'n' && s_.substr(pos_, 4) == "null") {
            pos_ += 4;
            out.v = nullptr;
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            return parse_number(out, err);
        }
        if (err) *err = "Unexpected JSON token";
        return false;
    }

    bool parse_string(std::string& out, std::string* err) {
        if (pos_ >= s_.size() || s_[pos_] != '"') return false;
        ++pos_;
        out.clear();
        while (pos_ < s_.size()) {
            const unsigned char uc = static_cast<unsigned char>(s_[pos_++]);
            const char c = static_cast<char>(uc);
            if (c == '"') return true;
            if (uc < 0x20u) {
                if (err) *err = "Unescaped control character in JSON string";
                return false;
            }
            if (out.size() >= kMaxStringBytes) {
                if (err) *err = "JSON string length limit exceeded";
                return false;
            }
            if (c == '\\') {
                if (pos_ >= s_.size()) break;
                const char esc = s_[pos_++];
                switch (esc) {
                    case '"': case '\\': case '/': out.push_back(esc); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        uint32_t cp = 0;
                        if (!parse_hex4(cp)) {
                            if (err) *err = "Invalid unicode escape";
                            return false;
                        }
                        if (cp >= 0xD800u && cp <= 0xDBFFu) {
                            if (pos_ + 6 > s_.size() || s_[pos_] != '\\' || s_[pos_ + 1] != 'u') {
                                if (err) *err = "Unpaired UTF-16 high surrogate in JSON string";
                                return false;
                            }
                            pos_ += 2;
                            uint32_t low = 0;
                            if (!parse_hex4(low) || low < 0xDC00u || low > 0xDFFFu) {
                                if (err) *err = "Invalid UTF-16 low surrogate in JSON string";
                                return false;
                            }
                            cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
                        } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                            if (err) *err = "Unpaired UTF-16 low surrogate in JSON string";
                            return false;
                        }
                        append_utf8(out, cp);
                        break;
                    }
                    default:
                        if (err) *err = "Invalid escape sequence in JSON string";
                        return false;
                }
            } else {
                out.push_back(c);
            }
        }
        if (err) *err = "Unterminated JSON string";
        return false;
    }

    bool parse_number(JsonVal& out, std::string* err) {
        const size_t start = pos_;
        if (s_[pos_] == '-') ++pos_;
        const size_t int_start = pos_;
        while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
        if (pos_ == int_start) {
            if (err) *err = "Invalid JSON number";
            return false;
        }
        if (s_[int_start] == '0' && pos_ > int_start + 1) {
            if (err) *err = "Leading zeros are not allowed in JSON numbers";
            return false;
        }
        bool is_float_syntax = false;
        if (pos_ < s_.size() && s_[pos_] == '.') {
            is_float_syntax = true;
            ++pos_;
            const size_t frac_start = pos_;
            while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
            if (pos_ == frac_start) {
                if (err) *err = "Invalid JSON fractional number";
                return false;
            }
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            is_float_syntax = true;
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            const size_t exp_start = pos_;
            while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
            if (pos_ == exp_start) {
                if (err) *err = "Invalid JSON exponent";
                return false;
            }
        }
        if (pos_ - start > kMaxNumberChars) {
            if (err) *err = "JSON number token exceeds maximum length";
            return false;
        }
        const std::string_view token = s_.substr(start, pos_ - start);
        out.has_exact_i64 = false;
        out.exact_i64 = 0;
        if (!is_float_syntax) {
            int64_t iv = 0;
            const auto res = std::from_chars(token.data(), token.data() + token.size(), iv);
            if (res.ec == std::errc{} && res.ptr == token.data() + token.size()) {
                out.v = static_cast<double>(iv);
                out.has_exact_i64 = true;
                out.exact_i64 = iv;
                return true;
            }
        }
        std::string num_str(token);
        char* endp = nullptr;
        const double val = std::strtod(num_str.c_str(), &endp);
        if (!endp || *endp != '\0' || !std::isfinite(val)) {
            if (err) *err = "Invalid JSON number: " + num_str;
            return false;
        }
        out.v = val;
        return true;
    }

    bool parse_array(JsonVal& out, int depth, std::string* err) {
        ++pos_; // '['
        JsonArray arr;
        skip_ws();
        if (pos_ < s_.size() && s_[pos_] == ']') {
            ++pos_;
            out.v = std::move(arr);
            return true;
        }
        while (pos_ < s_.size()) {
            JsonVal elem;
            if (!parse_value(elem, depth, err)) return false;
            arr.push_back(std::move(elem));
            skip_ws();
            if (pos_ < s_.size() && s_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (pos_ < s_.size() && s_[pos_] == ']') {
                ++pos_;
                out.v = std::move(arr);
                return true;
            }
            break;
        }
        if (err) *err = "Expected ',' or ']' in JSON array";
        return false;
    }

    bool parse_object(JsonVal& out, int depth, std::string* err) {
        ++pos_; // '{'
        JsonObject obj;
        skip_ws();
        if (pos_ < s_.size() && s_[pos_] == '}') {
            ++pos_;
            out.v = std::move(obj);
            return true;
        }
        while (pos_ < s_.size()) {
            skip_ws();
            std::string key;
            if (!parse_string(key, err)) {
                if (err && err->empty()) *err = "Expected string key in JSON object";
                return false;
            }
            skip_ws();
            if (pos_ >= s_.size() || s_[pos_] != ':') {
                if (err) *err = "Expected ':' after JSON key";
                return false;
            }
            ++pos_;
            JsonVal val;
            if (!parse_value(val, depth, err)) return false;
            obj.emplace_back(std::move(key), std::move(val));
            skip_ws();
            if (pos_ < s_.size() && s_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (pos_ < s_.size() && s_[pos_] == '}') {
                ++pos_;
                out.v = std::move(obj);
                return true;
            }
            break;
        }
        if (err) *err = "Expected ',' or '}' in JSON object";
        return false;
    }
};

[[nodiscard]] inline std::optional<JsonVal> parse(std::string_view src, std::string* err = nullptr) {
    JsonVal root;
    if (!MiniJsonParser(src).parse(root, err)) return std::nullopt;
    return root;
}

} // namespace ark::core::json
