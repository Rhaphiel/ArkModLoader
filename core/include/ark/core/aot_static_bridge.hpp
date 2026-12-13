#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ark/core/hal.hpp"

namespace ark::core {

/**
 * AOT Static Bridge (`__ARK_TEXT` RX + `__ARK_DATA` RW) ABI & runtime table.
 *
 * Used on stock non-jailbroken iOS (strict Apple W^X) where `ark_patcher.py patch-ipa`
 * pre-instruments profile-verified function entries, code-patch gates, and immediate-relocation
 * sites with 4-byte `B` branches into a dedicated read-execute `__ARK_TEXT` segment whose stubs
 * consult atomic control words in a dedicated read-write `__ARK_DATA` segment.
 *
 * At runtime, zero executable pages are ever written or remapped RWX; all hooks, gate toggles,
 * and immediate relocations execute via lock-free atomic loads/stores on `__ARK_DATA`.
 */

inline constexpr uint32_t kStaticBridgeMagic = 0x424B5241u; /* "ARKB" little-endian */
inline constexpr uint32_t kStaticBridgeLegacyVersion = 1u;
inline constexpr uint32_t kStaticBridgeVersion = 2u;
inline constexpr uint32_t kStaticBridgeMachO = 1u;
inline constexpr uint32_t kStaticBridgeElf = 2u;

struct alignas(8) ArkStaticVTableBridgeExt {
    uint32_t vtable_offset; /* Byte offset of ArkStaticVTableEntry[vtable_count] in __ARK_DATA */
    uint32_t vtable_count;  /* Number of AOT-bridged vtable slots */
};
static_assert(sizeof(ArkStaticVTableBridgeExt) == 8, "ArkStaticVTableBridgeExt ABI size must be 8 bytes");

enum class StaticImmKind : uint32_t {
    MovzW = 1u, /* MOVZ Wd, #(base_imm + delta) */
    Ldr64 = 2u, /* LDR  Xd, [Xn, #(base_imm + delta) * 8] */
};

struct alignas(8) ArkStaticBridgeHeaderV1 {
    uint32_t magic;
    uint32_t version;
    uint32_t header_size;
    uint32_t flags;
    uint32_t inline_offset;
    uint32_t inline_count;
    uint32_t gate_offset;
    uint32_t gate_count;
    uint32_t imm_offset;
    uint32_t imm_count;
    uint32_t text_rva;
    uint32_t text_size;
    uint8_t  target_uuid[16];
};
static_assert(sizeof(ArkStaticBridgeHeaderV1) == 64, "ArkStaticBridgeHeaderV1 ABI size must be 64 bytes");

struct alignas(8) ArkStaticBridgeHeader {
    uint32_t magic;
    uint32_t version;
    uint32_t header_size;
    uint32_t bridge_flags;
    uint32_t inline_offset;
    uint32_t gate_offset;
    uint32_t imm_offset;
    uint16_t inline_count;
    uint16_t gate_count;
    uint16_t imm_count;
    uint16_t reserved;
    uint32_t text_rva;
    uint32_t text_size;
    uint32_t target_build_id_len;
    uint8_t target_build_id[32];
};
static_assert(sizeof(ArkStaticBridgeHeader) == 80);
static_assert(offsetof(ArkStaticBridgeHeader, target_build_id) == 48);
inline constexpr uint32_t kStaticBridgeHeaderWithVTableSize =
    static_cast<uint32_t>(sizeof(ArkStaticBridgeHeader) + sizeof(ArkStaticVTableBridgeExt));

struct alignas(8) ArkStaticInlineEntry {
    uint64_t head_slot_ptr;  /* RW: std::atomic<void*>* read by __ARK_TEXT stub (0 = unhooked) */
    uint32_t target_rva;     /* RVA of instrumented function entry in __TEXT */
    uint32_t trampoline_rva; /* RVA of orig_trampoline inside __ARK_TEXT */
    uint32_t orig_word;      /* Pristine 32-bit ARM64 instruction originally at target_rva */
    uint32_t reserved;
};
static_assert(sizeof(ArkStaticInlineEntry) == 24, "ArkStaticInlineEntry ABI size must be 24 bytes");

struct alignas(8) ArkStaticGateEntry {
    uint32_t active_flag; /* RW: 0 = execute orig_word, non-zero = execute repl_word */
    uint32_t target_rva;  /* RVA of gate instruction in __TEXT */
    uint32_t orig_word;   /* Pristine 32-bit ARM64 instruction */
    uint32_t repl_word;   /* Active replacement 32-bit ARM64 instruction (e.g. NOP or B target) */
};
static_assert(sizeof(ArkStaticGateEntry) == 16, "ArkStaticGateEntry ABI size must be 16 bytes");

struct alignas(8) ArkStaticImmEntry {
    int32_t  delta;      /* RW: signed immediate delta added to base_word immediate */
    uint32_t target_rva; /* RVA of MOVZ/LDR instruction in __TEXT */
    uint32_t base_word;  /* Pristine 32-bit ARM64 instruction */
    uint32_t kind;       /* StaticImmKind */
};
static_assert(sizeof(ArkStaticImmEntry) == 16, "ArkStaticImmEntry ABI size must be 16 bytes");

struct alignas(8) ArkStaticVTableEntry {
    uint64_t detour_fn_ptr; /* RW: active detour pointer read by __ARK_TEXT stub (0 = unhooked -> B orig_fn) */
    uint32_t slot_rva;      /* RVA of vtable slot in __DATA_CONST,__const / __DATA,__const */
    uint32_t orig_fn_rva;   /* Pristine RVA of original virtual function in __TEXT */
};
static_assert(sizeof(ArkStaticVTableEntry) == 16, "ArkStaticVTableEntry ABI size must be 16 bytes");

class StaticBridgeTable {
public:
    static bool apply_imm_delta(uint32_t base_word, StaticImmKind kind, int32_t delta, uint32_t& out_word) noexcept {
        if (kind == StaticImmKind::MovzW) {
            if ((base_word & 0xFFE00000u) != 0x52800000u) return false;
            const int64_t next = static_cast<int64_t>((base_word >> 5) & 0xFFFFu) + static_cast<int64_t>(delta);
            if (next < 0 || next > 0xFFFF) return false;
            out_word = (base_word & ~(0xFFFFu << 5)) | (static_cast<uint32_t>(next) << 5);
            return true;
        }
        if (kind == StaticImmKind::Ldr64) {
            if ((base_word & 0xFFC00000u) != 0xF9400000u) return false;
            const int64_t next = static_cast<int64_t>((base_word >> 10) & 0xFFFu) + static_cast<int64_t>(delta);
            if (next < 0 || next > 0xFFF) return false;
            out_word = (base_word & ~(0xFFFu << 10)) | (static_cast<uint32_t>(next) << 10);
            return true;
        }
        return false;
    }

    static std::optional<int32_t> extract_imm_delta(uint32_t base_word,
                                                    StaticImmKind kind,
                                                    uint32_t target_word) noexcept {
        if (kind == StaticImmKind::MovzW) {
            if ((base_word & 0xFFE00000u) != 0x52800000u) return std::nullopt;
            if ((target_word & ~(0xFFFFu << 5)) != (base_word & ~(0xFFFFu << 5))) return std::nullopt;
            const int32_t base_imm = static_cast<int32_t>((base_word >> 5) & 0xFFFFu);
            const int32_t tgt_imm = static_cast<int32_t>((target_word >> 5) & 0xFFFFu);
            return tgt_imm - base_imm;
        }
        if (kind == StaticImmKind::Ldr64) {
            if ((base_word & 0xFFC00000u) != 0xF9400000u) return std::nullopt;
            if ((target_word & ~(0xFFFu << 10)) != (base_word & ~(0xFFFu << 10))) return std::nullopt;
            const int32_t base_imm = static_cast<int32_t>((base_word >> 10) & 0xFFFu);
            const int32_t tgt_imm = static_cast<int32_t>((target_word >> 10) & 0xFFFu);
            return tgt_imm - base_imm;
        }
        return std::nullopt;
    }

    bool bind(uintptr_t image_base,
              void* data_ptr,
              size_t data_size,
              std::string_view expected_build_id_hex = {},
              uint32_t expected_platform = 0) {
        reset();
        if (!data_ptr || data_size < sizeof(ArkStaticBridgeHeaderV1) ||
            reinterpret_cast<uintptr_t>(data_ptr) % 8u != 0) {
            return false;
        }

        ArkStaticBridgeHeaderV1 prefix{};
        std::memcpy(&prefix, data_ptr, sizeof(prefix));
        if (prefix.magic != kStaticBridgeMagic || prefix.header_size > data_size) return false;

        ArkStaticBridgeHeader hdr{};
        ArkStaticVTableBridgeExt vt_ext{};
        if (prefix.version == kStaticBridgeLegacyVersion) {
            if (prefix.header_size < sizeof(prefix)) return false;
            hdr.header_size = prefix.header_size;
            hdr.bridge_flags = kStaticBridgeMachO;
            hdr.inline_offset = prefix.inline_offset;
            hdr.gate_offset = prefix.gate_offset;
            hdr.imm_offset = prefix.imm_offset;
            if (prefix.inline_count > UINT16_MAX || prefix.gate_count > UINT16_MAX ||
                prefix.imm_count > UINT16_MAX) return false;
            hdr.inline_count = static_cast<uint16_t>(prefix.inline_count);
            hdr.gate_count = static_cast<uint16_t>(prefix.gate_count);
            hdr.imm_count = static_cast<uint16_t>(prefix.imm_count);
            hdr.text_rva = prefix.text_rva;
            hdr.text_size = prefix.text_size;
            hdr.target_build_id_len = sizeof(prefix.target_uuid);
            std::memcpy(hdr.target_build_id, prefix.target_uuid, sizeof(prefix.target_uuid));
        } else if (prefix.version == kStaticBridgeVersion &&
                   (prefix.header_size == sizeof(hdr) ||
                    prefix.header_size == kStaticBridgeHeaderWithVTableSize)) {
            std::memcpy(&hdr, data_ptr, sizeof(hdr));
            if (!hdr.target_build_id_len || hdr.target_build_id_len > sizeof(hdr.target_build_id) ||
                hdr.reserved || is_all_zero(hdr.target_build_id, hdr.target_build_id_len)) return false;
            if (prefix.header_size == kStaticBridgeHeaderWithVTableSize) {
                std::memcpy(&vt_ext, static_cast<const uint8_t*>(data_ptr) + sizeof(hdr), sizeof(vt_ext));
            }
        } else {
            return false;
        }
        if (hdr.bridge_flags != kStaticBridgeMachO && hdr.bridge_flags != kStaticBridgeElf) return false;
        if (expected_platform && expected_platform != hdr.bridge_flags) return false;
        if (!expected_build_id_hex.empty() &&
            !(prefix.version == kStaticBridgeLegacyVersion &&
              is_all_zero(hdr.target_build_id, hdr.target_build_id_len)) &&
            !identity_matches_hex(hdr.target_build_id, hdr.target_build_id_len, expected_build_id_hex)) {
            return false;
        }

        struct Range { size_t offset, count, stride; };
        const Range ranges[] = {
            {hdr.inline_offset, hdr.inline_count, sizeof(ArkStaticInlineEntry)},
            {hdr.gate_offset, hdr.gate_count, sizeof(ArkStaticGateEntry)},
            {hdr.imm_offset, hdr.imm_count, sizeof(ArkStaticImmEntry)},
            {vt_ext.vtable_offset, vt_ext.vtable_count, sizeof(ArkStaticVTableEntry)},
        };
        size_t min_offset = hdr.header_size;
        for (const auto& range : ranges) {
            if (range.count == 0) continue;
            if (range.offset % 8u || range.offset < min_offset || range.offset > data_size ||
                range.count > (data_size - range.offset) / range.stride) return false;
            min_offset = range.offset + range.count * range.stride;
        }
        if (!hdr.text_size || hdr.text_rva % 4u || hdr.text_size % 4u ||
            static_cast<uint64_t>(hdr.text_rva) + hdr.text_size > UINT32_MAX ||
            hdr.text_rva + hdr.text_size > UINTPTR_MAX - image_base) return false;

        auto* base_bytes = static_cast<uint8_t*>(data_ptr);
        image_base_ = image_base;
        version_ = prefix.version;
        platform_ = hdr.bridge_flags;
        text_rva_ = hdr.text_rva;
        text_size_ = hdr.text_size;
        inline_entries_ = hdr.inline_count
                              ? reinterpret_cast<ArkStaticInlineEntry*>(base_bytes + hdr.inline_offset)
                              : nullptr;
        inline_count_ = hdr.inline_count;
        gate_entries_ = hdr.gate_count
                            ? reinterpret_cast<ArkStaticGateEntry*>(base_bytes + hdr.gate_offset)
                            : nullptr;
        gate_count_ = hdr.gate_count;
        imm_entries_ = hdr.imm_count
                           ? reinterpret_cast<ArkStaticImmEntry*>(base_bytes + hdr.imm_offset)
                           : nullptr;
        imm_count_ = hdr.imm_count;
        vtable_entries_ = vt_ext.vtable_count
                              ? reinterpret_cast<ArkStaticVTableEntry*>(base_bytes + vt_ext.vtable_offset)
                              : nullptr;
        vtable_count_ = vt_ext.vtable_count;

        inline_index_.reserve(inline_count_);
        gate_index_.reserve(gate_count_);
        imm_index_.reserve(imm_count_);
        vtable_index_.reserve(vtable_count_);
        pristine_words_.reserve(inline_count_ + gate_count_ + imm_count_);

        for (size_t i = 0; i < inline_count_; ++i) {
            const uint32_t rva = inline_entries_[i].target_rva;
            if ((rva % 4u) != 0u || rva >= hdr.text_rva) {
                reset();
                return false;
            }
            const uint32_t trampoline = inline_entries_[i].trampoline_rva;
            if ((trampoline % 4u) != 0u || trampoline < hdr.text_rva ||
                trampoline - hdr.text_rva >= hdr.text_size || !inline_index_.emplace(rva, i).second) {
                reset();
                return false;
            }
            pristine_words_.push_back(PristineWord{rva, inline_entries_[i].orig_word});
        }
        for (size_t i = 0; i < gate_count_; ++i) {
            const uint32_t rva = gate_entries_[i].target_rva;
            if ((rva % 4u) != 0u || rva >= hdr.text_rva) {
                reset();
                return false;
            }
            if (inline_index_.contains(rva) || !gate_index_.emplace(rva, i).second) {
                reset();
                return false;
            }
            pristine_words_.push_back(PristineWord{rva, gate_entries_[i].orig_word});
        }
        for (size_t i = 0; i < imm_count_; ++i) {
            const uint32_t rva = imm_entries_[i].target_rva;
            if ((rva % 4u) != 0u || rva >= hdr.text_rva) {
                reset();
                return false;
            }
            uint32_t word = 0;
            if (inline_index_.contains(rva) || gate_index_.contains(rva) ||
                !apply_imm_delta(imm_entries_[i].base_word, static_cast<StaticImmKind>(imm_entries_[i].kind), 0, word) ||
                !imm_index_.emplace(rva, i).second) {
                reset();
                return false;
            }
            pristine_words_.push_back(PristineWord{rva, imm_entries_[i].base_word});
        }

        for (size_t i = 0; i < vtable_count_; ++i) {
            const uint32_t slot_rva = vtable_entries_[i].slot_rva;
            const uint32_t orig_rva = vtable_entries_[i].orig_fn_rva;
            if ((slot_rva % 8u) != 0u || slot_rva >= hdr.text_rva ||
                (orig_rva % 4u) != 0u || orig_rva >= hdr.text_rva ||
                !vtable_index_.emplace(slot_rva, i).second) {
                reset();
                return false;
            }
        }

        std::sort(pristine_words_.begin(), pristine_words_.end(),
                  [](const PristineWord& a, const PristineWord& b) { return a.rva < b.rva; });

        valid_ = (inline_count_ > 0 || gate_count_ > 0 || imm_count_ > 0 || vtable_count_ > 0);
        return valid_;
    }

