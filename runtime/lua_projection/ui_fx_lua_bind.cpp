#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "ui_service/layout_engine.hpp"
#include "ui_service/touch_port.hpp"
#include "ui_service/tween_port.hpp"
#include "ui_service/ui_bridge_port.hpp"
#include "ui_service/ui_tree_service.hpp"

#include <algorithm>
#include <cmath>
#include <new>
#include <string>
#include <vector>

namespace ark::runtime {

using lua_bind::caller_mod_id;
using lua_bind::check_handle;
using lua_bind::get_host;
using lua_bind::invoke_lua_callback;
using lua_bind::invoke_lua_callback_ret;
using lua_bind::retain_lua_ref;

inline void encode_platform_key_event(lua_State* L, const PlatformKeyEvent& value);
inline SliderSpec decode_slider_spec_base(lua_State* L, int idx);

namespace {

const char* key_action_name(int32_t action) noexcept {
    return (action == 1) ? "up" : ((action == 2) ? "repeat" : "down");
}

void* resolve_touch_owner_scene(IUiBridgePort* ui, ArkNodeHandle h) {
    return (ui && h != kInvalidNodeHandle && !ui->is_persistent_node(h)) ? ui->owner_scene_of(h) : nullptr;
}

template <typename ClickCb>
uint64_t register_button_lua(ITouchRouterPort& tr, LuaScriptHost* host, const std::string& mod_id,
                             ArkNodeHandle h, bool modal_only, ClickCb click_cb, ButtonPressCallback press_cb) {
    auto* ui = host ? host->service<IUiBridgePort>() : nullptr;
    if (!ui || h == kInvalidNodeHandle) return 0;
    DesignRect fb{};
    if (auto b = ui->get_design_bounds(h)) fb = {b->cx, b->cy, b->width, b->height};
    return tr.register_button(mod_id, resolve_touch_owner_scene(ui, h), h, fb, modal_only,
                              std::move(click_cb), std::move(press_cb));
}

template <typename Cb>
uint64_t register_scroll_area_lua(ITouchRouterPort& tr, LuaScriptHost* host, const std::string& mod_id,
                                  ArkNodeHandle bh, bool modal_only, Cb cb) {
    auto* ui = host ? host->service<IUiBridgePort>() : nullptr;
    if (!ui || bh == kInvalidNodeHandle) return 0;
    DesignRect fb{};
    if (auto b = ui->get_design_bounds(bh)) fb = {b->cx, b->cy, b->width, b->height};
    return tr.register_scroll_area(mod_id, resolve_touch_owner_scene(ui, bh), bh, fb, modal_only, std::move(cb));
}

template <typename Cb>
uint64_t register_scroll_rect_lua(ITouchRouterPort& tr, LuaScriptHost* host, const std::string& mod_id,
                                  ArkNodeHandle oh, DesignRect rect, bool modal_only, Cb cb) {
    auto* ui = host ? host->service<IUiBridgePort>() : nullptr;
    return ui ? tr.register_scroll_area(mod_id, resolve_touch_owner_scene(ui, oh), kInvalidNodeHandle, rect, modal_only, std::move(cb)) : 0;
}

template <typename Cb>
uint64_t register_drag_rect_lua(ITouchRouterPort& tr, LuaScriptHost* host, const std::string& mod_id,
                                ArkNodeHandle oh, DesignRect rect, bool modal_only, Cb cb) {
    auto* ui = host ? host->service<IUiBridgePort>() : nullptr;
    return ui ? tr.register_drag_area_filter(mod_id, resolve_touch_owner_scene(ui, oh), kInvalidNodeHandle, rect, modal_only, std::move(cb)) : 0;
}

void read_str_list_field(lua_State* L, int idx, const char* key, std::vector<std::string>& out) {
    lua_getfield(L, idx, key);
    if (lua_isstring(L, -1)) out.emplace_back(lua_tostring(L, -1));
    else if (lua_istable(L, -1)) {
        for (lua_Integer i = 1, n = std::min<lua_Integer>(luaL_len(L, -1), 64); i <= n; ++i) {
            lua_geti(L, -1, i);
            if (const char* s = lua_tostring(L, -1); s && s[0]) out.emplace_back(s);
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);
}

Color4u8 read_rgba_field(lua_State* L, int idx, const char* key, Color4u8 fb) {
    lua_getfield(L, idx, key);
    if (lua_istable(L, -1)) {
        auto ch = [&](int i, uint8_t d) {
            lua_geti(L, -1, i);
            const auto v = lua_isnumber(L, -1) ? static_cast<uint8_t>(std::clamp<lua_Integer>(lua_tointeger(L, -1), 0, 255)) : d;
            lua_pop(L, 1); return v;
        };
        fb = {ch(1, fb.r), ch(2, fb.g), ch(3, fb.b), ch(4, fb.a)};
    }
    lua_pop(L, 1);
    return fb;
}

bool read_opt_bool_field(lua_State* L, int idx, const char* key, bool fb) {
    lua_getfield(L, idx, key); const bool out = lua_isnil(L, -1) ? fb : (lua_toboolean(L, -1) != 0); lua_pop(L, 1); return out;
}

bool push_modal_lua(ITouchRouterPort& tr, LuaScriptHost* host, const std::string& mod_id, const char* modal_id, lua_State* L) {
    auto* ui = host ? host->service<IUiBridgePort>() : nullptr;
    ModalOptions opts{}; opts.owner_mod_id = mod_id; opts.block_back_key = true;
    if (lua_istable(L, 2)) {
        if (const auto oh = static_cast<ArkNodeHandle>(lua_bind::int_field(L, 2, "owner", 0)); ui && oh != 0) opts.owner_scene = resolve_touch_owner_scene(ui, oh);
        opts.block_back_key = read_opt_bool_field(L, 2, "block_back_key", true);
        lua_getfield(L, 2, "allow_nodes");
        if (lua_istable(L, -1)) {
            for (lua_Integer i = 1, n = std::min<lua_Integer>(luaL_len(L, -1), 128); i <= n; ++i) {
                lua_geti(L, -1, i);
                if (lua_isinteger(L, -1)) if (const auto nh = static_cast<ArkNodeHandle>(lua_tointeger(L, -1)); nh != kInvalidNodeHandle) opts.allow_nodes.push_back(nh);
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
        lua_getfield(L, 2, "on_back_key");
        if (lua_isfunction(L, -1)) {
            auto g = retain_lua_ref(L, host, lua_gettop(L));
            opts.on_back_key = [host, g, mod_id]() { invoke_lua_callback(host, g, mod_id, "Modal on_back_key error", 0, [](lua_State*) {}); };
        }
        lua_pop(L, 1);
    } else if (!lua_isnoneornil(L, 2)) {
        if (const auto oh = static_cast<ArkNodeHandle>(luaL_optinteger(L, 2, 0)); ui && oh != 0) opts.owner_scene = resolve_touch_owner_scene(ui, oh);
    }
    tr.push_modal_ex(modal_id, std::move(opts));
    return true;
}

uint64_t on_key_event_lua(ITouchRouterPort& tr, LuaScriptHost* host, const std::string& mod_id, lua_State* L) {
    luaL_checktype(L, 1, LUA_TFUNCTION);
    int32_t prio = lua_isinteger(L, 2) ? static_cast<int32_t>(lua_tointeger(L, 2)) : 0;
    std::vector<std::string> scenes;
    if (lua_istable(L, 2)) {
        prio = lua_bind::int_field(L, 2, "priority", 0);
        read_str_list_field(L, 2, "scene_filter", scenes);
        if (scenes.empty()) read_str_list_field(L, 2, "scenes", scenes);
    }
    auto g = retain_lua_ref(L, host, 1);
    return tr.register_key_listener(mod_id,
        [host, g, mod_id](const PlatformKeyEvent& ev) {
            bool c = false;
            invoke_lua_callback_ret(host, g, mod_id, "Key event callback error", 1, 1,
                [&ev](lua_State* vm) { encode_platform_key_event(vm, ev); },
                [&c](lua_State* vm) { c = lua_toboolean(vm, -1) != 0; });
            return c;
        }, prio, std::move(scenes));
}

bool show_toast_lua(IUiBridgePort& ui, LuaScriptHost* host, const std::string& mod_id, std::string_view msg, lua_State* L) {
    float dur = lua_isnumber(L, 2) ? static_cast<float>(lua_tonumber(L, 2)) : 2.0f;
    bool bottom = false;
    ArkNodeHandle parent = kInvalidNodeHandle;
    if (lua_istable(L, 2)) {
        dur = lua_bind::float_field(L, 2, "duration", 2.0f);
        bottom = (lua_bind::string_field(L, 2, "position") == "bottom");
        parent = static_cast<ArkNodeHandle>(lua_bind::int_field(L, 2, "parent", 0));
    }
    const ArkNodeHandle root = ui.create_toast_banner(mod_id, msg, bottom, parent);
    if (root == kInvalidNodeHandle) return false;
    if (auto* fx = host ? host->service<ITweenPort>() : nullptr) {
        TweenSpec fade{}; fade.target = root; fade.property = TweenProperty::Opacity; fade.ease = EaseType::OutQuad;
        fade.from_a = 240.0f; fade.to_a = 0.0f; fade.duration_sec = 0.25f;
        fade.delay_sec = std::clamp(std::isfinite(dur) ? dur : 2.0f, 0.4f, 10.0f); fade.owner_mod_id = mod_id;
        std::weak_ptr<LuaVmToken> tok = host->vm_token();
        fade.on_complete = [host, tok, root]() { if (!tok.expired() && host->service<IUiBridgePort>()) (void)host->service<IUiBridgePort>()->remove_node(root); };
        (void)fx->start(std::move(fade));
    }
    return true;
}

std::optional<ArkNodeHandle> create_persistent_overlay_lua(IUiBridgePort& ui, const std::string& mod_id, const char* oid, lua_State* L, std::string* err) {
    IUiBridgePort::PersistentOverlaySpec spec{};
    if (lua_istable(L, 2)) {
        spec.z_order = lua_bind::int_field(L, 2, "z_order", 9000);
        spec.visible = read_opt_bool_field(L, 2, "visible", spec.visible);
        read_str_list_field(L, 2, "scenes", spec.scenes);
    }
    const ArkNodeHandle h = ui.create_persistent_overlay_spec(mod_id, oid ? oid : "", std::move(spec));
    if (h == kInvalidNodeHandle) { if (err) *err = "Failed to allocate persistent overlay node"; return std::nullopt; }
    return h;
}

std::optional<ArkNodeHandle> create_slider_lua(IUiBridgePort& ui, LuaScriptHost* host, const std::string& mod_id, ArkNodeHandle parent, SliderSpec spec, lua_State* L) {
    if (parent == kInvalidNodeHandle) return std::nullopt;
    lua_getfield(L, 2, "value"); if (lua_isnil(L, -1)) spec.initial_value = spec.min_value; lua_pop(L, 1);
    spec.track_color = read_rgba_field(L, 2, "track_color", spec.track_color);
    spec.fill_color = read_rgba_field(L, 2, "fill_color", spec.fill_color);
    spec.thumb_color = read_rgba_field(L, 2, "thumb_color", spec.thumb_color);
    const bool modal_only = read_opt_bool_field(L, 2, "modal_only", false);
    const ArkNodeHandle h = ui.create_slider(mod_id, parent, spec);
    if (h == kInvalidNodeHandle) return std::nullopt;
    if (auto* tr = host ? host->service<ITouchRouterPort>() : nullptr) {
        SliderChangeCallback cb;
        if (lua_gettop(L) >= 3 && lua_isfunction(L, 3)) {
            auto g = retain_lua_ref(L, host, 3);
            cb = [host, g, mod_id](float val, int phase) {
                static constexpr const char* kPhases[] = {"begin", "move", "end", "cancel"};
                invoke_lua_callback(host, g, mod_id, "Slider on_change error", 2,
                    [val, pn = kPhases[phase]](lua_State* vm) { lua_pushnumber(vm, val); lua_pushstring(vm, pn); });
            };
        }
        (void)tr->bind_slider(mod_id, h, {spec.x, spec.y, spec.width, spec.height}, modal_only, std::move(cb));
    }
    return h;
}

std::vector<Vec2f> read_point_list(lua_State* L, int idx) {
    std::vector<Vec2f> pts;
    luaL_checktype(L, idx, LUA_TTABLE);
    const lua_Integer n = luaL_len(L, idx);
    if (n <= 0 || n > 4096) return pts;
    pts.reserve(static_cast<size_t>(n));
    for (lua_Integer i = 1; i <= n; ++i) {
        lua_geti(L, idx, i);
        if (lua_istable(L, -1)) {
            lua_geti(L, -1, 1); lua_geti(L, -2, 2);
            if (lua_isnumber(L, -2) && lua_isnumber(L, -1)) {
                pts.push_back(Vec2f{static_cast<float>(lua_tonumber(L, -2)), static_cast<float>(lua_tonumber(L, -1))});
                lua_pop(L, 2);
            } else {
                lua_pop(L, 2); lua_getfield(L, -1, "x"); lua_getfield(L, -2, "y");
                if (lua_isnumber(L, -2) && lua_isnumber(L, -1)) pts.push_back(Vec2f{static_cast<float>(lua_tonumber(L, -2)), static_cast<float>(lua_tonumber(L, -1))});
                lua_pop(L, 2);
            }
        }
        lua_pop(L, 1);
    }
    return pts;
}

template <typename Method, typename... Args>
ArkTweenHandle start_owned_tween(ITweenPort& engine, Method method, const std::string& owner, Args... args) {
    const ArkTweenHandle id = (engine.*method)(args...);
    if (id != kInvalidTweenHandle && !owner.empty()) engine.tag_owner(id, owner);
    return id;
}

bool set_axis_layout_lua(LayoutEngine& layout, ArkNodeHandle container, lua_State* L) {
    if (container == kInvalidNodeHandle) return false;
    AxisLayoutSpec s{};
    if (lua_istable(L, 2)) {
        auto str = [&](const char* k) { return lua_bind::string_field(L, 2, k); };
        auto flt = [&](const char* k, float d) { return lua_bind::float_field(L, 2, k, d); };
        auto bl = [&](const char* k, bool d) { return read_opt_bool_field(L, 2, k, d); };
        if (auto v = str("axis"); !v.empty()) s.axis = LayoutEngine::parse_axis(v, s.axis);
        if (auto v = str("direction"); !v.empty()) s.axis = LayoutEngine::parse_axis(v, s.axis);
        if (auto v = str("align"); !v.empty()) s.main_align = LayoutEngine::parse_alignment(v, s.main_align);
        if (auto v = str("main_align"); !v.empty()) s.main_align = LayoutEngine::parse_alignment(v, s.main_align);
        if (auto v = str("cross_align"); !v.empty()) s.cross_align = LayoutEngine::parse_alignment(v, s.cross_align);
        const float p = flt("padding", 0.0f);
        s.gap = flt("gap", s.gap); s.padding_left = flt("padding_left", p); s.padding_right = flt("padding_right", p);
        s.padding_top = flt("padding_top", p); s.padding_bottom = flt("padding_bottom", p);
        s.auto_scale = bl("auto_scale", s.auto_scale); s.auto_grow = bl("auto_grow", s.auto_grow); s.wrap = bl("wrap", s.wrap);
        s.reverse = bl("reverse", s.reverse); s.ignore_invisible = bl("ignore_invisible", s.ignore_invisible);
        s.respect_safe_area = bl("respect_safe_area", s.respect_safe_area);
        s.max_main_extent = flt("max_extent", s.max_main_extent);
        s.default_child_w = flt("default_child_w", s.default_child_w); s.default_child_h = flt("default_child_h", s.default_child_h);
    }
    return layout.set_axis_layout(container, s, true);
}

bool set_anchor_layout_lua(LayoutEngine& layout, ArkNodeHandle container, lua_State* L) {
    if (container == kInvalidNodeHandle) return false;
    AnchorLayoutSpec s{};
    if (lua_istable(L, 2)) {
        if (auto v = lua_bind::string_field(L, 2, "anchor"); !v.empty()) s.default_anchor = LayoutEngine::parse_anchor(v, s.default_anchor);
        if (auto v = lua_bind::string_field(L, 2, "default_anchor"); !v.empty()) s.default_anchor = LayoutEngine::parse_anchor(v, s.default_anchor);
        const float m = lua_bind::float_field(L, 2, "margin", 0.0f);
        s.margin_top = lua_bind::float_field(L, 2, "margin_top", m); s.margin_bottom = lua_bind::float_field(L, 2, "margin_bottom", m);
        s.margin_left = lua_bind::float_field(L, 2, "margin_left", m); s.margin_right = lua_bind::float_field(L, 2, "margin_right", m);
        s.respect_safe_area = read_opt_bool_field(L, 2, "respect_safe_area", s.respect_safe_area);
        s.ignore_invisible = read_opt_bool_field(L, 2, "ignore_invisible", s.ignore_invisible);
    }
    return layout.set_anchor_layout(container, s, true);
}

bool set_anchor_layout_child_lua(LayoutEngine& layout, ArkNodeHandle container, ArkNodeHandle child, const char* anchor_s, float ox, float oy) {
    return (container != kInvalidNodeHandle && child != kInvalidNodeHandle) &&
           layout.set_anchor_child_constraint(container, child, {LayoutEngine::parse_anchor(anchor_s ? anchor_s : "center", LayoutAnchor::Center), ox, oy}, true);
}

} // namespace

int lua_ui_create_button(lua_State* L) {
    auto* host = get_host(L);
    const ArkNodeHandle parent = check_handle(L, 1);
    const char* bg_tex = luaL_checkstring(L, 2);
    const char* label = luaL_checkstring(L, 3);
    const float x = static_cast<float>(luaL_checknumber(L, 4)), y = static_cast<float>(luaL_checknumber(L, 5));
    const float w = static_cast<float>(luaL_checknumber(L, 6)), h = static_cast<float>(luaL_checknumber(L, 7));
    const int z = static_cast<int>(luaL_optinteger(L, 8, 20));
    luaL_checktype(L, 9, LUA_TFUNCTION);
    const bool modal_only = lua_toboolean(L, 10) != 0;
    auto* ui = host ? host->service<IUiBridgePort>() : nullptr;
    if (!ui) { lua_pushinteger(L, 0); return 1; }
    const std::string mod_id = caller_mod_id(L);
    const ArkNodeHandle btn = ui->create_labeled_button_visual(mod_id, parent, bg_tex, label ? label : "", x, y, w, h, z);
    if (btn == kInvalidNodeHandle) { lua_pushinteger(L, 0); return 1; }
    if (auto* tr = host->service<ITouchRouterPort>()) {
        auto g = retain_lua_ref(L, host, 9);
        const auto sc = ui->get_scale(btn);
        const float bsx = sc ? sc->x : 1.0f, bsy = sc ? sc->y : 1.0f;
        DesignRect hr{x, y, w, h};
        if (auto b = ui->get_design_bounds(btn); b && b->width > 0.5f && b->height > 0.5f) hr = {b->cx, b->cy, b->width, b->height};
        std::weak_ptr<LuaVmToken> tok = host->vm_token();
        tr->register_button(mod_id, resolve_touch_owner_scene(ui, btn), btn, hr, modal_only,
            [host, g, mod_id]() {
                invoke_lua_callback(host, g, mod_id, "Button click error", 0, [host](lua_State*) {
                    if (auto* u = host->service<IUiBridgePort>()) u->play_ui_sfx(13);
                });
            },
            [host, tok, btn, bsx, bsy](bool pressed) {
                auto* u = (!tok.expired()) ? host->service<IUiBridgePort>() : nullptr;
                if (!u || !u->is_valid(btn)) return;
                const float k = pressed ? 0.94f : 1.0f;
                if (auto* fx = host->service<ITweenPort>()) {
                    fx->cancel_for_node(btn);
                    fx->fx_scale(btn, bsx * k, bsy * k, 0.06f, EaseType::OutQuad);
                } else { u->set_scale(btn, bsx * k, bsy * k); }
            });
    }
    lua_pushinteger(L, static_cast<lua_Integer>(btn));
    return 1;
}

int lua_ui_fields(lua_State* L) {
    const auto handle = check_handle(L, 1);
    auto* host = get_host(L);
    auto* ui = host ? host->service<UiTreeService>() : nullptr;
    if (!ui) { lua_pushnil(L); return 1; }
    struct Ctx { lua_State* vm; LuaScriptHost* host; } ctx{L, host};
    using Field = lua_bind::LuaRefGuard;
    auto* field = static_cast<Field*>(ui->get_or_create_field(
        handle, caller_mod_id(L), "fields", sizeof(Field), alignof(Field),
        [](void* s, void* r) {
            auto& c = *static_cast<Ctx*>(r);
            lua_newtable(c.vm);
            new (s) Field(c.host->vm_token(), luaL_ref(c.vm, LUA_REGISTRYINDEX));
            return true;
        },
        [](void* s) { static_cast<Field*>(s)->~Field(); }, &ctx, true));
    if (!field) { lua_pushnil(L); return 1; }
    if (field->vm_token.lock() != host->vm_token()) {
        lua_newtable(L);
        field->ref = luaL_ref(L, LUA_REGISTRYINDEX);
        field->vm_token = host->vm_token();
    }
    lua_rawgeti(L, LUA_REGISTRYINDEX, field->ref);
    return 1;
}

int lua_ui_tap_node(lua_State* L) {
    const auto handle = check_handle(L, 1);
    auto* host = get_host(L);
    auto* tr = host ? host->service<ITouchRouterPort>() : nullptr;
    const bool ok = (tr != nullptr) && tr->simulate_native_tap_node(handle);
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

int lua_ui_intercept_node_tap(lua_State* L) {
    const auto handle = check_handle(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    auto* host = get_host(L);
    auto* tr = host ? host->service<ITouchRouterPort>() : nullptr;
    auto* ui = host ? host->service<IUiBridgePort>() : nullptr;
    if (!tr || !ui || handle == kInvalidNodeHandle || !ui->is_valid(handle)) {
        lua_pushinteger(L, 0);
        return 1;
    }
    void* scene = ui->owner_scene_of(handle);
    const std::string mod_id = caller_mod_id(L);
    auto guard = retain_lua_ref(L, host, 2);
    DesignRect fallback{};
    if (auto b = ui->get_design_bounds(handle)) {
        fallback = {b->cx, b->cy, b->width, b->height};
    }
    const uint64_t id = tr->register_button(
        mod_id,
        scene,
        handle,
        fallback,
        /*modal_only=*/false,
        [host, guard, mod_id]() {
            invoke_lua_callback(host, guard, mod_id, "Node tap interceptor error", 0, [](lua_State*) {});
        },
        nullptr);
    lua_pushinteger(L, static_cast<lua_Integer>(id));
    return 1;
}

int lua_ui_remove_node_interceptor(lua_State* L) {
    const uint64_t id = static_cast<uint64_t>(luaL_checkinteger(L, 1));
    auto* host = get_host(L);
    auto* tr = host ? host->service<ITouchRouterPort>() : nullptr;
    const bool ok = (tr != nullptr && id != 0) && tr->unregister_button(id);
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

#include "generated/idl_ui_fx_lua_bind.generated.hpp"

namespace lua_bind {
void register_ui(ILuaBindingRegistrar& reg) { idl_register_ui(reg); }
void register_fx(ILuaBindingRegistrar& reg) { idl_register_fx(reg); }
} // namespace lua_bind
} // namespace ark::runtime
