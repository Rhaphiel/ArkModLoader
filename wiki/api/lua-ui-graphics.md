# Lua SDK：UI、WebView、图形特效与立绘

> 本文档由 `wiki/scripts/sync_api_docs.py` 从 `sdk/idl/*.yaml` 同步生成（当前版本为内部测试版，接口细节仍可能调整）。本页包含 **9 个命名空间 / 202 个 Lua 函数**。

涵盖托管式 Cocos2d-x 节点与矢量 DrawNode（`ark.ui`）、离线原生 WebView 前端界面与双向 JSON-RPC（`ark.webview`）、`.csb` 拦截补丁（`ark.ui.csb`）、全场景树检查与改造（`ark.ui.tree`）、动态 GLSL 着色器与 3D 精灵四边形（`ark.gfx`）、帧驱动 Tween 动画（`ark.fx`）、动态立绘与 Sprite3D（`ark.live_art`）、多 Mod 主题（`ark.theme`）与 `.mo` 本地化（`ark.i18n`）。

## 本页命名空间速览

| 命名空间 | 函数数 | 引入版本 | 功能简介 |
| :--- | :---: | :---: | :--- |
| [`ark.ui`](#arkui) | 92 | `0.1` | Managed Cocos2d-x nodes, overlays, buttons, modals, and vector drawing |
| [`ark.webview`](#arkwebview) | 12 | `1.2` | Sandboxed offline OS WebView surfaces for Mod popups, config UIs, and custom scenes |
| [`ark.ui.csb`](#arkuicsb) | 4 | `0.6` | CSB load interception and declarative node patching |
| [`ark.ui.tree`](#arkuitree) | 26 | `0.6` | Universal Cocos2d-x scene graph inspection and widget surgery |
| [`ark.gfx`](#arkgfx) | 21 | `0.5` | Dynamic GLSL shaders, screen FX, 3D quads, video, and presentation masks |
| [`ark.fx`](#arkfx) | 11 | `0.1` | Frame-driven tween and visual effect presets |
| [`ark.live_art`](#arklive_art) | 15 | `0.6` | Dynamic Live-Art sprites, flipbooks, and Sprite3D backends |
| [`ark.theme`](#arktheme) | 10 | `0.6` | Multi-mod UI theme tokens and asset overrides |
| [`ark.i18n`](#arki18n) | 11 | `0.6` | Gettext .mo localization and string lookup overrides |

## 常用代码示例

```lua
-- 在打歌 UILayer 上绘制自适应屏幕分辨率的矢量覆盖层
ark.events.on_scene_enter(function(scene_name)
    if scene_name ~= "GameScene" then return end
    local ui = ark.game.get_ui_layer()
    if ui == 0 or not ark.ui.is_valid(ui) then return end
    local ox, oy, vw, vh = ark.ui.get_visible_rect()
    local dn = ark.ui.create_draw_node(ui, 30)
    ark.ui.draw_solid_rect(dn, ox + vw * 0.5 - 100, oy + 40, 200, 12, 20, 24, 42, 200)
end)
```

---

## `ark.ui`

Managed Cocos2d-x nodes, overlays, buttons, modals, and vector drawing *（引入版本：`0.1`，所属契约域：`ui_tree`，共 92 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.ui.on_pause_overlay` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.unregister_pause_overlay` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.add_pause_button` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.remove_pause_button` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.find_child` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.find_child_recursive` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.find_child_recursive_handle` | - |
| `ark.ui.get_parent` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.get_customize_button` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.get_dialog_content_container` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.get_visible_size` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.get_visible_rect` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.get_visible_rect` | - |
| `ark.ui.play_sfx` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.get_content_size` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.get_scale` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.get_anchor` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.get_design_bounds` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.size_sprite` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.size_handle_sprite` | - |
| `ark.ui.register_button` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.unregister_button` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.register_scroll_area` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.register_scroll_rect` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.register_drag_rect` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.unregister_scroll_area` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.unregister_drag_area` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.create_sprite` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.create_sprite_handle` | - |
| `ark.ui.load_csb` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.create_label` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.create_label` | - |
| `ark.ui.set_text` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.set_handle_text` | - |
| `ark.ui.set_font` | `(node: integer, font_path: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Set TTF/OTF font asset path (game Fonts/* or VFS mod font) on a label node |
| `ark.ui.set_sprite_texture` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.set_handle_sprite_texture` | - |
| `ark.ui.create_dialog_panel` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.create_button` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.create_native_button` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.create_native_button_handle` | - |
| `ark.ui.push_modal` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.pop_modal` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.create_bar` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.set_bar_progress` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.get_bar_progress` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.remove` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.remove_handle_node` | - |
| `ark.ui.is_valid` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.is_handle_valid` | - |
| `ark.ui.fields` | `(node: integer) -> table\|nil` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Get the calling Mod's state table for a live node handle. The host releases its reference when the node is invalidated or the Mod unloads. |
| `ark.ui.set_pos` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.get_pos` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.set_scale` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.set_handle_scale` | - |
| `ark.ui.set_rotation` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.set_handle_rotation` | - |
| `ark.ui.set_position_3d` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.set_rotation_3d` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.set_scale_3d` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.set_anchor` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.set_handle_anchor` | - |
| `ark.ui.set_size` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.set_visible` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.set_handle_visible` | - |
| `ark.ui.set_opacity` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.set_handle_opacity` | - |
| `ark.ui.set_cascade_opacity` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.set_color` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.set_z` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.get_z` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.set_camera_mask` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.get_camera_mask` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.set_shader_float` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.create_draw_node` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.create_draw_node` | - |
| `ark.ui.draw_clear` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.draw_solid_rect` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.draw_solid_rect` | - |
| `ark.ui.draw_rect` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.draw_rect` | - |
| `ark.ui.draw_line` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.draw_line` | - |
| `ark.ui.draw_circle` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.draw_poly` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.draw_poly_outline` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.on_key_event` | `(handler: fun(ev: table): boolean?, opts?: table\|integer) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Register a global back-key/keyboard listener (hardware volume and power keys always pass through) |
| `ark.ui.unregister_key_event` | `(handle: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Unregister a previously registered key event listener |
| `ark.ui.show_toast` | `(message: string, duration_sec?: number\|table) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Show a non-blocking in-game overlay toast banner on the active scene |
| `ark.ui.create_persistent_overlay` | `(overlay_id: string, opts?: table) -> integer?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Create or update a cross-scene persistent overlay root retained across scene transitions |
| `ark.ui.set_persistent_overlay_scenes` | `(overlay_id: string, scenes: string[]\|'all') -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Update the scene visibility filter for a persistent overlay |
| `ark.ui.destroy_persistent_overlay` | `(overlay_id: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Destroy a mod-owned persistent overlay container and all of its children |
| `ark.ui.get_texture_stats` | `(mod_id?: string) -> table` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkUiTreeAPI.get_texture_memory_stats` | Query estimated GPU VRAM bytes, atlas counts, active texture references, and per-mod texture breakdown |
| `ark.ui.set_texture_memory_budget` | `(budget_bytes: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.set_texture_memory_budget` | Set the mobile soft texture VRAM budget in bytes (256 KiB to 1 GiB) and trigger LRU eviction if over budget |
| `ark.ui.purge_unused_textures` | `() -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkUiTreeAPI.purge_unused_textures` | Actively reclaim unreferenced mod textures and trigger Cocos TextureCache::removeUnusedTextures |
| `ark.ui.create_slider` | `(parent: integer, spec: table, on_change?: fun(value: number, phase: string)) -> integer?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Create an interactive DrawNode + TouchRouter slider widget |
| `ark.ui.set_slider_value` | `(slider_handle: integer, value: number) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Set the current value of a slider widget and redraw its thumb/fill |
| `ark.ui.get_slider_value` | `(slider_handle: integer) -> number?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Query the current value of a slider widget |
| `ark.ui.get_by_id` | `(node_id: string, root?: integer) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.get_by_id` | Find a Cocos2d-x node by its semantic ark.node-ids identifier (e.g. 'ark:main-menu/bottom-actions') |
| `ark.ui.set_node_id` | `(node: integer, node_id: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.set_node_id` | Assign a semantic node ID to a managed or borrowed Cocos2d-x node |
| `ark.ui.get_node_id` | `(node: integer) -> string` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.get_node_id` | Query the semantic node ID assigned to a Cocos2d-x node |
| `ark.ui.list_node_ids` | `(root?: integer) -> table[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | List all semantic node IDs registered in the active scene or under an optional root handle |
| `ark.ui.hit_test_node` | `(design_x: number, design_y: number, root?: integer) -> table?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Hit-test the live scene graph at Cocos design coordinates for the interactive Node Tree Inspector |
| `ark.ui.set_axis_layout` | `(container: integer, opts?: table) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.set_axis_layout` | Attach a horizontal/vertical AxisLayout with alignment, gap, padding, wrap, auto_grow, and idempotent auto_scale |
| `ark.ui.set_anchor_layout` | `(container: integer, opts?: table) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.set_anchor_layout` | Attach a 9-point Safe-Area-aware AnchorLayout to a container node |
| `ark.ui.set_anchor_layout_child` | `(container: integer, child: integer, anchor: string, offset_x?: number, offset_y?: number) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.set_anchor_layout_child` | Set a per-child 9-point anchor and offset constraint within an AnchorLayout container |
| `ark.ui.clear_layout` | `(container: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.clear_layout` | Detach any AxisLayout or AnchorLayout managed on a container node |
| `ark.ui.update_layout` | `(container: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.update_layout` | Recompute child layout positions and scales for a layout-managed container |
| `ark.ui.tap_node` | `(node: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Synthesize a native touch tap at the center of a Cocos2d-x node |
| `ark.ui.intercept_node_tap` | `(node: integer, on_tap: fun()) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Intercept touches on a live Cocos2d-x node at GLView level before native widget dispatch |
| `ark.ui.remove_node_interceptor` | `(id: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Unregister a node tap interceptor created by ark.ui.intercept_node_tap |

---

## `ark.webview`

Sandboxed offline OS WebView surfaces for Mod popups, config UIs, and custom scenes *（引入版本：`1.2`，所属契约域：`webview`，共 12 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.webview.is_available` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | - | Returns true when the OS WebView platform backend is available on this device. |
| `ark.webview.status` | `() -> table` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | `ArkWebViewAPI.get_status` | Returns current WebView subsystem status (backend_available, active_count, max_concurrent, in_gameplay, safe_mode). |
| `ark.webview.open` | `(opts: table) -> integer?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `platform_ui` | `main_gl` | `ArkWebViewAPI.open` | Opens a sandboxed offline WebView modal, panel, or fullscreen overlay owned by the calling Mod. |
| `ark.webview.open_scene` | `(opts: table) -> integer?, integer\|string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `platform_ui` | `main_gl` | - | Opens a WebView bound to a pushed/replaced custom Cocos host scene (pure or transparent hybrid_scene). Returns handle and Cocos scene root on success. |
| `ark.webview.open_settings` | `(mod_id?: string, title?: string, opts?: table) -> integer?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `platform_ui` | `main_gl` | - | Opens the built-in offline WebView settings renderer for a Mod's registered ark.settings / mod.json settings (or global native settings when mod_id is omitted). |
| `ark.webview.close` | `(handle: integer, reason?: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `platform_ui` | `main_gl` | `ArkWebViewAPI.close` | Closes an open WebView owned by the calling Mod. |
| `ark.webview.post_message` | `(handle: integer, event_name: string, payload?: any) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `platform_ui` | `main_gl` | `ArkWebViewAPI.post_message` | Sends a JSON-encoded event message to a WebView owned by the calling Mod. |
| `ark.webview.reply` | `(handle: integer, req_id: integer, ok: boolean, payload?: any) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `platform_ui` | `main_gl` | `ArkWebViewAPI.reply` | Resolves or rejects an in-flight window.arkWeb.invoke() Promise on a WebView owned by the calling Mod. |
| `ark.webview.set_visible` | `(handle: integer, visible: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `platform_ui` | `main_gl` | `ArkWebViewAPI.set_visible` | Shows or hides an open WebView owned by the calling Mod. |
| `ark.webview.reload` | `(handle: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `platform_ui` | `main_gl` | `ArkWebViewAPI.reload` | Reloads an open WebView's local entry document (useful during ark dev --watch hot reload). |
| `ark.webview.is_open` | `(handle: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | `ArkWebViewAPI.is_open` | Returns true if the given WebView handle is currently open. |
| `ark.webview.close_all` | `(reason?: string) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `platform_ui` | `main_gl` | `ArkWebViewAPI.close_all_for_mod` | Closes all open WebViews owned by the calling Mod and returns the count closed. |

---

## `ark.ui.csb`

CSB load interception and declarative node patching *（引入版本：`0.6`，所属契约域：`ui_tree`，共 4 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.ui.csb.on_load` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.register_csb_callback` | - |
| `ark.ui.csb.add_patch` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.csb.remove_patch` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.csb.recent_loads` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | - | - |

---

## `ark.ui.tree`

Universal Cocos2d-x scene graph inspection and widget surgery *（引入版本：`0.6`，所属契约域：`ui_tree`，共 26 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.ui.tree.is_ready` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.is_ready` | - |
| `ark.ui.tree.status` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.tree.running_scene` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.tree.inspect` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.tree.children` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.tree.dump` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.tree.find_path` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.tree.find_all` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.tree.reparent` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.tree.clone_widget` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.clone_widget` | - |
| `ark.ui.tree.on_widget_click` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.tree.create_container` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.tree.create_layout` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.create_layout` | - |
| `ark.ui.tree.create_clipping_node` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.create_clipping_node` | - |
| `ark.ui.tree.create_scale9_sprite` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.create_scale9_sprite` | - |
| `ark.ui.tree.set_name` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.set_name` | - |
| `ark.ui.tree.set_tag` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.set_tag` | - |
| `ark.ui.tree.set_skew` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.set_skew` | - |
| `ark.ui.tree.set_cascade_color` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.tree.remove_all_children` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.tree.set_widget_enabled` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.set_widget_enabled` | - |
| `ark.ui.tree.set_widget_touch_enabled` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.set_widget_touch_enabled` | - |
| `ark.ui.tree.set_widget_swallow_touches` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.tree.set_layout_clipping` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.set_layout_clipping` | - |
| `ark.ui.tree.set_layout_type` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.tree.force_do_layout` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | - | - |

---

## `ark.gfx`

Dynamic GLSL shaders, screen FX, 3D quads, video, and presentation masks *（引入版本：`0.5`，所属契约域：`graphics_media`，共 21 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.gfx.is_ready` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkGraphicsMediaAPI.is_ready` | - |
| `ark.gfx.status` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.gfx.compile_shader` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.gfx.compile_shader_file` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.gfx.apply_node_shader` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | `ArkGraphicsMediaAPI.apply_shader_to_handle` | - |
| `ark.gfx.apply_screen_shader` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | `ArkGraphicsMediaAPI.apply_screen_shader` | - |
| `ark.gfx.clear_screen_shader` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | `ArkGraphicsMediaAPI.clear_screen_shader` | - |
| `ark.gfx.set_shader_float` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.gfx.set_shader_vec2` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.gfx.set_shader_vec4` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.gfx.set_shader_texture` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.gfx.set_sprite_quad_3d` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.gfx.get_sprite_quad_3d` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.gfx.play_video` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | `ArkGraphicsMediaAPI.play_video` | - |
| `ark.gfx.set_hud_visible` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.gfx.set_health_visible` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.gfx.set_track_visible` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.gfx.set_track_display` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkGraphicsMediaAPI.set_track_display` | - |
| `ark.gfx.set_jacket_visible` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.gfx.mask_song_info` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkGraphicsMediaAPI.mask_song_info` | - |
| `ark.gfx.set_ui_group_opacity` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkGraphicsMediaAPI.set_ui_group_opacity` | - |

---

## `ark.fx`

Frame-driven tween and visual effect presets *（引入版本：`0.1`，所属契约域：`ui_tree`，共 11 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.fx.fade` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.fx.move` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.fx.scale` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.fx.rotate` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.fx.shake` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.fx.flash` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.fx.pulse` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.fx.bar_to` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.fx.shader_float` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.fx.cancel` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.fx.cancel_node` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |

---

## `ark.live_art`

Dynamic Live-Art sprites, flipbooks, and Sprite3D backends *（引入版本：`0.6`，所属契约域：`live_art`，共 15 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.live_art.is_ready` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkLiveArtAPI.is_ready` | - |
| `ark.live_art.status` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.live_art.spawn` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkLiveArtAPI.spawn_layered` | - |
| `ark.live_art.destroy` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkLiveArtAPI.destroy_instance` | - |
| `ark.live_art.get_root` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.live_art.set_expression` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkLiveArtAPI.set_expression` | - |
| `ark.live_art.trigger_motion` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkLiveArtAPI.trigger_motion` | - |
| `ark.live_art.set_paused` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.live_art.set_speed` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.live_art.set_transform` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.live_art.bind_background_character` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.live_art.unbind_background_character` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.live_art.get_tilt` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkLiveArtAPI.get_tilt` | - |
| `ark.live_art.set_synthetic_tilt` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkLiveArtAPI.set_synthetic_tilt` | - |
| `ark.live_art.list_backends` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |

---

## `ark.theme`

Multi-mod UI theme tokens and asset overrides *（引入版本：`0.6`，所属契约域：`i18n_theme`，共 10 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.theme.register_font` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.theme.register` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.theme.unregister` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.theme.activate` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkI18nThemeAPI.activate_theme` | - |
| `ark.theme.deactivate` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkI18nThemeAPI.deactivate_theme` | - |
| `ark.theme.get_active` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.theme.list` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.theme.bind_song` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.theme.unbind_song` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.theme.restore` | `(opts?: table\|string) -> table?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Restore base/scoped theme mounts and rewrite rules, purge VFS and TextureCache, clear optional caller VFS scopes, and report synchronized 4K/6K extra lane and judgement line asset states |

---

## `ark.i18n`

Gettext .mo localization and string lookup overrides *（引入版本：`0.6`，所属契约域：`i18n_theme`，共 11 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.i18n.is_ready` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkI18nThemeAPI.is_ready` | - |
| `ark.i18n.status` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.i18n.set_locale` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkI18nThemeAPI.set_locale` | - |
| `ark.i18n.get_locale` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.i18n.set` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkI18nThemeAPI.set_translation` | - |
| `ark.i18n.load_table` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.i18n.load_mo` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkI18nThemeAPI.load_mo_bytes` | - |
| `ark.i18n.remove` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.i18n.clear` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.i18n.lookup` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.i18n.recent_keys` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |

