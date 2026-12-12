#pragma once

// ArkModLoader Header-Only C++20 Native Extension SDK (`ark_sdk_cpp`, ADR-005).
//
// Architectural contract:
//  - Zero dependencies beyond the C++20 standard library and `sdk/c_api/` headers.
//  - Zero includes from `core/`, `runtime/`, `bindings/`, or `lua.h`.
//  - Zero static link requirements; safe across DSO boundaries with `-fvisibility=hidden`.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <new>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "ark_api.h"
#include "ark_capabilities_api.h"
#include "ark_host_binding_api.h"
#include "ark_host_binding_meta_api.h"
#include "ark_host_hook_api.h"
#include "ark_host_json_api.h"
#include "ark_host_lifecycle_api.h"
#include "ark_host_lua_bridge_api.h"
#include "ark_host_vfs_api.h"
#include "ark_net_api.h"
#include "ark_ui_tree_api.h"

#if defined(_WIN32)
#define ARK_SDK_PLUGIN_EXPORT extern "C" __declspec(dllexport)
#else
#define ARK_SDK_PLUGIN_EXPORT extern "C" __attribute__((visibility("default")))
#endif

namespace ark::sdk {

template <typename Table>
struct ApiTraits;

template <>
struct ApiTraits<ArkHostVfsAPI> {
    static constexpr const char* kModId = ARK_HOST_VFS_API_MOD_ID;
    static constexpr const char* kName = ARK_HOST_VFS_API_NAME;
    static constexpr uint32_t kMinVersion = ARK_HOST_VFS_API_VERSION;
};

template <>
struct ApiTraits<ArkHostLifecycleAPI> {
    static constexpr const char* kModId = ARK_HOST_LIFECYCLE_API_MOD_ID;
    static constexpr const char* kName = ARK_HOST_LIFECYCLE_API_NAME;
    static constexpr uint32_t kMinVersion = 0x00010000u;
    static constexpr size_t kMinSize = offsetof(ArkHostLifecycleAPI, subscribe_scene_init);
};

template <>
struct ApiTraits<ArkHostHookAPI> {
    static constexpr const char* kModId = ARK_HOST_HOOK_API_MOD_ID;
    static constexpr const char* kName = ARK_HOST_HOOK_API_NAME;
    static constexpr uint32_t kMinVersion = 0x00010000u;
};

template <>
struct ApiTraits<ArkHostBindingAPI> {
    static constexpr const char* kModId = ARK_HOST_BINDING_API_MOD_ID;
    static constexpr const char* kName = ARK_HOST_BINDING_API_NAME;
    static constexpr uint32_t kMinVersion = 0x00010000u;
};

template <>
struct ApiTraits<ArkHostBindingMetaAPI> {
    static constexpr const char* kModId = ARK_HOST_BINDING_META_API_MOD_ID;
    static constexpr const char* kName = ARK_HOST_BINDING_META_API_NAME;
    static constexpr uint32_t kMinVersion = ARK_HOST_BINDING_META_API_VERSION;
};

template <>
struct ApiTraits<ArkHostLuaBridgeAPI> {
    static constexpr const char* kModId = ARK_HOST_LUA_BRIDGE_API_MOD_ID;
    static constexpr const char* kName = ARK_HOST_LUA_BRIDGE_API_NAME;
    static constexpr uint32_t kMinVersion = ARK_HOST_LUA_BRIDGE_API_VERSION;
};

template <>
struct ApiTraits<ArkHostJsonAPI> {
    static constexpr const char* kModId = ARK_HOST_JSON_API_MOD_ID;
    static constexpr const char* kName = ARK_HOST_JSON_API_NAME;
    static constexpr uint32_t kMinVersion = ARK_HOST_JSON_API_VERSION;
};

template <>
struct ApiTraits<ArkCapabilitiesAPI> {
    static constexpr const char* kModId = ARK_CAPABILITIES_API_MOD_ID;
    static constexpr const char* kName = ARK_CAPABILITIES_API_NAME;
    static constexpr uint32_t kMinVersion = ARK_CAPABILITIES_API_VERSION;
};

template <>
struct ApiTraits<ArkNetAPI> {
    static constexpr const char* kModId = ARK_NET_API_MOD_ID;
    static constexpr const char* kName = ARK_NET_API_NAME;
    static constexpr uint32_t kMinVersion = ARK_NET_API_VERSION;
};

template <>
struct ApiTraits<ArkDispatchAPI> {
    static constexpr const char* kModId = "ark";
    static constexpr const char* kName = "dispatch";
    static constexpr uint32_t kMinVersion = ARK_DISPATCH_API_VERSION;
};

template <>
struct ApiTraits<ArkShadowVTableAPI> {
    static constexpr const char* kModId = "ark";
    static constexpr const char* kName = "shadow_vtable";
    static constexpr uint32_t kMinVersion = 0x00010000u;
    static constexpr size_t kMinSize = offsetof(ArkShadowVTableAPI, canonical_vtable_of);
};

template <>
struct ApiTraits<ArkEventV2API> {
    static constexpr const char* kModId = "ark";
    static constexpr const char* kName = "event_v2";
    static constexpr uint32_t kMinVersion = ARK_EVENT_V2_API_VERSION;
};

[[nodiscard]] constexpr uint32_t dispatch_signature_hash(std::string_view signature) noexcept {
    uint32_t hash = 2166136261u;
    for (unsigned char byte : signature) {
        hash = (hash ^ byte) * 16777619u;
    }
    return hash;
}

template <typename Table>
[[nodiscard]] inline const Table* import_api(const ArkHostAPI* host,
                                             const char* owner_mod_id,
                                             const char* api_name,
                                             uint32_t min_version) noexcept {
    if (!host || !host->import_mod_api || !owner_mod_id || !api_name) return nullptr;
    ArkModApiExport exp{};
    if (!host->import_mod_api(owner_mod_id, api_name, min_version, &exp) || !exp.api_table) {
        return nullptr;
    }
    size_t minimum = sizeof(Table);
    if constexpr (requires { ApiTraits<Table>::kMinSize; }) {
        if (min_version <= ApiTraits<Table>::kMinVersion) minimum = ApiTraits<Table>::kMinSize;
    }
    if (exp.struct_size < minimum) return nullptr;
    return static_cast<const Table*>(exp.api_table);
}

template <typename Table>
[[nodiscard]] inline const Table* import_api(const ArkHostAPI* host) noexcept {
    return import_api<Table>(host, ApiTraits<Table>::kModId, ApiTraits<Table>::kName, ApiTraits<Table>::kMinVersion);
}

template <typename EventStruct, uint32_t ExpectedTag>
[[nodiscard]] inline const EventStruct* decode_binary_event(const ArkModBinaryEvent* ev) noexcept {
    if (!ev || ev->type_tag != ExpectedTag || !ev->payload_data || ev->struct_size < sizeof(EventStruct)) {
        return nullptr;
    }
    return static_cast<const EventStruct*>(ev->payload_data);
}

namespace val {

[[nodiscard]] inline ArkValue nil() noexcept {
    ArkValue v{};
    v.type = ARK_VAL_NIL;
    return v;
}

[[nodiscard]] inline ArkValue boolean(bool b) noexcept {
    ArkValue v{};
    v.type = ARK_VAL_BOOL;
    v.bool_val = b;
    return v;
}

[[nodiscard]] inline ArkValue integer(int64_t i) noexcept {
    ArkValue v{};
    v.type = ARK_VAL_INT;
    v.int_val = i;
    v.num_val = static_cast<double>(i);
    return v;
}

[[nodiscard]] inline ArkValue number(double d) noexcept {
    ArkValue v{};
    v.type = ARK_VAL_NUMBER;
    v.num_val = d;
    return v;
}

[[nodiscard]] inline ArkValue string(std::string_view sv) noexcept {
    ArkValue v{};
    v.type = ARK_VAL_STRING;
    v.str_val = ArkStringView{sv.data() ? sv.data() : "", sv.size()};
    return v;
}

[[nodiscard]] inline ArkValue table(ArkLuaTableHandle h) noexcept {
    ArkValue v{};
    v.type = ARK_VAL_TABLE;
    v.table_handle = h;
    return v;
}

[[nodiscard]] inline ArkValue callback(ArkLuaCallbackRef ref) noexcept {
    ArkValue v{};
    v.type = ARK_VAL_CALLBACK;
    v.callback_ref = ref;
    return v;
}

} // namespace val

class LuaCallView {
public:
    LuaCallView(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call) noexcept
        : lua_(lua), call_(call) {}

    [[nodiscard]] bool valid() const noexcept { return lua_ != nullptr && call_ != nullptr; }
    [[nodiscard]] const ArkHostLuaBridgeAPI* api() const noexcept { return lua_; }
    [[nodiscard]] ArkLuaCallContext* raw() const noexcept { return call_; }

    bool push(const ArkValue& v) const noexcept {
        return valid() && lua_->lua_push_result && lua_->lua_push_result(call_, &v);
    }
    bool push_nil() const noexcept { return push(val::nil()); }
    bool push_bool(bool b) const noexcept { return push(val::boolean(b)); }
    bool push_int(int64_t i) const noexcept { return push(val::integer(i)); }
    bool push_num(double d) const noexcept { return push(val::number(d)); }
    bool push_str(std::string_view sv) const noexcept { return push(val::string(sv)); }
    bool push_table(ArkLuaTableHandle h) const noexcept { return push(val::table(h)); }

    void set_error(const char* message) const noexcept {
        if (valid() && lua_->lua_set_error) lua_->lua_set_error(call_, message ? message : "");
    }

    [[nodiscard]] ArkLuaTableHandle create_table(size_t array_hint = 0, size_t hash_hint = 0) const noexcept {
        if (!valid() || !lua_->lua_create_table) return ARK_INVALID_LUA_TABLE_HANDLE;
        return lua_->lua_create_table(call_, array_hint, hash_hint);
    }

    bool set_field(ArkLuaTableHandle t, const char* key, const ArkValue& v) const noexcept {
        return valid() && lua_->lua_table_set_field && lua_->lua_table_set_field(call_, t, key, &v);
    }

    bool get_field(ArkLuaTableHandle t, const char* key, ArkValue& out) const noexcept {
        return valid() && lua_->lua_table_get_field && lua_->lua_table_get_field(call_, t, key, &out);
    }

    bool set_index(ArkLuaTableHandle t, int64_t index, const ArkValue& v) const noexcept {
        return valid() && lua_->lua_table_set_index && lua_->lua_table_set_index(call_, t, index, &v);
    }

    bool get_index(ArkLuaTableHandle t, int64_t index, ArkValue& out) const noexcept {
        return valid() && lua_->lua_table_get_index && lua_->lua_table_get_index(call_, t, index, &out);
    }

    [[nodiscard]] size_t table_length(ArkLuaTableHandle t) const noexcept {
        return (valid() && lua_->lua_table_length) ? lua_->lua_table_length(call_, t) : 0u;
    }

private:
    const ArkHostLuaBridgeAPI* lua_ = nullptr;
    ArkLuaCallContext* call_ = nullptr;
};

class ScopedModApiExport {
public:
    ScopedModApiExport() = default;
    ScopedModApiExport(const ArkModContext* ctx, const ArkHostAPI* host, std::string api_name)
        : ctx_(ctx), host_(host), api_name_(std::move(api_name)) {}

    ScopedModApiExport(const ScopedModApiExport&) = delete;
    ScopedModApiExport& operator=(const ScopedModApiExport&) = delete;

    ScopedModApiExport(ScopedModApiExport&& other) noexcept
        : ctx_(std::exchange(other.ctx_, nullptr)),
          host_(std::exchange(other.host_, nullptr)),
          api_name_(std::move(other.api_name_)) {
        other.api_name_.clear();
    }

    ScopedModApiExport& operator=(ScopedModApiExport&& other) noexcept {
        if (this != &other) {
            reset();
            ctx_ = std::exchange(other.ctx_, nullptr);
            host_ = std::exchange(other.host_, nullptr);
            api_name_ = std::move(other.api_name_);
            other.api_name_.clear();
        }
        return *this;
    }

    ~ScopedModApiExport() { reset(); }

    [[nodiscard]] bool active() const noexcept { return ctx_ != nullptr && host_ != nullptr && !api_name_.empty(); }
    explicit operator bool() const noexcept { return active(); }

    void reset() noexcept {
        if (active() && host_->unexport_mod_api) {
            (void)host_->unexport_mod_api(ctx_, api_name_.c_str());
        }
        ctx_ = nullptr;
        host_ = nullptr;
        api_name_.clear();
    }

private:
    const ArkModContext* ctx_ = nullptr;
    const ArkHostAPI* host_ = nullptr;
    std::string api_name_;
};

class ScopedSceneEnterSub {
public:
    ScopedSceneEnterSub() = default;
    ScopedSceneEnterSub(const ArkModContext* ctx, const ArkHostLifecycleAPI* lc, uint64_t handle) noexcept
        : ScopedSceneEnterSub(ctx, lc ? lc->unsubscribe_scene_enter : nullptr, handle) {}
    ScopedSceneEnterSub(const ArkModContext* ctx, decltype(ArkHostLifecycleAPI::unsubscribe_scene_enter) unsubscribe,
                        uint64_t handle) noexcept
        : ctx_(ctx), unsubscribe_(unsubscribe), handle_(handle) {}

    ScopedSceneEnterSub(const ScopedSceneEnterSub&) = delete;
    ScopedSceneEnterSub& operator=(const ScopedSceneEnterSub&) = delete;

    ScopedSceneEnterSub(ScopedSceneEnterSub&& other) noexcept
        : ctx_(std::exchange(other.ctx_, nullptr)),
          unsubscribe_(std::exchange(other.unsubscribe_, nullptr)),
          handle_(std::exchange(other.handle_, 0)) {}

    ScopedSceneEnterSub& operator=(ScopedSceneEnterSub&& other) noexcept {
        if (this != &other) {
            reset();
            ctx_ = std::exchange(other.ctx_, nullptr);
            unsubscribe_ = std::exchange(other.unsubscribe_, nullptr);
            handle_ = std::exchange(other.handle_, 0);
        }
        return *this;
    }

    ~ScopedSceneEnterSub() { reset(); }

    [[nodiscard]] uint64_t handle() const noexcept { return handle_; }
    explicit operator bool() const noexcept { return handle_ != 0; }

    void reset() noexcept {
        if (handle_ != 0 && ctx_ && unsubscribe_) {
            unsubscribe_(ctx_, handle_);
        }
        ctx_ = nullptr;
        unsubscribe_ = nullptr;
        handle_ = 0;
    }

private:
    const ArkModContext* ctx_ = nullptr;
    decltype(ArkHostLifecycleAPI::unsubscribe_scene_enter) unsubscribe_ = nullptr;
    uint64_t handle_ = 0;
};

class ScopedSceneExitSub {
public:
    ScopedSceneExitSub() = default;
    ScopedSceneExitSub(const ArkModContext* ctx, const ArkHostLifecycleAPI* lc, uint64_t handle) noexcept
        : ctx_(ctx), lc_(lc), handle_(handle) {}

    ScopedSceneExitSub(const ScopedSceneExitSub&) = delete;
    ScopedSceneExitSub& operator=(const ScopedSceneExitSub&) = delete;

    ScopedSceneExitSub(ScopedSceneExitSub&& other) noexcept
        : ctx_(std::exchange(other.ctx_, nullptr)),
          lc_(std::exchange(other.lc_, nullptr)),
          handle_(std::exchange(other.handle_, 0)) {}

    ScopedSceneExitSub& operator=(ScopedSceneExitSub&& other) noexcept {
        if (this != &other) {
            reset();
            ctx_ = std::exchange(other.ctx_, nullptr);
            lc_ = std::exchange(other.lc_, nullptr);
            handle_ = std::exchange(other.handle_, 0);
        }
        return *this;
    }

    ~ScopedSceneExitSub() { reset(); }

    [[nodiscard]] uint64_t handle() const noexcept { return handle_; }
    explicit operator bool() const noexcept { return handle_ != 0; }

    void reset() noexcept {
        if (handle_ != 0 && ctx_ && lc_ && lc_->unsubscribe_scene_exit) {
            lc_->unsubscribe_scene_exit(ctx_, handle_);
        }
        ctx_ = nullptr;
        lc_ = nullptr;
        handle_ = 0;
    }

private:
    const ArkModContext* ctx_ = nullptr;
    const ArkHostLifecycleAPI* lc_ = nullptr;
    uint64_t handle_ = 0;
};

class ScopedFrameTickSub {
public:
    ScopedFrameTickSub() = default;
    ScopedFrameTickSub(const ArkModContext* ctx, const ArkHostLifecycleAPI* lc, uint64_t handle) noexcept
        : ctx_(ctx), lc_(lc), handle_(handle) {}

    ScopedFrameTickSub(const ScopedFrameTickSub&) = delete;
    ScopedFrameTickSub& operator=(const ScopedFrameTickSub&) = delete;

    ScopedFrameTickSub(ScopedFrameTickSub&& other) noexcept
        : ctx_(std::exchange(other.ctx_, nullptr)),
          lc_(std::exchange(other.lc_, nullptr)),
          handle_(std::exchange(other.handle_, 0)) {}

    ScopedFrameTickSub& operator=(ScopedFrameTickSub&& other) noexcept {
        if (this != &other) {
            reset();
            ctx_ = std::exchange(other.ctx_, nullptr);
            lc_ = std::exchange(other.lc_, nullptr);
            handle_ = std::exchange(other.handle_, 0);
        }
        return *this;
    }

    ~ScopedFrameTickSub() { reset(); }

    [[nodiscard]] uint64_t handle() const noexcept { return handle_; }
    explicit operator bool() const noexcept { return handle_ != 0; }

    void reset() noexcept {
        if (handle_ != 0 && ctx_ && lc_ && lc_->unsubscribe_frame_tick) {
            lc_->unsubscribe_frame_tick(ctx_, handle_);
        }
        ctx_ = nullptr;
        lc_ = nullptr;
        handle_ = 0;
    }

private:
    const ArkModContext* ctx_ = nullptr;
    const ArkHostLifecycleAPI* lc_ = nullptr;
    uint64_t handle_ = 0;
};

class ScopedModEventSub {
public:
    ScopedModEventSub() = default;
    ScopedModEventSub(const ArkModContext* ctx, const ArkHostAPI* host, uint64_t handle) noexcept
        : ctx_(ctx), host_(host), handle_(handle) {}

    ScopedModEventSub(const ScopedModEventSub&) = delete;
    ScopedModEventSub& operator=(const ScopedModEventSub&) = delete;

    ScopedModEventSub(ScopedModEventSub&& other) noexcept
        : ctx_(std::exchange(other.ctx_, nullptr)),
          host_(std::exchange(other.host_, nullptr)),
          handle_(std::exchange(other.handle_, 0)) {}

    ScopedModEventSub& operator=(ScopedModEventSub&& other) noexcept {
        if (this != &other) {
            reset();
            ctx_ = std::exchange(other.ctx_, nullptr);
            host_ = std::exchange(other.host_, nullptr);
            handle_ = std::exchange(other.handle_, 0);
        }
        return *this;
    }

    ~ScopedModEventSub() { reset(); }

    [[nodiscard]] uint64_t handle() const noexcept { return handle_; }
    explicit operator bool() const noexcept { return handle_ != 0; }

