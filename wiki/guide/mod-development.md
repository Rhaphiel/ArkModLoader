# Mod 开发入门与清单规范

ArkModLoader 支持 **Lua 5.4.7 脚本 Mod**、**纯解释态 WebAssembly（WAMR 2.4.6）Mod**、**C11 / C++20 原生 Mod** 以及 **混合（Lua + Wasm / Native + Lua）Mod**，统一通过 Mod 根目录下的 `mod.json` 声明元数据。

> 提示：项目当前对应 `3.2.0-beta` 版本，部分实验性接口和边缘行为仍可能微调，编写 Mod 时建议对返回值与能力可用性做好判空处理。Lua Mod 可直接通过 `require("ark_stdlib.*")` 复用 9 个内置只读标准库模块（`ark_stdlib` / `event_helpers` / `layout_presets` / `ui_components` / `theme_kit` / `practice_kit` / `text_edits` / `data` / `parser_kit`）；构建现代前端弹窗、设置面板与场景可直接参考 [离线 WebView UI 前端开发](/guide/webview-ui)。

---

## 一、`mod.json` 清单规范（Manifest v1 / v2 / v3）

清单格式由 `schemas/mod.manifest.schema.json` 校验。新建 Lua Mod 推荐使用 **Manifest v2**，原生/混合 Mod 使用 **Manifest v3**。

| 字段 | 类型 | 必填 | 说明 |
| :--- | :--- | :-: | :--- |
| `manifest_version` | `integer` (`1 \| 2 \| 3`) | 推荐 | `1` 兼容旧格式；`2` 支持 `loader_api` SemVer 与 `permissions`；`3` 支持原生依赖与 `required_binding_keys` |
| `id` | `string` | 是 | 全局唯一 ID，正则 `^[a-zA-Z0-9][a-zA-Z0-9._-]{1,95}$`（`ark.*` 为内置保留前缀） |
| `name` | `string` | 推荐 | 显示在 Mod 管理器中的名称 |
| `version` | `string` | 是 | SemVer 版本号，如 `1.0.0`、`1.0.0-alpha` |
| `author` | `string` | 否 | 作者名称 |
| `description` | `string` | 否 | 简介（在 Mod 管理器详情页显示） |
| `loader_api` | `string` | v2+ 推荐 | 兼容的 Lua API 范围，如 `"^1.2.0"` |
| `abi_min` | `string` | v3 原生 | 最低 C-ABI 版本，如 `"2.0"` / `"2.1"` / `"2.2"`（须与导出的 `ark_mod_min_api_version()` 一致；缺失入口或不兼容会在进入 `ark_mod_init()` 前被拒绝） |
| `type` | `string` | 推荐 | Mod 分类：`VIS` / `HELP` / `FIX` / `FUN` / `HACK`（见 [沙箱隔离、权限与安全边界](/guide/sandbox-security)） |
| `sandbox` | `boolean \| string` | 否 | 声明是否要求离线沙箱：`true` / `"offline"` 或 `false` / `"standard"` |
| `entry_script` | `string` | 视形态 | Lua 入口脚本（如 `"main.lua"`）或纯原生插件库名（如 `"libmy_mod.so"`） |
| `lua_memory_limit_mb` | `integer` | 否 | 独立 Lua VM 内存上限（`16` 或 `32` MiB，默认 `16`；仅声明 Lua 入口时允许） |
| `native_entry` | `string` | 混合 Mod | 混合 Mod 的原生库名（与 `entry_script: "main.lua"` 并存） |
| `wasm_entry` | `string` | Wasm Mod | WebAssembly 入口相对路径（如 `"mod.wasm"`，可与 `entry_script` 混合使用） |
| `wasm_memory_limit_mb` | `integer` | 否 | Wasm 线性内存上限（`1`–`64` MiB，默认 `16`） |
| `asset_root` | `string` | 否 | VFS 自动挂载资源目录（通常为 `"assets"`，并自动分配 `<mod_id>/...` 私有前缀） |
| `spritesheets` | `object` | 否 | 声明式 Cocos2d-x `.plist + .png` 精灵图集映射，激活时自动预注册 |
| `settings` | `object` | 否 | 声明式设置项定义（支持 `bool`/`toggle`、`int`/`float`、`string`、`enum`/`choice`、`file`、`title`/`header` 与 `requires_restart`） |
| `priority` | `integer` | 否 | 加载与 VFS 覆盖优先级（`-10000` ~ `10000`，默认 `0`） |
| `enabled` | `boolean` | 否 | 默认启用状态（默认 `true`） |
| `experimental_apis` | `boolean` | 否 | 是否允许调用标记为 `experimental` 的 Lua API（默认 `false`） |
| `permissions` / `capabilities` | `string[]` | 按需 | 申请的受限权限列表（v2+ 推荐用 `permissions`） |
| `depends` / `dependencies` | `array \| object` | 否 | 依赖声明，支持对象 `{"ark.modes": "^1.0.0"}` 或数组 `[{"id": "ark.story", "version": "^1.0.0", "optional": false}]` |
| `incompatibilities` | `array \| object` | 否 | SemVer 互斥声明，与已启用冲突 Mod 同时存在时自动拦截并报错 |
| `required_binding_keys` | `string[]` | v3 | 原生扩展需要的绑定键列表 |

