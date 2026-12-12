# Lua SDK：核心、事件与场景

> 本文档由 `wiki/scripts/sync_api_docs.py` 从 `sdk/idl/*.yaml` 同步生成（当前版本为内部测试版，接口细节仍可能调整）。本页包含 **9 个命名空间 / 49 个 Lua 函数**。

涵盖运行时基础信息（版本号、Build-ID、沙箱状态）、生命周期与帧事件订阅、场景对象与句柄管理、注册表自省、Hook 仲裁、跨 Mod 通信以及安全 JSON 编解码。

## 本页命名空间速览

| 命名空间 | 函数数 | 引入版本 | 功能简介 |
| :--- | :---: | :---: | :--- |
| [`ark`](#ark) | 4 | `0.1` | Core ArkModLoader runtime info, logging, and constants |
| [`ark.events`](#arkevents) | 6 | `0.1` | Lifecycle, scene, note judgement, and per-frame event hooks |
| [`ark.scenes`](#arkscenes) | 10 | `0.2` | Active scene stack inspection, custom scene types, and scene/cache lifecycle controls |
| [`ark.registry`](#arkregistry) | 9 | `0.2` | Typed descriptor registry, HostProfile, and API metadata introspection |
| [`ark.hooks`](#arkhooks) | 10 | `0.2` | Observer, modifier, and exclusive replacement hook arbitration |
| [`ark.dispatch`](#arkdispatch) | 2 | `2.1` | Synchronous JSON request and response between Mods |
| [`ark.reflect`](#arkreflect) | 5 | `2.2` | Whitelist-driven controlled engine reflection (ark.reflect). Read-only inspection requires engine_reflect; field writes, mutating calls, and virtual method hooks strictly require ARK_SANDBOX_OFFLINE + NOT SAVED + OnlineSyncIsolator isolation. |
| [`ark.json`](#arkjson) | 2 | `0.6` | Safe bounded JSON encoder and decoder |
| [`ark.wasm`](#arkwasm) | 1 | `2.5` | Call a metered export in this Mod's WebAssembly instance with an optional binary payload |

## 常用代码示例

```lua
-- 查询加载器版本与宿主能力状态
ark.log("info", "Loader version: " .. ark.get_version() .. ", build_id: " .. ark.get_build_id())
local hp = ark.registry.host_profile()

-- 订阅场景生命周期事件
ark.events.on_scene_enter(function(scene_name, root)
    ark.log("info", "Entered " .. tostring(scene_name) .. " (root=" .. tostring(root) .. ")")
end)

-- 跨 Mod 同步 Dispatch RPC
ark.dispatch.register("my.mod:greet", function(req)
    return { reply = "Hi, " .. tostring(req and req.name or "world") }
end)
```

---

## `ark`

Core ArkModLoader runtime info, logging, and constants *（引入版本：`0.1`，所属契约域：`core`，共 4 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.log` | `(level_or_msg: string, msg?: string)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | `ArkHostAPI.log` | Write a message to the ArkModLoader log |
| `ark.get_sandbox_mode` | `() -> 'standard' \| 'offline'` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | `ArkHostAPI.get_sandbox_mode` | Query active sandbox mode |
| `ark.get_build_id` | `() -> string` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | - | Query detected target game ELF Build-ID |
| `ark.get_version` | `() -> string` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | - | Query ArkModLoader runtime version |

---

## `ark.events`

Lifecycle, scene, note judgement, and per-frame event hooks *（引入版本：`0.1`，所属契约域：`core`，共 6 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.events.on_note_judged` | `(cb: fun(event: table, stats: table)) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkGameplayAPI.subscribe_note_judged` | 音符判定结算回调，包含精确 delta_ms、judge_type 与实时遥测 stats |
| `ark.events.on_gl_ready` | `(cb: fun()) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Cocos2d-x OpenGL / AppDelegate 就绪时触发一次 |
| `ark.events.on_scene_init` | `(cb: fun(scene_name: string, root: integer)) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkHostLifecycleAPI.subscribe_scene_init` | 场景完成 init() 初始化后触发 |
| `ark.events.on_scene_enter` | `(cb: fun(scene_name: string, root: integer)) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkHostLifecycleAPI.subscribe_scene_enter` | 场景进入 onEnter() 时触发 |
| `ark.events.on_scene_exit` | `(cb: fun(scene_name: string, root: integer)) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkHostLifecycleAPI.subscribe_scene_exit` | 场景退出 onExit() 时触发 |
| `ark.events.on_frame` | `(cb: fun(dt: number, run: table)) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkHostLifecycleAPI.subscribe_frame_tick` | 每帧更新回调（60–120fps，运行于 main_gl 线程） |

---

## `ark.scenes`

Active scene stack inspection, custom scene types, and scene/cache lifecycle controls *（引入版本：`0.2`，所属契约域：`lua_services`，共 10 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.scenes.of` | `(root_handle: integer) -> table?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Inspect an active scene handle (returns lightweight scene metadata or custom scene proxy) |
| `ark.scenes.current` | `() -> table?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Inspect the currently active top scene (returns scene info table or custom scene proxy) |
| `ark.scenes.list` | `() -> table[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | List active primary and custom scenes |
| `ark.scenes.register_type` | `(local_name: string, spec: table) -> string?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Register a mod-owned custom scene type |
| `ark.scenes.unregister_type` | `(type_id: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Unregister a mod-owned custom scene type |
| `ark.scenes.list_types` | `() -> table[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | List all registered custom scene types |
| `ark.scenes.open` | `(type_id: string, params?: any, mode?: 'push' \| 'replace') -> table?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Instantiate and present a custom scene |
| `ark.scenes.close` | `(scene_or_root?: table \| integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Dismiss an active custom scene |
| `ark.scenes.return_to_start` | `(purge_caches?: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkRuntimeServicesAPI.lifecycle_return_to_start_scene` | Safely transition to StartScene via verified Director::replaceScene |
| `ark.scenes.purge_caches` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkRuntimeServicesAPI.lifecycle_purge_caches` | Purge FileUtils VFS path cache and unused Cocos2d-x GPU textures |

---

## `ark.registry`

Typed descriptor registry, HostProfile, and API metadata introspection *（引入版本：`0.2`，所属契约域：`core`，共 9 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.registry.register` | `(kind: string, local_name: string, spec: table) -> string?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | 向类型注册表注册 &lt;mod_id&gt;:&lt;local_name&gt; 描述符 |
| `ark.registry.unregister` | `(kind: string, id: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | 注销当前 Mod 拥有的描述符 |
| `ark.registry.get` | `(kind: string, id: string) -> table?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | 按完整 ID 获取已注册描述符 |
| `ark.registry.describe` | `(kind: string, id: string) -> table?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | 返回描述符的完整元数据与能力说明 |
| `ark.registry.has` | `(kind: string, id: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | 检查指定类型与 ID 是否存在 |
| `ark.registry.list` | `(kind: string) -> table[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | 列出某分类下全部已注册描述符 |
| `ark.registry.kinds` | `() -> string[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | 列出注册表中全部描述符分类名称 |
| `ark.registry.host_profile` | `() -> table` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Return host diagnostics, binding_profile_id/source, binding_coverage_ratio, active capabilities, degraded_capabilities, degraded_modules, and per-module module_capabilities |
| `ark.registry.api_metadata` | `(namespace?: string, stability?: string) -> table[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | - | List declarative Lua API binding metadata entries (filterable by namespace and stability tier) |

---

## `ark.hooks`

Observer, modifier, and exclusive replacement hook arbitration *（引入版本：`0.2`，所属契约域：`core`，共 10 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.hooks.list_points` | `() -> table[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | 列出宿主开放的所有扩展 Hook 点 |
| `ark.hooks.describe` | `(point_id: string) -> table?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | 查询指定 Hook 点的上下文、返回类型与能力要求 |
| `ark.hooks.active_claim` | `(point_id: string) -> table?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | 查询指定 Hook 点当前生效的独占替换声明 |
| `ark.hooks.observe` | `(point_id: string, cb: fun(ctx: table), priority?: integer) -> integer?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | 注册只读观察者（Observe）回调 |
| `ark.hooks.modify` | `(point_id: string, cb: fun(ctx: table, val: any): any, priority?: integer) -> integer?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | 注册确定性串联修改器（Modify）回调 |
| `ark.hooks.claim_replace` | `(point_id: string, cb: fun(ctx: table): any, priority?: integer) -> integer?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | 申请独占替换（Replace）声明，释放或失效时自动回退 |
| `ark.hooks.release` | `(handle: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | 释放已注册的 observe / modify / replace 句柄 |
| `ark.hooks.dispatch_observers` | `(point_id: string, ctx?: table) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | 触发指定 Hook 点的全部观察者 |
| `ark.hooks.run_modifiers` | `(point_id: string, ctx: table, initial: any) -> any` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | 依次执行指定 Hook 点的全部修改器 |
| `ark.hooks.invoke_replacement` | `(point_id: string, ctx?: table) -> boolean, any` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | 调用当前生效的独占替换实现 |

---

## `ark.dispatch`

Synchronous JSON request and response between Mods *（引入版本：`2.1`，所属契约域：`core`，共 2 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.dispatch.register` | `(channel: string, handler: function, opts?: table) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkDispatchAPI.register_handler` | - |
| `ark.dispatch.call` | `(channel: string, payload: any, opts?: table) -> any, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkDispatchAPI.call` | - |

---

## `ark.reflect`

Whitelist-driven controlled engine reflection (ark.reflect). Read-only inspection requires engine_reflect; field writes, mutating calls, and virtual method hooks strictly require ARK_SANDBOX_OFFLINE + NOT SAVED + OnlineSyncIsolator isolation. *（引入版本：`2.2`，所属契约域：`reflect`，共 5 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.reflect.classes` | `() -> string[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `engine_reflect` | `any` | - | List all compile-time whitelisted engine classes available for reflection (security-sensitive classes are omitted at compile time) |
| `ark.reflect.describe` | `(class_name: string) -> table?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `engine_reflect` | `any` | - | Inspect whitelisted reflection metadata (fields, methods, access tiers, base chain) for a class by C++ or RTTI name |
| `ark.reflect.wrap` | `(handle: integer, expected_class?: string) -> userdata?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `engine_reflect` | `main_gl` | - | Wrap a live generation-checked node handle into a managed ReflectRef userdata (zero raw pointer exposure; exposes :is_valid, :class_name, :rtti, :get, :set, :call) |
| `ark.reflect.hook_vmethod` | `(target: userdata\|integer, method_name: string, opts_or_cb: table\|function, cb?: function) -> integer?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `engine_reflect` | `main_gl` | - | Install a Shadow VTable hook on a whitelisted virtual method in Offline Sandbox (latches NOT SAVED, hard-blocks *.lowiro.com, auto-restores vptr on mod unload) |
| `ark.reflect.unhook` | `(handle: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `engine_reflect` | `main_gl` | - | Remove a previously installed ark.reflect.hook_vmethod hook owned by the calling mod and restore the original vtable when no hooks remain |

---

## `ark.json`

Safe bounded JSON encoder and decoder *（引入版本：`0.6`，所属契约域：`core`，共 2 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.json.decode` | `(json_text: string) -> any, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | - | Parse a JSON string (up to 2 MiB) into Lua values |
| `ark.json.encode` | `(value: any) -> string?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | - | Serialize a JSON-compatible Lua value to a JSON string |

---

## `ark.wasm`

Call a metered export in this Mod's WebAssembly instance with an optional binary payload *（引入版本：`2.5`，所属契约域：`core`，共 1 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.wasm.call` | `(export: string, payload?: string, ...: integer) -> integer?, string` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |

