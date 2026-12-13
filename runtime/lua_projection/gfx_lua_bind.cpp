#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "graphics_service/graphics_media_service.hpp"
#include "ui_service/cocos_bridge.hpp"

#include <algorithm>
#include <array>
#include <optional>
#include <string_view>

namespace ark::runtime {

using lua_bind::caller_mod_id;
using lua_bind::check_handle;
using lua_bind::get_host;

namespace {

template <typename ScreenFn, typename HandleFn, typename... Args>
bool dispatch_shader_uniform(GraphicsMediaService& gfx, lua_State* L,
                             ScreenFn screen_fn, HandleFn handle_fn,
                             const char* uniform, Args... args) {
    if (lua_type(L, 1) == LUA_TSTRING && std::string_view(lua_tostring(L, 1)) == "screen") {
        return (gfx.*screen_fn)(uniform, args...);
    }
    return (gfx.*handle_fn)(check_handle(L, 1), uniform, args...);
}

bool set_sprite_quad_3d_lua(GraphicsMediaService& gfx, ArkNodeHandle h, lua_State* L) {
    luaL_checktype(L, 2, LUA_TTABLE);
    ArkQuadVertex3D verts[4]{};
    static constexpr float kDefU[4]{0.0f, 0.0f, 1.0f, 1.0f};
    static constexpr float kDefV[4]{0.0f, 1.0f, 0.0f, 1.0f};
    if (!gfx.get_handle_quad_vertices(h, verts)) {
        for (int i = 0; i < 4; ++i) {
            verts[i] = ArkQuadVertex3D{0.0f, 0.0f, 0.0f, 255, 255, 255, 255, kDefU[i], kDefV[i]};
        }
    }
    for (int i = 0; i < 4; ++i) {
        lua_rawgeti(L, 2, i + 1);
        if (!lua_istable(L, -1)) { lua_pop(L, 1); return false; }
        auto num = [&](const char* k, float def) { return lua_bind::float_field(L, -1, k, def); };
        auto u8 = [&](const char* k, uint8_t def) {
            return static_cast<uint8_t>(std::clamp(lua_bind::int_field(L, -1, k, def), 0, 255));
        };
        verts[i].x = num("x", verts[i].x); verts[i].y = num("y", verts[i].y); verts[i].z = num("z", verts[i].z);
        verts[i].r = u8("r", verts[i].r);  verts[i].g = u8("g", verts[i].g);  verts[i].b = u8("b", verts[i].b);
        verts[i].a = u8("a", verts[i].a);  verts[i].u = num("u", verts[i].u); verts[i].v = num("v", verts[i].v);
        lua_pop(L, 1);
    }
    return gfx.set_handle_quad_vertices(h, verts);
}

std::optional<std::array<ArkQuadVertex3D, 4>> get_sprite_quad_3d_lua(GraphicsMediaService& gfx, ArkNodeHandle h) {
    std::array<ArkQuadVertex3D, 4> verts{};
    if (!gfx.get_handle_quad_vertices(h, verts.data())) return std::nullopt;
    return verts;
}

} // namespace

int lua_gfx_play_video(lua_State* L) {
    auto* host = get_host(L);
    auto* gfx = host ? host->service<GraphicsMediaService>() : nullptr;
    const char* res_id = luaL_checkstring(L, 1);
    const int32_t offset_ms = static_cast<int32_t>(luaL_optinteger(L, 2, 0));
    if (!lua_isnoneornil(L, 3)) {
        const auto parent = check_handle(L, 3);
        const auto z = static_cast<int32_t>(luaL_optinteger(L, 4, 1));
        const auto video = gfx ? gfx->play_video_on_node(caller_mod_id(L), parent, res_id, offset_ms, z)
                               : kInvalidNodeHandle;
        lua_pushinteger(L, static_cast<lua_Integer>(video));
        return 1;
    }
    lua_pushboolean(L, gfx && gfx->play_video(res_id, offset_ms) ? 1 : 0);
    return 1;
}

#include "generated/idl_gfx_lua_bind.generated.hpp"

namespace lua_bind {

void register_gfx(ILuaBindingRegistrar& reg) {
    idl_register_gfx(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