    void reset() noexcept {
        valid_ = false;
        image_base_ = 0;
        version_ = 0;
        platform_ = 0;
        text_rva_ = 0;
        text_size_ = 0;
        inline_entries_ = nullptr;
        inline_count_ = 0;
        gate_entries_ = nullptr;
        gate_count_ = 0;
        imm_entries_ = nullptr;
        imm_count_ = 0;
        vtable_entries_ = nullptr;
        vtable_count_ = 0;
        inline_index_.clear();
        gate_index_.clear();
        imm_index_.clear();
        vtable_index_.clear();
        pristine_words_.clear();
    }

    [[nodiscard]] bool valid() const noexcept { return valid_; }
    [[nodiscard]] uintptr_t image_base() const noexcept { return image_base_; }
    [[nodiscard]] uint32_t version() const noexcept { return version_; }
    [[nodiscard]] uint32_t platform() const noexcept { return platform_; }
    [[nodiscard]] bool covers_inline(uintptr_t address) const noexcept {
        const auto rva = vaddr_to_rva(address);
        return rva && inline_index_.contains(*rva);
    }
    [[nodiscard]] bool covers_vtable_slot(uintptr_t slot_vaddr) const noexcept {
        const auto rva = vaddr_to_rva(slot_vaddr);
        return rva && (*rva % 8u) == 0u && vtable_index_.contains(*rva);
    }
    [[nodiscard]] size_t inline_count() const noexcept { return inline_count_; }
    [[nodiscard]] size_t gate_count() const noexcept { return gate_count_; }
    [[nodiscard]] size_t imm_count() const noexcept { return imm_count_; }
    [[nodiscard]] size_t vtable_count() const noexcept { return vtable_count_; }
    [[nodiscard]] uint32_t text_rva() const noexcept { return text_rva_; }
    [[nodiscard]] uint32_t text_size() const noexcept { return text_size_; }

