#if defined(__APPLE__) && defined(__MACH__)

#include "ios_hal.hpp"

#include <Foundation/Foundation.h>
#include <dlfcn.h>
#if __has_include(<libkern/OSCacheControl.h>)
#include <libkern/OSCacheControl.h>
#define ARK_IOS_HAS_OSCACHECONTROL 1
#endif
#include <mach-o/dyld.h>
#include <mach-o/getsect.h>
#include <mach-o/loader.h>
#include <mach/mach.h>
#include <mach/vm_prot.h>
#include <os/log.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ark/core/arm64_trampoline.hpp"

namespace ark::ios {
namespace {

bool only_current_thread() noexcept {
    const auto task = mach_task_self();
    thread_act_array_t threads = nullptr;
    mach_msg_type_number_t count = 0;
    if (task_threads(task, &threads, &count) != KERN_SUCCESS) return false;
    for (mach_msg_type_number_t i = 0; i < count; ++i) {
        (void)mach_port_deallocate(task, threads[i]);
    }
    (void)vm_deallocate(task, reinterpret_cast<vm_address_t>(threads), count * sizeof(thread_t));
    return count == 1;
}

void invalidate_ios_icache(void* addr, size_t len) noexcept {
    if (!addr || len == 0) return;
#if defined(ARK_IOS_HAS_OSCACHECONTROL)
    sys_icache_invalidate(addr, len);
#else
    auto* p = static_cast<char*>(addr);
    __builtin___clear_cache(p, p + len);
#endif
}

using CsOpsFn = int (*)(pid_t, unsigned int, void*, size_t);

CsOpsFn resolve_csops_fn() noexcept {
    static std::atomic<void*> cached{nullptr};
    static std::atomic<bool> resolved{false};
    if (!resolved.load(std::memory_order_acquire)) {
        void* sym = dlsym(RTLD_DEFAULT, "csops");
        cached.store(sym, std::memory_order_release);
        resolved.store(true, std::memory_order_release);
    }
    return reinterpret_cast<CsOpsFn>(cached.load(std::memory_order_acquire));
}

bool overlaps_static_bridge(const core::StaticBridgeTable& bridge, uintptr_t target_addr) noexcept {
    for (size_t off = 0; off < core::Arm64TrampolineBuilder::kPatchBytes; off += 4u) {
        if (bridge.read_effective_code_word(target_addr + off).has_value()) {
            return true;
        }
    }
    return false;
}

std::string uuid_to_hex(const uint8_t uuid[16]) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(32);
    for (int i = 0; i < 16; ++i) {
        out.push_back(kHex[(uuid[i] >> 4) & 0xF]);
        out.push_back(kHex[uuid[i] & 0xF]);
    }
    return out;
}

std::string extract_macho_uuid(const mach_header_64* header) {
    if (!header || header->magic != MH_MAGIC_64) return {};
    const uint8_t* cmds_base = reinterpret_cast<const uint8_t*>(header + 1);
    const size_t total_cmds = header->sizeofcmds;
    size_t off = 0;
    for (uint32_t i = 0; i < header->ncmds; ++i) {
        if (off > total_cmds || total_cmds - off < sizeof(load_command)) break;
        const auto* lc = reinterpret_cast<const load_command*>(cmds_base + off);
        if (lc->cmdsize < sizeof(load_command) || lc->cmdsize > total_cmds - off) break;
        if (lc->cmd == LC_UUID && lc->cmdsize >= sizeof(uuid_command)) {
            const auto* ucmd = reinterpret_cast<const uuid_command*>(cmds_base + off);
            return uuid_to_hex(ucmd->uuid);
        }
        off += lc->cmdsize;
    }
    return {};
}

bool validate_ios_ark_bridge_segments(const mach_header_64* header,
                                      uint32_t text_rva,
                                      uint32_t text_size) noexcept {
    if (!header || header->magic != MH_MAGIC_64 || text_size == 0) return false;
    const uint8_t* cmds_base = reinterpret_cast<const uint8_t*>(header + 1);
    const size_t total_cmds = header->sizeofcmds;
    size_t off = 0;
    const segment_command_64* text_seg = nullptr;
    const segment_command_64* ark_text_seg = nullptr;
    const segment_command_64* ark_data_seg = nullptr;
    for (uint32_t i = 0; i < header->ncmds; ++i) {
        if (off > total_cmds || total_cmds - off < sizeof(load_command)) break;
        const auto* lc = reinterpret_cast<const load_command*>(cmds_base + off);
        if (lc->cmdsize < sizeof(load_command) || lc->cmdsize > total_cmds - off) break;
        if (lc->cmd == LC_SEGMENT_64 && lc->cmdsize >= sizeof(segment_command_64)) {
            const auto* seg = reinterpret_cast<const segment_command_64*>(cmds_base + off);
            if (std::strncmp(seg->segname, "__TEXT", sizeof(seg->segname)) == 0) {
                text_seg = seg;
            } else if (std::strncmp(seg->segname, "__ARK_TEXT", sizeof(seg->segname)) == 0) {
                ark_text_seg = seg;
            } else if (std::strncmp(seg->segname, "__ARK_DATA", sizeof(seg->segname)) == 0) {
                ark_data_seg = seg;
            }
        }
        off += lc->cmdsize;
    }
    if (!text_seg || !ark_text_seg || !ark_data_seg) return false;
    constexpr vm_prot_t kRx = VM_PROT_READ | VM_PROT_EXECUTE;
    constexpr vm_prot_t kRw = VM_PROT_READ | VM_PROT_WRITE;
    if ((ark_text_seg->initprot & kRx) != kRx ||
        (ark_text_seg->initprot & VM_PROT_WRITE) != 0 ||
        (ark_text_seg->maxprot & VM_PROT_WRITE) != 0) {
        return false;
    }
    if ((ark_data_seg->initprot & kRw) != kRw ||
        (ark_data_seg->initprot & VM_PROT_EXECUTE) != 0) {
        return false;
    }
    if (ark_text_seg->vmaddr < text_seg->vmaddr) return false;
    const uint64_t seg_rel_start = ark_text_seg->vmaddr - text_seg->vmaddr;
    const uint64_t bridge_rva = static_cast<uint64_t>(text_rva);
    const uint64_t bridge_len = static_cast<uint64_t>(text_size);
    if (bridge_rva < seg_rel_start) return false;
    const uint64_t delta = bridge_rva - seg_rel_start;
    if (delta > ark_text_seg->vmsize || bridge_len > ark_text_seg->vmsize - delta) {
        return false;
    }
    return true;
}

const char* level_label(ArkLogLevel level) noexcept {
    switch (level) {
        case ARK_LOG_DEBUG: return "D";
        case ARK_LOG_INFO:  return "I";
        case ARK_LOG_WARN:  return "W";
        case ARK_LOG_ERROR: return "E";
        default:            return "I";
    }
}

os_log_type_t level_to_os_log_type(ArkLogLevel level) noexcept {
    switch (level) {
        case ARK_LOG_DEBUG: return OS_LOG_TYPE_DEBUG;
        case ARK_LOG_INFO:  return OS_LOG_TYPE_INFO;
        case ARK_LOG_WARN:  return OS_LOG_TYPE_DEFAULT;
        case ARK_LOG_ERROR: return OS_LOG_TYPE_ERROR;
        default:            return OS_LOG_TYPE_DEFAULT;
    }
}

class MachOBinaryImage final : public core::IBinaryImage {
public:
    core::StaticBridgeTable* aot_bridge() const noexcept override {
        return static_bridge_ && static_bridge_->valid() ? static_bridge_.get() : nullptr;
    }

    explicit MachOBinaryImage(std::shared_ptr<core::StaticBridgeTable> static_bridge)
        : static_bridge_(std::move(static_bridge)) {
        discover_main_executable();
    }

    std::string image_name() const override { return image_name_; }
    std::string build_id() const override { return uuid_; }
    uintptr_t base_address() const override { return base_addr_; }
    bool supports_native_game_abi() const noexcept override { return base_addr_ != 0; }

    std::optional<core::SectionView> text_section() const override {
        return text_.valid() ? std::optional<core::SectionView>(text_) : std::nullopt;
    }

    std::optional<core::SectionView> plt_section() const override {
        return stubs_.valid() ? std::optional<core::SectionView>(stubs_) : std::nullopt;
    }

    std::optional<core::SectionView> rodata_section() const override {
        return rodata_.valid() ? std::optional<core::SectionView>(rodata_) : std::nullopt;
    }

    std::optional<core::SectionView> relro_section() const override {
        return relro_.valid() ? std::optional<core::SectionView>(relro_) : std::nullopt;
    }

    void* find_exported_symbol(std::string_view symbol_name) const override {
        if (symbol_name.empty()) return nullptr;
        std::string sym(symbol_name);
        if (void* fn = dlsym(RTLD_DEFAULT, sym.c_str())) {
            return fn;
        }
        return dlsym(RTLD_MAIN_ONLY, sym.c_str());
    }

    uintptr_t find_module_base(std::string_view module_name) const override {
        if (module_name.empty() || image_name_.find(module_name) != std::string::npos) {
            return base_addr_;
        }
        const uint32_t count = _dyld_image_count();
        for (uint32_t i = 0; i < count; ++i) {
            const char* name = _dyld_get_image_name(i);
            if (name && std::string_view(name).find(module_name) != std::string_view::npos) {
                return reinterpret_cast<uintptr_t>(_dyld_get_image_header(i));
            }
        }
        return 0;
    }

    void* find_module_symbol(std::string_view module_name,
                             std::string_view symbol_name) const override {
        if (symbol_name.empty()) return nullptr;
        if (module_name.empty() || image_name_.find(module_name) != std::string::npos) {
            return find_exported_symbol(symbol_name);
        }
        const uint32_t count = _dyld_image_count();
        for (uint32_t i = 0; i < count; ++i) {
            const char* name = _dyld_get_image_name(i);
            if (name && std::string_view(name).find(module_name) != std::string_view::npos) {
                void* handle = dlopen(name, RTLD_NOLOAD | RTLD_LAZY);
                if (handle) {
                    void* sym = dlsym(handle, std::string(symbol_name).c_str());
                    dlclose(handle);
                    if (sym) return sym;
                }
            }
        }
        return dlsym(RTLD_DEFAULT, std::string(symbol_name).c_str());
    }

    std::optional<uintptr_t> read_relro_pointer(uintptr_t slot_vaddr) const override {
        if (!relro_.contains_vaddr(slot_vaddr) ||
            (slot_vaddr + sizeof(uintptr_t)) > (relro_.vaddr + relro_.size)) {
            return std::nullopt;
        }
        if (static_bridge_ && static_bridge_->valid()) {
            if (auto pristine = static_bridge_->read_pristine_vtable_slot(slot_vaddr)) {
                return pristine;
            }
        }
        uintptr_t val = 0;
        std::memcpy(&val, reinterpret_cast<const void*>(slot_vaddr), sizeof(val));
        return val;
    }

    bool read_pristine_code(uintptr_t vaddr, uint8_t* out_buf, size_t len) const override {
        if (!core::IBinaryImage::read_pristine_code(vaddr, out_buf, len)) {
            return false;
        }
        if (static_bridge_ && static_bridge_->valid()) {
            static_bridge_->overlay_pristine_code(vaddr, out_buf, len);
        }
        return true;
    }

    std::optional<uint32_t> read_effective_code_word(uintptr_t vaddr) const override {
        if (static_bridge_ && static_bridge_->valid()) {
            if (auto eff = static_bridge_->read_effective_code_word(vaddr)) {
                return eff;
            }
        }
        return core::IBinaryImage::read_effective_code_word(vaddr);
    }

private:
    void discover_main_executable() {
        const char* name = nullptr;
        const auto* header = find_ios_main_executable(&name);
        if (!header || header->magic != MH_MAGIC_64) return;
        image_name_ = name ? name : "Arc-mobile";
        base_addr_ = reinterpret_cast<uintptr_t>(header);
        uuid_ = extract_macho_uuid(header);

        unsigned long sz = 0;
        if (uint8_t* p = getsectiondata(header, "__TEXT", "__text", &sz); p && sz > 0) {
            text_ = core::SectionView{"__TEXT,__text", reinterpret_cast<uintptr_t>(p), p, sz};
        }
        if (uint8_t* p = getsectiondata(header, "__TEXT", "__stubs", &sz); p && sz > 0) {
            stubs_ = core::SectionView{"__TEXT,__stubs", reinterpret_cast<uintptr_t>(p), p, sz};
        }

        // Expose contiguous __TEXT,__const + __TEXT,__cstring (Itanium _ZTS names live in __TEXT,__const
        // and string literals in __TEXT,__cstring; both reside consecutively inside __TEXT).
        unsigned long const_sz = 0;
        unsigned long cstr_sz = 0;
        uint8_t* const_p = getsectiondata(header, "__TEXT", "__const", &const_sz);
        uint8_t* cstr_p = getsectiondata(header, "__TEXT", "__cstring", &cstr_sz);
        if (const_p && const_sz > 0 && cstr_p && cstr_sz > 0) {
            const uintptr_t s1 = reinterpret_cast<uintptr_t>(const_p);
            const uintptr_t e1 = s1 + const_sz;
            const uintptr_t s2 = reinterpret_cast<uintptr_t>(cstr_p);
            const uintptr_t e2 = s2 + cstr_sz;
            const uintptr_t lo = std::min(s1, s2);
            const uintptr_t hi = std::max(e1, e2);
            // Only merge if both sections are within the same __TEXT span (no large hole).
            if (hi - lo <= (const_sz + cstr_sz + 0x100000u)) {
                rodata_ = core::SectionView{
                    "__TEXT,__const+__cstring",
                    lo,
                    reinterpret_cast<const uint8_t*>(lo),
                    static_cast<size_t>(hi - lo),
                };
            } else {
                rodata_ = core::SectionView{"__TEXT,__const", s1, const_p, const_sz};
            }
        } else if (const_p && const_sz > 0) {
            rodata_ = core::SectionView{"__TEXT,__const", reinterpret_cast<uintptr_t>(const_p), const_p, const_sz};
        } else if (cstr_p && cstr_sz > 0) {
            rodata_ = core::SectionView{"__TEXT,__cstring", reinterpret_cast<uintptr_t>(cstr_p), cstr_p, cstr_sz};
        }

        // Newer iOS builds (7.3.1+) place vtables/typeinfo in __DATA_CONST,__const;
        // older builds (6.15.0) have no __DATA_CONST segment and place them in __DATA,__const.
        if (uint8_t* p = getsectiondata(header, "__DATA_CONST", "__const", &sz); p && sz > 0) {
            relro_ = core::SectionView{"__DATA_CONST,__const", reinterpret_cast<uintptr_t>(p), p, sz};
        } else if (uint8_t* p2 = getsectiondata(header, "__DATA", "__const", &sz); p2 && sz > 0) {
            relro_ = core::SectionView{"__DATA,__const", reinterpret_cast<uintptr_t>(p2), p2, sz};
        }
    }

    std::string image_name_;
    std::string uuid_;
    uintptr_t base_addr_ = 0;
    core::SectionView text_;
    core::SectionView stubs_;
    core::SectionView rodata_;
    core::SectionView relro_;
    std::shared_ptr<core::StaticBridgeTable> static_bridge_;
};

/**
 * Stock non-jailbreak iOS W^X-safe hook backend with adaptive `CS_DEBUGGED` support.
 *
 * - Always supports VTableSlot (remaps __DATA_CONST/__DATA data pages RW via Mach vm_protect,
 *   never RWX), ShadowVTable (heap vptr swap), and GotPlt.
 * - When `ark_patcher.py patch-ipa` has pre-instrumented the executable with an AOT Static Bridge
 *   (`__ARK_TEXT` RX + `__ARK_DATA` RW), handles InlineCode (`hook_inline_indirect` / `hook_inline`)
 *   and `replace_code_words` purely via atomic RW writes into `__ARK_DATA` (zero runtime code
 *   writes, 100% stock Apple W^X compliant).
 * - Probes `csops(getpid(), CS_OPS_STATUS, ...)` to detect `CS_DEBUGGED` (SideStore JIT /
 *   StikDebug / LiveContainer). When `!CS_DEBUGGED`, strictly fails closed to AOT/VTable-only.
 *   When `CS_DEBUGGED` is active, AOT Static Bridge remains primary for covered sites while
 *   uncovered sites unlock strict two-phase W^X dynamic ARM64 fallback (RW -> icache flush ->
 *   one-way RX; never simultaneous W+X).
 */
class IosHookBackend final : public core::IHookBackend {
public:
    explicit IosHookBackend(std::shared_ptr<core::StaticBridgeTable> static_bridge)
        : static_bridge_(std::move(static_bridge)),
          page_size_(resolve_page_size()) {}

    ~IosHookBackend() override {
        for (vm_address_t page : dynamic_trampoline_pages_) {
            if (page != 0) {
                (void)vm_deallocate(mach_task_self(), page, page_size_);
            }
        }
    }

    bool supports_strategy(core::HookStrategy strategy) const noexcept override {
        if (strategy == core::HookStrategy::InlineCode) {
            return (static_bridge_ != nullptr && static_bridge_->valid()) ||
                   is_cs_debugged_dynamic_unlocked();
        }
        return strategy == core::HookStrategy::ShadowVTable ||
               strategy == core::HookStrategy::VTableSlot ||
               strategy == core::HookStrategy::GotPlt;
    }

