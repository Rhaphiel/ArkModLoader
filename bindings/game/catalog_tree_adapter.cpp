#include "game/catalog_tree_adapter.hpp"

#include <algorithm>
#include <cstring>

#include "game/targets.hpp"
#include "game/views.hpp"

namespace ark::bindings {

namespace {

template <typename T>
T& field_at(void* ptr, size_t offset) noexcept {
    return *reinterpret_cast<T*>(static_cast<uint8_t*>(ptr) + offset);
}

template <typename T>
const T& field_at_const(const void* ptr, size_t offset) noexcept {
    return *reinterpret_cast<const T*>(static_cast<const uint8_t*>(ptr) + offset);
}

void* host_alloc(CatalogTreeAdapter::AllocFn alloc_fn, size_t bytes) {
    return alloc_fn ? alloc_fn(bytes) : ::operator new(bytes);
}

constexpr size_t kRbNodeLeftOffset = 0;
constexpr size_t kRbNodeRightOffset = 8;
constexpr size_t kRbNodeParentOffset = 16;
constexpr size_t kRbNodeKeyOffset = 32;
constexpr size_t kRbIntNodeValOffset = 40;
constexpr size_t kRbIntNodeSize = 48;
constexpr size_t kRbStrNodeValOffset = 56;

} // namespace

ScopedGameString::ScopedGameString() {
    std::memset(&value, 0, sizeof(value));
}

ScopedGameString::ScopedGameString(std::string_view sv) {
    std::memset(&value, 0, sizeof(value));
    GameStdStringBridge::init_from_view(&value, sv);
}

ScopedGameString::~ScopedGameString() {
    GameStdStringBridge::destroy(&value);
}

HostStringPtrPair::HostStringPtrPair(std::string_view k, void* v) : value(v) {
    std::memset(&key, 0, sizeof(key));
    GameStdStringBridge::init_from_view(&key, k);
}

HostStringPtrPair::~HostStringPtrPair() {
    GameStdStringBridge::destroy(&key);
}

size_t CatalogTreeAdapter::position_pack(std::span<void*> order, size_t index,
                                         std::string_view after, std::string_view before,
                                         const ResolvedBindings& bindings) {
    if (index >= order.size()) return index;
    size_t left = order.size();
    size_t right = order.size();
    if (!after.empty() || !before.empty()) {
        for (size_t i = 0; i < order.size(); ++i) {
            if (i == index) continue;
            const auto id = PackView(order[i], bindings).id_view();
            if (!id) continue;
            if (!after.empty() && *id == after) left = i;
            if (!before.empty() && *id == before) right = i;
        }
    }

    // A missing anchor can occur during incremental loading. Keep the current
    // order if neither anchor exists or their relative order is contradictory.
    size_t dest = index;
    if (left < right) {
        dest = index < left ? left : left + 1;
    } else if (left == order.size() && right < order.size()) {
        dest = index < right ? right - 1 : right;
    }
    auto first = order.begin();
    if (dest < index) std::rotate(first + dest, first + index, first + index + 1);
    if (dest > index) std::rotate(first + index, first + index + 1, first + dest + 1);
    for (size_t i = 0; i < order.size(); ++i) {
        PackView(order[i], bindings).set_ordinal(static_cast<uint32_t>(i + 1));
    }
    return dest;
}

bool CatalogTreeAdapter::read_host_string(const void* raw, std::string* out) {
    if (!raw || !out) return false;
    const auto* gs = reinterpret_cast<const GameStdString*>(raw);
    const std::string_view sv = gs->view();
    if (sv.size() > 4096) return false;
    out->assign(sv.data(), sv.size());
    return true;
}

bool CatalogTreeAdapter::safe_vector_size(const HostPointerVector& vec,
                                          size_t max_elems,
                                          size_t* out_count) noexcept {
    const auto b = reinterpret_cast<uintptr_t>(vec.begin);
    const auto e = reinterpret_cast<uintptr_t>(vec.end);
    const auto c = reinterpret_cast<uintptr_t>(vec.capacity);
    if (b == 0 && e == 0 && c == 0) {
        if (out_count) *out_count = 0;
        return true;
    }
    if (b > e || e > c) return false;
    if (((e - b) % sizeof(void*)) != 0 || ((c - b) % sizeof(void*)) != 0) return false;
    const size_t cap_elems = (c - b) / sizeof(void*);
    if (cap_elems > max_elems) return false;
    if (out_count) *out_count = (e - b) / sizeof(void*);
    return true;
}

void* CatalogTreeAdapter::rbtree_find_string(const HostRbTree& tree,
                                             std::string_view key,
                                             bool* out_corrupt) {
    void* node = tree.root;
    std::string node_key;
    for (unsigned depth = 0; node && depth < 256; ++depth) {
        if (!read_host_string(static_cast<const uint8_t*>(node) + kRbNodeKeyOffset, &node_key)) {
            if (out_corrupt) *out_corrupt = true;
            return nullptr;
        }
        const int cmp = key.compare(node_key);
        if (cmp == 0) return node;
        node = field_at<void*>(node, cmp < 0 ? kRbNodeLeftOffset : kRbNodeRightOffset);
    }
    if (node && out_corrupt) *out_corrupt = true;
    return nullptr;
}

void* CatalogTreeAdapter::rbtree_node_ptr_value(const void* node) noexcept {
    return node ? field_at_const<void*>(node, kRbStrNodeValOffset) : nullptr;
}

void CatalogTreeAdapter::set_rbtree_node_ptr_value(void* node, void* value) noexcept {
    if (node) field_at<void*>(node, kRbStrNodeValOffset) = value;
}

void CatalogTreeAdapter::move_rbtree(HostRbTree& dst, HostRbTree& src) noexcept {
    dst = src;
    if (dst.root) {
        field_at<void*>(dst.root, kRbNodeParentOffset) = &dst.root;
    } else {
        dst.begin = &dst.root;
    }
    src.root = nullptr;
    src.begin = &src.root;
    src.size = 0;
}

bool CatalogTreeAdapter::insert_int_rbtree_node(HostRbTree& tree,
                                                int32_t key,
                                                void* value,
                                                AllocFn alloc_fn,
                                                RbTreeBalanceFn balance_fn) {
    void* parent = &tree.root;
    void** edge = &tree.root;
    void* cur = tree.root;
    while (cur) {
        const int32_t existing = field_at<int32_t>(cur, kRbNodeKeyOffset);
        if (existing == key) return false;
        parent = cur;
        edge = &field_at<void*>(cur, key < existing ? kRbNodeLeftOffset : kRbNodeRightOffset);
        cur = *edge;
    }
    void* raw = host_alloc(alloc_fn, kRbIntNodeSize);
    auto* node = static_cast<uint8_t*>(raw);
    std::memset(node, 0, kRbIntNodeSize);
    field_at<void*>(node, kRbNodeParentOffset) = parent;
    field_at<int32_t>(node, kRbNodeKeyOffset) = key;
    field_at<void*>(node, kRbIntNodeValOffset) = value;
    *edge = node;
    if (tree.begin == &tree.root || key < field_at<int32_t>(tree.begin, kRbNodeKeyOffset)) {
        tree.begin = node;
    }
    if (balance_fn) balance_fn(tree.root, node);
    ++tree.size;
    return true;
}

HostPointerVector CatalogTreeAdapter::alloc_pointer_vector(const std::vector<void*>& items, AllocFn alloc_fn) {
    HostPointerVector vec{};
    if (items.empty()) return vec;
    void* raw = host_alloc(alloc_fn, items.size() * sizeof(void*));
    vec.begin = static_cast<void**>(raw);
    std::copy(items.begin(), items.end(), vec.begin);
    vec.end = vec.capacity = vec.begin + items.size();
    return vec;
}

void CatalogTreeAdapter::append_pointer_retiring_old(HostPointerVector& vec,
                                                     size_t current_count,
                                                     void* item,
                                                     AllocFn alloc_fn,
                                                     std::vector<void*>& retired_buffers) {
    if (vec.end == vec.capacity) {
        const size_t new_cap = std::max<size_t>(current_count * 2, 16);
        auto** storage = static_cast<void**>(host_alloc(alloc_fn, new_cap * sizeof(void*)));
        if (current_count > 0) {
            std::memcpy(storage, vec.begin, current_count * sizeof(void*));
        }
        if (vec.begin) {
            retired_buffers.push_back(vec.begin);
        }
        vec.begin = storage;
        vec.end = storage + current_count;
        vec.capacity = storage + new_cap;
    }
    *vec.end++ = item;
}

bool CatalogTreeAdapter::build_song_indices(const std::vector<void*>& songs,
                                            const ResolvedBindings& bindings,
                                            AllocFn alloc_fn,
                                            PairInsertFn song_id_insert,
                                            RbTreeBalanceFn rb_tree_balance,
                                            bool reject_corrupt_or_duplicate,
                                            CatalogSongIndexBundle& out_bundle,
                                            std::string* out_error) {
    out_bundle.order = alloc_pointer_vector(songs, alloc_fn);
    for (void* s : songs) {
        std::string sid;
        if (!read_host_string(s, &sid)) {
            if (reject_corrupt_or_duplicate) {
                if (out_error) *out_error = "Corrupt song id encountered during index build";
                return false;
            }
            continue;
        }
        if (reject_corrupt_or_duplicate && rbtree_find_string(out_bundle.ids, sid) != nullptr) {
            if (out_error) *out_error = "Duplicate song id during index build: " + sid;
            return false;
        }
        HostStringPtrPair spair(sid, s);
        song_id_insert(&out_bundle.ids, &spair, &spair);

        const int32_t idx = SongView(s, bindings).idx();
        if (idx != LiveCatalogConstants::kSongNoIndexSentinel) {
            (void)insert_int_rbtree_node(out_bundle.numbers, idx, s, alloc_fn, rb_tree_balance);
        }
    }
    return true;
}

void CatalogTreeAdapter::swap_song_indices(void* catalogue_ptr,
                                           const ResolvedBindings& bindings,
                                           CatalogSongIndexBundle& fresh,
                                           CatalogSongIndexBundle& out_retired) noexcept {
    out_retired.order = songs_order(catalogue_ptr, bindings);
    move_rbtree(out_retired.ids, songs_by_id(catalogue_ptr, bindings));
    move_rbtree(out_retired.numbers, songs_by_idx(catalogue_ptr, bindings));

    songs_order(catalogue_ptr, bindings) = fresh.order;
    fresh.order = {};
    move_rbtree(songs_by_id(catalogue_ptr, bindings), fresh.ids);
    move_rbtree(songs_by_idx(catalogue_ptr, bindings), fresh.numbers);
}

HostPointerVector& CatalogTreeAdapter::songs_order(void* catalogue_ptr, const ResolvedBindings& b) noexcept {
    return field_at<HostPointerVector>(catalogue_ptr, b.live_catalog.songs_order_vector_offset);
}

const HostPointerVector& CatalogTreeAdapter::songs_order(const void* catalogue_ptr, const ResolvedBindings& b) noexcept {
    return field_at_const<HostPointerVector>(catalogue_ptr, b.live_catalog.songs_order_vector_offset);
}

HostPointerVector& CatalogTreeAdapter::packs_order(void* catalogue_ptr, const ResolvedBindings& b) noexcept {
    return field_at<HostPointerVector>(catalogue_ptr, b.live_catalog.packs_order_vector_offset);
}

const HostPointerVector& CatalogTreeAdapter::packs_order(const void* catalogue_ptr, const ResolvedBindings& b) noexcept {
    return field_at_const<HostPointerVector>(catalogue_ptr, b.live_catalog.packs_order_vector_offset);
}

HostRbTree& CatalogTreeAdapter::songs_by_id(void* catalogue_ptr, const ResolvedBindings& b) noexcept {
    return field_at<HostRbTree>(catalogue_ptr, b.live_catalog.songs_by_id_tree_offset);
}

const HostRbTree& CatalogTreeAdapter::songs_by_id(const void* catalogue_ptr, const ResolvedBindings& b) noexcept {
    return field_at_const<HostRbTree>(catalogue_ptr, b.live_catalog.songs_by_id_tree_offset);
}

HostRbTree& CatalogTreeAdapter::songs_by_idx(void* catalogue_ptr, const ResolvedBindings& b) noexcept {
    return field_at<HostRbTree>(catalogue_ptr, b.live_catalog.songs_by_idx_tree_offset);
}

HostRbTree& CatalogTreeAdapter::packs_by_id(void* catalogue_ptr, const ResolvedBindings& b) noexcept {
    return field_at<HostRbTree>(catalogue_ptr, b.live_catalog.packs_by_id_tree_offset);
}

const HostRbTree& CatalogTreeAdapter::packs_by_id(const void* catalogue_ptr, const ResolvedBindings& b) noexcept {
    return field_at_const<HostRbTree>(catalogue_ptr, b.live_catalog.packs_by_id_tree_offset);
}

const HostRbTree& CatalogTreeAdapter::favorites_by_id(const void* catalogue_ptr, const ResolvedBindings& b) noexcept {
    return field_at_const<HostRbTree>(catalogue_ptr, b.live_catalog.favorites_by_id_tree_offset);
}

const HostPointerVector& CatalogTreeAdapter::raw_vector_at_zero(const void* ptr) noexcept {
    return field_at_const<HostPointerVector>(ptr, 0);
}

} // namespace ark::bindings