---

## 二、编写一个简单 Lua Mod

### 1. 目录结构

放置到加载器数据目录的 `mods/` 下（例如 `mods/demo.hello_ark/`）：

```text
demo.hello_ark/
├── mod.json
├── main.lua
└── assets/               # 可选：放入 img/、songs/ 等 VFS 覆盖资源
```

### 2. `mod.json`

```json
{
  "manifest_version": 2,
  "id": "demo.hello_ark",
  "name": "Hello Ark",
  "version": "1.0.0",
  "author": "YourName",
  "description": "在场景切换时打印日志，并在打歌界面显示加载器版本。",
  "loader_api": "^1.2.0",
  "type": "VIS",
  "sandbox": false,
  "entry_script": "main.lua",
  "permissions": ["hud_overlay"]
}
```

### 3. `main.lua`

```lua
if ark.settings then
    ark.settings.add_category("general", "基础设置", 10)
    ark.settings.add_toggle("show_badge", "general", "显示版本角标",
        "在打歌界面左上角显示 ArkModLoader 版本号", { "关闭", "开启" }, 1)
end

local badge_label = 0

ark.events.on_scene_enter(function(scene_name, root)
    ark.log("info", "进入场景: " .. tostring(scene_name) .. " (loader " .. ark.get_version() .. ")")

    if scene_name ~= "GameScene" then return end
    if ark.settings and ark.settings.get_option("show_badge") ~= 1 then return end

    local ui_layer = ark.game.get_ui_layer()
    if ui_layer == 0 or not ark.ui.is_valid(ui_layer) then return end

    local ox, oy, _, vh = ark.ui.get_visible_rect()
    badge_label = ark.ui.create_label(ui_layer, "Ark " .. ark.get_version(), 0.34, 50)
    if badge_label ~= 0 then
        ark.ui.set_anchor(badge_label, 0.0, 1.0)
        ark.ui.set_pos(badge_label, ox + 16, oy + vh - 16)
        ark.ui.set_color(badge_label, 210, 225, 255)
    end
end)

ark.events.on_scene_exit(function(scene_name)
    if scene_name == "GameScene" then
        badge_label = 0
    end
end)

ark.log("info", "Hello Ark loaded!")
```

### 4. 热重载、数据事务、解析器扩展与资源监听

- 修改 `main.lua` 后可在游戏内 **Mod 管理器** 中点击对应 Mod 的 **热重载**，加载器会按纯快照依赖计划清理该 Mod 及其受影响依赖链的旧回调与节点，并同步最新声明式设置。
- **曲库事务与高层数据封装**：使用 `require("ark_stdlib.data")`（底层复用 `ark.catalog.{get_revision,hot_update_song,validate_changes,apply_changes,undo_changes,invalidate}`）进行 `open`/`schema`/`query`/`begin_transaction`/`insert`/`update`/`patch`（支持 `data.DELETE` 与 `data.NULL`）/`commit`/`undo`，提交失败自动回滚并保留未知字段。
- **解析器接管与受控对象**：使用 `ark.parser.*`（`observe`/`transform`/`extend`/`replace` 四种模式、统一 IR、`register_field`/`on_field_apply` 与 7 层诊断）、`ark.object.*` 代次句柄与 `require("ark_stdlib.parser_kit")` 的 `define_extension()` + 单次 `dispose()`。
- **授权资源监听、资产来源与主题恢复**：`ark.platform.{watch_store,unwatch_store,poll_store_watches}` 监听本 Mod 授权目录并按 `key` 去重防热重载重复触发；`ark.vfs.{describe_asset,invalidate_scope}` 查询资产来源与按作用域刷新 `FileUtils`/`TextureCache`；`ark.theme.restore(opts?)` 一键还原主题并同步检验/恢复 4K/6K 附加轨道与判定线；`ark.platform.export_file_to_directory()` 呼起系统目录选择器（Android SAF / iOS 文件）导出文件。
- 将 `sdk/lua_meta` 加入 VSCode LuaLS（`sumneko.lua`）的 `Lua.workspace.library` 即可获得 `ark.*` 补全与类型提示。
- 可通过 `pip install .` 离线安装 `arkmodloader-tools` 后在仓库外或只读环境运行 `ark new` / `ark verify` / `ark pack`（用户清单错误返回退出码 `1`，安装资源损坏返回退出码 `3`）。