    void reset() noexcept {
        if (handle_ != 0 && ctx_ && host_ && host_->unsubscribe_mod_event) {
            host_->unsubscribe_mod_event(ctx_, handle_);
        }
        ctx_ = nullptr;
        host_ = nullptr;
        handle_ = 0;
    }

private:
    const ArkModContext* ctx_ = nullptr;
    const ArkHostAPI* host_ = nullptr;
    uint64_t handle_ = 0;
};

class ScopedBinaryEventSub {
public:
    ScopedBinaryEventSub() = default;
    ScopedBinaryEventSub(const ArkModContext* ctx, const ArkHostAPI* host, uint64_t handle) noexcept
        : ctx_(ctx), host_(host), handle_(handle) {}

    ScopedBinaryEventSub(const ScopedBinaryEventSub&) = delete;
    ScopedBinaryEventSub& operator=(const ScopedBinaryEventSub&) = delete;

    ScopedBinaryEventSub(ScopedBinaryEventSub&& other) noexcept
        : ctx_(std::exchange(other.ctx_, nullptr)),
          host_(std::exchange(other.host_, nullptr)),
          handle_(std::exchange(other.handle_, 0)) {}

    ScopedBinaryEventSub& operator=(ScopedBinaryEventSub&& other) noexcept {
        if (this != &other) {
            reset();
            ctx_ = std::exchange(other.ctx_, nullptr);
            host_ = std::exchange(other.host_, nullptr);
            handle_ = std::exchange(other.handle_, 0);
        }
        return *this;
    }

    ~ScopedBinaryEventSub() { reset(); }

    [[nodiscard]] uint64_t handle() const noexcept { return handle_; }
    explicit operator bool() const noexcept { return handle_ != 0; }

    void reset() noexcept {
        if (handle_ != 0 && ctx_ && host_ && host_->unsubscribe_binary_event) {
            host_->unsubscribe_binary_event(ctx_, handle_);
        }
        ctx_ = nullptr;
        host_ = nullptr;
        handle_ = 0;
    }

private:
    const ArkModContext* ctx_ = nullptr;
    const ArkHostAPI* host_ = nullptr;
    uint64_t handle_ = 0;
};

class ScopedNativeHook {
public:
    ScopedNativeHook() = default;
    ScopedNativeHook(const ArkModContext* ctx, const ArkHostHookAPI* hook_api, const ArkHookResult& result) noexcept
        : ctx_(ctx), hook_(hook_api), result_(result) {}

    ScopedNativeHook(const ScopedNativeHook&) = delete;
    ScopedNativeHook& operator=(const ScopedNativeHook&) = delete;

    ScopedNativeHook(ScopedNativeHook&& other) noexcept
        : ctx_(std::exchange(other.ctx_, nullptr)),
          hook_(std::exchange(other.hook_, nullptr)),
          result_(std::exchange(other.result_, ArkHookResult{})) {}

    ScopedNativeHook& operator=(ScopedNativeHook&& other) noexcept {
        if (this != &other) {
            reset();
            ctx_ = std::exchange(other.ctx_, nullptr);
            hook_ = std::exchange(other.hook_, nullptr);
            result_ = std::exchange(other.result_, ArkHookResult{});
        }
        return *this;
    }

    ~ScopedNativeHook() { reset(); }

    [[nodiscard]] uint64_t handle() const noexcept { return result_.handle; }
    [[nodiscard]] void* const* next_fn_slot() const noexcept { return result_.next_fn_slot; }
    [[nodiscard]] void* original_fn() const noexcept { return result_.original_fn; }
    [[nodiscard]] const ArkHookResult& result() const noexcept { return result_; }
    explicit operator bool() const noexcept { return result_.handle != 0; }

    template <typename Fn>
    [[nodiscard]] Fn load_next() const noexcept {
        if (result_.next_fn_slot && *result_.next_fn_slot) {
            return reinterpret_cast<Fn>(*result_.next_fn_slot);
        }
        return reinterpret_cast<Fn>(result_.original_fn);
    }

    template <typename Fn>
    [[nodiscard]] Fn next() const noexcept {
        return load_next<Fn>();
    }

    void reset() noexcept {
        if (result_.handle != 0 && ctx_ && hook_ && hook_->unhook_native) {
            (void)hook_->unhook_native(ctx_, result_.handle);
        }
        ctx_ = nullptr;
        hook_ = nullptr;
        result_ = {};
    }

private:
    const ArkModContext* ctx_ = nullptr;
    const ArkHostHookAPI* hook_ = nullptr;
    ArkHookResult result_{};
};

class ScopedCodePatch {
public:
    ScopedCodePatch() = default;
    ScopedCodePatch(const ArkModContext* ctx, const ArkHostBindingAPI* binding, std::string patch_key)
        : ctx_(ctx), binding_(binding), patch_key_(std::move(patch_key)) {}

    ScopedCodePatch(const ScopedCodePatch&) = delete;
    ScopedCodePatch& operator=(const ScopedCodePatch&) = delete;

    ScopedCodePatch(ScopedCodePatch&& other) noexcept
        : ctx_(std::exchange(other.ctx_, nullptr)),
          binding_(std::exchange(other.binding_, nullptr)),
          patch_key_(std::move(other.patch_key_)) {
        other.patch_key_.clear();
    }

    ScopedCodePatch& operator=(ScopedCodePatch&& other) noexcept {
        if (this != &other) {
            reset();
            ctx_ = std::exchange(other.ctx_, nullptr);
            binding_ = std::exchange(other.binding_, nullptr);
            patch_key_ = std::move(other.patch_key_);
            other.patch_key_.clear();
        }
        return *this;
    }

    ~ScopedCodePatch() { reset(); }

    [[nodiscard]] bool active() const noexcept { return ctx_ != nullptr && binding_ != nullptr && !patch_key_.empty(); }
    explicit operator bool() const noexcept { return active(); }

    void reset() noexcept {
        if (active() && binding_->restore_code_patch) {
            (void)binding_->restore_code_patch(ctx_, patch_key_.c_str());
        }
        ctx_ = nullptr;
        binding_ = nullptr;
        patch_key_.clear();
    }

private:
    const ArkModContext* ctx_ = nullptr;
    const ArkHostBindingAPI* binding_ = nullptr;
    std::string patch_key_;
};

class ScopedVfsMount {
public:
    ScopedVfsMount() = default;
    ScopedVfsMount(const ArkModContext* ctx, const ArkHostVfsAPI* vfs, std::string sub_owner)
        : ctx_(ctx), vfs_(vfs), sub_owner_(std::move(sub_owner)) {}

    ScopedVfsMount(const ScopedVfsMount&) = delete;
    ScopedVfsMount& operator=(const ScopedVfsMount&) = delete;

    ScopedVfsMount(ScopedVfsMount&& other) noexcept
        : ctx_(std::exchange(other.ctx_, nullptr)),
          vfs_(std::exchange(other.vfs_, nullptr)),
          sub_owner_(std::move(other.sub_owner_)) {
        other.sub_owner_.clear();
    }

    ScopedVfsMount& operator=(ScopedVfsMount&& other) noexcept {
        if (this != &other) {
            reset();
            ctx_ = std::exchange(other.ctx_, nullptr);
            vfs_ = std::exchange(other.vfs_, nullptr);
            sub_owner_ = std::move(other.sub_owner_);
            other.sub_owner_.clear();
        }
        return *this;
    }

    ~ScopedVfsMount() { reset(); }

    [[nodiscard]] bool active() const noexcept { return ctx_ != nullptr && vfs_ != nullptr && !sub_owner_.empty(); }
    explicit operator bool() const noexcept { return active(); }

    void reset() noexcept {
        if (active() && vfs_->unmount_scoped) {
            vfs_->unmount_scoped(ctx_, sub_owner_.c_str());
        }
        ctx_ = nullptr;
        vfs_ = nullptr;
        sub_owner_.clear();
    }

private:
    const ArkModContext* ctx_ = nullptr;
    const ArkHostVfsAPI* vfs_ = nullptr;
    std::string sub_owner_;
};

class ScopedLuaCallback {
public:
    ScopedLuaCallback() = default;
    ScopedLuaCallback(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua, ArkLuaCallbackRef ref) noexcept
        : ctx_(ctx), lua_(lua), ref_(ref) {}

    ScopedLuaCallback(const ScopedLuaCallback&) = delete;
    ScopedLuaCallback& operator=(const ScopedLuaCallback&) = delete;

    ScopedLuaCallback(ScopedLuaCallback&& other) noexcept
        : ctx_(std::exchange(other.ctx_, nullptr)),
          lua_(std::exchange(other.lua_, nullptr)),
          ref_(std::exchange(other.ref_, ARK_INVALID_LUA_CALLBACK_REF)) {}

    ScopedLuaCallback& operator=(ScopedLuaCallback&& other) noexcept {
        if (this != &other) {
            reset();
            ctx_ = std::exchange(other.ctx_, nullptr);
            lua_ = std::exchange(other.lua_, nullptr);
            ref_ = std::exchange(other.ref_, ARK_INVALID_LUA_CALLBACK_REF);
        }
        return *this;
    }

    ~ScopedLuaCallback() { reset(); }

    [[nodiscard]] ArkLuaCallbackRef ref() const noexcept { return ref_; }
    explicit operator bool() const noexcept { return ref_ != ARK_INVALID_LUA_CALLBACK_REF; }

    bool invoke(ArkLuaInvokeSetupFn setup_args, void* setup_user_data) const noexcept {
        return ref_ != ARK_INVALID_LUA_CALLBACK_REF && ctx_ && lua_ && lua_->lua_invoke_callback &&
               lua_->lua_invoke_callback(ctx_, ref_, setup_args, setup_user_data);
    }

    bool invoke_ex(ArkLuaInvokeSetupFn setup_args,
                   void* setup_user_data,
                   ArkLuaInvokeResultFn handle_results,
                   void* result_user_data) const noexcept {
        return ref_ != ARK_INVALID_LUA_CALLBACK_REF && ctx_ && lua_ && lua_->lua_invoke_callback_ex &&
               lua_->lua_invoke_callback_ex(ctx_, ref_, setup_args, setup_user_data, handle_results, result_user_data);
    }

    void reset() noexcept {
        if (ref_ != ARK_INVALID_LUA_CALLBACK_REF && ctx_ && lua_ && lua_->lua_release_callback) {
            lua_->lua_release_callback(ctx_, ref_);
        }
        ctx_ = nullptr;
        lua_ = nullptr;
        ref_ = ARK_INVALID_LUA_CALLBACK_REF;
    }

private:
    const ArkModContext* ctx_ = nullptr;
    const ArkHostLuaBridgeAPI* lua_ = nullptr;
    ArkLuaCallbackRef ref_ = ARK_INVALID_LUA_CALLBACK_REF;
};

class ScopedLuaNamespace {
public:
    ScopedLuaNamespace() = default;
    ScopedLuaNamespace(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua, std::string path)
        : ctx_(ctx), lua_(lua), path_(std::move(path)) {}

    ScopedLuaNamespace(const ScopedLuaNamespace&) = delete;
    ScopedLuaNamespace& operator=(const ScopedLuaNamespace&) = delete;

    ScopedLuaNamespace(ScopedLuaNamespace&& other) noexcept
        : ctx_(std::exchange(other.ctx_, nullptr)),
          lua_(std::exchange(other.lua_, nullptr)),
          path_(std::move(other.path_)) {
        other.path_.clear();
    }

    ScopedLuaNamespace& operator=(ScopedLuaNamespace&& other) noexcept {
        if (this != &other) {
            reset();
            ctx_ = std::exchange(other.ctx_, nullptr);
            lua_ = std::exchange(other.lua_, nullptr);
            path_ = std::move(other.path_);
            other.path_.clear();
        }
        return *this;
    }

    ~ScopedLuaNamespace() { reset(); }

    [[nodiscard]] bool active() const noexcept { return ctx_ != nullptr && lua_ != nullptr && !path_.empty(); }
    explicit operator bool() const noexcept { return active(); }

    void reset() noexcept {
        if (active() && lua_->unregister_lua_namespace) {
            (void)lua_->unregister_lua_namespace(ctx_, path_.c_str());
        }
        ctx_ = nullptr;
        lua_ = nullptr;
        path_.clear();
    }

private:
    const ArkModContext* ctx_ = nullptr;
    const ArkHostLuaBridgeAPI* lua_ = nullptr;
    std::string path_;
};

class ScopedLuaSceneRole {
public:
    ScopedLuaSceneRole() = default;
    ScopedLuaSceneRole(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua, std::string role_name)
        : ctx_(ctx), lua_(lua), role_name_(std::move(role_name)) {}

    ScopedLuaSceneRole(const ScopedLuaSceneRole&) = delete;
    ScopedLuaSceneRole& operator=(const ScopedLuaSceneRole&) = delete;

    ScopedLuaSceneRole(ScopedLuaSceneRole&& other) noexcept
        : ctx_(std::exchange(other.ctx_, nullptr)),
          lua_(std::exchange(other.lua_, nullptr)),
          role_name_(std::move(other.role_name_)) {
        other.role_name_.clear();
    }

    ScopedLuaSceneRole& operator=(ScopedLuaSceneRole&& other) noexcept {
        if (this != &other) {
            reset();
            ctx_ = std::exchange(other.ctx_, nullptr);
            lua_ = std::exchange(other.lua_, nullptr);
            role_name_ = std::move(other.role_name_);
            other.role_name_.clear();
        }
        return *this;
    }

    ~ScopedLuaSceneRole() { reset(); }

    [[nodiscard]] bool active() const noexcept { return ctx_ != nullptr && lua_ != nullptr && !role_name_.empty(); }
    explicit operator bool() const noexcept { return active(); }

    void reset() noexcept {
        if (active() && lua_->unregister_lua_scene_role) {
            (void)lua_->unregister_lua_scene_role(ctx_, role_name_.c_str());
        }
        ctx_ = nullptr;
        lua_ = nullptr;
        role_name_.clear();
    }

private:
    const ArkModContext* ctx_ = nullptr;
    const ArkHostLuaBridgeAPI* lua_ = nullptr;
    std::string role_name_;
};

class ScopedLuaHookPayload {
public:
    ScopedLuaHookPayload() = default;
    ScopedLuaHookPayload(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua, std::string payload_type)
        : ctx_(ctx), lua_(lua), payload_type_(std::move(payload_type)) {}

    ScopedLuaHookPayload(const ScopedLuaHookPayload&) = delete;
    ScopedLuaHookPayload& operator=(const ScopedLuaHookPayload&) = delete;

    ScopedLuaHookPayload(ScopedLuaHookPayload&& other) noexcept
        : ctx_(std::exchange(other.ctx_, nullptr)),
          lua_(std::exchange(other.lua_, nullptr)),
          payload_type_(std::move(other.payload_type_)) {
        other.payload_type_.clear();
    }

    ScopedLuaHookPayload& operator=(ScopedLuaHookPayload&& other) noexcept {
        if (this != &other) {
            reset();
            ctx_ = std::exchange(other.ctx_, nullptr);
            lua_ = std::exchange(other.lua_, nullptr);
            payload_type_ = std::move(other.payload_type_);
            other.payload_type_.clear();
        }
        return *this;
    }

    ~ScopedLuaHookPayload() { reset(); }

    [[nodiscard]] bool active() const noexcept { return ctx_ != nullptr && lua_ != nullptr && !payload_type_.empty(); }
    explicit operator bool() const noexcept { return active(); }

    void reset() noexcept {
        if (active() && lua_->unregister_lua_hook_payload) {
            (void)lua_->unregister_lua_hook_payload(ctx_, payload_type_.c_str());
        }
        ctx_ = nullptr;
        lua_ = nullptr;
        payload_type_.clear();
    }

private:
    const ArkModContext* ctx_ = nullptr;
    const ArkHostLuaBridgeAPI* lua_ = nullptr;
    std::string payload_type_;
};

class SubscriptionBag {
public:
    void add(ScopedSceneEnterSub sub) {
        if (sub) scene_enter_.push_back(std::move(sub));
    }
    void add(ScopedSceneExitSub sub) {
        if (sub) scene_exit_.push_back(std::move(sub));
    }
    void add(ScopedFrameTickSub sub) {
        if (sub) frame_tick_.push_back(std::move(sub));
    }
    void add(ScopedModEventSub sub) {
        if (sub) mod_events_.push_back(std::move(sub));
    }
    void add(ScopedBinaryEventSub sub) {
        if (sub) binary_events_.push_back(std::move(sub));
    }

    void clear() noexcept {
        binary_events_.clear();
        mod_events_.clear();
        frame_tick_.clear();
        scene_exit_.clear();
        scene_enter_.clear();
    }

    [[nodiscard]] size_t size() const noexcept {
        return scene_enter_.size() + scene_exit_.size() + frame_tick_.size() +
               mod_events_.size() + binary_events_.size();
    }
    [[nodiscard]] bool empty() const noexcept { return size() == 0; }

private:
    std::vector<ScopedSceneEnterSub> scene_enter_;
    std::vector<ScopedSceneExitSub> scene_exit_;
    std::vector<ScopedFrameTickSub> frame_tick_;
    std::vector<ScopedModEventSub> mod_events_;
    std::vector<ScopedBinaryEventSub> binary_events_;
};

class HostClient {
public:
    HostClient() = default;

    bool bind(const ArkModContext* ctx, const ArkHostAPI* host) noexcept {
        reset();
        if (!ctx || !host) return false;
        if (ARK_API_VERSION_MAJOR_OF(host->api_version) != ARK_API_VERSION_MAJOR ||
            host->api_version < ARK_API_VERSION_PACKED ||
            host->struct_size < sizeof(ArkHostAPI) ||
            !host->import_mod_api) {
            return false;
        }
        ctx_ = ctx;
        host_ = host;
        vfs_ = ark::sdk::import_api<ArkHostVfsAPI>(host_);
        lifecycle_ = ark::sdk::import_api<ArkHostLifecycleAPI>(host_);
        hook_ = ark::sdk::import_api<ArkHostHookAPI>(host_);
        binding_ = ark::sdk::import_api<ArkHostBindingAPI>(host_);
        lua_ = ark::sdk::import_api<ArkHostLuaBridgeAPI>(host_);
        json_ = ark::sdk::import_api<ArkHostJsonAPI>(host_);
        capabilities_ = ark::sdk::import_api<ArkCapabilitiesAPI>(host_);
        shadow_vtable_ = ark::sdk::import_api<ArkShadowVTableAPI>(host_);
        return true;
    }

    void reset() noexcept {
        ctx_ = nullptr;
        host_ = nullptr;
        vfs_ = nullptr;
        lifecycle_ = nullptr;
        hook_ = nullptr;
        binding_ = nullptr;
        lua_ = nullptr;
        json_ = nullptr;
        capabilities_ = nullptr;
        shadow_vtable_ = nullptr;
    }

    [[nodiscard]] bool bound() const noexcept { return ctx_ != nullptr && host_ != nullptr; }
    explicit operator bool() const noexcept { return bound(); }

    [[nodiscard]] const ArkModContext* ctx() const noexcept { return ctx_; }
    [[nodiscard]] const ArkHostAPI* host() const noexcept { return host_; }
    [[nodiscard]] const ArkHostVfsAPI* vfs() const noexcept { return vfs_; }
    [[nodiscard]] const ArkHostLifecycleAPI* lifecycle() const noexcept { return lifecycle_; }
    [[nodiscard]] const ArkHostHookAPI* hook() const noexcept { return hook_; }
    [[nodiscard]] const ArkHostBindingAPI* binding() const noexcept { return binding_; }
    [[nodiscard]] const ArkHostLuaBridgeAPI* lua() const noexcept { return lua_; }
    [[nodiscard]] const ArkHostJsonAPI* json() const noexcept { return json_; }
    [[nodiscard]] const ArkCapabilitiesAPI* capabilities() const noexcept { return capabilities_; }
    [[nodiscard]] const ArkShadowVTableAPI* shadow_vtable() const noexcept { return shadow_vtable_; }

