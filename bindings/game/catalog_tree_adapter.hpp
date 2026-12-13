#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "cocos312/game_string.hpp"
#include "game/resolved_bindings.hpp"

namespace ark::bindings {

struct HostPointerVector {
    void** begin = nullptr;
    void** end = nullptr;
    void** capacity = nullptr;
};

struct HostRbTree {
    void* begin = nullptr;
    void* root = nullptr;
    size_t size = 0;

    HostRbTree() : begin(&root) {}
};

static_assert(sizeof(HostPointerVector) == 24, "Host libc++ std::vector must be 24 bytes");
static_assert(sizeof(HostRbTree) == 24, "Host libc++ std::map tree header must be 24 bytes");
static_assert(sizeof(GameStdString) == 24, "Host libc++ std::string must be 24 bytes");

struct ScopedGameString {
    GameStdString value{};

    ScopedGameString();
    explicit ScopedGameString(std::string_view sv);
    ~ScopedGameString();

    ScopedGameString(const ScopedGameString&) = delete;
    ScopedGameString& operator=(const ScopedGameString&) = delete;
};

struct HostStringPtrPair {
    GameStdString key{};
    void* value = nullptr;

    HostStringPtrPair(std::string_view k, void* v);
    ~HostStringPtrPair();

    HostStringPtrPair(const HostStringPtrPair&) = delete;
    HostStringPtrPair& operator=(const HostStringPtrPair&) = delete;
};

struct CatalogSongIndexBundle {
    HostPointerVector order{};
    HostRbTree ids{};
    HostRbTree numbers{};
};

/**
 * Encapsulates host libc++ SongDatabase / PackList container ABI (`std::vector<void*>`,
 * `std::map<std::string, void*>`, `std::map<int32_t, void*>`) so `runtime/chart_service`
 * operates on typed catalog operations without raw RB-tree node pointer arithmetic.
 */
class CatalogTreeAdapter {
public:
    using AllocFn = void* (*)(size_t);
    using PairInsertFn = void* (*)(void* tree, const void* key_pair, const void* val_pair);
    using RbTreeBalanceFn = void (*)(void* root, void* node);

    // Move an existing pack relative to its neighbors, then restore 1-based ordinals.
    static size_t position_pack(std::span<void*> order, size_t index,
                                std::string_view after, std::string_view before,
                                const ResolvedBindings& bindings);

    static bool read_host_string(const void* raw, std::string* out);
    static bool safe_vector_size(const HostPointerVector& vec, size_t max_elems, size_t* out_count) noexcept;

    static void* rbtree_find_string(const HostRbTree& tree, std::string_view key, bool* out_corrupt = nullptr);
    static void* rbtree_node_ptr_value(const void* node) noexcept;
    static void set_rbtree_node_ptr_value(void* node, void* value) noexcept;
    static void move_rbtree(HostRbTree& dst, HostRbTree& src) noexcept;
    static bool insert_int_rbtree_node(HostRbTree& tree,
                                       int32_t key,
                                       void* value,
                                       AllocFn alloc_fn,
                                       RbTreeBalanceFn balance_fn);

    static HostPointerVector alloc_pointer_vector(const std::vector<void*>& items, AllocFn alloc_fn);
    static void append_pointer_retiring_old(HostPointerVector& vec,
                                            size_t current_count,
                                            void* item,
                                            AllocFn alloc_fn,
                                            std::vector<void*>& retired_buffers);

    static bool build_song_indices(const std::vector<void*>& songs,
                                   const ResolvedBindings& bindings,
                                   AllocFn alloc_fn,
                                   PairInsertFn song_id_insert,
                                   RbTreeBalanceFn rb_tree_balance,
                                   bool reject_corrupt_or_duplicate,
                                   CatalogSongIndexBundle& out_bundle,
                                   std::string* out_error = nullptr);

    static void swap_song_indices(void* catalogue_ptr,
                                  const ResolvedBindings& bindings,
                                  CatalogSongIndexBundle& fresh,
                                  CatalogSongIndexBundle& out_retired) noexcept;

    static HostPointerVector& songs_order(void* catalogue_ptr, const ResolvedBindings& b) noexcept;
    static const HostPointerVector& songs_order(const void* catalogue_ptr, const ResolvedBindings& b) noexcept;
    static HostPointerVector& packs_order(void* catalogue_ptr, const ResolvedBindings& b) noexcept;
    static const HostPointerVector& packs_order(const void* catalogue_ptr, const ResolvedBindings& b) noexcept;
    static HostRbTree& songs_by_id(void* catalogue_ptr, const ResolvedBindings& b) noexcept;
    static const HostRbTree& songs_by_id(const void* catalogue_ptr, const ResolvedBindings& b) noexcept;
    static HostRbTree& songs_by_idx(void* catalogue_ptr, const ResolvedBindings& b) noexcept;
    static HostRbTree& packs_by_id(void* catalogue_ptr, const ResolvedBindings& b) noexcept;
    static const HostRbTree& packs_by_id(const void* catalogue_ptr, const ResolvedBindings& b) noexcept;
    static const HostRbTree& favorites_by_id(const void* catalogue_ptr, const ResolvedBindings& b) noexcept;
    static const HostPointerVector& raw_vector_at_zero(const void* ptr) noexcept;
};

} // namespace ark::bindings
