#include "lua_projection/reflect_engine.hpp"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "ark/core/rtti_resolver.hpp"
#include "ark/core/shadow_vtable_manager.hpp"
#include "cocos312/game_string.hpp"
#include "generated/reflection_descriptors.generated.hpp"
#include "host/reflect_host_port.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/lua_script_host.hpp"
#include "ui_service/ui_bridge_port.hpp"
#include "ui_service/ui_tree_service.hpp"

namespace ark::runtime {
namespace {

namespace refl = bindings::reflection;

using lua_bind::caller_mod_id;
using lua_bind::check_handle;
using lua_bind::get_host;
using lua_bind::retain_lua_ref;

constexpr const char* kReflectRefMeta = "ark.reflect.ref";

struct ReflectRefUd {
    LuaScriptHost* host = nullptr;
    ArkNodeHandle handle = kInvalidNodeHandle;
    uint32_t class_id = 0;
    std::string owner_mod_id;
};

struct RawVec2 { float x = 0.0f; float y = 0.0f; };
struct RawColor3B { uint8_t r = 255; uint8_t g = 255; uint8_t b = 255; };

const char* access_name(refl::Access access) noexcept {
    return access == refl::Access::ReadWriteOffline ? "rw_offline" : "ro";
}

const refl::Class* find_class(std::string_view name_or_rtti) noexcept {
    for (const auto& cls : refl::kClasses) {
        if (cls.name == name_or_rtti || cls.rtti == name_or_rtti) return &cls;
    }
    return nullptr;
}

const refl::Class* find_class_by_id(uint32_t class_id) noexcept {
    for (const auto& cls : refl::kClasses) {
        if (cls.id == class_id) return &cls;
    }
    return nullptr;
}

bool class_is_a(const refl::Class& cls, std::string_view target_rtti) noexcept {
    if (cls.rtti == target_rtti || cls.name == target_rtti) return true;
    for (const char* base : cls.bases) {
        if (base && target_rtti == base) return true;
    }
    return false;
}

const refl::Class* resolve_whitelisted_class(const IReflectHostPort* rhost,
                                             const UiTreeService* ui_tree,
                                             const void* raw,
                                             std::string_view expected = {}) {
    std::string detected_rtti = rhost ? rhost->identify_rtti_class(raw) : std::string{};
    if (detected_rtti.empty() && ui_tree) detected_rtti = ui_tree->identify_rtti_class(raw);
    if (detected_rtti.empty()) return nullptr;

    // 1. Direct match against whitelisted ArkBind descriptors.
    const refl::Class* matched = find_class(detected_rtti);

    // 2. Walk RTTI inheritance for derived native subclasses to the most specific whitelisted ancestor.
    if (!matched && rhost && rhost->rtti_resolver()) {
        const auto* rtti = rhost->rtti_resolver();
        for (const auto& candidate : refl::kClasses) {
            if (!rtti->is_derived_from(detected_rtti, candidate.rtti)) continue;
            if (!matched || candidate.bases.size() > matched->bases.size()) matched = &candidate;
        }
    }
    if (!matched) return nullptr;
    if (!expected.empty()) {
        const refl::Class* want = find_class(expected);
        return (want && class_is_a(*matched, want->rtti)) ? want : nullptr;
    }
    return matched;
}

template <typename Fn>
void for_each_in_hierarchy(const refl::Class& cls, Fn&& fn) {
    fn(cls, false);
    for (const char* base_rtti : cls.bases) {
        if (base_rtti) {
            if (const auto* base_cls = find_class(base_rtti)) fn(*base_cls, true);
        }
    }
}

template <auto MemberPtr>
auto find_in_hierarchy(const refl::Class& cls, std::string_view name) noexcept
    -> std::pair<const std::remove_reference_t<decltype((cls.*MemberPtr)[0])>*, const refl::Class*> {
    using ElemT = std::remove_reference_t<decltype((cls.*MemberPtr)[0])>;
    const ElemT* found = nullptr;
    const refl::Class* owner = nullptr;
    for_each_in_hierarchy(cls, [&](const refl::Class& c, bool) {
        if (found) return;
        for (const auto& item : c.*MemberPtr) {
            if (item.name == name) { found = &item; owner = &c; return; }
        }
    });
    return {found, owner};
}

int push_nil_err(lua_State* L, std::string_view msg) {
    lua_pushnil(L);
    lua_pushlstring(L, msg.data(), msg.size());
    return 2;
}

int push_false_err(lua_State* L, std::string_view msg) {
    lua_pushboolean(L, 0);
    lua_pushlstring(L, msg.data(), msg.size());
    return 2;
}

template <typename T>
T read_mem(const uint8_t* src) noexcept {
    T v{};
    std::memcpy(&v, src, sizeof(v));
    return v;
}

template <typename T>
int write_mem_ok(lua_State* L, uint8_t* dst, T v) noexcept {
    std::memcpy(dst, &v, sizeof(v));
    lua_pushboolean(L, 1);
    return 1;
}

std::string effective_caller_mod(const ReflectRefUd& ud) {
    if (!ud.host) return ud.owner_mod_id;
    std::string active = ud.host->vm().current_exec_mod_id_locked();
    return active.empty() ? ud.owner_mod_id : active;
}

bool check_reflect_permission(const ReflectRefUd& ud, std::string* out_err) {
    auto fail = [&](const char* m) { if (out_err) *out_err = m; return false; };
    if (!ud.host) return fail("LuaScriptHost unavailable");
    if (!ud.host->has_capability(ud.owner_mod_id, ARK_CAP_ENGINE_REFLECT)) {
        return fail("missing required capability 'engine_reflect'");
    }
    const std::string active = ud.host->vm().current_exec_mod_id_locked();
    if (!active.empty() && active != ud.owner_mod_id &&
        !ud.host->has_capability(active, ARK_CAP_ENGINE_REFLECT)) {
        return fail("caller mod lacks required capability 'engine_reflect'");
    }
    return true;
}

bool enforce_offline_mutation_guard(LuaScriptHost* host,
                                    const IReflectHostPort* rhost,
                                    std::string_view mod_id,
                                    std::string_view action,
                                    std::string* out_err) {
    auto fail = [&](const char* m) { if (out_err) *out_err = m; return false; };
    if (!host || !rhost) return fail("reflection host unavailable");
    if (rhost->is_safe_mode()) return fail("reflection mutation disabled in safe mode");
    if (!rhost->is_main_thread()) return fail("reflection mutation must run on main GL thread");
    if (host->sandbox_mode() != ARK_SANDBOX_OFFLINE) return fail("ark.reflect mutation requires ARK_SANDBOX_OFFLINE");
    auto* iso = resolve_reflect_services(host).isolator;
    if (!iso) return fail("OnlineSyncIsolator unavailable (fail-closed)");
    return iso->enforce_offline_reflect_guard(mod_id, action, rhost->supports_native_game_abi(), out_err);
}

void ensure_reflect_ref_metatable(lua_State* L);

void push_reflect_ref(lua_State* L, LuaScriptHost* host, ArkNodeHandle handle,
                      uint32_t class_id, std::string owner_mod_id) {
    ensure_reflect_ref_metatable(L);
    void* mem = lua_newuserdatauv(L, sizeof(ReflectRefUd), 0);
    new (mem) ReflectRefUd{host, handle, class_id, std::move(owner_mod_id)};
    luaL_setmetatable(L, kReflectRefMeta);
}

void push_wrapped_object_ptr(lua_State* L, LuaScriptHost* host, void* ptr, void* owner_scene,
                             std::string_view fallback_rtti, const std::string& owner_mod_id) {
    if (!ptr || !host) { lua_pushnil(L); return; }
    const auto svc = resolve_reflect_services(host);
    if (!svc.bridge) { lua_pushnil(L); return; }
    const refl::Class* cls = resolve_whitelisted_class(svc.rhost, svc.ui_tree, ptr);
    if (!cls && !fallback_rtti.empty()) cls = find_class(fallback_rtti);
    const ArkNodeHandle child = cls ? svc.bridge->wrap_borrowed_node(ptr, owner_scene ? owner_scene : ptr)
                                    : kInvalidNodeHandle;
    if (child == kInvalidNodeHandle) { lua_pushnil(L); return; }
    push_reflect_ref(L, host, child, cls->id, owner_mod_id);
}

ReflectRefUd* check_reflect_ref(lua_State* L, int idx) {
    return static_cast<ReflectRefUd*>(luaL_checkudata(L, idx, kReflectRefMeta));
}

void* resolve_live_object(const ReflectRefUd& ud, const refl::Class** out_cls, std::string* out_err) {
    auto fail = [&](const char* m) -> void* { if (out_err) *out_err = m; return nullptr; };
    if (!ud.host) return fail("host unavailable");
    const auto* cls = find_class_by_id(ud.class_id);
    if (!cls) return fail("invalid class descriptor");
    const auto svc = resolve_reflect_services(ud.host);
    if (svc.rhost && !svc.rhost->is_main_thread()) return fail("reflection object access must run on main GL thread");
    if (!svc.bridge) return fail("UI bridge unavailable");
    void* raw = svc.bridge->raw_node_of(ud.handle);
    if (!raw) return fail("object handle is invalid or destroyed");
    const auto* live_cls = resolve_whitelisted_class(svc.rhost, svc.ui_tree, raw);
    if (!live_cls || !class_is_a(*live_cls, cls->rtti)) {
        return fail("object RTTI identity no longer matches whitelisted class");
    }
    if (out_cls) *out_cls = cls;
    return raw;
}

struct RefCallContext {
    const ReflectRefUd* ud = nullptr;
    std::string_view member;
    const refl::Class* cls = nullptr;
    void* raw = nullptr;
    const IReflectHostPort* rhost = nullptr;
    std::shared_ptr<const core::BindingProfile> profile;
};

bool resolve_ref_context(lua_State* L, RefCallContext& ctx, std::string& err) {
    ctx.ud = check_reflect_ref(L, 1);
    size_t len = 0;
    const char* name_c = luaL_checklstring(L, 2, &len);
    ctx.member = std::string_view(name_c, len);
    if (!check_reflect_permission(*ctx.ud, &err)) return false;
    ctx.raw = resolve_live_object(*ctx.ud, &ctx.cls, &err);
    if (!ctx.raw || !ctx.cls) return false;
    ctx.rhost = resolve_reflect_services(ctx.ud->host).rhost;
    ctx.profile = ctx.rhost ? ctx.rhost->binding_profile() : nullptr;
    if (!ctx.profile) { err = "BindingProfile unavailable"; return false; }
    return true;
}

std::optional<size_t> resolve_verified_slot(const core::BindingProfile& profile,
                                            const refl::Class& cls,
                                            const refl::VirtualSlot& slot) {
    size_t idx = slot.index;
    if (!slot.profile_key.empty()) {
        const auto it = profile.vtable_slots.find(std::string(slot.profile_key));
        if (it == profile.vtable_slots.end()) return std::nullopt;
        idx = it->second;
    }
    const auto len_it = profile.class_vtable_lengths.find(std::string(cls.rtti));
    if (len_it == profile.class_vtable_lengths.end() || idx >= len_it->second) return std::nullopt;
    return idx;
}

int lua_ref_gc(lua_State* L) {
    if (auto* ud = static_cast<ReflectRefUd*>(luaL_testudata(L, 1, kReflectRefMeta))) ud->~ReflectRefUd();
    return 0;
}

int lua_ref_tostring(lua_State* L) {
    const auto* ud = check_reflect_ref(L, 1);
    const auto* cls = find_class_by_id(ud->class_id);
    // Security redline: never expose raw memory addresses.
    const std::string text = std::string("ReflectRef<") + (cls ? std::string(cls->name) : std::string("invalid")) + ">";
    lua_pushlstring(L, text.data(), text.size());
    return 1;
}

int lua_ref_is_valid(lua_State* L) {
    const auto* ud = check_reflect_ref(L, 1);
    std::string err;
    const bool ok = check_reflect_permission(*ud, &err) && resolve_live_object(*ud, nullptr, nullptr) != nullptr;
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

template <std::string_view refl::Class::*Field>
int lua_ref_class_str(lua_State* L) {
    const auto* cls = find_class_by_id(check_reflect_ref(L, 1)->class_id);
    if (!cls) { lua_pushnil(L); return 1; }
    const auto sv = cls->*Field;
    lua_pushlstring(L, sv.data(), sv.size());
    return 1;
}

int lua_ref_get(lua_State* L) {
    RefCallContext ctx;
    std::string err;
    if (!resolve_ref_context(L, ctx, err)) return push_nil_err(L, err);

    const auto [fld, owner_cls] = find_in_hierarchy<&refl::Class::fields>(*ctx.cls, ctx.member);
    (void)owner_cls;
    if (!fld || !fld->resolve) return push_nil_err(L, "field is not in reflection whitelist");
    const auto offset = fld->resolve(*ctx.profile, fld->key);
    if (!offset) return push_nil_err(L, "field offset unavailable in active BindingProfile");

    const auto* base = static_cast<const uint8_t*>(ctx.raw) + *offset;
    const std::string_view t = fld->type;
    if (t == "bool")   { lua_pushboolean(L, read_mem<uint8_t>(base) != 0 ? 1 : 0); return 1; }
    if (t == "uint8")  { lua_pushinteger(L, static_cast<lua_Integer>(read_mem<uint8_t>(base))); return 1; }
    if (t == "uint16") { lua_pushinteger(L, static_cast<lua_Integer>(read_mem<uint16_t>(base))); return 1; }
    if (t == "int32")  { lua_pushinteger(L, static_cast<lua_Integer>(read_mem<int32_t>(base))); return 1; }
    if (t == "uint32") { lua_pushinteger(L, static_cast<lua_Integer>(read_mem<uint32_t>(base))); return 1; }
    if (t == "float")  { lua_pushnumber(L, static_cast<lua_Number>(read_mem<float>(base))); return 1; }
    if (t == "double") { lua_pushnumber(L, static_cast<lua_Number>(read_mem<double>(base))); return 1; }
    if (t == "Vec2") {
        const auto v = read_mem<RawVec2>(base);
        lua_createtable(L, 0, 2);
        lua_pushnumber(L, static_cast<lua_Number>(v.x)); lua_setfield(L, -2, "x");
        lua_pushnumber(L, static_cast<lua_Number>(v.y)); lua_setfield(L, -2, "y");
        return 1;
    }
    if (t == "Color3B") {
        const auto c = read_mem<RawColor3B>(base);
        lua_createtable(L, 0, 3);
        lua_pushinteger(L, c.r); lua_setfield(L, -2, "r");
        lua_pushinteger(L, c.g); lua_setfield(L, -2, "g");
        lua_pushinteger(L, c.b); lua_setfield(L, -2, "b");
        return 1;
    }
    if (t == "GameStdString") {
        const std::string_view sv = reinterpret_cast<const bindings::GameStdString*>(base)->view();
        lua_pushlstring(L, sv.data(), sv.size());
        return 1;
    }
    if (t == "void*") {
        auto* bridge = resolve_reflect_services(ctx.ud->host).bridge;
        void* owner_scene = bridge ? bridge->owner_scene_of(ctx.ud->handle) : nullptr;
        push_wrapped_object_ptr(L, ctx.ud->host, read_mem<void*>(base), owner_scene,
                                fld->target_rtti, effective_caller_mod(*ctx.ud));
        return 1;
    }
    return push_nil_err(L, "unsupported reflection field type");
}

int lua_ref_set(lua_State* L) {
    RefCallContext ctx;
    std::string err;
    if (!resolve_ref_context(L, ctx, err)) return push_false_err(L, err);
    luaL_checkany(L, 3);

    const auto [fld, owner_cls] = find_in_hierarchy<&refl::Class::fields>(*ctx.cls, ctx.member);
    (void)owner_cls;
    if (!fld || !fld->resolve) return push_false_err(L, "field is not in reflection whitelist");
    if (fld->access != refl::Access::ReadWriteOffline) return push_false_err(L, "field is read-only");

    const std::string action = "set:" + std::string(ctx.cls->name) + "." + std::string(ctx.member);
    if (!enforce_offline_mutation_guard(ctx.ud->host, ctx.rhost, effective_caller_mod(*ctx.ud), action, &err)) {
        return push_false_err(L, err);
    }
    const auto offset = fld->resolve(*ctx.profile, fld->key);
    if (!offset) return push_false_err(L, "field offset unavailable in active BindingProfile");

    auto* dst = static_cast<uint8_t*>(ctx.raw) + *offset;
    const std::string_view t = fld->type;
    if (t == "bool") {
        if (!lua_isboolean(L, 3)) return push_false_err(L, "expected boolean value");
        return write_mem_ok<uint8_t>(L, dst, lua_toboolean(L, 3) != 0 ? 1u : 0u);
    }
    if (t == "uint8" || t == "uint16" || t == "int32" || t == "uint32") {
        if (!lua_isnumber(L, 3)) return push_false_err(L, "expected integer value");
        const lua_Integer raw_i = lua_tointeger(L, 3);
        if (t == "uint8")  return write_mem_ok(L, dst, static_cast<uint8_t>(std::clamp<lua_Integer>(raw_i, 0, 255)));
        if (t == "uint16") return write_mem_ok(L, dst, static_cast<uint16_t>(std::clamp<lua_Integer>(raw_i, 0, 65535)));
        if (t == "int32")  return write_mem_ok(L, dst, static_cast<int32_t>(raw_i));
        return write_mem_ok(L, dst, static_cast<uint32_t>(std::max<lua_Integer>(0, raw_i)));
    }
    if (t == "float" || t == "double") {
        if (!lua_isnumber(L, 3)) return push_false_err(L, "expected number value");
        return (t == "float") ? write_mem_ok(L, dst, static_cast<float>(lua_tonumber(L, 3)))
                              : write_mem_ok(L, dst, static_cast<double>(lua_tonumber(L, 3)));
    }
    if (t == "Vec2") {
        if (!lua_istable(L, 3)) return push_false_err(L, "expected {x=..., y=...} table for Vec2");
        RawVec2 v{lua_bind::float_field(L, 3, "x", 0.0f), lua_bind::float_field(L, 3, "y", 0.0f)};
        return write_mem_ok(L, dst, v);
    }
    if (t == "Color3B") {
        if (!lua_istable(L, 3)) return push_false_err(L, "expected {r=..., g=..., b=...} table for Color3B");
        auto ch = [&](const char* k, uint8_t d) {
            lua_getfield(L, 3, k);
            const uint8_t v = lua_isnumber(L, -1) ? static_cast<uint8_t>(std::clamp<lua_Integer>(lua_tointeger(L, -1), 0, 255)) : d;
            lua_pop(L, 1);
            return v;
        };
        return write_mem_ok(L, dst, RawColor3B{ch("r", 255), ch("g", 255), ch("b", 255)});
    }
    return push_false_err(L, "field type cannot be directly written");
}

int lua_ref_call(lua_State* L) {
    RefCallContext ctx;
    std::string err;
    if (!resolve_ref_context(L, ctx, err)) return push_nil_err(L, err);

    const auto [slot, owner_cls] = find_in_hierarchy<&refl::Class::slots>(*ctx.cls, ctx.member);
    if (!slot || !owner_cls) return push_nil_err(L, "method is not in reflection whitelist");

    if (slot->access != refl::Access::ReadOnly) {
        const std::string action = "call:" + std::string(ctx.cls->name) + "::" + std::string(ctx.member);
        if (!enforce_offline_mutation_guard(ctx.ud->host, ctx.rhost, effective_caller_mod(*ctx.ud), action, &err)) {
            return push_nil_err(L, err);
        }
    }
    const auto slot_index = resolve_verified_slot(*ctx.profile, *owner_cls, *slot);
    if (!slot_index) return push_nil_err(L, "method vtable slot unverified in active BindingProfile");

    void** vt = *reinterpret_cast<void***>(ctx.raw);
    if (!vt || !vt[*slot_index]) return push_nil_err(L, "target object vtable slot is null");
    void* fn = vt[*slot_index];

    using core::VCallSignature;
    switch (slot->vcall_signature) {
        case VCallSignature::Void_This:
            reinterpret_cast<void (*)(void*)>(fn)(ctx.raw);
            lua_pushboolean(L, 1); return 1;
        case VCallSignature::Int_This:
            lua_pushinteger(L, static_cast<lua_Integer>(reinterpret_cast<int32_t (*)(void*)>(fn)(ctx.raw))); return 1;
        case VCallSignature::Float_This:
            lua_pushnumber(L, static_cast<lua_Number>(reinterpret_cast<float (*)(void*)>(fn)(ctx.raw))); return 1;
        case VCallSignature::Bool_This:
            lua_pushboolean(L, reinterpret_cast<bool (*)(void*)>(fn)(ctx.raw) ? 1 : 0); return 1;
        case VCallSignature::Uint8_This:
            lua_pushinteger(L, static_cast<lua_Integer>(reinterpret_cast<uint8_t (*)(void*)>(fn)(ctx.raw))); return 1;
        case VCallSignature::Ptr_This: {
            void* res = reinterpret_cast<void* (*)(void*)>(fn)(ctx.raw);
            auto* bridge = resolve_reflect_services(ctx.ud->host).bridge;
            push_wrapped_object_ptr(L, ctx.ud->host, res, bridge ? bridge->owner_scene_of(ctx.ud->handle) : nullptr,
                                    "N7cocos2d4NodeE", effective_caller_mod(*ctx.ud));
            return 1;
        }
        case VCallSignature::Void_This_Float:
            reinterpret_cast<void (*)(void*, float)>(fn)(ctx.raw, static_cast<float>(luaL_checknumber(L, 3)));
            lua_pushboolean(L, 1); return 1;
        case VCallSignature::Void_This_Float_Float:
            reinterpret_cast<void (*)(void*, float, float)>(fn)(
                ctx.raw, static_cast<float>(luaL_checknumber(L, 3)), static_cast<float>(luaL_checknumber(L, 4)));
            lua_pushboolean(L, 1); return 1;
        case VCallSignature::Void_This_Bool:
            luaL_checktype(L, 3, LUA_TBOOLEAN);
            reinterpret_cast<void (*)(void*, bool)>(fn)(ctx.raw, lua_toboolean(L, 3) != 0);
            lua_pushboolean(L, 1); return 1;
        case VCallSignature::Void_This_Int:
            reinterpret_cast<void (*)(void*, int32_t)>(fn)(ctx.raw, static_cast<int32_t>(luaL_checkinteger(L, 3)));
            lua_pushboolean(L, 1); return 1;
        case VCallSignature::Void_This_Uint8:
            reinterpret_cast<void (*)(void*, uint8_t)>(fn)(
                ctx.raw, static_cast<uint8_t>(std::clamp<lua_Integer>(luaL_checkinteger(L, 3), 0, 255)));
            lua_pushboolean(L, 1); return 1;
        case VCallSignature::Void_This_Ptr:
            if (slot->signature == "void(const Vec2&)") {
                RawVec2 vec = lua_istable(L, 3)
                    ? RawVec2{lua_bind::float_field(L, 3, "x", 0.0f), lua_bind::float_field(L, 3, "y", 0.0f)}
                    : RawVec2{static_cast<float>(luaL_checknumber(L, 3)), static_cast<float>(luaL_checknumber(L, 4))};
                reinterpret_cast<void (*)(void*, const RawVec2*)>(fn)(ctx.raw, &vec);
                lua_pushboolean(L, 1); return 1;
            }
            return push_nil_err(L, "unsupported pointer parameter signature for ref:call");
        default:
            return push_nil_err(L, "unsupported virtual call signature");
    }
}

void ensure_reflect_ref_metatable(lua_State* L) {
    if (!luaL_newmetatable(L, kReflectRefMeta)) { lua_pop(L, 1); return; }
    lua_pushliteral(L, "locked");              lua_setfield(L, -2, "__metatable");
    lua_pushcfunction(L, lua_ref_gc);          lua_setfield(L, -2, "__gc");
    lua_pushcfunction(L, lua_ref_tostring);    lua_setfield(L, -2, "__tostring");
    lua_createtable(L, 0, 6);
    lua_pushcfunction(L, lua_ref_is_valid);                         lua_setfield(L, -2, "is_valid");
    lua_pushcfunction(L, (lua_ref_class_str<&refl::Class::name>));  lua_setfield(L, -2, "class_name");
    lua_pushcfunction(L, (lua_ref_class_str<&refl::Class::rtti>));  lua_setfield(L, -2, "rtti");
    lua_pushcfunction(L, lua_ref_get);                              lua_setfield(L, -2, "get");
    lua_pushcfunction(L, lua_ref_set);                              lua_setfield(L, -2, "set");
    lua_pushcfunction(L, lua_ref_call);                             lua_setfield(L, -2, "call");
    lua_setfield(L, -2, "__index");
    lua_pop(L, 1);
}

void push_vcall_args_table(lua_State* L, const refl::VirtualSlot& slot, const ArkVCallFrame& frame) {
    using core::VCallSignature;
    lua_createtable(L, 2, 0);
    auto set_f = [&](int i, uint64_t reg) {
        lua_pushnumber(L, static_cast<lua_Number>(std::bit_cast<float>(static_cast<uint32_t>(reg))));
        lua_rawseti(L, -2, i);
    };
    switch (slot.vcall_signature) {
        case VCallSignature::Void_This_Float:       set_f(1, frame.fpr[0]); break;
        case VCallSignature::Void_This_Float_Float: set_f(1, frame.fpr[0]); set_f(2, frame.fpr[1]); break;
        case VCallSignature::Void_This_Bool:
            lua_pushboolean(L, (frame.gpr[1] & 0xFFu) != 0 ? 1 : 0); lua_rawseti(L, -2, 1); break;
        case VCallSignature::Void_This_Int:
            lua_pushinteger(L, static_cast<lua_Integer>(static_cast<int32_t>(frame.gpr[1]))); lua_rawseti(L, -2, 1); break;
        case VCallSignature::Void_This_Uint8:
            lua_pushinteger(L, static_cast<lua_Integer>(static_cast<uint8_t>(frame.gpr[1]))); lua_rawseti(L, -2, 1); break;
        case VCallSignature::Void_This_Ptr:
            if (slot.signature == "void(const Vec2&)" && frame.gpr[1] != 0) {
                const auto* vec = reinterpret_cast<const RawVec2*>(static_cast<uintptr_t>(frame.gpr[1]));
                lua_createtable(L, 0, 2);
                lua_pushnumber(L, static_cast<lua_Number>(vec->x)); lua_setfield(L, -2, "x");
                lua_pushnumber(L, static_cast<lua_Number>(vec->y)); lua_setfield(L, -2, "y");
                lua_rawseti(L, -2, 1);
            }
            break;
        default: break;
    }
}

void write_back_vcall_args(lua_State* L, int ctx_idx, const refl::VirtualSlot& slot, ArkVCallFrame& frame) {
    using core::VCallSignature;
    lua_getfield(L, ctx_idx, "args");
    if (!lua_istable(L, -1)) { lua_pop(L, 1); return; }
    auto read_f = [&](int i, uint64_t& dst) {
        lua_rawgeti(L, -1, i);
        if (lua_isnumber(L, -1)) dst = std::bit_cast<uint32_t>(static_cast<float>(lua_tonumber(L, -1)));
        lua_pop(L, 1);
    };
    switch (slot.vcall_signature) {
        case VCallSignature::Void_This_Float:       read_f(1, frame.fpr[0]); break;
        case VCallSignature::Void_This_Float_Float: read_f(1, frame.fpr[0]); read_f(2, frame.fpr[1]); break;
        case VCallSignature::Void_This_Bool:
            lua_rawgeti(L, -1, 1);
            if (lua_isboolean(L, -1)) frame.gpr[1] = lua_toboolean(L, -1) != 0 ? 1u : 0u;
            lua_pop(L, 1); break;
        case VCallSignature::Void_This_Int:
            lua_rawgeti(L, -1, 1);
            if (lua_isnumber(L, -1)) frame.gpr[1] = static_cast<uint64_t>(static_cast<int32_t>(lua_tointeger(L, -1)));
            lua_pop(L, 1); break;
        case VCallSignature::Void_This_Uint8:
            lua_rawgeti(L, -1, 1);
            if (lua_isnumber(L, -1)) frame.gpr[1] = static_cast<uint64_t>(static_cast<uint8_t>(std::clamp<lua_Integer>(lua_tointeger(L, -1), 0, 255)));
            lua_pop(L, 1); break;
        default: break;
    }
    lua_pop(L, 1);
}

void write_vcall_return_override(lua_State* L, int val_idx, core::VCallSignature sig, ArkVCallFrame& frame) {
    using core::VCallSignature;
    if (lua_isnil(L, val_idx)) return;
    switch (sig) {
        case VCallSignature::Int_This:
        case VCallSignature::Int_This_Ptr:
            if (lua_isnumber(L, val_idx)) frame.return_gpr[0] = static_cast<uint64_t>(static_cast<int32_t>(lua_tointeger(L, val_idx)));
            break;
        case VCallSignature::Float_This:
            if (lua_isnumber(L, val_idx)) frame.return_fpr[0] = std::bit_cast<uint32_t>(static_cast<float>(lua_tonumber(L, val_idx)));
            break;
        case VCallSignature::Bool_This:
            frame.return_gpr[0] = lua_toboolean(L, val_idx) != 0 ? 1u : 0u;
            break;
        case VCallSignature::Uint8_This:
            if (lua_isnumber(L, val_idx)) frame.return_gpr[0] = static_cast<uint64_t>(static_cast<uint8_t>(std::clamp<lua_Integer>(lua_tointeger(L, val_idx), 0, 255)));
            break;
        default: break;
    }
}

} // namespace

int lua_reflect_classes(lua_State* L) {
    lua_createtable(L, static_cast<int>(refl::kClasses.size()), 0);
    int idx = 1;
    for (const auto& cls : refl::kClasses) {
        lua_pushlstring(L, cls.name.data(), cls.name.size());
        lua_rawseti(L, -2, idx++);
    }
    return 1;
}

int lua_reflect_describe(lua_State* L) {
    size_t len = 0;
    const char* name_c = luaL_checklstring(L, 1, &len);
    const auto* cls = find_class(std::string_view(name_c, len));
    if (!cls) return push_nil_err(L, "unknown or forbidden reflection class");

    lua_createtable(L, 0, 7);
    lua_pushinteger(L, static_cast<lua_Integer>(cls->id));      lua_setfield(L, -2, "id");
    lua_bind::set_string_field(L, "name", cls->name);
    lua_bind::set_string_field(L, "rtti", cls->rtti);
    lua_pushstring(L, access_name(cls->access));                lua_setfield(L, -2, "access");

    lua_createtable(L, static_cast<int>(cls->bases.size()), 0);
    for (size_t i = 0; i < cls->bases.size(); ++i) {
        lua_pushstring(L, cls->bases[i]);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, "bases");

    lua_createtable(L, static_cast<int>(cls->fields.size()), 0);
    int f_idx = 1;
    for_each_in_hierarchy(*cls, [&](const refl::Class& c, bool inherited) {
        for (const auto& fld : c.fields) {
            lua_createtable(L, 0, 5);
            lua_bind::set_string_field(L, "name", fld.name);
            lua_bind::set_string_field(L, "type", fld.type);
            lua_pushstring(L, access_name(fld.access)); lua_setfield(L, -2, "access");
            lua_pushboolean(L, inherited ? 1 : 0);      lua_setfield(L, -2, "inherited");
            if (!fld.target_rtti.empty()) lua_bind::set_string_field(L, "target_rtti", fld.target_rtti);
            lua_rawseti(L, -2, f_idx++);
        }
    });
    lua_setfield(L, -2, "fields");

    lua_createtable(L, static_cast<int>(cls->slots.size()), 0);
    int m_idx = 1;
    for_each_in_hierarchy(*cls, [&](const refl::Class& c, bool inherited) {
        for (const auto& slot : c.slots) {
            lua_createtable(L, 0, 5);
            lua_bind::set_string_field(L, "name", slot.name);
            lua_bind::set_string_field(L, "signature", slot.signature);
            lua_pushstring(L, access_name(slot.access));                 lua_setfield(L, -2, "access");
            lua_pushinteger(L, static_cast<lua_Integer>(slot.index));    lua_setfield(L, -2, "slot");
            lua_pushboolean(L, inherited ? 1 : 0);                       lua_setfield(L, -2, "inherited");
            lua_rawseti(L, -2, m_idx++);
        }
    });
    lua_setfield(L, -2, "methods");
    return 1;
}

int lua_reflect_wrap(lua_State* L) {
    auto* host = get_host(L);
    if (!host) return push_nil_err(L, "LuaScriptHost unavailable");
    const auto svc = resolve_reflect_services(host);
    if (svc.rhost && !svc.rhost->is_main_thread()) return push_nil_err(L, "ark.reflect.wrap must run on main GL thread");
    if (!svc.bridge) return push_nil_err(L, "UI bridge unavailable");

    const ArkNodeHandle handle = check_handle(L, 1);
    std::string_view expected;
    if (!lua_isnoneornil(L, 2)) {
        size_t len = 0;
        const char* s = luaL_checklstring(L, 2, &len);
        expected = std::string_view(s, len);
    }
    void* raw = svc.bridge->raw_node_of(handle);
    if (!raw) return push_nil_err(L, "invalid or destroyed node handle");
    const refl::Class* cls = resolve_whitelisted_class(svc.rhost, svc.ui_tree, raw, expected);
    if (!cls) return push_nil_err(L, "object class is not in reflection whitelist");

    push_reflect_ref(L, host, handle, cls->id, caller_mod_id(L));
    return 1;
}

int lua_reflect_hook_vmethod(lua_State* L) {
    auto* host = get_host(L);
    if (!host) return push_nil_err(L, "LuaScriptHost unavailable");
    const auto svc = resolve_reflect_services(host);
    auto* rhost = svc.rhost;
    auto* bridge = svc.bridge;
    if (!rhost || !bridge) return push_nil_err(L, "reflection host or UI bridge unavailable");

    ArkNodeHandle target_handle = kInvalidNodeHandle;
    const refl::Class* cls = nullptr;
    if (auto* ud = static_cast<ReflectRefUd*>(luaL_testudata(L, 1, kReflectRefMeta))) {
        std::string err;
        if (!resolve_live_object(*ud, &cls, &err)) return push_nil_err(L, err);
        target_handle = ud->handle;
    } else {
        target_handle = check_handle(L, 1);
    }

    size_t mname_len = 0;
    const char* mname_c = luaL_checklstring(L, 2, &mname_len);
    const std::string_view mname(mname_c, mname_len);

    int32_t priority = 0;
    bool whole_class = false;
    int cb_idx = 3;
    if (lua_istable(L, 3)) {
        priority = lua_bind::int_field(L, 3, "priority", 0);
        lua_getfield(L, 3, "whole_class");
        whole_class = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        cb_idx = 4;
    }
    luaL_checktype(L, cb_idx, LUA_TFUNCTION);

    const std::string owner = caller_mod_id(L);
    std::string guard_err;
    if (!enforce_offline_mutation_guard(host, rhost, owner, "hook_vmethod:" + std::string(mname), &guard_err)) {
        return push_nil_err(L, guard_err);
    }

    void* raw = bridge->raw_node_of(target_handle);
    if (!raw) return push_nil_err(L, "invalid or destroyed target handle");
    if (!cls) cls = resolve_whitelisted_class(rhost, svc.ui_tree, raw);
    if (!cls) return push_nil_err(L, "target object class is not in reflection whitelist");

    const auto profile = rhost->binding_profile();
    auto* shadow = rhost->shadow_vtables();
    if (!profile || !shadow) return push_nil_err(L, "BindingProfile or ShadowVTableManager unavailable");

    const auto [slot, owner_cls] = find_in_hierarchy<&refl::Class::slots>(*cls, mname);
    if (!slot || !owner_cls) return push_nil_err(L, "method is not in reflection whitelist");
    const auto slot_index = resolve_verified_slot(*profile, *owner_cls, *slot);
    if (!slot_index) return push_nil_err(L, "method vtable slot unverified in active BindingProfile");

    void** orig_vt = nullptr;
    size_t vt_slots = 0;
    if (!rhost->track_object_lifetime(raw, cls->rtti, &orig_vt, &vt_slots) || !orig_vt || *slot_index >= vt_slots) {
        return push_nil_err(L, "failed to verify vtable lifetime for target object");
    }

    auto fn_guard = retain_lua_ref(L, host, cb_idx);
    const refl::Class* captured_cls = cls;
    const refl::VirtualSlot captured_slot = *slot;
    const size_t captured_slot_idx = *slot_index;
    void* captured_owner_scene = bridge->owner_scene_of(target_handle);

    auto callback = [host, rhost, bridge, fn_guard, owner, captured_cls, captured_slot, captured_slot_idx,
                     captured_owner_scene](ArkVCallFrame& frame) -> ArkEventResult {
        if (!host || !rhost || !bridge || rhost->is_safe_mode() || host->sandbox_mode() != ARK_SANDBOX_OFFLINE) {
            return ARK_EVENT_PROPAGATE;
        }
        auto* iso = resolve_reflect_services(host).isolator;
        if (!iso || !iso->is_reflect_isolation_latched()) return ARK_EVENT_PROPAGATE;

        std::string err_msg;
        ArkEventResult decision = ARK_EVENT_PROPAGATE;
        {
            std::lock_guard lock(host->vm_mutex());
            if (!fn_guard || fn_guard->ref == LUA_NOREF) return ARK_EVENT_PROPAGATE;
            LuaScriptHost::ScopedVm selected(*host, fn_guard->vm_token.lock());
            lua_State* vm = selected.state();
            if (!vm) return ARK_EVENT_PROPAGATE;
            const int saved_top = lua_gettop(vm);
            LuaScriptHost::ScopedModExecution exec(host, owner, "lua.reflect.hook_vmethod", false);

            lua_createtable(vm, 0, 5);
            const int ctx_idx = lua_gettop(vm);
            void* self_ptr = reinterpret_cast<void*>(static_cast<uintptr_t>(frame.gpr[0]));
            const ArkNodeHandle self_h = self_ptr
                ? bridge->wrap_borrowed_node(self_ptr, captured_owner_scene ? captured_owner_scene : self_ptr)
                : kInvalidNodeHandle;
            if (self_h != kInvalidNodeHandle) push_reflect_ref(vm, host, self_h, captured_cls->id, owner);
            else lua_pushnil(vm);
            lua_setfield(vm, ctx_idx, "self");
            lua_bind::set_string_field(vm, "class_name", captured_cls->name);
            lua_bind::set_string_field(vm, "method", captured_slot.name);
            lua_pushinteger(vm, static_cast<lua_Integer>(captured_slot_idx)); lua_setfield(vm, ctx_idx, "slot");
            push_vcall_args_table(vm, captured_slot, frame);                  lua_setfield(vm, ctx_idx, "args");

            lua_rawgeti(vm, LUA_REGISTRYINDEX, fn_guard->ref);
            lua_pushvalue(vm, ctx_idx);
            host->reset_watchdog();
            if (lua_pcall(vm, 1, 2, 0) != LUA_OK) {
                exec.mark_error();
                const char* err = lua_tostring(vm, -1);
                err_msg = err ? err : "ark.reflect.hook_vmethod callback error";
                host->log(ARK_LOG_ERROR, "ark.reflect.hook_vmethod error (" + owner + "): " + err_msg);
            } else {
                const int ctx_slot = saved_top + 1, ret1_slot = saved_top + 2, ret2_slot = saved_top + 3;
                if (lua_isinteger(vm, ret1_slot)) {
                    decision = static_cast<ArkEventResult>(
                        static_cast<uint32_t>(lua_tointeger(vm, ret1_slot)) &
                        static_cast<uint32_t>(ARK_EVENT_STOP_AND_CANCEL_DEFAULT));
                }
                if ((decision & ARK_EVENT_CANCEL_DEFAULT) != 0) {
                    if (!lua_isnil(vm, ret2_slot)) {
                        write_vcall_return_override(vm, ret2_slot, captured_slot.vcall_signature, frame);
                    } else {
                        lua_getfield(vm, ctx_slot, "result");
                        write_vcall_return_override(vm, -1, captured_slot.vcall_signature, frame);
                        lua_pop(vm, 1);
                    }
                } else {
                    write_back_vcall_args(vm, ctx_slot, captured_slot, frame);
                }
            }
            lua_settop(vm, saved_top);
        }
        if (!err_msg.empty()) {
            if (auto cb = host->error_callback()) cb(owner, err_msg, false);
        }
        return decision;
    };

    const core::ShadowVTableManager::Target target{orig_vt, vt_slots, true};
    const uint64_t handle = whole_class
        ? shadow->hook_class_vslot(owner, target, *slot_index, slot->vcall_signature, priority, std::move(callback))
        : shadow->hook_instance_vslot(owner, raw, *slot_index, slot->vcall_signature, priority, std::move(callback));
    if (handle == 0) return push_nil_err(L, "failed to install shadow vtable hook");
    if (whole_class) rhost->track_existing_class_objects();
    lua_pushinteger(L, static_cast<lua_Integer>(handle));
    return 1;
}

int lua_reflect_unhook(lua_State* L) {
    auto* host = get_host(L);
    const auto handle = static_cast<uint64_t>(luaL_checkinteger(L, 1));
    auto* rhost = host ? resolve_reflect_services(host).rhost : nullptr;
    auto* shadow = rhost ? rhost->shadow_vtables() : nullptr;
    const bool ok = rhost && shadow && rhost->is_main_thread() && shadow->unhook(handle, caller_mod_id(L));
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

} // namespace ark::runtime
