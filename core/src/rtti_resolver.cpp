#include "ark/core/rtti_resolver.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <unordered_set>

namespace ark::core {

namespace {

bool is_ident_start(char c) noexcept {
    return std::isalpha(static_cast<unsigned char>(c)) || c == '_';
}

bool is_ident_char(char c) noexcept {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

std::string_view read_cstr_bounded(const SectionView& sec, uintptr_t addr, size_t max_len = 256) {
    const uint8_t* ptr = sec.vaddr_to_ptr(addr);
    if (!ptr) return {};
    const size_t avail = static_cast<size_t>((sec.vaddr + sec.size) - addr);
    const size_t limit = std::min(avail, max_len);
    for (size_t i = 0; i < limit; ++i) {
        if (ptr[i] == 0) {
            return std::string_view(reinterpret_cast<const char*>(ptr), i);
        }
    }
    return {};
}

template <typename T>
bool read_pod(const SectionView& sec, uintptr_t addr, T& out) {
    if (!sec.valid() || addr < sec.vaddr || (addr + sizeof(T)) > (sec.vaddr + sec.size)) {
        return false;
    }
    std::memcpy(&out, sec.data + (addr - sec.vaddr), sizeof(T));
    return true;
}

} // namespace

RttiResolver::RttiResolver(const IBinaryImage& image) : image_(image) {}

std::optional<std::string> RttiResolver::parse_itanium_zts(std::string_view raw) {
    if (raw.empty() || raw.size() > 200) return std::nullopt;

    if (raw.front() == 'N') {
        if (raw.size() < 4 || raw.back() != 'E') return std::nullopt;
        // Validate leading namespace segment "<len><ident>" (supports nested & templated Itanium names)
        size_t pos = 1;
        if (!std::isdigit(static_cast<unsigned char>(raw[pos]))) return std::nullopt;
        size_t len = 0;
        while (pos < raw.size() - 1 && std::isdigit(static_cast<unsigned char>(raw[pos]))) {
            len = len * 10 + static_cast<size_t>(raw[pos] - '0');
            ++pos;
            if (len > raw.size()) return std::nullopt;
        }
        if (len == 0 || pos + len > raw.size() - 1) return std::nullopt;
        if (!is_ident_start(raw[pos])) return std::nullopt;
        for (size_t i = 1; i < len; ++i) {
            if (!is_ident_char(raw[pos + i])) return std::nullopt;
        }
        // Remaining mangled characters (nested segments, templates I...E, substitutions S_...)
        for (size_t i = pos + len; i < raw.size() - 1; ++i) {
            if (!is_ident_char(raw[i])) return std::nullopt;
        }
        return std::string(raw);
    }

    // Simple unqualified name: "<len><ident>"
    if (!std::isdigit(static_cast<unsigned char>(raw.front()))) return std::nullopt;
    size_t pos = 0;
    size_t len = 0;
    while (pos < raw.size() && std::isdigit(static_cast<unsigned char>(raw[pos]))) {
        len = len * 10 + static_cast<size_t>(raw[pos] - '0');
        ++pos;
        if (len > raw.size()) return std::nullopt;
    }
    if (len == 0 || pos + len != raw.size()) return std::nullopt;
    if (!is_ident_start(raw[pos])) return std::nullopt;
    for (size_t i = 1; i < len; ++i) {
        if (!is_ident_char(raw[pos + i])) return std::nullopt;
    }
    return std::string(raw.substr(pos, len));
}

size_t RttiResolver::build_index() {
    classes_.clear();

    const auto rodata = image_.rodata_section();
    const auto relro = image_.relro_section();
    const auto text = image_.text_section();
    if (!rodata || !relro || !text || !rodata->valid() || !relro->valid() || !text->valid()) {
        return 0;
    }

    constexpr size_t kPtrSize = sizeof(uintptr_t);
    const uintptr_t relro_start = relro->vaddr;
    const uintptr_t relro_end = relro->vaddr + relro->size;

    // Optional pure-virtual sentinel (for abstract base classes)
    const uintptr_t pure_virtual_addr =
        reinterpret_cast<uintptr_t>(image_.find_exported_symbol("__cxa_pure_virtual"));

    // Pass 1: Locate typeinfo objects where [ti + kPtrSize] points to a valid _ZTS string in .rodata.
    // On Apple ARM64 (iOS Mach-O), libc++abi sets bit 63 (_LIBCXXABI_NON_UNIQUE_RTTI_BIT) on
    // non-unique typeinfo __type_name pointers; mask it off when the unmasked target lies in rodata.
    constexpr uintptr_t kAppleNonUniqueRttiBit =
        (sizeof(uintptr_t) == 8) ? (uintptr_t{1} << 63) : uintptr_t{0};
    std::unordered_map<uintptr_t, std::string> ti_to_name;
    for (uintptr_t addr = relro_start + kPtrSize; addr + kPtrSize <= relro_end; addr += kPtrSize) {
        const auto target = image_.read_relro_pointer(addr);
        if (!target) continue;
        uintptr_t zts_addr = *target;
        if (!rodata->contains_vaddr(zts_addr)) {
            if (kAppleNonUniqueRttiBit != 0 && (zts_addr & kAppleNonUniqueRttiBit) != 0 &&
                rodata->contains_vaddr(zts_addr & ~kAppleNonUniqueRttiBit)) {
                zts_addr &= ~kAppleNonUniqueRttiBit;
            } else {
                continue;
            }
        }

        const std::string_view raw = read_cstr_bounded(*rodata, zts_addr);
        if (auto parsed = parse_itanium_zts(raw)) {
            ti_to_name.emplace(addr - kPtrSize, std::move(*parsed));
        }
    }

    if (ti_to_name.empty()) return 0;

    // Pass 2: Resolve single-inheritance (__si_class_type_info) & multiple-inheritance (__vmi_class_type_info)
    std::unordered_map<uintptr_t, std::vector<BaseClassLink>> ti_bases;
    for (const auto& [ti_addr, _] : ti_to_name) {
        const auto single_base = image_.read_relro_pointer(ti_addr + 2 * kPtrSize);
        if (single_base) {
            auto it = ti_to_name.find(*single_base);
            if (it != ti_to_name.end()) {
                ti_bases[ti_addr].push_back(BaseClassLink{it->second, 0});
                continue;
            }
        }

        // Check VMI: [ti + 16] = uint32 flags, [ti + 20] = uint32 base_count
        uint32_t vmi_flags = 0;
        uint32_t base_count = 0;
        if (read_pod(*relro, ti_addr + 2 * kPtrSize, vmi_flags) &&
            read_pod(*relro, ti_addr + 2 * kPtrSize + 4, base_count) &&
            base_count >= 1 && base_count <= 24) {
            std::vector<BaseClassLink> bases;
            bases.reserve(base_count);
            bool valid = true;
            for (uint32_t i = 0; i < base_count; ++i) {
                const uintptr_t entry_addr = ti_addr + 3 * kPtrSize + static_cast<uintptr_t>(i) * (2 * kPtrSize);
                const auto bti = image_.read_relro_pointer(entry_addr);
                if (!bti) {
                    valid = false;
                    break;
                }
                auto bit = ti_to_name.find(*bti);
                if (bit == ti_to_name.end()) {
                    valid = false;
                    break;
                }
                int64_t offset_flags = 0;
                if (!read_pod(*relro, entry_addr + kPtrSize, offset_flags)) {
                    valid = false;
                    break;
                }
                bases.push_back(BaseClassLink{bit->second, offset_flags >> 8, (offset_flags & 1) != 0});
            }
            if (valid && !bases.empty()) {
                ti_bases.emplace(ti_addr, std::move(bases));
            }
        }
    }

    // A virtual base's RTTI displacement indexes its vbase entry relative to
    // the address point. Include inherited entries that precede this table.
    std::unordered_map<std::string, uintptr_t> typeinfo_by_name;
    for (const auto& [address, name] : ti_to_name) typeinfo_by_name.try_emplace(name, address);
    const auto prefix_slots = [&](uintptr_t typeinfo, uintptr_t address_point) -> size_t {
        constexpr int64_t kMaxPrefixBytes = 64 * sizeof(uintptr_t);
        constexpr int64_t kDefaultBytes = 2 * sizeof(uintptr_t);
        int64_t prefix_bytes = kDefaultBytes;
        std::vector<uintptr_t> ancestors{typeinfo};
        std::unordered_set<uintptr_t> visited;
        while (!ancestors.empty()) {
            const auto current = ancestors.back();
            ancestors.pop_back();
            if (!visited.insert(current).second) continue;
            const auto bases = ti_bases.find(current);
            if (bases == ti_bases.end()) continue;
            for (const auto& base : bases->second) {
                if (base.is_virtual) {
                    if (base.byte_offset >= -kDefaultBytes || base.byte_offset < -kMaxPrefixBytes ||
                        base.byte_offset % static_cast<int64_t>(kPtrSize) != 0) return 0;
                    prefix_bytes = std::max(prefix_bytes, -base.byte_offset);
                }
                if (auto it = typeinfo_by_name.find(base.name); it != typeinfo_by_name.end()) {
                    ancestors.push_back(it->second);
                }
            }
        }
        if (address_point - relro_start < static_cast<uintptr_t>(prefix_bytes)) return 0;
        return static_cast<size_t>(prefix_bytes) / kPtrSize;
    };

    auto is_vfunc_target = [&](uintptr_t fn_addr) noexcept -> bool {
        if (text->contains_vaddr(fn_addr)) return true;
        if (pure_virtual_addr != 0 && fn_addr == pure_virtual_addr) return true;
        return false;
    };

    // Pass 3: Locate primary vtables (offset_to_top == 0, [addr] == typeinfo*, [addr + 8] == vfunc[0])
    for (uintptr_t addr = relro_start + kPtrSize; addr + 2 * kPtrSize <= relro_end; addr += kPtrSize) {
        const auto target = image_.read_relro_pointer(addr);
        if (!target) continue;
        const auto ti_it = ti_to_name.find(*target);
        if (ti_it == ti_to_name.end()) continue;

        const auto first_vf = image_.read_relro_pointer(addr + kPtrSize);
        if (!first_vf || !is_vfunc_target(*first_vf)) continue;

        int64_t offset_to_top = 0;
        if (!read_pod(*relro, addr - kPtrSize, offset_to_top) || offset_to_top != 0) {
            continue; // Secondary vtable for multiple inheritance
        }

        std::vector<uintptr_t> vfuncs;
        for (uintptr_t cur = addr + kPtrSize; cur + kPtrSize <= relro_end; cur += kPtrSize) {
            const auto vf = image_.read_relro_pointer(cur);
            if (!vf || !is_vfunc_target(*vf)) break;
            vfuncs.push_back(*vf);
        }

        const std::string& cname = ti_it->second;
        auto existing = classes_.find(cname);
        if (existing == classes_.end() || vfuncs.size() > existing->second.vfuncs.size()) {
            ResolvedClass rc;
            rc.rtti_name = cname;
            rc.typeinfo_vaddr = *target;
            rc.vtable_vaddr = addr + kPtrSize;
            rc.vtable_prefix_slots = prefix_slots(*target, rc.vtable_vaddr);
            if (auto bit = ti_bases.find(*target); bit != ti_bases.end()) {
                rc.bases = bit->second;
            }
            rc.vfuncs = std::move(vfuncs);
            classes_.insert_or_assign(cname, std::move(rc));
        }
    }

    return classes_.size();
}

const ResolvedClass* RttiResolver::find_class(std::string_view rtti_name) const {
    auto it = classes_.find(std::string(rtti_name));
    return it == classes_.end() ? nullptr : &it->second;
}

bool RttiResolver::is_derived_from(std::string_view derived_name, std::string_view base_name) const {
    if (derived_name.empty() || base_name.empty()) return false;
    if (derived_name == base_name) return true;
    std::vector<std::string_view> stack;
    std::unordered_set<std::string_view> visited;
    stack.push_back(derived_name);
    while (!stack.empty()) {
        const std::string_view cur = stack.back();
        stack.pop_back();
        if (!visited.insert(cur).second) continue;
        const auto* rc = find_class(cur);
        if (!rc) continue;
        for (const auto& b : rc->bases) {
            if (b.name == base_name) return true;
            stack.push_back(b.name);
        }
    }
    return false;
}

std::vector<std::string> RttiResolver::find_classes_with_prefix(std::string_view prefix) const {
    std::vector<std::string> out;
    for (const auto& [name, _] : classes_) {
        if (name.rfind(prefix, 0) == 0) {
            out.push_back(name);
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

std::vector<VTableOverrideDiff> RttiResolver::diff_overrides(
    std::string_view derived_name,
    std::string_view base_name) const {
    std::vector<VTableOverrideDiff> diffs;
    const auto* d = find_class(derived_name);
    const auto* b = find_class(base_name);
    if (!d || !b) return diffs;

    const size_t common = std::min(d->vfuncs.size(), b->vfuncs.size());
    for (size_t i = 0; i < common; ++i) {
        if (d->vfuncs[i] != b->vfuncs[i]) {
            diffs.push_back(VTableOverrideDiff{i, b->vfuncs[i], d->vfuncs[i]});
        }
    }
    return diffs;
}

} // namespace ark::core