    core::HookHandle hook_vtable_slot(void** vtable_slot_addr, void* replacement_fn) override {
        if (!vtable_slot_addr || !replacement_fn) return {};

        std::lock_guard lock(mutex_);
        const uintptr_t slot_addr = reinterpret_cast<uintptr_t>(vtable_slot_addr);
        if (static_bridge_ && static_bridge_->valid() && static_bridge_->covers_vtable_slot(slot_addr)) {
            const auto orig = static_bridge_->install_vtable_slot(vtable_slot_addr, replacement_fn);
            if (!orig) return {};
            const uint64_t id = next_id_.fetch_add(1, std::memory_order_relaxed);
            records_.emplace(id, HookRecord{vtable_slot_addr, *orig, /*is_static_bridge=*/true});
            return core::HookHandle{id, core::HookStrategy::VTableSlot, *orig};
        }
        if (!make_data_page_writable(vtable_slot_addr)) {
            return {};
        }

        void* orig = __atomic_exchange_n(vtable_slot_addr, replacement_fn, __ATOMIC_ACQ_REL);
        const uint64_t id = next_id_.fetch_add(1, std::memory_order_relaxed);
        records_.emplace(id, HookRecord{vtable_slot_addr, orig, /*is_static_bridge=*/false});
        return core::HookHandle{id, core::HookStrategy::VTableSlot, orig};
    }

    core::HookHandle hook_inline_indirect(void* target_fn, std::atomic<void*>* head_slot) override {
        if (!target_fn || !head_slot) return {};
        const uintptr_t target_addr = reinterpret_cast<uintptr_t>(target_fn);
        if ((target_addr & 3u) != 0) return {};

        std::lock_guard lock(mutex_);
        if (has_inline_conflict_locked(target_addr)) return {};
        if (static_bridge_ && static_bridge_->valid()) {
            if (static_bridge_->covers_inline(target_addr)) {
                const auto tramp = static_bridge_->install_inline_indirect(target_fn, head_slot);
                if (!tramp) return {};
                const uint64_t id = next_id_.fetch_add(1, std::memory_order_relaxed);
                InlineHookRecord rec;
                rec.target_fn = target_fn;
                inline_records_.emplace(id, std::move(rec));
                return core::HookHandle{id, core::HookStrategy::InlineCode, *tramp};
            }
            if (overlaps_static_bridge(*static_bridge_, target_addr)) {
                return {};
            }
        }

        if (!is_cs_debugged_dynamic_unlocked()) {
            return {};
        }
        return install_dynamic_inline_indirect_locked(target_fn, head_slot, nullptr);
    }

    core::HookHandle hook_inline(void* target_fn, void* replacement_fn) override {
        if (!target_fn || !replacement_fn) return {};
        const uintptr_t target_addr = reinterpret_cast<uintptr_t>(target_fn);
        if ((target_addr & 3u) != 0) return {};

        std::lock_guard lock(mutex_);
        if (has_inline_conflict_locked(target_addr)) return {};
        if (static_bridge_ && static_bridge_->valid()) {
            if (static_bridge_->covers_inline(target_addr)) {
                auto owned_slot = std::make_unique<std::atomic<void*>>(nullptr);
                const auto tramp = static_bridge_->install_inline_indirect(target_fn, owned_slot.get());
                if (!tramp) return {};
                owned_slot->store(replacement_fn, std::memory_order_release);
                const uint64_t id = next_id_.fetch_add(1, std::memory_order_relaxed);
                InlineHookRecord rec;
                rec.target_fn = target_fn;
                rec.owned_slot = std::move(owned_slot);
                inline_records_.emplace(id, std::move(rec));
                return core::HookHandle{id, core::HookStrategy::InlineCode, *tramp};
            }
            if (overlaps_static_bridge(*static_bridge_, target_addr)) {
                return {};
            }
        }

        if (!is_cs_debugged_dynamic_unlocked()) {
            return {};
        }
        auto owned_slot = std::make_unique<std::atomic<void*>>(nullptr);
        auto* raw_slot = owned_slot.get();
        auto handle = install_dynamic_inline_indirect_locked(target_fn, raw_slot, std::move(owned_slot));
        if (handle.valid()) {
            raw_slot->store(replacement_fn, std::memory_order_release);
        }
        return handle;
    }

    bool replace_code_words(std::span<const core::CodeWordChange> changes) override {
        if (changes.empty()) return false;
        std::lock_guard lock(mutex_);
        if (static_bridge_ && static_bridge_->valid()) {
            size_t covered = 0;
            for (const auto& change : changes) {
                if (static_bridge_->read_effective_code_word(change.address).has_value()) {
                    ++covered;
                }
            }
            if (covered != 0) {
                return covered == changes.size() && static_bridge_->replace_code_words(changes);
            }
        }
        if (!is_cs_debugged_dynamic_unlocked() || !only_current_thread()) {
            return false;
        }
        return replace_code_words_dynamic_wx_locked(changes);
    }

    bool patch_vtable_slot_value(void** vtable_slot_addr, void* new_fn) override {
        if (!vtable_slot_addr || !new_fn) return false;
        std::lock_guard lock(mutex_);
        const uintptr_t slot_addr = reinterpret_cast<uintptr_t>(vtable_slot_addr);
        if (static_bridge_ && static_bridge_->valid() && static_bridge_->covers_vtable_slot(slot_addr)) {
            return static_bridge_->patch_vtable_slot(vtable_slot_addr, new_fn);
        }
        if (!make_data_page_writable(vtable_slot_addr)) {
            return false;
        }
        __atomic_store_n(vtable_slot_addr, new_fn, __ATOMIC_RELEASE);
        return true;
    }

