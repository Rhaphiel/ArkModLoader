#pragma once

#include <functional>
#include <memory>
#include <string_view>

#include "ark/core/vcall_dispatcher.hpp"

namespace ark::core {

// Vptr publication, virtual calls and object lifetime changes must run on the
// owning engine thread. A compiler-generated virtual load is not an atomic_ref
// load, so the release store alone does not make concurrent calls safe.
class ShadowVTableManager {
public:
    using Callback = std::function<ArkEventResult(ArkVCallFrame&)>;
    using AroundCallback = std::function<void(ArkVCallFrame&, ArkVCallProceedFn, void*)>;
    using InvokeOriginal = void (*)(void*, ArkVCallFrame&);
    using OnDestroy = std::function<void(void*)>;

    struct Target {
        void** vtable = nullptr;
        size_t slots = 0;
        bool virtual_destructor = false; // Primary complete/deleting destructor starts at slot 0.
#ifdef _MSC_VER
        size_t prefix_slots = 1;
#else
        size_t prefix_slots = 2;
#endif
    };

    ShadowVTableManager();
    ~ShadowVTableManager();
    ShadowVTableManager(const ShadowVTableManager&) = delete;
    ShadowVTableManager& operator=(const ShadowVTableManager&) = delete;

    bool track(void* instance, Target target, OnDestroy&& on_destroy = {});
    bool detach(void* instance);
    [[nodiscard]] void** original_vtable(void* instance) const;
    [[nodiscard]] static void** canonical_vtable(const void* instance);
    [[nodiscard]] bool has_class_hooks(void** vtable) const;
    uint64_t hook_instance_vslot(std::string_view owner, void* instance, size_t slot,
                                VCallSignature signature, int32_t priority, Callback&& callback);
    uint64_t hook_class_vslot(std::string_view owner, Target target, size_t slot,
                             VCallSignature signature, int32_t priority, Callback&& callback);
    uint64_t hook_instance_vslot_around(std::string_view owner, void* instance, size_t slot,
                                       VCallSignature signature, int32_t priority, AroundCallback&& callback);
    uint64_t hook_class_vslot_around(std::string_view owner, Target target, size_t slot,
                                    VCallSignature signature, int32_t priority, AroundCallback&& callback);
    bool unhook(uint64_t handle, std::string_view owner = {});
    size_t unregister_mod(std::string_view owner);
    void clear();

    static void advance_frame();
    static void* route(void* instance, size_t slot, ArkVCallFrame& frame, InvokeOriginal invoke);
    static void* before_destroy(void* instance, size_t slot);

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace ark::core