    void log(ArkLogLevel level, const char* tag, std::string_view message) const {
        if (!host_ || !host_->log) return;
        const std::string copy(message);
        host_->log(level, tag ? tag : "Mod", copy.c_str());
    }

    [[nodiscard]] std::string_view mod_id() const noexcept {
        if (!ctx_ || !host_ || !host_->get_mod_id) return {};
        const char* s = host_->get_mod_id(ctx_);
        return s ? std::string_view(s) : std::string_view{};
    }

    [[nodiscard]] std::string_view data_dir() const noexcept {
        if (!ctx_ || !host_ || !host_->get_mod_data_dir) return {};
        const char* s = host_->get_mod_data_dir(ctx_);
        return s ? std::string_view(s) : std::string_view{};
    }

    [[nodiscard]] std::string_view mods_root_dir() const noexcept {
        if (!host_ || !host_->get_mods_root_dir) return {};
        const char* s = host_->get_mods_root_dir();
        return s ? std::string_view(s) : std::string_view{};
    }

    [[nodiscard]] std::string_view cache_dir() const noexcept {
        if (!host_ || !host_->get_cache_dir) return {};
        const char* s = host_->get_cache_dir();
        return s ? std::string_view(s) : std::string_view{};
    }

    [[nodiscard]] std::string_view game_build_id() const noexcept {
        if (!host_ || !host_->get_game_build_id) return {};
        const char* s = host_->get_game_build_id();
        return s ? std::string_view(s) : std::string_view{};
    }

    [[nodiscard]] ArkSandboxMode sandbox_mode() const noexcept {
        return (host_ && host_->get_sandbox_mode) ? host_->get_sandbox_mode() : ARK_SANDBOX_STANDARD;
    }

    [[nodiscard]] ArkNetworkMode network_mode() const noexcept {
        return (host_ && host_->get_network_mode) ? host_->get_network_mode() : ARK_NET_MODE_OFFICIAL;
    }

    [[nodiscard]] bool is_safe_mode() const noexcept {
        return host_ && host_->is_safe_mode && host_->is_safe_mode();
    }

    [[nodiscard]] bool has_capability_id(const char* cap_id) const noexcept {
        return ctx_ && capabilities_ && capabilities_->has_mod_capability_id && cap_id &&
               capabilities_->has_mod_capability_id(ctx_, cap_id);
    }

    [[nodiscard]] uint32_t legacy_capability_mask() const noexcept {
        return (ctx_ && capabilities_ && capabilities_->get_legacy_capability_mask)
                   ? capabilities_->get_legacy_capability_mask(ctx_)
                   : static_cast<uint32_t>(ARK_CAP_NONE);
    }

    [[nodiscard]] bool has_legacy_capability(uint32_t flag) const noexcept {
        return (legacy_capability_mask() & flag) == flag;
    }

    template <typename Table>
    [[nodiscard]] const Table* import_api(const char* owner_mod_id,
                                          const char* api_name,
                                          uint32_t min_version) const noexcept {
        return ark::sdk::import_api<Table>(host_, owner_mod_id, api_name, min_version);
    }

    [[nodiscard]] ScopedModApiExport export_api(const char* api_name,
                                                uint32_t api_version,
                                                const void* api_table,
                                                uint32_t struct_size) const {
        if (!ctx_ || !host_ || !host_->export_mod_api || !api_name || !api_table) return {};
        if (!host_->export_mod_api(ctx_, api_name, api_version, api_table, struct_size)) return {};
        return ScopedModApiExport(ctx_, host_, api_name);
    }

    [[nodiscard]] ScopedSceneEnterSub on_scene_enter(ArkSceneCallback cb, void* user_data) const noexcept {
        if (!ctx_ || !lifecycle_ || !lifecycle_->subscribe_scene_enter || !cb) return {};
        const uint64_t h = lifecycle_->subscribe_scene_enter(ctx_, cb, user_data);
        return h ? ScopedSceneEnterSub(ctx_, lifecycle_, h) : ScopedSceneEnterSub{};
    }

    [[nodiscard]] ScopedSceneEnterSub on_scene_init(ArkSceneCallback cb, void* user_data) const noexcept {
        if (!ctx_ || !cb || !ARK_API_HAS_FIELD(lifecycle_, ArkHostLifecycleAPI, unsubscribe_scene_init) ||
            !lifecycle_->subscribe_scene_init) return {};
        const auto handle = lifecycle_->subscribe_scene_init(ctx_, cb, user_data);
        return {ctx_, lifecycle_->unsubscribe_scene_init, handle};
    }

    [[nodiscard]] ScopedSceneExitSub on_scene_exit(ArkSceneCallback cb, void* user_data) const noexcept {
        if (!ctx_ || !lifecycle_ || !lifecycle_->subscribe_scene_exit || !cb) return {};
        const uint64_t h = lifecycle_->subscribe_scene_exit(ctx_, cb, user_data);
        return h ? ScopedSceneExitSub(ctx_, lifecycle_, h) : ScopedSceneExitSub{};
    }

    [[nodiscard]] ScopedFrameTickSub on_frame_tick(ArkFrameTickCallback cb, void* user_data) const noexcept {
        if (!ctx_ || !lifecycle_ || !lifecycle_->subscribe_frame_tick || !cb) return {};
        const uint64_t h = lifecycle_->subscribe_frame_tick(ctx_, cb, user_data);
        return h ? ScopedFrameTickSub(ctx_, lifecycle_, h) : ScopedFrameTickSub{};
    }

    [[nodiscard]] ScopedModEventSub on_mod_event(const char* topic,
                                                 ArkModBusCallback cb,
                                                 void* user_data) const noexcept {
        if (!ctx_ || !host_ || !host_->subscribe_mod_event || !topic || !cb) return {};
        const uint64_t h = host_->subscribe_mod_event(ctx_, topic, cb, user_data);
        return h ? ScopedModEventSub(ctx_, host_, h) : ScopedModEventSub{};
    }

    [[nodiscard]] ScopedBinaryEventSub on_binary_event(const char* topic,
                                                       ArkModBinaryEventCallback cb,
                                                       void* user_data) const noexcept {
        if (!ctx_ || !host_ || !host_->subscribe_binary_event || !topic || !cb) return {};
        const uint64_t h = host_->subscribe_binary_event(ctx_, topic, cb, user_data);
        return h ? ScopedBinaryEventSub(ctx_, host_, h) : ScopedBinaryEventSub{};
    }