    bool unhook(const core::HookHandle& handle) override {
        if (!handle.valid()) return false;
        std::lock_guard lock(mutex_);
        if (handle.strategy == core::HookStrategy::InlineCode) {
            const auto it = inline_records_.find(handle.id);
            if (it == inline_records_.end()) return false;
            bool ok = true;
            if (it->second.is_dynamic) {
                ok = patch_code_bytes_wx(it->second.target_fn,
                                         it->second.saved_bytes.data(),
                                         it->second.saved_bytes.size());
            } else if (static_bridge_ && static_bridge_->valid()) {
                ok = static_bridge_->clear_inline_slot(it->second.target_fn);
            }
            if (!ok) return false;
            if (it->second.owned_slot) {
                it->second.owned_slot->store(handle.original_fn, std::memory_order_release);
                retired_inline_slots_.push_back(std::move(it->second.owned_slot));
            }
            inline_records_.erase(it);
            return true;
        }
        if (handle.strategy != core::HookStrategy::VTableSlot) {
            return false;
        }
        const auto it = records_.find(handle.id);
        if (it == records_.end()) return false;
        const HookRecord rec = it->second;
        if (rec.is_static_bridge) {
            if (!static_bridge_ || !static_bridge_->valid() || !static_bridge_->clear_vtable_slot(rec.slot)) {
                return false;
            }
            records_.erase(it);
            return true;
        }
        if (!make_data_page_writable(rec.slot)) {
            return false;
        }
        __atomic_store_n(rec.slot, rec.original_fn, __ATOMIC_RELEASE);
        records_.erase(it);
        return true;
    }

private:
    struct HookRecord {
        void** slot = nullptr;
        void* original_fn = nullptr;
        bool is_static_bridge = false;
    };

    struct InlineHookRecord {
        void* target_fn = nullptr;
        std::unique_ptr<std::atomic<void*>> owned_slot;
        bool is_dynamic = false;
        std::array<uint8_t, core::Arm64TrampolineBuilder::kPatchBytes> saved_bytes{};
    };

    static void replace_code_words_self_anchor() noexcept {}

    static size_t resolve_page_size() noexcept {
        const long raw_ps = sysconf(_SC_PAGESIZE);
        return (raw_ps > 0) ? static_cast<size_t>(raw_ps) : 16384u;
    }

    static bool is_cs_debugged_dynamic_unlocked() noexcept {
#if defined(ARK_DEBUG_ALLOW_DYNAMIC_TEXT_PATCH)
        return evaluate_ios_adaptive_policy(nullptr, true).allow_dynamic_wx_inline_fallback;
#else
        return false;
#endif
    }

    bool freeze_trampoline_page_wx(vm_address_t page_addr, size_t used_bytes) const noexcept {
        if (page_addr == 0 || used_bytes == 0 || used_bytes > page_size_) return false;
        void* page_ptr = reinterpret_cast<void*>(page_addr);
        invalidate_ios_icache(page_ptr, used_bytes);
        // One-way W^X transition: RW -> RX (never simultaneous W+X).
        const kern_return_t kr = vm_protect(
            mach_task_self(), page_addr, page_size_, FALSE, VM_PROT_READ | VM_PROT_EXECUTE);
        if (kr != KERN_SUCCESS) return false;
        invalidate_ios_icache(page_ptr, used_bytes);
        return true;
    }

    bool make_code_pages_writable_wx(vm_address_t page_begin, vm_size_t span) const noexcept {
        kern_return_t kr = vm_protect(
            mach_task_self(), page_begin, span, FALSE,
            VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
        if (kr == KERN_SUCCESS) return true;
        kr = vm_protect(mach_task_self(), page_begin, span, FALSE, VM_PROT_READ | VM_PROT_WRITE);
        return kr == KERN_SUCCESS;
    }

    bool has_inline_conflict_locked(uintptr_t target_addr) const noexcept {
        constexpr uintptr_t kLen = core::Arm64TrampolineBuilder::kPatchBytes;
        if (target_addr > std::numeric_limits<uintptr_t>::max() - kLen) return true;
        const uintptr_t target_end = target_addr + kLen;
        for (const auto& [_, rec] : inline_records_) {
            if (!rec.target_fn) continue;
            const uintptr_t rec_addr = reinterpret_cast<uintptr_t>(rec.target_fn);
            const uintptr_t rec_end = rec_addr + kLen;
            if (target_addr < rec_end && rec_addr < target_end) return true;
        }
        return false;
    }

    bool patch_code_bytes_wx(void* target, const uint8_t* bytes, size_t len, bool* out_written = nullptr) const noexcept {
        if (out_written) *out_written = false;
        if (!target || !bytes || len == 0 || page_size_ == 0 || !only_current_thread()) return false;
        const uintptr_t start = reinterpret_cast<uintptr_t>(target);
        if (start % alignof(uint32_t) != 0) return false;
        if (start > std::numeric_limits<uintptr_t>::max() - len - page_size_) return false;
        const uintptr_t page_begin = start & ~(static_cast<uintptr_t>(page_size_) - 1u);
        const uintptr_t page_end =
            (start + len + page_size_ - 1u) & ~(static_cast<uintptr_t>(page_size_) - 1u);
        const vm_size_t span = static_cast<vm_size_t>(page_end - page_begin);
        const uintptr_t self_page =
            reinterpret_cast<uintptr_t>(&replace_code_words_self_anchor) &
            ~(static_cast<uintptr_t>(page_size_) - 1u);
        if (self_page >= page_begin && self_page < page_end) {
            return false;
        }
        // Phase 1 (W^X): remap target code page(s) RW (never X).
        if (!make_code_pages_writable_wx(static_cast<vm_address_t>(page_begin), span)) {
            return false;
        }
        if (out_written) *out_written = true;
        std::memcpy(target, bytes, len);
        invalidate_ios_icache(target, len);
        // Phase 2 (W^X): restore target code page(s) to RX (never W).
        const kern_return_t kr = vm_protect(
            mach_task_self(), static_cast<vm_address_t>(page_begin), span,
            FALSE, VM_PROT_READ | VM_PROT_EXECUTE);
        invalidate_ios_icache(target, len);
        return kr == KERN_SUCCESS;
    }

    core::HookHandle install_dynamic_inline_indirect_locked(
        void* target_fn,
        std::atomic<void*>* head_slot,
        std::unique_ptr<std::atomic<void*>> owned_slot) {
        constexpr size_t kSlotSize = core::Arm64TrampolineBuilder::kMaxTrampolineBytes;
        constexpr size_t kPairBytes = kSlotSize + core::Arm64TrampolineBuilder::kIndirectDispatchBytes;
        if (kPairBytes > page_size_) return {};
        if (has_inline_conflict_locked(reinterpret_cast<uintptr_t>(target_fn))) return {};

        uint8_t orig_bytes[core::Arm64TrampolineBuilder::kPatchBytes]{};
        std::memcpy(orig_bytes, target_fn, sizeof(orig_bytes));

        // Phase 1 (W^X): vm_allocate yields RW-only anonymous memory (never RWX).
        vm_address_t page_addr = 0;
        if (vm_allocate(mach_task_self(), &page_addr, page_size_, VM_FLAGS_ANYWHERE) != KERN_SUCCESS ||
            page_addr == 0) {
            return {};
        }

        auto* page_bytes = reinterpret_cast<uint8_t*>(page_addr);
        void* tramp_mem = page_bytes;
        void* stub_mem = page_bytes + kSlotSize;

        const auto built = core::Arm64TrampolineBuilder::build(
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(target_fn)),
            orig_bytes,
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(tramp_mem)));
        if (!built.ok || built.trampoline_code.empty() || built.trampoline_code.size() > kSlotSize) {
            (void)vm_deallocate(mach_task_self(), page_addr, page_size_);
            return {};
        }