    [[nodiscard]] std::optional<uintptr_t> read_pristine_vtable_slot(uintptr_t slot_vaddr) const noexcept {
        const auto rva = vaddr_to_rva(slot_vaddr);
        if (!rva || (*rva % 8u) != 0u) return std::nullopt;
        const auto it = vtable_index_.find(*rva);
        if (it == vtable_index_.end()) return std::nullopt;
        return image_base_ + static_cast<uintptr_t>(vtable_entries_[it->second].orig_fn_rva);
    }

    [[nodiscard]] std::optional<void*> install_vtable_slot(void** slot_addr, void* replacement_fn) noexcept {
        if (!valid_ || !slot_addr || !replacement_fn) return std::nullopt;
        const auto rva = vaddr_to_rva(reinterpret_cast<uintptr_t>(slot_addr));
        if (!rva || (*rva % 8u) != 0u) return std::nullopt;
        const auto it = vtable_index_.find(*rva);
        if (it == vtable_index_.end()) return std::nullopt;
        auto& entry = vtable_entries_[it->second];
        void* orig_fn = reinterpret_cast<void*>(image_base_ + static_cast<uintptr_t>(entry.orig_fn_rva));
        atomic_store_release(&entry.detour_fn_ptr, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(replacement_fn)));
        return orig_fn;
    }