---

## 三、编写 C++20 原生 Mod (`ark_sdk_cpp`)

如果需要更低开销的回调或直接调用/导出 C-ABI 接口，可以使用 `sdk/cpp/ark_sdk.hpp` 与 `sdk/c_api/*.h`。

### 1. 三个导出入口

原生插件使用隐藏符号可见性编译，仅导出以下三个 C 函数：

```cpp
#include "ark_sdk.hpp"

namespace {
ark::sdk::HostClient g_host;
ark::sdk::ScopedSceneEnterSub g_scene_sub;

const ArkModMetadata kMeta{
    "example.my_native_mod",
    "My Native Mod",
    "1.0.0",
    ARK_CAP_NONE,
    0,
};
} // namespace

ARK_SDK_PLUGIN_EXPORT uint32_t ark_mod_min_api_version() {
    return ARK_API_VERSION_PACKED; // 0x00020000 (C-ABI v2.0)
}

ARK_SDK_PLUGIN_EXPORT bool ark_mod_init(const ArkHostAPI* host,
                                        ArkModContext* ctx,
                                        const ArkModMetadata** out_meta) {
    if (!host || !ctx || !out_meta) return false;
    *out_meta = &kMeta;
    g_host.bind(host, ctx);

    g_scene_sub = g_host.on_scene_enter([](const char* name, ArkSceneHandle) {
        g_host.log(ARK_LOG_INFO, std::string("Entered scene: ") + (name ? name : ""));
    });
    g_host.log(ARK_LOG_INFO, "My Native Mod initialized!");
    return true;
}

ARK_SDK_PLUGIN_EXPORT void ark_mod_shutdown() {
    g_scene_sub.reset();
    g_host.reset();
}
```

### 2. CMake 配置示例

```cmake
cmake_minimum_required(VERSION 3.22)
project(MyNativeMod LANGUAGES CXX)

set(ARK_SDK_ROOT "/path/to/ArkModLoader/sdk" CACHE PATH "Ark SDK root")
add_subdirectory("${ARK_SDK_ROOT}/cpp" ark-sdk-cpp)

add_library(my_native_mod SHARED plugin.cpp)
target_link_libraries(my_native_mod PRIVATE ark_sdk_cpp)
set_target_properties(my_native_mod PROPERTIES CXX_VISIBILITY_PRESET hidden)
if (ANDROID)
    target_link_options(my_native_mod PRIVATE -Wl,-z,max-page-size=16384 -Wl,--exclude-libs,ALL)
endif()
```

::: warning Android API 29+ 原生库加载与 `0400` 私有 DCL
受 Android SELinux 与 Android 14+ Safer DCL 策略限制，不能直接对可写外部目录中的 `.so` 执行 `dlopen`。标准做法是将原生 Mod 的 `.so` 随 APK 打包到 `lib/arm64-v8a/`（可使用 `ark_patcher.py patch --mod-so ...`），并在 `mods/<id>/mod.json` 中填写同名 `.so` 文件名。

自 `2.6.0-alpha` 起，对于通过受信 Ed25519 公钥签名（`allow_native_code == true` 且未被吊销）的 `.amod` 原生扩展，用户亦可在内置 Mod 管理器工具箱通过二次确认显式开启「允许未内置签名原生扩展（高风险）」，由 `PrivateNativeDclStore` 校验 SHA-256 并以只读 `0400` 权限落盘至应用私有 `native_cache/<sha256>.so` 后加载（默认严格关闭）。若需跨双端免重签热重载且追求高性能算力，优先考虑纯解释态 **Wasm Mod**（使用 `ark new --wasm-cpp/--wasm-rust` 与 `ark build`）。
:::

---

## 四、混合 Mod 与依赖解析

- **混合 Mod**：清单同时填写 `"native_entry"` 与 `"entry_script"` 时，会先加载原生入口再加载 Lua 脚本；若 Lua 部分初始化失败，会尝试调用 `shutdown_native_mod` 撤销原生实例。
- **依赖隔离**：`dependencies` 支持声明对宿主扩展或其他 Mod 的依赖；当某 Mod 缺失依赖或版本冲突时，`ModResolver::resolve_partial()` 会跳过该 Mod 及其依赖方，不阻断无关 Mod 的加载。
