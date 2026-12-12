#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <utility>

#include "ark/core/native_hook_registry.hpp"

namespace ark::core {

/**
 * W^X-Safe Compile-Time Detour Trampoline Slot Pool.
 *
 * Eliminates file-scope `g_*` global singletons for native C/C++ detour functions without
 * emitting runtime JIT code (strictly compliant with non-jailbroken iOS W^X and Android
 * SELinux execute-only/W^X policies).
 *
 * Usage:
 *   struct MyHookTag {
 *       using Service = MyService;
 *       static Ret invoke(MyService* self, Ret (*next)(Args...), Args... args) {
 *           return self ? self->handle(next, args...) : (next ? next(args...) : Ret{});
 *       }
 *   };
 *   using MyPool = ark::core::TrampolineSlotPool<MyHookTag, Ret(Args...), 8>;
 *   auto lease = MyPool::acquire(this);
 *   // Pass `lease.fn_ptr()` and `lease.next_slot_sink()` to NativeHookRegistry.
 *   // On uninstall / destruction, `lease.release()` atomically detaches the slot for reuse.
 */
template <typename Tag, typename Signature, size_t Capacity = 8>
class TrampolineSlotPool;

template <typename Tag, typename Ret, typename... Args, size_t Capacity>
class TrampolineSlotPool<Tag, Ret(Args...), Capacity> {
public:
    static_assert(Capacity > 0, "TrampolineSlotPool Capacity must be >= 1");

    using Service = typename Tag::Service;
    using FnPtr = Ret (*)(Args...);

    class Lease {
    public:
        Lease() = default;
        ~Lease() { release(); }

        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;

        Lease(Lease&& other) noexcept : index_(other.index_) {
            other.index_ = kInvalidIndex;
        }

        Lease& operator=(Lease&& other) noexcept {
            if (this != &other) {
                release();
                index_ = other.index_;
                other.index_ = kInvalidIndex;
            }
            return *this;
        }

        [[nodiscard]] bool valid() const noexcept { return index_ < Capacity; }
        explicit operator bool() const noexcept { return valid(); }

        [[nodiscard]] FnPtr fn() const noexcept {
            return valid() ? entry_table()[index_] : nullptr;
        }

        [[nodiscard]] void* fn_ptr() const noexcept {
            return reinterpret_cast<void*>(fn());
        }

        [[nodiscard]] std::atomic<void* const*>* next_slot_sink() noexcept {
            return valid() ? &slots()[index_].next_fn_slot : nullptr;
        }

        [[nodiscard]] FnPtr load_next() const noexcept {
            if (!valid()) return nullptr;
            return load_chained_next<FnPtr>(slots()[index_].next_fn_slot);
        }

        void release() noexcept {
            if (!valid()) return;
            auto& slot = slots()[index_];
            slot.service.store(nullptr, std::memory_order_release);
            slot.next_fn_slot.store(nullptr, std::memory_order_release);
            slot.in_use.store(false, std::memory_order_release);
            index_ = kInvalidIndex;
        }

    private:
        friend class TrampolineSlotPool;
        static constexpr size_t kInvalidIndex = Capacity;
        explicit Lease(size_t idx) noexcept : index_(idx) {}
        size_t index_ = kInvalidIndex;
    };

    [[nodiscard]] static Lease acquire(Service* service, void* const* next_fn_slot = nullptr) noexcept {
        auto& pool = slots();
        for (size_t i = 0; i < Capacity; ++i) {
            bool expected = false;
            if (pool[i].in_use.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
                pool[i].next_fn_slot.store(next_fn_slot, std::memory_order_release);
                pool[i].service.store(service, std::memory_order_release);
                return Lease(i);
            }
        }
        return Lease{};
    }

    [[nodiscard]] static size_t active_count() noexcept {
        size_t n = 0;
        for (const auto& s : slots()) {
            if (s.in_use.load(std::memory_order_acquire)) ++n;
        }
        return n;
    }

    static constexpr size_t capacity() noexcept { return Capacity; }

private:
    struct Slot {
        std::atomic<bool> in_use{false};
        std::atomic<Service*> service{nullptr};
        std::atomic<void* const*> next_fn_slot{nullptr};
    };

    static std::array<Slot, Capacity>& slots() noexcept {
        static std::array<Slot, Capacity> storage{};
        return storage;
    }

    template <size_t Index>
    static Ret entry(Args... args) {
        auto& slot = slots()[Index];
        Service* svc = slot.service.load(std::memory_order_acquire);
        FnPtr next = load_chained_next<FnPtr>(slot.next_fn_slot);
        return Tag::invoke(svc, next, std::forward<Args>(args)...);
    }

