# 离线 WebView UI 前端开发 (`ark.webview`)

> 本页同步自 `docs/WEBVIEW_UI_GUIDE.md`（适用于 `3.2.0-beta` 及以上版本）。完整接口定义见 [UI、WebView、图形特效与立绘](/api/lua-ui-graphics#arkwebview) 与 [运行时服务接口表 (`ArkWebViewAPI`)](/api/c-abi-runtime#arkwebviewapi)。

ArkModLoader 内核提供原生离线 **WebView 子系统**（Android `android.webkit.WebView` / iOS `WKWebView`），允许 Mod 作者使用标准 **HTML5 / CSS3 / JavaScript** 编写现代化弹窗、配置面板与自定义/混合场景，同时严格保持**离线零外网沙盒**与官方服零污染隔离。

---

## 1. 架构与安全模型

- **离线零外网（Fail-Closed）**：
  - 仅允许通过受控虚拟协议加载本地资产：
    - iOS：`ark-mod://<mod_id>/<path>`（`WKURLSchemeHandler` + `WKContentRuleList`）
    - Android：`https://ark-mod.invalid/<mod_id>/<path>`（`shouldInterceptRequest` 拦截 + `shouldOverrideUrlLoading` 锁死）
  - 所有外部 `http://`、`https://`、`ws://`、`wss://`、`file://`、`content://`、`intent://`、`javascript:` 请求一律返回 `403` 拦截，无法接触 `*.lowiro.com` 或任意公网地址。
  - 所有响应自动注入严格 CSP：`default-src 'self' 'unsafe-inline' data: blob:; connect-src 'none'; object-src 'none'; frame-src 'none'`。
  - 禁用持久化 Cookie、DOM Storage、缓存目录、文件访问与内容访问（Android 清理缓存，iOS 使用 `nonPersistentDataStore`）。
- **路径与资产隔离**：
  - 每个 WebView 仅可读取**所属 Mod 目录**下的前端资源，自动拦截路径穿越（`..`、URL 编码、符号链接逃逸）与源码/可执行文件（`.lua`、`.so`、`.dylib`、`.dll`、`.wasm`、`.amod` 等）。
  - Mod 私有存储目录只读挂载在 `/_data/<rel_path>`。
  - 若 Mod 同时拥有 `vfs_overlay` 权限并在打开时声明 `allow_vfs_assets = true`，可通过 `/_ark/vfs/<rel_path>` 只读加载 VFS / 游戏包内的媒体白名单资源（`.png` / `.jpg` / `.webp` / `.svg` / `.ogg` / `.wav` / `.ttf` / `.woff2` 等）；双端媒体解析会优先探测热更内容包目录（`cb/active/`），再回落 APK `assets/` 或 iOS App Bundle。
- **轻量 JSON-RPC 桥**：
  - 页面内不会直接暴露 800+ 个 `ark.*` 宿主 API；所有交互均经过 `window.arkWeb` 发送到拥有该 WebView 的 Lua 或原生 Mod 处理器，由 Mod 自身在受权限保护的上下文中执行业务逻辑。
- **游玩与崩溃保护**：
  - 进入打歌场景（`GameScene`）时自动暂停隐藏（若配置 `close_on_gameplay = true` 则直接关闭），且打歌期间禁止第三方 Mod 新开 WebView，避免 120Hz 掉帧。
  - 安全模式下仅允许受保护内置管理器使用 WebView。
  - Android `onRenderProcessGone` 与 iOS `webViewWebContentProcessDidTerminate:` 自动销毁异常视图并回调 `on_close(reason)`，避免拖垮主游戏进程。
  - 宿主不支持或未绑定 WebView 后端时，`ark.webview.is_available()` 返回 `false`，Mod 可优雅回退到 CocosUI。

---

## 2. 声明权限 (`mod.json`)

使用 `ark.webview.open` / `ark.webview.open_scene` / `ark.webview.open_settings` 需在 `mod.json` 中声明 `platform_ui` 权限（如需访问 `/_ark/vfs/` 媒体路由，再追加 `vfs_overlay`）：

```json
{
  "manifest_version": 2,
  "id": "demo.my_web_mod",
  "name": "我的前端 UI Mod",
  "version": "1.0.0",
  "loader_api": "^1.2.0",
  "type": "VIS",
  "sandbox": false,
  "entry_script": "main.lua",
  "permissions": ["platform_ui"]
}
```

---

## 3. Lua API 速查 (`ark.webview.*`)

| 函数 | 说明 |
| :--- | :--- |
| `ark.webview.is_available()` | 返回当前运行环境是否已绑定系统原生 WebView 后端（`boolean`） |
| `ark.webview.status()` | 返回 `{ backend_available, in_gameplay, safe_mode, active_count, max_concurrent }` |
| `ark.webview.open(opts)` | 打开 WebView（`modal` / `fullscreen` / `panel`），成功返回 `handle`，失败返回 `nil, err` |
| `ark.webview.open_scene(opts)` | 打开独占或透明混合场景（`scene` / `hybrid_scene`），成功返回 `handle, scene_root` |
| `ark.webview.open_settings(mod_id?, title?, opts?)` | 打开内置离线 WebView 设置渲染器（支持全部 8 种控件、子菜单、搜索与文件选择） |
| `ark.webview.close(handle, reason?)` | 关闭指定 WebView（同时自动退栈关联的自定义 Cocos 场景） |
| `ark.webview.post_message(handle, event, payload?)` | 向页面推送事件（触发 `window.arkWeb.on(event, fn)`） |
| `ark.webview.set_visible(handle, visible)` | 切换显隐 |
| `ark.webview.reload(handle)` | 重新加载当前页面 |
| `ark.webview.is_open(handle)` | 查询句柄是否仍打开 |

### `open(opts)` 常用选项

```lua
local handle, err = ark.webview.open({
    entry = "ui/index.html",      -- Mod 目录内相对路径（也可使用 html = "..." 内联模板）
    title = "自定义面板",
    mode = "modal",               -- "modal" | "fullscreen" | "panel" | "scene" | "hybrid_scene"
    width_ratio = 0.86,           -- 仅 modal / panel 生效 (0.20 ~ 1.0)
    height_ratio = 0.82,
    transparent = false,          -- hybrid_scene 默认为 true
    backdrop_dismiss = true,      -- modal 点击遮罩关闭
    close_on_back = false,        -- false 时返回键触发 JS 事件 "ark:back"
    close_on_gameplay = true,     -- 进入打歌界面时直接关闭（否则自动暂停隐藏）
    allow_vfs_assets = false,     -- 需同时拥有 vfs_overlay 权限以启用 /_ark/vfs/ 媒体路由
    initial_data = { theme = 0 }, -- 注入为 window.arkWeb.initialData
    on_ready = function(h) end,
    on_message = function(event, payload, h) end,
    on_invoke = function(method, payload, reply, h)
        if method == "ping" then return { pong = true } end
    end,
    on_close = function(reason, h) end,
})
```

---

## 4. 前端 JS Bridge (`window.arkWeb`)

内核会在文档加载阶段自动注入不可篡改的 `window.arkWeb` 对象，并设置安全区 CSS 变量 `--ark-safe-top`、`--ark-safe-bottom`、`--ark-safe-left`、`--ark-safe-right`：

```javascript
const init = window.arkWeb.initialData;
const insets = window.arkWeb.safeArea; // { top, bottom, left, right }

// 请求-响应 RPC（Promise）
const res = await window.arkWeb.invoke('save_greeting', { text: 'Hello!' });

// 单向通知 Lua（触发 on_message）
window.arkWeb.emit('ping', { ts: Date.now() });

// 监听 Lua / 宿主推送事件（包含返回键 "ark:back"、首帧显示完成 "ark:revealed"）
const off = window.arkWeb.on('pong', (payload) => {
  console.log('received:', payload);
});

window.arkWeb.ready();
window.arkWeb.close('user_close');
```

---

## 5. 原生 C-ABI (`ark:webview` v1.0)

C11 / C++20 原生 Mod 可通过 `ModBus` 导入 `ARK_WEBVIEW_API_MOD_ID`（`"ark.webview"`） / `ARK_WEBVIEW_API_NAME`（`"ark:webview"`）v1.0 表（详见 [运行时服务接口表](/api/c-abi-runtime#arkwebviewapi)），支持 `get_status`、`open`、`close`、`post_message`、`reply`、`set_visible`、`reload`、`is_open`、`close_all_for_mod`、`mount_virtual_file` 与 `unregister_mod`。

---

## 6. 桌面浏览器预览与真机热同步

### 桌面浏览器本地预览（无需打包手机）

```bash
# 预览 WebView 基础示例
python tools/ark_cli.py preview-web examples/ark.webview_demo --entry ui/index.html --port 8765 --open

# 预览星曜曲库 (Chart Studio v1.3.0) 现代音游前端
python tools/ark_cli.py preview-web examples/ark.chart_studio --entry web/index.html --port 8765 --open
```

- 仅监听 `127.0.0.1`，复用与真机一致的严格离线 CSP（`connect-src 'none'`）与扩展名禁令，在桌面阶段即可提前发现意外的外网请求。
- 自动注入桌面 Mock `window.arkWeb`（支持读取 Mod 根目录 `preview.mocks.json` 作为默认 RPC 模拟返回值，并在右下角提供日志/返回键模拟工具条）。

### 真机文件监听热同步

```bash
python tools/ark_cli.py dev --watch examples/ark.chart_studio --token <PAIRING_TOKEN>
```

`ark dev --watch` 现已同步监听 `.html`、`.htm`、`.css`、`.js`、`.mjs`、`.json`、`.svg`、`.jpg`/`.png` 与 `.lua`/`.plist`/`.wasm` 文件，保存后自动推送到设备并通过热重载/调用 `ark.webview.reload(h)` 生效。

---

## 7. 参考示例与内置集成

- **完整示例 Mod**：`examples/ark.webview_demo/` 与 `examples/ark.chart_studio/`（详见 [示例 Mod 说明](/guide/examples)）。
- **内置设置渲染器**：`SettingsUiInjector` 默认保持原生 CocosUI 配置页以兼容旧主题与轻量运行，并可通过 `ark.webview.open_settings()` 或工具箱随时切换至离线 WebView 设置渲染器（支持全部 8 类控件与实时保存）。
- **内置 Mod 管理器**：`mods_builtin/ark.mod_manager` 默认使用经典 CocosUI，同时内置与原生 `Dialog.csb` 风格一致的现代 WebView 前端（`web/index.html`），可在工具箱顶部一键在 CocosUI 与 WebView 之间自由切换。
