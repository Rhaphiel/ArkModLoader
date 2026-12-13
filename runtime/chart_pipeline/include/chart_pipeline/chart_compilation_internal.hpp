#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

namespace ark::runtime {

class ChartCompilationService;

namespace chart_pipeline_detail {

struct RawPtrVec {
    void** begin = nullptr;
    void** end = nullptr;
    void** cap = nullptr;
};

template <typename T>
inline T read_at(const void* p, size_t off) noexcept {
    T val{};
    std::memcpy(&val, static_cast<const uint8_t*>(p) + off, sizeof(T));
    return val;
}

template <typename T>
inline void write_at(void* p, size_t off, const T& val) noexcept {
    std::memcpy(static_cast<uint8_t*>(p) + off, &val, sizeof(T));
}

inline bool safe_ptr_vec_count(const RawPtrVec& v, size_t& out_count) noexcept {
    const uintptr_t b = reinterpret_cast<uintptr_t>(v.begin);
    const uintptr_t e = reinterpret_cast<uintptr_t>(v.end);
    const uintptr_t c = reinterpret_cast<uintptr_t>(v.cap);
    if (b == 0 && e == 0) {
        out_count = 0;
        return true;
    }
    if (b > e || e > c || ((e - b) % sizeof(void*)) != 0) return false;
    const size_t n = static_cast<size_t>((e - b) / sizeof(void*));
    if (n > 250000u) return false;
    out_count = n;
    return true;
}

inline std::string rtti_name_of(const void* obj) {
    if (!obj) return {};
    const auto* vt = read_at<const uintptr_t*>(obj, 0);
    if (!vt) return {};
    const uintptr_t ti = vt[-1];
    if (!ti) return {};
    uintptr_t raw_name = read_at<uintptr_t>(reinterpret_cast<const void*>(ti), 8);
    if constexpr (sizeof(uintptr_t) == 8) {
        raw_name &= ~(uintptr_t{1} << 63); /* Strip Apple ARM64 _LIBCXXABI_NON_UNIQUE_RTTI_BIT */
    }
    const char* name = reinterpret_cast<const char*>(raw_name);
    if (!name) return {};
    size_t len = 0;
    while (len < 96 && name[len] != '\0') ++len;
    return std::string(name, len);
}

ChartCompilationService* active_chart_pipeline_instance() noexcept;

} // namespace chart_pipeline_detail
} // namespace ark::runtime