    bool patch_vtable_slot(void** slot_addr, void* new_fn) noexcept {
        if (!valid_ || !slot_addr || !new_fn) return false;
        const auto rva = vaddr_to_rva(reinterpret_cast<uintptr_t>(slot_addr));
        if (!rva || (*rva % 8u) != 0u) return false;
        const auto it = vtable_index_.find(*rva);
        if (it == vtable_index_.end()) return false;
        atomic_store_release(&vtable_entries_[it->second].detour_fn_ptr,
                             static_cast<uint64_t>(reinterpret_cast<uintptr_t>(new_fn)));
        return true;
    }

    bool clear_vtable_slot(void** slot_addr) noexcept {
        if (!valid_ || !slot_addr) return false;
        const auto rva = vaddr_to_rva(reinterpret_cast<uintptr_t>(slot_addr));
        if (!rva || (*rva % 8u) != 0u) return false;
        const auto it = vtable_index_.find(*rva);
        if (it == vtable_index_.end()) return false;
        atomic_store_release(&vtable_entries_[it->second].detour_fn_ptr, uint64_t{0});
        return true;
    }

    /**
     * Overlays pristine (pre-AOT-bridge) 4-byte instruction words onto `out_buf` for any
     * instrumented inline/gate/imm site overlapping `[vaddr, vaddr + len)`.
     */
    void overlay_pristine_code(uintptr_t vaddr, uint8_t* out_buf, size_t len) const noexcept {
        if (!valid_ || !out_buf || len == 0 || vaddr < image_base_) return;
        const uintptr_t rel_start = vaddr - image_base_;
        if (rel_start > static_cast<uintptr_t>(std::numeric_limits<uint32_t>::max())) return;
        const uint64_t req_start = static_cast<uint64_t>(rel_start);
        const uint64_t req_end = req_start + static_cast<uint64_t>(len);

        // First candidate whose [rva, rva + 4) could overlap req_start has rva >= req_start - 3.
        const uint32_t search_key = req_start > 3u ? static_cast<uint32_t>(req_start - 3u) : 0u;
        auto it = std::lower_bound(pristine_words_.begin(), pristine_words_.end(), search_key,
                                   [](const PristineWord& w, uint32_t key) { return w.rva < key; });
        for (; it != pristine_words_.end(); ++it) {
            const uint64_t w_start = it->rva;
            if (w_start >= req_end) break;
            const uint64_t w_end = w_start + 4u;
            const uint64_t ov_start = std::max(req_start, w_start);
            const uint64_t ov_end = std::min(req_end, w_end);
            if (ov_start < ov_end) {
                uint8_t word_bytes[4];
                std::memcpy(word_bytes, &it->word, sizeof(word_bytes));
                std::memcpy(out_buf + static_cast<size_t>(ov_start - req_start),
                            word_bytes + static_cast<size_t>(ov_start - w_start),
                            static_cast<size_t>(ov_end - ov_start));
            }
        }
    }