        std::memcpy(tramp_mem, built.trampoline_code.data(), built.trampoline_code.size());
        uint8_t stub[core::Arm64TrampolineBuilder::kIndirectDispatchBytes]{};
        core::Arm64TrampolineBuilder::encode_indirect_dispatch(
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(head_slot)), stub);
        std::memcpy(stub_mem, stub, sizeof(stub));

        // Phase 2 (W^X): freeze trampoline+dispatch page permanently to RX.
        if (!freeze_trampoline_page_wx(page_addr, kPairBytes)) {
            (void)vm_deallocate(mach_task_self(), page_addr, page_size_);
            return {};
        }

        head_slot->store(tramp_mem, std::memory_order_release);

        uint8_t patch[core::Arm64TrampolineBuilder::kPatchBytes]{};
        core::Arm64TrampolineBuilder::encode_abs_jump(
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(stub_mem)), patch);
        bool bytes_written = false;
        if (!patch_code_bytes_wx(target_fn, patch, sizeof(patch), &bytes_written)) {
            if (bytes_written) {
                dynamic_trampoline_pages_.push_back(page_addr);
            } else {
                (void)vm_deallocate(mach_task_self(), page_addr, page_size_);
            }
            return {};
        }

        dynamic_trampoline_pages_.push_back(page_addr);
        const uint64_t id = next_id_.fetch_add(1, std::memory_order_relaxed);
        InlineHookRecord rec;
        rec.target_fn = target_fn;
        rec.owned_slot = std::move(owned_slot);
        rec.is_dynamic = true;
        std::memcpy(rec.saved_bytes.data(), orig_bytes, sizeof(orig_bytes));
        inline_records_.emplace(id, std::move(rec));
        return core::HookHandle{id, core::HookStrategy::InlineCode, tramp_mem};
    }

    bool replace_code_words_dynamic_wx_locked(std::span<const core::CodeWordChange> changes) const noexcept {
        if (changes.empty() || page_size_ == 0) return false;
        const uintptr_t self_page =
            reinterpret_cast<uintptr_t>(&replace_code_words_self_anchor) &
            ~(static_cast<uintptr_t>(page_size_) - 1u);
        std::vector<uintptr_t> pages;
        pages.reserve(changes.size());
        for (const auto& change : changes) {
            if ((change.address & 3u) != 0) return false;
            const uint32_t current_word =
                __atomic_load_n(reinterpret_cast<const uint32_t*>(change.address), __ATOMIC_ACQUIRE);
            if (current_word != change.expected) return false;
            const uintptr_t page = change.address & ~(static_cast<uintptr_t>(page_size_) - 1u);
            if (page == self_page) return false;
            if (std::find(pages.begin(), pages.end(), page) == pages.end()) {
                pages.push_back(page);
            }
        }

        size_t writable = 0;
        for (const uintptr_t page : pages) {
            if (!make_code_pages_writable_wx(static_cast<vm_address_t>(page), page_size_)) {
                break;
            }
            ++writable;
        }
        const bool ready = (writable == pages.size());
        bool matched = ready;
        if (ready) {
            for (const auto& change : changes) {
                const uint32_t live =
                    __atomic_load_n(reinterpret_cast<const uint32_t*>(change.address), __ATOMIC_ACQUIRE);
                if (live != change.expected) {
                    matched = false;
                    break;
                }
            }
            if (matched) {
                for (const auto& change : changes) {
                    __atomic_store_n(reinterpret_cast<uint32_t*>(change.address),
                                     change.replacement, __ATOMIC_RELEASE);
                    invalidate_ios_icache(reinterpret_cast<void*>(change.address), sizeof(uint32_t));
                }
            }
        }
        bool restored = true;
        for (size_t i = 0; i < writable; ++i) {
            if (vm_protect(mach_task_self(), static_cast<vm_address_t>(pages[i]), page_size_,
                           FALSE, VM_PROT_READ | VM_PROT_EXECUTE) != KERN_SUCCESS) {
                restored = false;
            }
        }
        if (matched) {
            for (const auto& change : changes) {
                invalidate_ios_icache(reinterpret_cast<void*>(change.address), sizeof(uint32_t));
            }
        }
        return matched && restored;
    }

    bool make_data_page_writable(void* addr) const noexcept {
        const vm_address_t page =
            static_cast<vm_address_t>(reinterpret_cast<uintptr_t>(addr) & ~(page_size_ - 1u));
        const vm_size_t len = page_size_;
        const kern_return_t kr1 = vm_protect(mach_task_self(), page, len, FALSE, VM_PROT_READ | VM_PROT_WRITE);
        if (kr1 == KERN_SUCCESS) return true;
        // Fallback 1: copy-on-write data remap (still W^X: never X).
        const kern_return_t kr2 = vm_protect(mach_task_self(), page, len, FALSE,
                                             VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
        if (kr2 == KERN_SUCCESS) return true;

        // Fallback 2: remap read-only __DATA_CONST data page with a private RW copy via vm_remap.
        // Pure data-only RW page (never VM_PROT_EXECUTE) — W^X compliant and handles iOS 15+
        // dyld4 __DATA_CONST regions whose max_protection was reduced to VM_PROT_READ.
        kern_return_t kr_remap = KERN_FAILURE;
        vm_address_t copy_page = 0;
        const kern_return_t kr_alloc = vm_allocate(mach_task_self(), &copy_page, len, VM_FLAGS_ANYWHERE);
        if (kr_alloc == KERN_SUCCESS && copy_page != 0) {
            std::memcpy(reinterpret_cast<void*>(copy_page), reinterpret_cast<const void*>(page), len);
            vm_address_t target_page = page;
            vm_prot_t cur_prot = VM_PROT_NONE;
            vm_prot_t max_prot = VM_PROT_NONE;
            kr_remap = vm_remap(
                mach_task_self(),
                &target_page,
                len,
                0,
                VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE,
                mach_task_self(),
                copy_page,
                FALSE,
                &cur_prot,
                &max_prot,
                VM_INHERIT_DEFAULT);
            (void)vm_deallocate(mach_task_self(), copy_page, len);
            if (kr_remap == KERN_SUCCESS) {
                const kern_return_t kr_post =
                    vm_protect(mach_task_self(), page, len, FALSE, VM_PROT_READ | VM_PROT_WRITE);
                if (kr_post == KERN_SUCCESS || (cur_prot & VM_PROT_WRITE) != 0) {
                    return true;
                }
            }
        }

        static std::atomic<bool> logged_once{false};
        if (!logged_once.exchange(true, std::memory_order_relaxed)) {
            os_log_error(
                OS_LOG_DEFAULT,
                "[ArkModLoader/iOS] make_data_page_writable failed (addr=0x%llx kr_rw=%d kr_copy=%d kr_remap=%d); "
                "re-patch IPA with AOT Static VTable Bridge for TPRO __DATA_CONST devices",
                static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(addr)),
                static_cast<int>(kr1),
                static_cast<int>(kr2),
                static_cast<int>(kr_remap));
        }
        return false;
    }

    std::shared_ptr<core::StaticBridgeTable> static_bridge_;
    size_t page_size_ = 16384u;
    std::mutex mutex_;
    std::atomic<uint64_t> next_id_{1};
    std::unordered_map<uint64_t, HookRecord> records_;
    std::unordered_map<uint64_t, InlineHookRecord> inline_records_;
    std::vector<vm_address_t> dynamic_trampoline_pages_;
    std::vector<std::unique_ptr<std::atomic<void*>>> retired_inline_slots_;
};

class IosLogger final : public core::ILogger {
public:
    explicit IosLogger(std::string logs_dir) : logs_dir_(std::move(logs_dir)) {
        os_log_handle_ = os_log_create("com.arkmodloader.ios", "runtime");
        if (!logs_dir_.empty()) {
            std::error_code ec;
            std::filesystem::create_directories(logs_dir_, ec);
            log_path_ = logs_dir_ + "/arkloader.log";
            rotate_if_oversized();
        }
    }

    void log(ArkLogLevel level, std::string_view tag, std::string_view msg) override {
        os_log_with_type(os_log_handle_ ? os_log_handle_ : OS_LOG_DEFAULT,
                         level_to_os_log_type(level),
                         "[%{public}.*s] %{public}.*s",
                         static_cast<int>(tag.size()), tag.data(),
                         static_cast<int>(msg.size()), msg.data());

        if (log_path_.empty()) return;
        std::lock_guard lock(file_mutex_);
        if (bytes_written_ >= kMaxLogBytes) {
            rotate_if_oversized();
            bytes_written_ = 0;
        }
        std::ofstream ofs(log_path_, std::ios::app);
        if (!ofs.is_open()) return;

        std::time_t now = std::time(nullptr);
        std::tm tm_buf{};
        localtime_r(&now, &tm_buf);
        char ts[32]{};
        std::snprintf(ts, sizeof(ts), "%02d:%02d:%02d", tm_buf.tm_hour, tm_buf.tm_min, tm_buf.tm_sec);
        ofs << ts << " [" << level_label(level) << "/" << tag << "] " << msg << '\n';
        bytes_written_ += tag.size() + msg.size() + 16u;
    }

private:
    static constexpr size_t kMaxLogBytes = 2u * 1024u * 1024u;

    void rotate_if_oversized() {
        if (log_path_.empty()) return;
        std::error_code ec;
        const auto sz = std::filesystem::file_size(log_path_, ec);
        if (!ec && sz >= kMaxLogBytes) {
            const std::string prev = logs_dir_ + "/arkloader.prev.log";
            std::filesystem::remove(prev, ec);
            ec.clear();
            std::filesystem::rename(log_path_, prev, ec);
        }
    }

