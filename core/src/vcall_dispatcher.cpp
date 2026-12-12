#include "ark/core/shadow_vtable_manager.hpp"

#include <array>
#include <bit>
#include <tuple>
#include <type_traits>
#include <utility>

namespace ark::core {
namespace {

#if (defined(__aarch64__) && (defined(__ANDROID__) || defined(__APPLE__)))
extern "C" const unsigned char ark_vcall_thunks_begin[];
extern "C" void ark_vcall_invoke_original(void* target, ArkVCallFrame& frame);
#else
template <typename T>
uint64_t encode(T value) {
    if constexpr (std::is_pointer_v<T>) return reinterpret_cast<uintptr_t>(value);
    else if constexpr (std::is_same_v<T, float>) return std::bit_cast<uint32_t>(value);
    else return static_cast<uint64_t>(value);
}

template <typename T>
T decode(uint64_t value) {
    if constexpr (std::is_pointer_v<T>) return reinterpret_cast<T>(static_cast<uintptr_t>(value));
    else if constexpr (std::is_same_v<T, float>) return std::bit_cast<float>(static_cast<uint32_t>(value));
    else return static_cast<T>(value);
}

template <typename T>
T forward_arg(ArkVCallFrame& frame, size_t& gp, size_t& fp) {
    if constexpr (std::is_same_v<T, float>) return decode<T>(frame.fpr[fp++]);
    else return decode<T>(frame.gpr[gp++]);
}

template <size_t Slot, typename R, typename... Args>
R typed_thunk(void* instance, Args... args) {
    ArkVCallFrame frame{};
    frame.gpr[0] = encode(instance);
    size_t gp = 1;
    size_t fp = 0;
    const auto pack = [&]<typename T>(T value) {
        if constexpr (std::is_same_v<T, float>) frame.fpr[fp++] = encode(value);
        else frame.gpr[gp++] = encode(value);
    };
    (void)pack;
    (pack(args), ...);
    const auto invoke = [](void* original, ArkVCallFrame& call) {
        size_t arg_gp = 1;
        size_t arg_fp = 0;
        // Braced initialization keeps arguments in declaration order.
        const std::tuple<Args...> unpacked{forward_arg<Args>(call, arg_gp, arg_fp)...};
        const auto forward = [&](Args... forwarded) {
            return reinterpret_cast<R (*)(void*, Args...)>(original)(decode<void*>(call.gpr[0]), forwarded...);
        };
        if constexpr (std::is_void_v<R>) std::apply(forward, unpacked);
        else if constexpr (std::is_same_v<R, float>) call.return_fpr[0] = encode(std::apply(forward, unpacked));
        else call.return_gpr[0] = encode(std::apply(forward, unpacked));
    };
    if (auto* original = ShadowVTableManager::route(instance, Slot, frame, invoke)) invoke(original, frame);
    if constexpr (std::is_same_v<R, float>) return decode<R>(frame.return_fpr[0]);
    else if constexpr (!std::is_void_v<R>) return decode<R>(frame.return_gpr[0]);
}

template <typename R, typename... Args, size_t... Slots>
auto make_thunks(std::index_sequence<Slots...>) {
    return std::array<void*, sizeof...(Slots)>{reinterpret_cast<void*>(&typed_thunk<Slots, R, Args...>)...};
}

template <typename R, typename... Args>
void* static_thunk(size_t slot) {
    static const auto entries = make_thunks<R, Args...>(std::make_index_sequence<kVCallSlotCount>{});
    return entries[slot];
}
#endif

#ifdef _MSC_VER
void* deleting_destructor(void* instance, unsigned flags) {
    auto* original = ShadowVTableManager::before_destroy(instance, 0);
    return original ? reinterpret_cast<void* (*)(void*, unsigned)>(original)(instance, flags) : instance;
}
#else
template <size_t Slot>
void itanium_destructor(void* instance) {
    if (auto* original = ShadowVTableManager::before_destroy(instance, Slot)) {
        reinterpret_cast<void (*)(void*)>(original)(instance);
    }
}
#endif

} // namespace

void* vcall_thunk(size_t slot, VCallSignature signature) noexcept {
    if (slot >= kVCallSlotCount) return nullptr;
#if (defined(__aarch64__) && (defined(__ANDROID__) || defined(__APPLE__)))
    if (signature > VCallSignature::Arm64Registers) return nullptr;
    return const_cast<unsigned char*>(ark_vcall_thunks_begin + slot * 12);
#else
    switch (signature) {
        case VCallSignature::Void_This: return static_thunk<void>(slot);
        case VCallSignature::Void_This_Float: return static_thunk<void, float>(slot);
        case VCallSignature::Bool_This: return static_thunk<bool>(slot);
        case VCallSignature::Ptr_This: return static_thunk<void*>(slot);
        case VCallSignature::Void_This_Ptr: return static_thunk<void, void*>(slot);
        case VCallSignature::Int_This_Ptr: return static_thunk<int32_t, void*>(slot);
        case VCallSignature::Void_This_Ptr_Int: return static_thunk<void, void*, int32_t>(slot);
        case VCallSignature::Void_This_Float_Float: return static_thunk<void, float, float>(slot);
        case VCallSignature::Int_This: return static_thunk<int32_t>(slot);
        case VCallSignature::Float_This: return static_thunk<float>(slot);
        case VCallSignature::Void_This_Bool: return static_thunk<void, bool>(slot);
        case VCallSignature::Void_This_Int: return static_thunk<void, int32_t>(slot);
        case VCallSignature::Uint8_This: return static_thunk<uint8_t>(slot);
        case VCallSignature::Void_This_Uint8: return static_thunk<void, uint8_t>(slot);
        default: return nullptr;
    }
#endif
}

void* destructor_thunk(size_t slot) noexcept {
#ifdef _MSC_VER
    return slot == 0 ? reinterpret_cast<void*>(&deleting_destructor) : nullptr;
#else
    if (slot == 0) return reinterpret_cast<void*>(&itanium_destructor<0>);
    if (slot == 1) return reinterpret_cast<void*>(&itanium_destructor<1>);
    return nullptr;
#endif
}

extern "C" void* ark_vcall_route(void* instance, size_t slot, ArkVCallFrame* frame) noexcept {
    static_assert(offsetof(ArkVCallFrame, fpr) == 64);
    static_assert(offsetof(ArkVCallFrame, indirect_result) == 128);
    static_assert(offsetof(ArkVCallFrame, return_gpr) == 136);
    static_assert(offsetof(ArkVCallFrame, return_fpr) == 152);
    static_assert(sizeof(ArkVCallFrame) == 184);
#if (defined(__aarch64__) && (defined(__ANDROID__) || defined(__APPLE__)))
    return ShadowVTableManager::route(instance, slot, *frame, &ark_vcall_invoke_original);
#else
    return ShadowVTableManager::route(instance, slot, *frame, nullptr);
#endif
}

} // namespace ark::core
