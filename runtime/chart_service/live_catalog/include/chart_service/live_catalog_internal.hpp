#pragma once

#include <utility>

#include "chart_service/live_catalog_service.hpp"
#include "game/catalog_tree_adapter.hpp"

namespace ark::runtime {

struct LiveCatalogService::RetiredIndices {
    bindings::CatalogSongIndexBundle indices{};
    uint64_t approx_bytes = 0;
    /* Deliberately never invokes native destructors during process teardown */
};

namespace live_catalog_detail {

inline constexpr size_t kMaxSessionSongs = 16384;

// Parser input is thread-local. Restore the outer document on nested calls
// and exceptions so the loader never keeps a pointer to a dead string.
class ScopedListOverride {
public:
    ScopedListOverride(const std::string*& slot, const std::string& document)
        : slot_(slot), previous_(std::exchange(slot, &document)) {}
    ~ScopedListOverride() { slot_ = previous_; }
    ScopedListOverride(const ScopedListOverride&) = delete;
    ScopedListOverride& operator=(const ScopedListOverride&) = delete;

private:
    const std::string*& slot_;
    const std::string* previous_;
};

class ScopedLiveParserFlags {
public:
    ScopedLiveParserFlags(bool skip_hooks, bool skip_notify)
        : prev_hooks_(std::exchange(tls_skip_hooks(), skip_hooks)),
          prev_notify_(std::exchange(tls_skip_notify(), skip_notify)) {}
    ~ScopedLiveParserFlags() {
        tls_skip_hooks() = prev_hooks_;
        tls_skip_notify() = prev_notify_;
    }
    ScopedLiveParserFlags(const ScopedLiveParserFlags&) = delete;
    ScopedLiveParserFlags& operator=(const ScopedLiveParserFlags&) = delete;

    static bool& tls_skip_hooks() noexcept {
        static thread_local bool flag = false;
        return flag;
    }
    static bool& tls_skip_notify() noexcept {
        static thread_local bool flag = false;
        return flag;
    }

private:
    bool prev_hooks_;
    bool prev_notify_;
};

inline uint32_t effective_declared_mask(const LiveSongSpec& spec) {
    if (spec.declared_class_mask != 0) return spec.declared_class_mask & 0x1Fu;
    if (!spec.aff_files.empty()) {
        uint32_t mask = 0;
        for (const auto& [rc, fname] : spec.aff_files) {
            if (rc >= 0 && rc <= 4 && !fname.empty()) {
                mask |= (1u << static_cast<uint32_t>(rc));
            }
        }
        if (mask != 0) return mask;
    }
    uint32_t mask = 0x07u; /* 0..2 always declared */
    if (spec.rating_class >= 0 && spec.rating_class <= 4) {
        mask |= (1u << static_cast<uint32_t>(spec.rating_class));
    }
    return mask;
}

} // namespace live_catalog_detail
} // namespace ark::runtime