    template <size_t... Is>
    static const std::array<FnPtr, Capacity>& build_table(std::index_sequence<Is...>) noexcept {
        static constexpr std::array<FnPtr, Capacity> kTable{&entry<Is>...};
        return kTable;
    }

    static const std::array<FnPtr, Capacity>& entry_table() noexcept {
        return build_table(std::make_index_sequence<Capacity>{});
    }
};

/**
 * Caller-Aware W^X-Safe Compile-Time Detour Trampoline Slot Pool.
 *
 * Identical to TrampolineSlotPool, except the top-level static entry function captures
 * the direct native return address (`__builtin_return_address(0)` on Clang/GCC) before
 * forwarding `(Service* self, FnPtr next, uintptr_t caller_addr, Args... args)` to
 * `Tag::invoke`. This preserves exact caller PC checks (e.g. SettingsLayerV2 call-site
 * disambiguation in NativeMenuService) without any file-scope `g_*` globals or JIT code.
 */
template <typename Tag, typename Signature, size_t Capacity = 8>
class CallerTrampolineSlotPool;

template <typename Tag, typename Ret, typename... Args, size_t Capacity>
class CallerTrampolineSlotPool<Tag, Ret(Args...), Capacity> {
public:
    static_assert(Capacity > 0, "CallerTrampolineSlotPool Capacity must be >= 1");

    using Service = typename Tag::Service;
    using FnPtr = Ret (*)(Args...);

    class Lease {
    public:
        Lease() = default;
        ~Lease() { release(); }

        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;

        Lease(Lease&& other) noexcept : index_(other.index_) {
            other.index_ = kInvalidIndex;
        }

        Lease& operator=(Lease&& other) noexcept {
            if (this != &other) {
                release();
                index_ = other.index_;
                other.index_ = kInvalidIndex;
            }
            return *this;
        }

        [[nodiscard]] bool valid() const noexcept { return index_ < Capacity; }
        explicit operator bool() const noexcept { return valid(); }

        [[nodiscard]] FnPtr fn() const noexcept {
            return valid() ? entry_table()[index_] : nullptr;
        }

        [[nodiscard]] void* fn_ptr() const noexcept {
            return reinterpret_cast<void*>(fn());
        }

        [[nodiscard]] std::atomic<void* const*>* next_slot_sink() noexcept {
            return valid() ? &slots()[index_].next_fn_slot : nullptr;
        }

        [[nodiscard]] FnPtr load_next() const noexcept {
            if (!valid()) return nullptr;
            return load_chained_next<FnPtr>(slots()[index_].next_fn_slot);
        }

        void release() noexcept {
            if (!valid()) return;
            auto& slot = slots()[index_];
            slot.service.store(nullptr, std::memory_order_release);
            slot.next_fn_slot.store(nullptr, std::memory_order_release);
            slot.in_use.store(false, std::memory_order_release);
            index_ = kInvalidIndex;
        }

    private:
        friend class CallerTrampolineSlotPool;
        static constexpr size_t kInvalidIndex = Capacity;
        explicit Lease(size_t idx) noexcept : index_(idx) {}
        size_t index_ = kInvalidIndex;
    };

    [[nodiscard]] static Lease acquire(Service* service, void* const* next_fn_slot = nullptr) noexcept {
        auto& pool = slots();
        for (size_t i = 0; i < Capacity; ++i) {
            bool expected = false;
            if (pool[i].in_use.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
                pool[i].next_fn_slot.store(next_fn_slot, std::memory_order_release);
                pool[i].service.store(service, std::memory_order_release);
                return Lease(i);
            }
        }
        return Lease{};
    }

    [[nodiscard]] static size_t active_count() noexcept {
        size_t n = 0;
        for (const auto& s : slots()) {
            if (s.in_use.load(std::memory_order_acquire)) ++n;
        }
        return n;
    }

    static constexpr size_t capacity() noexcept { return Capacity; }

private:
    struct Slot {
        std::atomic<bool> in_use{false};
        std::atomic<Service*> service{nullptr};
        std::atomic<void* const*> next_fn_slot{nullptr};
    };

    static std::array<Slot, Capacity>& slots() noexcept {
        static std::array<Slot, Capacity> storage{};
        return storage;
    }

