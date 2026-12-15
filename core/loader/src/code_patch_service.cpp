#include "ark/core/code_patch_service.hpp"

#include <cstring>
#include <limits>
#include <utility>

#include "ark/core/binding_profile.hpp"
#include "ark/core/signature_resolver.hpp"

namespace ark::core {

CodePatchService::CodePatchService(const IBinaryImage* image,
                                   NativeHookRegistry* hook_registry) noexcept
    : image_(image), hook_registry_(hook_registry) {}

bool CodePatchService::resolve_sites(std::string_view patch_key,
                                     std::vector<CodeWordChange>& out_changes,
                                     bool& out_simulated) const {
    out_changes.clear();
    out_simulated = false;
    if (patch_key.empty() || !image_ || !hook_registry_) return false;

    const auto prof = image_->binding_profile();
    if (!prof) return false;
    const auto* patch = prof->find_code_patch(patch_key);
    if (!patch || patch->disabled || patch->sites.empty()) return false;

    const bool ordinary_patching_available = hook_registry_->is_inline_hooking_available();
    const bool safe_mode_patching_available = patch->safe_mode_required &&
                                              hook_registry_->is_safe_mode_code_patching_available();
    if (!ordinary_patching_available && !safe_mode_patching_available) return false;

    const bool simulated = (image_->base_address() == 0);
    if (!simulated && !hook_registry_->is_code_patching_available() && !safe_mode_patching_available) return false;

    SignatureResolver sig(*image_, prof);
    const auto text = image_->text_section();
    out_changes.reserve(patch->sites.size());

    for (const auto& site : patch->sites) {
        if (site.symbol.empty() || (site.word_offset % 4u) != 0u) {
            out_changes.clear();
            return false;
        }
        const auto* sym = prof->find_symbol(site.symbol);
        if (!sym || sym->disabled || sym->rva == 0) {
            out_changes.clear();
            return false;
        }
        const VerifiedEntry ve{site.symbol, sym->rva, sym->expected_bytes};
        const auto resolved = sig.verify_entry(ve);
        if (!resolved.has_value()) {
            out_changes.clear();
            return false;
        }
        if (site.word_offset <= sym->expected_bytes.size() - sizeof(uint32_t)) {
            uint32_t prologue_word = 0;
            std::memcpy(&prologue_word, sym->expected_bytes.data() + site.word_offset, sizeof(prologue_word));
            if (prologue_word != site.expected_word) {
                out_changes.clear();
                return false;
            }
        }
        if (site.word_offset > std::numeric_limits<uintptr_t>::max() - *resolved) {
            out_changes.clear();
            return false;
        }
        const uintptr_t target_addr = *resolved + site.word_offset;
        if (!text || !text->valid() || text->size < sizeof(uint32_t) || !text->contains_vaddr(target_addr) ||
            target_addr - text->vaddr > text->size - sizeof(uint32_t)) {
            out_changes.clear();
            return false;
        }
        const auto current_word = image_->read_effective_code_word(target_addr);
        if (!current_word || *current_word != site.expected_word) {
            out_changes.clear();
            return false;
        }
        out_changes.push_back(CodeWordChange{target_addr, site.expected_word, site.replacement_word});
    }

    out_simulated = simulated;
    return !out_changes.empty();
}

bool CodePatchService::has_patch(std::string_view patch_key) const {
    if (patch_key.empty() || !hook_registry_) return false;

    std::lock_guard lock(mutex_);
    if (active_patches_.contains(std::string(patch_key))) return true;
    std::vector<CodeWordChange> changes;
    bool is_sim = false;
    return resolve_sites(patch_key, changes, is_sim);
}

bool CodePatchService::apply_patch(std::string_view mod_id, std::string_view patch_key) {
    if (mod_id.empty() || patch_key.empty() || !hook_registry_) return false;
    std::lock_guard lock(mutex_);
    const std::string key_str(patch_key);
    if (auto it = active_patches_.find(key_str); it != active_patches_.end()) {
        it->second.owners.insert(std::string(mod_id));
        return true;
    }

    std::vector<CodeWordChange> changes;
    bool simulated = false;
    if (!resolve_sites(patch_key, changes, simulated)) {
        return false;
    }
    const auto profile = image_ ? image_->binding_profile() : nullptr;
    const auto* patch = profile ? profile->find_code_patch(patch_key) : nullptr;
    if (!simulated && (!patch || !hook_registry_->replace_code_words(changes, patch->safe_mode_required))) {
        return false;
    }
    ActiveCodePatch state{};
    state.changes = std::move(changes);
    state.simulated = simulated;
    state.safe_mode_required = patch->safe_mode_required;
    state.owners.insert(std::string(mod_id));
    active_patches_.emplace(key_str, std::move(state));
    return true;
}

bool CodePatchService::restore_patch(std::string_view mod_id, std::string_view patch_key) {
    if (mod_id.empty() || patch_key.empty() || !hook_registry_) return false;
    std::lock_guard lock(mutex_);
    const auto it = active_patches_.find(std::string(patch_key));
    if (it == active_patches_.end()) {
        return true;
    }
    const std::string owner_str(mod_id);
    it->second.owners.erase(owner_str);
    if (!it->second.owners.empty()) {
        return true;
    }
    if (!it->second.simulated) {
        std::vector<CodeWordChange> restore;
        restore.reserve(it->second.changes.size());
        for (const auto& c : it->second.changes) {
            restore.push_back(CodeWordChange{c.address, c.replacement, c.expected});
        }
        if (!hook_registry_->replace_code_words(restore, it->second.safe_mode_required)) {
            it->second.owners.insert(owner_str);
            return false;
        }
    }
    active_patches_.erase(it);
    return true;
}

void CodePatchService::release_for_mod(std::string_view mod_id) {
    if (mod_id.empty() || !hook_registry_) return;
    std::lock_guard lock(mutex_);
    const std::string owner_str(mod_id);
    for (auto it = active_patches_.begin(); it != active_patches_.end();) {
        const bool had_owner = it->second.owners.erase(owner_str) > 0;
        if (had_owner && it->second.owners.empty()) {
            bool restored = true;
            if (!it->second.simulated) {
                std::vector<CodeWordChange> restore;
                restore.reserve(it->second.changes.size());
                for (const auto& c : it->second.changes) {
                    restore.push_back(CodeWordChange{c.address, c.replacement, c.expected});
                }
                restored = hook_registry_->replace_code_words(restore, it->second.safe_mode_required);
            }
            if (restored) {
                it = active_patches_.erase(it);
            } else {
                // Keep patch record active so active_patch_count() remains accurate and restore_all() can retry.
                ++it;
            }
        } else {
            ++it;
        }
    }
}

void CodePatchService::restore_all() {
    std::lock_guard lock(mutex_);
    if (!hook_registry_) {
        active_patches_.clear();
        return;
    }
    for (auto it = active_patches_.begin(); it != active_patches_.end();) {
        bool restored = true;
        if (!it->second.simulated) {
            std::vector<CodeWordChange> restore;
            restore.reserve(it->second.changes.size());
            for (const auto& c : it->second.changes) {
                restore.push_back(CodeWordChange{c.address, c.replacement, c.expected});
            }
            restored = hook_registry_->replace_code_words(restore, it->second.safe_mode_required);
        }
        if (restored) {
            it = active_patches_.erase(it);
        } else {
            ++it;
        }
    }
}

size_t CodePatchService::active_patch_count() const {
    std::lock_guard lock(mutex_);
    return active_patches_.size();
}

} // namespace ark::core