    /**
     * Returns the logical current 32-bit instruction word at `vaddr` if it is managed by the
     * static bridge (reflecting live gate flags & immediate deltas), or `std::nullopt` if
     * `vaddr` is an uninstrumented instruction.
     */
    [[nodiscard]] std::optional<uint32_t> read_effective_code_word(uintptr_t vaddr) const noexcept {
        const auto rva = vaddr_to_rva(vaddr);
        if (!rva) return std::nullopt;

        if (const auto it = gate_index_.find(*rva); it != gate_index_.end()) {
            const auto& g = gate_entries_[it->second];
            const uint32_t flag = atomic_load_acquire(&g.active_flag);
            return flag != 0u ? g.repl_word : g.orig_word;
        }
        if (const auto it = imm_index_.find(*rva); it != imm_index_.end()) {
            const auto& im = imm_entries_[it->second];
            const int32_t delta = atomic_load_acquire(&im.delta);
            uint32_t eff = im.base_word;
            if (apply_imm_delta(im.base_word, static_cast<StaticImmKind>(im.kind), delta, eff)) {
                return eff;
            }
            return im.base_word;
        }
        if (const auto it = inline_index_.find(*rva); it != inline_index_.end()) {
            return inline_entries_[it->second].orig_word;
        }
        return std::nullopt;
    }

    /**
     * Binds `head_slot` to the pre-emitted indirect inline dispatch stub for `target_fn`.
     * Initializes `*head_slot = orig_trampoline` BEFORE publishing `head_slot` to `__ARK_DATA`.
     * Returns `orig_trampoline` on success, or `std::nullopt` if `target_fn` is not instrumented.
     */
    [[nodiscard]] std::optional<void*> install_inline_indirect(void* target_fn,
                                                               std::atomic<void*>* head_slot) noexcept {
        if (!valid_ || !target_fn || !head_slot) return std::nullopt;
        const auto rva = vaddr_to_rva(reinterpret_cast<uintptr_t>(target_fn));
        if (!rva) return std::nullopt;
        const auto it = inline_index_.find(*rva);
        if (it == inline_index_.end()) return std::nullopt;

        auto& entry = inline_entries_[it->second];
        if (entry.trampoline_rva == 0u) return std::nullopt;
        void* trampoline = reinterpret_cast<void*>(image_base_ + entry.trampoline_rva);
        head_slot->store(trampoline, std::memory_order_release);
        atomic_store_release(&entry.head_slot_ptr, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(head_slot)));
        return trampoline;
    }

    bool clear_inline_slot(void* target_fn) noexcept {
        if (!valid_ || !target_fn) return false;
        const auto rva = vaddr_to_rva(reinterpret_cast<uintptr_t>(target_fn));
        if (!rva) return false;
        const auto it = inline_index_.find(*rva);
        if (it == inline_index_.end()) return false;
        atomic_store_release(&inline_entries_[it->second].head_slot_ptr, uint64_t{0});
        return true;
    }

    /**
     * Transactionally applies a verified batch of code-word changes onto `__ARK_DATA`
     * gate flags and dynamic immediate deltas (zero executable code writes).
     */
    bool replace_code_words(std::span<const CodeWordChange> changes) noexcept {
        if (!valid_ || changes.empty()) return false;

        struct PendingOp {
            bool is_gate = false;
            size_t index = 0;
            uint32_t gate_flag = 0;
            int32_t imm_delta = 0;
        };

        std::vector<PendingOp> ops;
        ops.reserve(changes.size());

        // Phase 1: validate every requested change before mutating any state.
        for (const auto& change : changes) {
            const auto rva = vaddr_to_rva(change.address);
            if (!rva) return false;

            if (const auto git = gate_index_.find(*rva); git != gate_index_.end()) {
                const auto& g = gate_entries_[git->second];
                const uint32_t cur = atomic_load_acquire(&g.active_flag) != 0u ? g.repl_word : g.orig_word;
                if (change.expected != cur) return false;
                uint32_t next_flag = 0u;
                if (change.replacement == g.repl_word) {
                    next_flag = 1u;
                } else if (change.replacement == g.orig_word) {
                    next_flag = 0u;
                } else {
                    return false;
                }
                ops.push_back(PendingOp{true, git->second, next_flag, 0});
                continue;
            }

            if (const auto iit = imm_index_.find(*rva); iit != imm_index_.end()) {
                const auto& im = imm_entries_[iit->second];
                const auto kind = static_cast<StaticImmKind>(im.kind);
                const int32_t cur_delta = atomic_load_acquire(&im.delta);
                uint32_t cur_word = 0u;
                if (!apply_imm_delta(im.base_word, kind, cur_delta, cur_word) || cur_word != change.expected) {
                    return false;
                }
                const auto next_delta = extract_imm_delta(im.base_word, kind, change.replacement);
                if (!next_delta) return false;
                ops.push_back(PendingOp{false, iit->second, 0u, *next_delta});
                continue;
            }

            return false;
        }

        // Phase 2: commit atomically to RW __ARK_DATA slots.
        for (const auto& op : ops) {
            if (op.is_gate) {
                atomic_store_release(&gate_entries_[op.index].active_flag, op.gate_flag);
            } else {
                atomic_store_release(&imm_entries_[op.index].delta, op.imm_delta);
            }
        }
        return true;
    }