    template <size_t Index>
    static Ret entry(Args... args) {
#if defined(__GNUC__) || defined(__clang__)
        const auto caller = reinterpret_cast<uintptr_t>(__builtin_return_address(0));
#else
        const uintptr_t caller = 0;
#endif
        auto& slot = slots()[Index];
        Service* svc = slot.service.load(std::memory_order_acquire);
        FnPtr next = load_chained_next<FnPtr>(slot.next_fn_slot);
        return Tag::invoke(svc, next, caller, std::forward<Args>(args)...);
    }

    template <size_t... Is>
    static const std::array<FnPtr, Capacity>& build_table(std::index_sequence<Is...>) noexcept {
        static constexpr std::array<FnPtr, Capacity> kTable{&entry<Is>...};
        return kTable;
    }

    static const std::array<FnPtr, Capacity>& entry_table() noexcept {
        return build_table(std::make_index_sequence<Capacity>{});
    }
};

/**
 * Stack-Safe RAII Active Service Slot for Context-Free C-ABI VTables.
 *
 * Replaces raw file-scope `std::atomic<Service*> g_active_*` globals across C-ABI ModBus
 * service exporters with deterministic RAII bind/unbind semantics that safely support both
 * LIFO nested and FIFO out-of-order multi-instance lifecycles while keeping `get()` wait-free.
 */
template <typename Service, typename Tag = void>
class ServiceInstanceSlot {
public:
    class Guard {
    public:
        Guard() = default;
        explicit Guard(Service* instance) noexcept { bind(instance); }
        ~Guard() { reset(); }

        Guard(const Guard&) = delete;
        Guard& operator=(const Guard&) = delete;

        Guard(Guard&& other) noexcept { steal_from(other); }
        Guard& operator=(Guard&& other) noexcept {
            if (this != &other) {
                reset();
                steal_from(other);
            }
            return *this;
        }

        void bind(Service* instance) noexcept {
            if (bound_ == instance) return;
            reset();
            if (!instance) return;
            std::lock_guard lock(state().mutex);
            bound_ = instance;
            prev_ = state().tail;
            next_ = nullptr;
            if (state().tail) {
                state().tail->next_ = this;
            } else {
                state().head = this;
            }
            state().tail = this;
            state().active.store(bound_, std::memory_order_release);
        }

        void reset() noexcept {
            if (!bound_) return;
            std::lock_guard lock(state().mutex);
            unlink_locked();
            bound_ = nullptr;
            state().active.store(state().tail ? state().tail->bound_ : nullptr,
                                 std::memory_order_release);
        }

        [[nodiscard]] bool active() const noexcept { return bound_ != nullptr; }
        [[nodiscard]] Service* bound() const noexcept { return bound_; }

    private:
        void unlink_locked() noexcept {
            if (prev_) {
                prev_->next_ = next_;
            } else if (state().head == this) {
                state().head = next_;
            }
            if (next_) {
                next_->prev_ = prev_;
            } else if (state().tail == this) {
                state().tail = prev_;
            }
            prev_ = nullptr;
            next_ = nullptr;
        }

        void steal_from(Guard& other) noexcept {
            if (!other.bound_) return;
            std::lock_guard lock(state().mutex);
            bound_ = other.bound_;
            prev_ = other.prev_;
            next_ = other.next_;
            if (prev_) {
                prev_->next_ = this;
            } else if (state().head == &other) {
                state().head = this;
            }
            if (next_) {
                next_->prev_ = this;
            } else if (state().tail == &other) {
                state().tail = this;
            }
            other.bound_ = nullptr;
            other.prev_ = nullptr;
            other.next_ = nullptr;
        }

        Service* bound_ = nullptr;
        Guard* prev_ = nullptr;
        Guard* next_ = nullptr;
    };

    [[nodiscard]] static Service* get() noexcept {
        return state().active.load(std::memory_order_acquire);
    }

    // For short callbacks racing unbind. Guard::reset waits for the reader.
    // Never bind, unbind, or wait for another thread while holding this access.
    class Access {
    public:
        Access() : lock_(state().mutex), service_(get()) {}
        Access(const Access&) = delete;
        Access& operator=(const Access&) = delete;
        explicit operator bool() const noexcept { return service_ != nullptr; }
        Service* operator->() const noexcept { return service_; }

    private:
        std::lock_guard<std::mutex> lock_;
        Service* service_;
    };

private:
    struct State {
        std::atomic<Service*> active{nullptr};
        std::mutex mutex;
        Guard* head = nullptr;
        Guard* tail = nullptr;
    };

    static State& state() noexcept {
        static State s;
        return s;
    }
};

} // namespace ark::core
