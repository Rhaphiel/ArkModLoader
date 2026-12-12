#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ark/core/hal.hpp"

namespace ark::core {

struct BaseClassLink {
    std::string name;
    int64_t byte_offset = 0;
    bool is_virtual = false;
};

struct ResolvedClass {
    std::string rtti_name;
    uintptr_t typeinfo_vaddr = 0;
    uintptr_t vtable_vaddr = 0; /* Points to vfunc[0] (the vptr stored in object instances) */
    std::vector<BaseClassLink> bases;
    std::vector<uintptr_t> vfuncs;
    size_t vtable_prefix_slots = 2;

    [[nodiscard]] size_t vfunc_count() const noexcept { return vfuncs.size(); }
    [[nodiscard]] std::optional<uintptr_t> slot_vaddr(size_t index) const noexcept {
        if (index >= vfuncs.size()) return std::nullopt;
        return vtable_vaddr + index * sizeof(uintptr_t);
    }
};

struct VTableOverrideDiff {
    size_t slot_index = 0;
    uintptr_t base_fn = 0;
    uintptr_t derived_fn = 0;
};

struct CoreTargetProbeResult {
    size_t special_scene_count = 0;
    size_t resolved_p0_targets = 0;
    size_t missing_p0_targets = 0;
    std::vector<std::string> missing_target_names;
};

/**
 * Cross-platform Itanium C++ ABI RTTI & VTable runtime resolver.
 *
 * Works identically on:
 *  - Android AArch64 ELF (.rodata + .data.rel.ro + .text)
 *  - iOS ARM64 Mach-O (__TEXT,__const + __DATA_CONST,__const + __TEXT,__text)
 *  - Host unit test / offline ELF buffer
 */
class RttiResolver {
public:
    explicit RttiResolver(const IBinaryImage& image);

    /**
     * Indexes all discoverable live C++ classes with primary vtables.
     * Returns the number of resolved classes.
     */
    size_t build_index();

    [[nodiscard]] size_t class_count() const noexcept { return classes_.size(); }
    [[nodiscard]] const IBinaryImage& image() const noexcept { return image_; }
    [[nodiscard]] const std::unordered_map<std::string, ResolvedClass>& classes() const noexcept { return classes_; }
    [[nodiscard]] const ResolvedClass* find_class(std::string_view rtti_name) const;
    [[nodiscard]] bool is_derived_from(std::string_view derived_name, std::string_view base_name) const;
    [[nodiscard]] std::vector<std::string> find_classes_with_prefix(std::string_view prefix) const;

    /**
     * Computes overridden virtual slots between a derived class and its base class.
     */
    [[nodiscard]] std::vector<VTableOverrideDiff> diff_overrides(
        std::string_view derived_name,
        std::string_view base_name) const;

    /**
     * Validates an Itanium ABI _ZTS string (e.g. "9GameScene" -> "GameScene",
     * "N7cocos2d16FileUtilsAndroidE" -> "N7cocos2d16FileUtilsAndroidE").
     */
    [[nodiscard]] static std::optional<std::string> parse_itanium_zts(std::string_view raw);

private:
    const IBinaryImage& image_;
    std::unordered_map<std::string, ResolvedClass> classes_;
};

} // namespace ark::core