private:
    struct PristineWord {
        uint32_t rva = 0;
        uint32_t word = 0;
    };

    template <typename T>
    static T atomic_load_acquire(const T* ptr) noexcept {
#if defined(_MSC_VER)
        return std::atomic_ref<T>(*const_cast<T*>(ptr)).load(std::memory_order_acquire);
#else
        return __atomic_load_n(ptr, __ATOMIC_ACQUIRE);
#endif
    }

    template <typename T>
    static void atomic_store_release(T* ptr, T value) noexcept {
#if defined(_MSC_VER)
        std::atomic_ref<T>(*ptr).store(value, std::memory_order_release);
#else
        __atomic_store_n(ptr, value, __ATOMIC_RELEASE);
#endif
    }

    static bool is_all_zero(const uint8_t* p, size_t n) noexcept {
        for (size_t i = 0; i < n; ++i) {
            if (p[i] != 0) return false;
        }
        return true;
    }

    static bool identity_matches_hex(const uint8_t* identity, size_t len, std::string_view hex) noexcept {
        if (hex.size() != len * 2u) return false;
        auto nibble = [](char c) noexcept -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        for (size_t i = 0; i < len; ++i) {
            const int hi = nibble(hex[i * 2u]);
            const int lo = nibble(hex[i * 2u + 1u]);
            if (hi < 0 || lo < 0) return false;
            if (identity[i] != static_cast<uint8_t>((hi << 4) | lo)) return false;
        }
        return true;
    }

    [[nodiscard]] std::optional<uint32_t> vaddr_to_rva(uintptr_t vaddr) const noexcept {
        if (!valid_ || vaddr < image_base_) return std::nullopt;
        const uintptr_t rel = vaddr - image_base_;
        if ((rel % 4u) != 0u || rel > static_cast<uintptr_t>(std::numeric_limits<uint32_t>::max())) {
            return std::nullopt;
        }
        return static_cast<uint32_t>(rel);
    }

    bool valid_ = false;
    uint32_t version_ = 0;
    uint32_t platform_ = 0;
    uintptr_t image_base_ = 0;
    uint32_t text_rva_ = 0;
    uint32_t text_size_ = 0;
    ArkStaticInlineEntry* inline_entries_ = nullptr;
    size_t inline_count_ = 0;
    ArkStaticGateEntry* gate_entries_ = nullptr;
    size_t gate_count_ = 0;
    ArkStaticImmEntry* imm_entries_ = nullptr;
    size_t imm_count_ = 0;
    ArkStaticVTableEntry* vtable_entries_ = nullptr;
    size_t vtable_count_ = 0;

    std::unordered_map<uint32_t, size_t> inline_index_;
    std::unordered_map<uint32_t, size_t> gate_index_;
    std::unordered_map<uint32_t, size_t> imm_index_;
    std::unordered_map<uint32_t, size_t> vtable_index_;
    std::vector<PristineWord> pristine_words_;
};

} // namespace ark::core