    [[nodiscard]] ScopedNativeHook hook_vtable(void** vtable_slot_addr,
                                               void* detour_fn,
                                               int32_t priority = 0) const noexcept {
        if (!ctx_ || !hook_ || !hook_->hook_vtable_slot || !vtable_slot_addr || !detour_fn) return {};
        ArkHookResult res{};
        if (!hook_->hook_vtable_slot(ctx_, vtable_slot_addr, detour_fn, priority, &res) || res.handle == 0) {
            return {};
        }
        return ScopedNativeHook(ctx_, hook_, res);
    }

    [[nodiscard]] ScopedNativeHook hook_inline(uintptr_t rva_or_addr,
                                               bool is_rva,
                                               const uint8_t* expected_16_bytes,
                                               void* detour_fn,
                                               int32_t priority = 0) const noexcept {
        if (!ctx_ || !hook_ || !hook_->hook_inline_verified || !expected_16_bytes || !detour_fn) return {};
        ArkHookResult res{};
        if (!hook_->hook_inline_verified(ctx_, rva_or_addr, is_rva, expected_16_bytes, detour_fn, priority, &res) ||
            res.handle == 0) {
            return {};
        }
        return ScopedNativeHook(ctx_, hook_, res);
    }

    [[nodiscard]] ScopedCodePatch apply_code_patch(const char* patch_key) const {
        if (!ctx_ || !binding_ || !binding_->apply_code_patch || !patch_key || !patch_key[0]) return {};
        if (!binding_->apply_code_patch(ctx_, patch_key)) return {};
        return ScopedCodePatch(ctx_, binding_, patch_key);
    }

    [[nodiscard]] ScopedVfsMount mount_vfs_file_scoped(const char* sub_owner,
                                                       int32_t priority,
                                                       const char* virtual_path,
                                                       const char* host_file_path) const {
        if (!ctx_ || !vfs_ || !vfs_->mount_file_scoped || !sub_owner || !sub_owner[0] ||
            !virtual_path || !host_file_path) {
            return {};
        }
        if (!vfs_->mount_file_scoped(ctx_, sub_owner, priority, virtual_path, host_file_path)) {
            return {};
        }
        return ScopedVfsMount(ctx_, vfs_, sub_owner);
    }

    [[nodiscard]] ScopedLuaCallback retain_lua_callback(ArkLuaCallContext* call,
                                                        ArkLuaCallbackRef transient_ref) const noexcept {
        if (!ctx_ || !lua_ || !lua_->lua_retain_callback || !call ||
            transient_ref == ARK_INVALID_LUA_CALLBACK_REF) {
            return {};
        }
        const ArkLuaCallbackRef retained = lua_->lua_retain_callback(ctx_, call, transient_ref);
        return (retained != ARK_INVALID_LUA_CALLBACK_REF)
                   ? ScopedLuaCallback(ctx_, lua_, retained)
                   : ScopedLuaCallback{};
    }

    [[nodiscard]] ScopedLuaNamespace register_lua_namespace(const ArkNativeLuaNamespaceSpec& spec) const {
        if (!ctx_ || !lua_ || !lua_->register_lua_namespace || !spec.namespace_path || !spec.namespace_path[0]) {
            return {};
        }
        if (!lua_->register_lua_namespace(ctx_, &spec)) return {};
        return ScopedLuaNamespace(ctx_, lua_, spec.namespace_path);
    }

    [[nodiscard]] ScopedLuaSceneRole register_lua_scene_role(const ArkNativeLuaSceneRoleSpec& spec) const {
        if (!ctx_ || !lua_ || !lua_->register_lua_scene_role || !spec.role_name || !spec.role_name[0]) {
            return {};
        }
        if (!lua_->register_lua_scene_role(ctx_, &spec)) return {};
        return ScopedLuaSceneRole(ctx_, lua_, spec.role_name);
    }

    [[nodiscard]] ScopedLuaHookPayload register_lua_hook_payload(const ArkNativeLuaHookPayloadSpec& spec) const {
        if (!ctx_ || !lua_ || !lua_->register_lua_hook_payload || !spec.type_tag || !spec.type_tag[0]) {
            return {};
        }
        if (!lua_->register_lua_hook_payload(ctx_, &spec)) return {};
        return ScopedLuaHookPayload(ctx_, lua_, spec.type_tag);
    }

private:
    const ArkModContext* ctx_ = nullptr;
    const ArkHostAPI* host_ = nullptr;
    const ArkHostVfsAPI* vfs_ = nullptr;
    const ArkHostLifecycleAPI* lifecycle_ = nullptr;
    const ArkHostHookAPI* hook_ = nullptr;
    const ArkHostBindingAPI* binding_ = nullptr;
    const ArkHostLuaBridgeAPI* lua_ = nullptr;
    const ArkHostJsonAPI* json_ = nullptr;
    const ArkCapabilitiesAPI* capabilities_ = nullptr;
    const ArkShadowVTableAPI* shadow_vtable_ = nullptr;
};

} // namespace ark::sdk

namespace ark {

// The Mod must use a distinct key for each native type. Borrowed pointers are
// valid on the GL thread until erase, node invalidation, or Mod unload.
template <typename T>
class Fields {
public:
    Fields(const ArkUiTreeAPI* api, std::string mod_id, std::string key)
        : api_(api), owner_(std::move(mod_id)), key_(std::move(key)) {}

    [[nodiscard]] T* get_or_create(uint64_t node) const {
        static_assert(std::is_nothrow_destructible_v<T>);
        if (!ARK_API_HAS_FIELD(api_, ArkUiTreeAPI, get_or_create_field_blob) ||
            !api_->get_or_create_field_blob) return nullptr;
        const auto construct = [](void* storage, void*) -> bool {
            try {
                new (storage) T{};
                return true;
            } catch (...) {
                return false;
            }
        };
        const auto destroy = [](void* storage) { static_cast<T*>(storage)->~T(); };
        return static_cast<T*>(api_->get_or_create_field_blob(
            node, owner_.c_str(), key_.c_str(), sizeof(T), alignof(T), construct, destroy, nullptr));
    }

    bool erase(uint64_t node) const {
        return ARK_API_HAS_FIELD(api_, ArkUiTreeAPI, erase_field_blob) && api_->erase_field_blob &&
               api_->erase_field_blob(node, owner_.c_str(), key_.c_str());
    }

private:
    const ArkUiTreeAPI* api_;
    std::string owner_;
    std::string key_;
};

} // namespace ark
