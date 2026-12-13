#include "ark/core/native_hook_registry.hpp"

#include <algorithm>
#include <cstring>
#include <sstream>

namespace ark::core {

static_assert(sizeof(std::atomic<void*>) == sizeof(void*),
              "std::atomic<void*> must match void* ABI size for C-ABI next_fn_slot");
static_assert(alignof(std::atomic<void*>) == alignof(void*),
              "std::atomic<void*> must match void* ABI alignment for C-ABI next_fn_slot");

namespace {

template <typename EntryPtr>
void sort_chain_entries(std::vector<EntryPtr>& entries) {
    std::sort(entries.begin(), entries.end(), [](const EntryPtr& a, const EntryPtr& b) {
        if (a->priority != b->priority) return a->priority > b->priority;
        return a->seq < b->seq;
    });
}

} // namespace

NativeHookRegistry::NativeHookRegistry(const IBinaryImage* image,
                                       IHookBackend* backend,
                                       ILogger* logger)
    : image_(image), backend_(backend), logger_(logger) {}

NativeHookRegistry::~NativeHookRegistry() {
    shutdown_all();
}

void NativeHookRegistry::log(ArkLogLevel level, std::string_view msg) const {
    if (logger_) {
        logger_->log(level, "NativeHookRegistry", msg);
    }
}

void NativeHookRegistry::set_inline_hooking_enabled(bool enabled) noexcept {
    inline_enabled_.store(enabled, std::memory_order_release);
}

void NativeHookRegistry::set_safe_mode_code_patching_enabled(bool enabled) noexcept {
    safe_mode_code_patching_enabled_.store(enabled, std::memory_order_release);
}

void NativeHookRegistry::set_safe_mode_essential_inline_hooking_enabled(bool enabled) noexcept {
    safe_mode_essential_inline_enabled_.store(enabled, std::memory_order_release);
}

bool NativeHookRegistry::is_inline_hooking_available() const noexcept {
    return inline_enabled_.load(std::memory_order_acquire) &&
           backend_ != nullptr &&
           backend_->supports_strategy(HookStrategy::InlineCode);
}

bool NativeHookRegistry::is_safe_mode_essential_inline_hooking_available() const noexcept {
    return safe_mode_essential_inline_enabled_.load(std::memory_order_acquire) &&
           backend_ != nullptr &&
           backend_->supports_strategy(HookStrategy::InlineCode);
}

bool NativeHookRegistry::is_vtable_hooking_available() const noexcept {
    return backend_ != nullptr &&
           backend_->supports_strategy(HookStrategy::VTableSlot);
}

bool NativeHookRegistry::is_code_patching_available() const noexcept {
    return is_inline_hooking_available() && image_ && image_->supports_native_game_abi();
}

bool NativeHookRegistry::is_safe_mode_code_patching_available() const noexcept {
    return safe_mode_code_patching_enabled_.load(std::memory_order_acquire) && backend_ && image_ &&
           backend_->supports_strategy(HookStrategy::InlineCode) && image_->supports_native_game_abi();
}

bool NativeHookRegistry::replace_code_words(std::span<const CodeWordChange> changes) {
    return replace_code_words(changes, false);
}

bool NativeHookRegistry::replace_code_words(std::span<const CodeWordChange> changes, bool safe_mode_required) {
    const bool ordinary_code_patching_available = is_code_patching_available();
    const bool safe_mode_code_patching_available = safe_mode_required &&
                                                    is_safe_mode_code_patching_available();
    if (changes.empty() || (!ordinary_code_patching_available && !safe_mode_code_patching_available)) return false;
    const auto text = image_->text_section();
    if (!text || !text->valid() || text->size < sizeof(uint32_t)) return false;
    std::lock_guard lock(mutex_);
    for (const auto& change : changes) {
        if (change.address % sizeof(uint32_t) || !text->contains_vaddr(change.address) ||
            change.address - text->vaddr > text->size - sizeof(uint32_t)) return false;
        for (const auto& [address, chain] : inline_chains_) {
            if (change.address >= address && change.address - address < chain->pristine_bytes.size()) return false;
        }
        const auto current = image_->read_effective_code_word(change.address);
        if (!current || *current != change.expected) return false;
    }
    return backend_->replace_code_words(changes);
}

bool NativeHookRegistry::read_host_or_live_bytes(uintptr_t addr, uint8_t* out_buf, size_t len) const {
    if (!addr || !out_buf || len == 0) return false;
    if (image_) {
        auto try_sec = [&](const std::optional<SectionView>& sec) -> bool {
            if (!sec || !sec->valid()) return false;
            if (!sec->contains_vaddr(addr) || len > sec->size - (addr - sec->vaddr)) return false;
            const uint8_t* ptr = sec->vaddr_to_ptr(addr);
            if (!ptr) return false;
            std::memcpy(out_buf, ptr, len);
            return true;
        };
        if (image_->read_pristine_code(addr, out_buf, len) ||
            try_sec(image_->rodata_section()) ||
            try_sec(image_->relro_section())) {
            return true;
        }
        if (image_->base_address() == 0) {
            return false; // Offline image: never dereference unmapped RVA directly
        }
    }
    // External live module or synthetic host target pointer
    std::memcpy(out_buf, reinterpret_cast<const void*>(addr), len);
    return true;
}

void NativeHookRegistry::retire_slot_locked(std::unique_ptr<std::atomic<void*>> slot) {
    if (slot) {
        retired_slots_.push_back(std::move(slot));
    }
}

void NativeHookRegistry::rewire_vtable_chain_locked(VTableChain& chain) {
    sort_chain_entries(chain.entries);
    if (chain.entries.empty()) {
        if (chain.backend_handle.valid() && backend_) {
            backend_->unhook(chain.backend_handle);
        }
        chain.backend_handle = {};
        return;
    }

    // Link tail-to-head so every entry's next_slot is valid BEFORE exposing a new head.
    void* next_target = chain.true_original;
    for (auto it = chain.entries.rbegin(); it != chain.entries.rend(); ++it) {
        (*it)->next_slot->store(next_target, std::memory_order_release);
        next_target = (*it)->detour_fn;
    }

    void* new_head = chain.entries.front()->detour_fn;
    if (backend_) {
        if (!backend_->patch_vtable_slot_value(chain.slot_addr, new_head)) {
            if (chain.backend_handle.valid()) {
                backend_->unhook(chain.backend_handle);
            }
            chain.backend_handle = backend_->hook_vtable_slot(chain.slot_addr, new_head);
        }
    }
}

void NativeHookRegistry::rewire_inline_chain_locked(InlineChain& chain) {
    sort_chain_entries(chain.entries);
    if (chain.entries.empty()) {
        if (chain.uses_indirect_stub && chain.head_slot) {
            chain.head_slot->store(chain.true_original, std::memory_order_release);
        } else if (chain.backend_handle.valid() && backend_) {
            backend_->unhook(chain.backend_handle);
            chain.backend_handle = {};
        }
        return;
    }

    // Link tail-to-head so every entry's next_slot is valid BEFORE updating head_slot.
    void* next_target = chain.true_original;
    for (auto it = chain.entries.rbegin(); it != chain.entries.rend(); ++it) {
        (*it)->next_slot->store(next_target, std::memory_order_release);
        next_target = (*it)->detour_fn;
    }

    void* new_head = chain.entries.front()->detour_fn;
    if (chain.uses_indirect_stub && chain.head_slot) {
        chain.head_slot->store(new_head, std::memory_order_release);
    } else if (backend_) {
        if (chain.backend_handle.valid()) {
            backend_->unhook(chain.backend_handle);
        }
        chain.backend_handle = backend_->hook_inline(reinterpret_cast<void*>(chain.target_addr), new_head);
        if (chain.backend_handle.valid()) {
            chain.true_original = chain.backend_handle.original_fn;
            // Refresh tail next_slot in case fallback backend allocated a fresh trampoline
            chain.entries.back()->next_slot->store(chain.true_original, std::memory_order_release);
        }
    }
}

bool NativeHookRegistry::hook_vtable_slot(std::string_view owner_mod_id,
                                          void** vtable_slot_addr,
                                          void* detour_fn,
                                          int32_t priority,
                                          ArkHookResult* out_result,
                                          std::atomic<void* const*>* publish_next_slot) {
    if (owner_mod_id.empty() || !vtable_slot_addr || !detour_fn || !backend_) {
        return false;
    }
    if (!backend_->supports_strategy(HookStrategy::VTableSlot)) {
        return false;
    }

    std::lock_guard lock(mutex_);
    const uintptr_t key = reinterpret_cast<uintptr_t>(vtable_slot_addr);

    auto entry = std::make_unique<ChainEntry>();
    entry->handle = next_handle_++;
    entry->seq = next_seq_++;
    entry->owner_mod_id = std::string(owner_mod_id);
    entry->priority = priority;
    entry->detour_fn = detour_fn;
    entry->next_slot = std::make_unique<std::atomic<void*>>(nullptr);
    void* const* next_ptr = reinterpret_cast<void* const*>(entry->next_slot.get());

    auto it = vtable_chains_.find(key);
    if (it == vtable_chains_.end()) {
        // Pre-seed next_slot with the pristine slot target before patching to prevent concurrent
        // null calls or recursive re-entry through an AOT-bridged vtable stub.
        void* current_fn = *vtable_slot_addr;
        if (image_) {
            if (auto pristine = image_->read_relro_pointer(reinterpret_cast<uintptr_t>(vtable_slot_addr))) {
                current_fn = reinterpret_cast<void*>(*pristine);
            }
        }
        entry->next_slot->store(current_fn, std::memory_order_release);
        if (publish_next_slot) publish_next_slot->store(next_ptr, std::memory_order_release);

        HookHandle h = backend_->hook_vtable_slot(vtable_slot_addr, detour_fn);
        if (!h.valid()) {
            if (publish_next_slot) publish_next_slot->store(nullptr, std::memory_order_release);
            return false;
        }
        entry->next_slot->store(h.original_fn, std::memory_order_release);

        auto chain = std::make_unique<VTableChain>();
        chain->slot_addr = vtable_slot_addr;
        chain->backend_handle = h;
        chain->true_original = h.original_fn;

        const uint64_t handle = entry->handle;
        void* orig_fn = chain->true_original;

        chain->entries.push_back(std::move(entry));
        vtable_chains_.emplace(key, std::move(chain));
        handle_index_.emplace(handle, HandleIndex{ARK_HOOK_VTABLE_SLOT, key, std::string(owner_mod_id)});

        if (out_result) {
            out_result->handle = handle;
            out_result->next_fn_slot = next_ptr;
            out_result->original_fn = orig_fn;
        }
        return true;
    }

    auto& chain = *it->second;
    const uint64_t handle = entry->handle;
    void* orig_fn = chain.true_original;

    chain.entries.push_back(std::move(entry));
    if (publish_next_slot) publish_next_slot->store(next_ptr, std::memory_order_release);
    rewire_vtable_chain_locked(chain);
    handle_index_.emplace(handle, HandleIndex{ARK_HOOK_VTABLE_SLOT, key, std::string(owner_mod_id)});

    if (out_result) {
        out_result->handle = handle;
        out_result->next_fn_slot = next_ptr;
        out_result->original_fn = orig_fn;
    }
    return true;
}

bool NativeHookRegistry::hook_inline_verified(std::string_view owner_mod_id,
                                              uintptr_t rva_or_addr,
                                              bool is_rva,
                                              const uint8_t* expected_16_bytes,
                                              void* detour_fn,
                                              int32_t priority,
                                              ArkHookResult* out_result,
                                              std::atomic<void* const*>* publish_next_slot) {
    return hook_inline_verified_impl(owner_mod_id, rva_or_addr, is_rva, expected_16_bytes,
                                     detour_fn, priority, /*allow_in_safe_mode=*/false, out_result,
                                     publish_next_slot);
}

bool NativeHookRegistry::hook_inline_essential(std::string_view owner_mod_id,
                                               uintptr_t rva_or_addr,
                                               bool is_rva,
                                               const uint8_t* expected_16_bytes,
                                               void* detour_fn,
                                               int32_t priority,
                                               ArkHookResult* out_result,
                                               std::atomic<void* const*>* publish_next_slot) {
    return hook_inline_verified_impl(owner_mod_id, rva_or_addr, is_rva, expected_16_bytes,
                                     detour_fn, priority, /*allow_in_safe_mode=*/true, out_result,
                                     publish_next_slot);
}

bool NativeHookRegistry::hook_inline_verified_impl(std::string_view owner_mod_id,
                                                   uintptr_t rva_or_addr,
                                                   bool is_rva,
                                                   const uint8_t* expected_16_bytes,
                                                   void* detour_fn,
                                                   int32_t priority,
                                                   bool allow_in_safe_mode,
                                                   ArkHookResult* out_result,
                                                   std::atomic<void* const*>* publish_next_slot) {
    const bool inline_allowed = is_inline_hooking_available() ||
                                (allow_in_safe_mode && is_safe_mode_essential_inline_hooking_available());
    if (owner_mod_id.empty() || !detour_fn || !inline_allowed) {
        return false;
    }

    uintptr_t target_addr = rva_or_addr;
    if (is_rva) {
        if (!image_ || (image_->base_address() == 0 && !image_->text_section().has_value())) {
            return false;
        }
        target_addr = image_->base_address() + rva_or_addr;
    }
    if (target_addr == 0) {
        return false;
    }

    std::lock_guard lock(mutex_);
    auto it = inline_chains_.find(target_addr);

    if (it != inline_chains_.end()) {
        auto& chain = *it->second;
        // Verify against the CACHED PRISTINE 16-byte prologue so multi-mod hooks never break each other!
        if (expected_16_bytes != nullptr) {
            if (!chain.has_pristine_bytes ||
                std::memcmp(chain.pristine_bytes.data(), expected_16_bytes, 16) != 0) {
                log(ARK_LOG_WARN,
                    "Inline hook signature mismatch against cached pristine prologue for mod '" +
                        std::string(owner_mod_id) + "'");
                return false;
            }
        }

        auto entry = std::make_unique<ChainEntry>();
        entry->handle = next_handle_++;
        entry->seq = next_seq_++;
        entry->owner_mod_id = std::string(owner_mod_id);
        entry->priority = priority;
        entry->detour_fn = detour_fn;
        entry->next_slot = std::make_unique<std::atomic<void*>>(chain.true_original);

        void* const* next_ptr = reinterpret_cast<void* const*>(entry->next_slot.get());
        const uint64_t handle = entry->handle;
        void* orig_fn = chain.true_original;

        chain.entries.push_back(std::move(entry));
        if (publish_next_slot) publish_next_slot->store(next_ptr, std::memory_order_release);
        rewire_inline_chain_locked(chain);
        handle_index_.emplace(handle, HandleIndex{ARK_HOOK_INLINE, target_addr, std::string(owner_mod_id)});

        if (out_result) {
            out_result->handle = handle;
            out_result->next_fn_slot = next_ptr;
            out_result->original_fn = orig_fn;
        }
        return true;
    }

    // First inline hook on target_addr: read and verify pristine 16-byte prologue
    std::array<uint8_t, 16> pristine{};
    const bool have_bytes = read_host_or_live_bytes(target_addr, pristine.data(), pristine.size());
    if (expected_16_bytes != nullptr) {
        if (!have_bytes || std::memcmp(pristine.data(), expected_16_bytes, 16) != 0) {
            log(ARK_LOG_WARN,
                "Inline hook 16-byte prologue verification failed for mod '" +
                    std::string(owner_mod_id) + "'");
            return false;
        }
    }

    auto chain = std::make_unique<InlineChain>();
    chain->target_addr = target_addr;
    chain->pristine_bytes = pristine;
    chain->has_pristine_bytes = have_bytes;
    chain->head_slot = std::make_unique<std::atomic<void*>>(nullptr);

    auto entry = std::make_unique<ChainEntry>();
    entry->handle = next_handle_++;
    entry->seq = next_seq_++;
    entry->owner_mod_id = std::string(owner_mod_id);
    entry->priority = priority;
    entry->detour_fn = detour_fn;
    entry->next_slot = std::make_unique<std::atomic<void*>>(reinterpret_cast<void*>(target_addr));
    void* const* next_ptr = reinterpret_cast<void* const*>(entry->next_slot.get());
    const uint64_t handle = entry->handle;
    chain->entries.push_back(std::move(entry));

    // Prefer race-free indirect dispatch stub on ARM64 backends
    HookHandle h = backend_->hook_inline_indirect(reinterpret_cast<void*>(target_addr),
                                                  chain->head_slot.get());
    if (h.valid()) {
        chain->uses_indirect_stub = true;
    } else {
        // Direct-only host backends do not patch executable code. Mobile code detours
        // use the indirect stub, which owns the original-code trampoline.
        if (publish_next_slot) publish_next_slot->store(next_ptr, std::memory_order_release);
        h = backend_->hook_inline(reinterpret_cast<void*>(target_addr), detour_fn);
        if (!h.valid()) {
            if (publish_next_slot) publish_next_slot->store(nullptr, std::memory_order_release);
            return false;
        }
        chain->uses_indirect_stub = false;
    }

    chain->backend_handle = h;
    chain->true_original = h.original_fn;

    chain->entries.front()->next_slot->store(chain->true_original, std::memory_order_release);
    void* orig_fn = chain->true_original;

    if (chain->uses_indirect_stub) {
        // Entry next_slot already points to true_original; now atomically publish detour as chain head.
        if (publish_next_slot) publish_next_slot->store(next_ptr, std::memory_order_release);
        chain->head_slot->store(detour_fn, std::memory_order_release);
    }

    inline_chains_.emplace(target_addr, std::move(chain));
    handle_index_.emplace(handle, HandleIndex{ARK_HOOK_INLINE, target_addr, std::string(owner_mod_id)});

    if (out_result) {
        out_result->handle = handle;
        out_result->next_fn_slot = next_ptr;
        out_result->original_fn = orig_fn;
    }
    return true;
}

std::optional<uintptr_t> NativeHookRegistry::resolve_verified_entry(const VerifiedEntry& entry) const {
    if (!image_) return std::nullopt;
    const SignatureResolver resolver(*image_);
    const auto binding = resolver.binding_for(entry);
    if (!binding) return std::nullopt;
    const auto address = resolver.executable_address(binding->rva, binding->expected_bytes.size());
    std::array<uint8_t, 16> pristine{};
    if (!address || !read_pristine_bytes(*address, pristine.data(), pristine.size()) ||
        pristine != binding->expected_bytes) {
        return std::nullopt;
    }
    return address;
}

bool NativeHookRegistry::hook_inline_verified(std::string_view owner_mod_id,
                                              const VerifiedEntry& entry,
                                              void* detour_fn,
                                              int32_t priority,
                                              ArkHookResult* out_result,
                                              std::atomic<void* const*>* publish_next_slot) {
    if (!image_ || !is_inline_hooking_available()) return false;
    const SignatureResolver resolver(*image_);
    const auto binding = resolver.binding_for(entry);
    if (!binding) return false;
    const auto address = resolver.executable_address(binding->rva, binding->expected_bytes.size());
    return address && hook_inline_verified(owner_mod_id, *address, false, binding->expected_bytes.data(),
                                           detour_fn, priority, out_result, publish_next_slot);
}

bool NativeHookRegistry::read_pristine_bytes(uintptr_t target_addr,
                                             uint8_t* out_buf,
                                             size_t len) const {
    if (!target_addr || !out_buf || len == 0) return false;
    std::lock_guard lock(mutex_);

    if (!read_host_or_live_bytes(target_addr, out_buf, len)) {
        return false;
    }

    // Overlay cached pristine 16-byte regions for any active inline hook overlapping [target_addr, target_addr+len)
    const uintptr_t req_end = target_addr + len;
    for (const auto& [hook_addr, chain] : inline_chains_) {
        if (!chain || !chain->has_pristine_bytes) continue;
        const uintptr_t hook_end = hook_addr + chain->pristine_bytes.size();
        const uintptr_t ov_start = std::max(target_addr, hook_addr);
        const uintptr_t ov_end = std::min(req_end, hook_end);
        if (ov_start < ov_end) {
            std::memcpy(out_buf + (ov_start - target_addr),
                        chain->pristine_bytes.data() + (ov_start - hook_addr),
                        static_cast<size_t>(ov_end - ov_start));
        }
    }
    return true;
}

bool NativeHookRegistry::unhook(uint64_t handle, std::string_view requester_mod_id) {
    if (handle == 0) return false;
    std::lock_guard lock(mutex_);

    auto idx_it = handle_index_.find(handle);
    if (idx_it == handle_index_.end()) return false;
    if (!requester_mod_id.empty() && idx_it->second.owner_mod_id != requester_mod_id) {
        return false;
    }

    const ArkHookKind kind = idx_it->second.kind;
    const uintptr_t key = idx_it->second.target_key;
    handle_index_.erase(idx_it);

    if (kind == ARK_HOOK_VTABLE_SLOT) {
        auto it = vtable_chains_.find(key);
        if (it == vtable_chains_.end()) return false;
        auto& chain = *it->second;
        for (auto eit = chain.entries.begin(); eit != chain.entries.end(); ++eit) {
            if ((*eit)->handle == handle) {
                (*eit)->next_slot->store(chain.true_original, std::memory_order_release);
                retire_slot_locked(std::move((*eit)->next_slot));
                chain.entries.erase(eit);
                break;
            }
        }
        rewire_vtable_chain_locked(chain);
        if (chain.entries.empty()) {
            vtable_chains_.erase(it);
        }
        return true;
    }

    auto it = inline_chains_.find(key);
    if (it == inline_chains_.end()) return false;
    auto& chain = *it->second;
    for (auto eit = chain.entries.begin(); eit != chain.entries.end(); ++eit) {
        if ((*eit)->handle == handle) {
            (*eit)->next_slot->store(chain.true_original, std::memory_order_release);
            retire_slot_locked(std::move((*eit)->next_slot));
            chain.entries.erase(eit);
            break;
        }
    }
    rewire_inline_chain_locked(chain);
    if (chain.entries.empty() && !chain.uses_indirect_stub) {
        inline_chains_.erase(it);
    }
    return true;
}

size_t NativeHookRegistry::unregister_mod(std::string_view owner_mod_id) {
    if (owner_mod_id.empty()) return 0;
    std::vector<uint64_t> to_remove;
    {
        std::lock_guard lock(mutex_);
        for (const auto& [h, idx] : handle_index_) {
            if (idx.owner_mod_id == owner_mod_id) {
                to_remove.push_back(h);
            }
        }
    }
    size_t removed = shadow_vtables_.unregister_mod(owner_mod_id);
    for (uint64_t h : to_remove) {
        if (unhook(h)) ++removed;
    }
    if (removed > 0) {
        log(ARK_LOG_INFO,
            "Unhooked " + std::to_string(removed) + " native hooks for mod '" +
                std::string(owner_mod_id) + "'");
    }
    return removed;
}

void NativeHookRegistry::shutdown_all() {
    shadow_vtables_.clear();
    std::lock_guard lock(mutex_);
    for (auto& [key, chain] : vtable_chains_) {
        (void)key;
        if (chain) {
            for (auto& e : chain->entries) {
                if (e && e->next_slot) {
                    e->next_slot->store(chain->true_original, std::memory_order_release);
                    retire_slot_locked(std::move(e->next_slot));
                }
            }
            chain->entries.clear();
            if (chain->backend_handle.valid() && backend_) {
                backend_->unhook(chain->backend_handle);
            }
        }
    }
    vtable_chains_.clear();

    for (auto& [key, chain] : inline_chains_) {
        (void)key;
        if (chain) {
            if (chain->head_slot) {
                chain->head_slot->store(chain->true_original, std::memory_order_release);
            }
            for (auto& e : chain->entries) {
                if (e && e->next_slot) {
                    e->next_slot->store(chain->true_original, std::memory_order_release);
                    retire_slot_locked(std::move(e->next_slot));
                }
            }
            chain->entries.clear();
            if (chain->backend_handle.valid() && backend_) {
                backend_->unhook(chain->backend_handle);
            }
        }
    }
    inline_chains_.clear();
    handle_index_.clear();
}

size_t NativeHookRegistry::active_hook_count() const {
    std::lock_guard lock(mutex_);
    return handle_index_.size();
}

size_t NativeHookRegistry::active_vtable_chain_count() const {
    std::lock_guard lock(mutex_);
    return vtable_chains_.size();
}

size_t NativeHookRegistry::active_inline_chain_count() const {
    std::lock_guard lock(mutex_);
    size_t active = 0;
    for (const auto& [k, c] : inline_chains_) {
        (void)k;
        if (c && !c->entries.empty()) ++active;
    }
    return active;
}

std::vector<HookDiagnosticEntry> NativeHookRegistry::list_active_hooks() const {
    std::lock_guard lock(mutex_);
    std::vector<HookDiagnosticEntry> out;
    out.reserve(handle_index_.size());

    for (const auto& [key, chain] : vtable_chains_) {
        if (!chain) continue;
        const size_t len = chain->entries.size();
        for (size_t i = 0; i < len; ++i) {
            const auto& e = chain->entries[i];
            if (!e) continue;
            out.push_back(HookDiagnosticEntry{
                e->handle,
                e->owner_mod_id,
                ARK_HOOK_VTABLE_SLOT,
                key,
                e->priority,
                len,
                i,
                false,
            });
        }
    }

    for (const auto& [key, chain] : inline_chains_) {
        if (!chain || chain->entries.empty()) continue;
        const size_t len = chain->entries.size();
        for (size_t i = 0; i < len; ++i) {
            const auto& e = chain->entries[i];
            if (!e) continue;
            out.push_back(HookDiagnosticEntry{
                e->handle,
                e->owner_mod_id,
                ARK_HOOK_INLINE,
                key,
                e->priority,
                len,
                i,
                chain->uses_indirect_stub,
            });
        }
    }

    std::sort(out.begin(), out.end(), [](const HookDiagnosticEntry& a, const HookDiagnosticEntry& b) {
        if (a.kind != b.kind) return a.kind < b.kind;
        if (a.target_addr != b.target_addr) return a.target_addr < b.target_addr;
        if (a.chain_position != b.chain_position) return a.chain_position < b.chain_position;
        return a.handle < b.handle;
    });
    return out;
}

} // namespace ark::core