    std::string logs_dir_;
    std::string log_path_;
    os_log_t os_log_handle_ = nullptr;
    std::mutex file_mutex_;
    size_t bytes_written_ = 0;
};

class IosStorageProvider final : public core::IStorageProvider {
public:
    explicit IosStorageProvider(std::string base_dir) : base_dir_(std::move(base_dir)) {}

    std::string mods_root_dir() const override { return base_dir_ + "/mods"; }
    std::string cache_dir() const override { return base_dir_ + "/cache"; }
    std::string logs_dir() const override { return base_dir_ + "/logs"; }

    bool file_exists(std::string_view host_path) const override {
        std::string p(host_path);
        struct stat st{};
        return stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
    }

private:
    std::string base_dir_;
};

} // namespace

core::IosCodeSignProbeResult probe_ios_codesign_status() noexcept {
    core::IosCodeSignProbeResult res{};
    const auto fn = resolve_csops_fn();
    if (!fn) {
        return res;
    }
    uint32_t flags = 0u;
    if (fn(getpid(), core::kCsOpsStatus, &flags, sizeof(flags)) == 0) {
        res.probe_succeeded = true;
        res.cs_flags = flags;
    }
    return res;
}

core::IosAdaptivePolicy evaluate_ios_adaptive_policy(
    const core::StaticBridgeTable* static_bridge,
    bool allow_adaptive_dynamic) noexcept {
    const auto probe = probe_ios_codesign_status();
    const bool aot_bound = (static_bridge != nullptr && static_bridge->valid());
    return core::IosAdaptivePolicy::evaluate(probe, aot_bound, allow_adaptive_dynamic);
}

const struct mach_header_64* find_ios_main_executable(const char** out_name) noexcept {
    const uint32_t count = _dyld_image_count();
    const mach_header_64* main_exec = nullptr;
    const char* main_exec_name = nullptr;
    const mach_header_64* bridged_img = nullptr;
    const char* bridged_name = nullptr;
    const mach_header_64* fallback_img = nullptr;
    const char* fallback_name = nullptr;

    for (uint32_t i = 0; i < count; ++i) {
        const auto* hdr = reinterpret_cast<const mach_header_64*>(_dyld_get_image_header(i));
        if (!hdr || hdr->magic != MH_MAGIC_64) continue;
        const char* name = _dyld_get_image_name(i);
        if (!fallback_img) {
            fallback_img = hdr;
            fallback_name = name;
        }
        unsigned long bridge_sz = 0;
        const bool has_bridge =
            getsectiondata(hdr, "__ARK_DATA", "__ark_bridge", &bridge_sz) != nullptr &&
            bridge_sz >= sizeof(core::ArkStaticBridgeHeaderV1);
        if (hdr->filetype == MH_EXECUTE) {
            if (has_bridge) {
                if (out_name) *out_name = name;
                return hdr;
            }
            if (!main_exec) {
                main_exec = hdr;
                main_exec_name = name;
            }
        } else if (has_bridge && !bridged_img) {
            bridged_img = hdr;
            bridged_name = name;
        }
    }

    if (bridged_img) {
        if (out_name) *out_name = bridged_name;
        return bridged_img;
    }
    if (main_exec) {
        if (out_name) *out_name = main_exec_name;
        return main_exec;
    }
    if (out_name) *out_name = fallback_name;
    return fallback_img;
}

std::shared_ptr<core::StaticBridgeTable> discover_ios_static_bridge() {
    const auto* header = find_ios_main_executable();
    if (!header || header->magic != MH_MAGIC_64) return nullptr;

    unsigned long sz = 0;
    uint8_t* data_ptr = getsectiondata(header, "__ARK_DATA", "__ark_bridge", &sz);
    if (!data_ptr || sz < sizeof(core::ArkStaticBridgeHeaderV1)) {
        return nullptr;
    }

    auto table = std::make_shared<core::StaticBridgeTable>();
    const std::string uuid = extract_macho_uuid(header);
    if (!table->bind(reinterpret_cast<uintptr_t>(header), data_ptr, static_cast<size_t>(sz), uuid, core::kStaticBridgeMachO)) {
        os_log_error(OS_LOG_DEFAULT,
                     "[ArkModLoader/iOS] Found __ARK_DATA,__ark_bridge (%lu B) but header validation failed",
                     sz);
        return nullptr;
    }
    if (!validate_ios_ark_bridge_segments(header, table->text_rva(), table->text_size())) {
        os_log_error(OS_LOG_DEFAULT,
                     "[ArkModLoader/iOS] __ARK_TEXT/__ARK_DATA segment protection or range validation failed");
        return nullptr;
    }

    os_log(OS_LOG_DEFAULT,
           "[ArkModLoader/iOS] AOT Static Bridge active (W^X-safe): inline=%zu gates=%zu imm=%zu vtable=%zu",
           table->inline_count(),
           table->gate_count(),
           table->imm_count(),
           table->vtable_count());
    return table;
}

std::unique_ptr<core::IBinaryImage> create_macho_binary_image(
    std::shared_ptr<core::StaticBridgeTable> static_bridge) {
    if (!static_bridge) {
        static_bridge = discover_ios_static_bridge();
    }
    return std::make_unique<MachOBinaryImage>(std::move(static_bridge));
}

std::unique_ptr<core::IHookBackend> create_ios_hook_backend(
    std::shared_ptr<core::StaticBridgeTable> static_bridge) {
    if (!static_bridge) {
        static_bridge = discover_ios_static_bridge();
    }
    return std::make_unique<IosHookBackend>(std::move(static_bridge));
}

std::unique_ptr<core::ILogger> create_ios_logger(const std::string& logs_dir) {
    return std::make_unique<IosLogger>(logs_dir);
}

std::unique_ptr<core::IStorageProvider> create_ios_storage(const std::string& base_dir) {
    return std::make_unique<IosStorageProvider>(base_dir);
}

} // namespace ark::ios

#endif // __APPLE__ && __MACH__
