#!/usr/bin/env python3
"""Sync detailed ArkModLoader Wiki API pages from single-source SDK IDL (`sdk/idl/*.yaml`).

Generates VitePress-safe Chinese/bilingual API documentation pages under `wiki/api/`:
  - 7 grouped Lua 5.4 SDK reference pages (all IDL namespaces and functions)
  - 3 grouped C-ABI v2.2 reference pages (all IDL tables and methods)
  - 1 unified domain event catalog page (all 23 IDL events)

Usage:
  python wiki/scripts/sync_api_docs.py
"""

from __future__ import annotations

import pathlib
import sys
from typing import Any, Dict, List, Optional, Tuple

WIKI_DIR = pathlib.Path(__file__).resolve().parent.parent
REPO_ROOT = WIKI_DIR.parent
TOOLS_DIR = REPO_ROOT / "tools"
IDL_DIR = REPO_ROOT / "sdk" / "idl"
OUT_API_DIR = WIKI_DIR / "api"

if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import mini_yaml  # noqa: E402
from sdk_idl import c_api_table_metadata  # noqa: E402

CAP_SHORT_NAMES: Dict[str, str] = {
    "ARK_CAP_NONE": "-",
    "ARK_CAP_VFS_OVERLAY": "`vfs_overlay`",
    "ARK_CAP_HUD_OVERLAY": "`hud_overlay`",
    "ARK_CAP_CUSTOM_CHART": "`custom_chart`",
    "ARK_CAP_TIMELINE_CONTROL": "`timeline_control`",
    "ARK_CAP_ANOMALY_VISUAL": "`anomaly_visual`",
    "ARK_CAP_STORY_SCRIPT": "`story_script`",
    "ARK_CAP_LOCAL_IPC": "`local_ipc`",
    "ARK_CAP_AUDIO_CONTROL": "`audio_control`",
    "ARK_CAP_SONG_SELECT": "`song_select`",
    "ARK_CAP_NET_OBSERVE": "`net_observe`",
    "ARK_CAP_NET_ROUTE": "`net_route`",
    "ARK_CAP_NATIVE_HOOK": "`native_hook`",
    "ARK_CAP_PLATFORM_UI": "`platform_ui`",
    "ARK_CAP_FILE_IMPORT": "`file_import`",
    "ARK_CAP_COMMUNITY_SERVER": "`community_server`",
    "ARK_CAP_ENGINE_REFLECT": "`engine_reflect`",
}

# Supplementary signature & Chinese description fallbacks for IDL entries without inline signature/doc
CURATED_LUA_FALLBACKS: Dict[str, Tuple[str, str]] = {
    "ark.events.on_gl_ready": ("(cb: fun()) -> integer", "Cocos2d-x OpenGL / AppDelegate 就绪时触发一次"),
    "ark.events.on_scene_init": ("(cb: fun(scene_name: string, root: integer)) -> integer", "场景完成 init() 初始化后触发"),
    "ark.events.on_scene_enter": ("(cb: fun(scene_name: string, root: integer)) -> integer", "场景进入 onEnter() 时触发"),
    "ark.events.on_scene_exit": ("(cb: fun(scene_name: string, root: integer)) -> integer", "场景退出 onExit() 时触发"),
    "ark.events.on_frame": ("(cb: fun(dt: number, run: table)) -> integer", "每帧更新回调（60–120fps，运行于 main_gl 线程）"),
    "ark.events.on_note_judged": ("(cb: fun(event: table, stats: table)) -> integer", "音符判定结算回调，包含精确 delta_ms、judge_type 与实时遥测 stats"),
    "ark.registry.register": ("(kind: string, local_name: string, spec: table) -> string?, string?", "向类型注册表注册 <mod_id>:<local_name> 描述符"),
    "ark.registry.unregister": ("(kind: string, id: string) -> boolean", "注销当前 Mod 拥有的描述符"),
    "ark.registry.get": ("(kind: string, id: string) -> table?", "按完整 ID 获取已注册描述符"),
    "ark.registry.describe": ("(kind: string, id: string) -> table?", "返回描述符的完整元数据与能力说明"),
    "ark.registry.has": ("(kind: string, id: string) -> boolean", "检查指定类型与 ID 是否存在"),
    "ark.registry.list": ("(kind: string) -> table[]", "列出某分类下全部已注册描述符"),
    "ark.registry.kinds": ("() -> string[]", "列出注册表中全部描述符分类名称"),
    "ark.hooks.list_points": ("() -> table[]", "列出宿主开放的所有扩展 Hook 点"),
    "ark.hooks.describe": ("(point_id: string) -> table?", "查询指定 Hook 点的上下文、返回类型与能力要求"),
    "ark.hooks.active_claim": ("(point_id: string) -> table?", "查询指定 Hook 点当前生效的独占替换声明"),
    "ark.hooks.observe": ("(point_id: string, cb: fun(ctx: table), priority?: integer) -> integer?", "注册只读观察者（Observe）回调"),
    "ark.hooks.modify": ("(point_id: string, cb: fun(ctx: table, val: any): any, priority?: integer) -> integer?", "注册确定性串联修改器（Modify）回调"),
    "ark.hooks.claim_replace": ("(point_id: string, cb: fun(ctx: table): any, priority?: integer) -> integer?", "申请独占替换（Replace）声明，释放或失效时自动回退"),
    "ark.hooks.release": ("(handle: integer) -> boolean", "释放已注册的 observe / modify / replace 句柄"),
    "ark.hooks.dispatch_observers": ("(point_id: string, ctx?: table) -> integer", "触发指定 Hook 点的全部观察者"),
    "ark.hooks.run_modifiers": ("(point_id: string, ctx: table, initial: any) -> any", "依次执行指定 Hook 点的全部修改器"),
    "ark.hooks.invoke_replacement": ("(point_id: string, ctx?: table) -> boolean, any", "调用当前生效的独占替换实现"),
    "ark.json.decode": ("(json_text: string) -> any?, string?", "安全解析受限深度的 JSON 字符串（null 映射为 ark.json.null）"),
    "ark.json.encode": ("(value: any) -> string?, string?", "将 Lua 值序列化为 JSON 字符串（自动检测循环引用）"),
    "ark.charts.register": ("(spec: table) -> boolean, string?", "在离线沙箱下注册自制曲并自动受保护不上传官方服"),
    "ark.vfs.mount_file": ("(virtual_path: string, host_path: string, priority?: integer) -> boolean", "按优先级挂载单个虚拟文件路径覆写"),
    "ark.vfs.mount_dir": ("(virtual_prefix: string, host_dir: string, priority?: integer) -> boolean", "按优先级挂载虚拟目录前缀覆写"),
    "ark.vfs.resolve_host_path": ("(virtual_path: string) -> string?", "依次通过 VFS 与宿主搜索路径解析逻辑资源对应的本地真实文件路径"),
    "ark.webview.is_available": ("() -> boolean", "检查当前宿主是否绑定了可用的离线 WebView 后端（Android/iOS）"),
    "ark.webview.open": ("(opts: table) -> integer?, string?", "打开离线沙箱 WebView 弹窗、面板或全屏页面并建立 JSON-RPC 双向桥"),
    "ark.webview.open_scene": ("(opts: table) -> integer?, integer?, string?", "创建独立/混合自定义 Cocos 场景并对称绑定 WebView 界面"),
    "ark.webview.open_settings": ("(mod_id?: string, title?: string, opts?: table) -> integer?, string?", "使用离线 WebView 渲染指定 Mod 的声明式设置页"),
    "ark.webview.close": ("(handle: integer, reason?: string) -> boolean", "关闭指定 WebView 实例并清理其虚拟挂载与回调"),
    "ark.webview.post_message": ("(handle: integer, event: string, payload?: any) -> boolean", "向 WebView 前端派发单向事件消息（window.arkWeb.on 监听）"),
    "ark.webview.set_visible": ("(handle: integer, visible: boolean) -> boolean", "动态显示或隐藏已打开的 WebView 视图"),
    "ark.webview.reload": ("(handle: integer) -> boolean", "重新加载当前 WebView 入口文档（支持开发期前端热刷新）"),
    "ark.webview.mount_virtual_file": ("(handle: integer, rel_path: string, content: string, mime?: string) -> boolean", "为指定 WebView 挂载内存只读虚拟文件（优先级高于磁盘文件）"),
    "ark.webview.is_open": ("(handle: integer) -> boolean", "查询指定 WebView 句柄是否仍处于打开状态"),
    "ark.webview.list_open": ("() -> table[]", "列出当前 Mod 已打开的全部 WebView 实例摘要"),
    "ark.webview.close_all": ("(reason?: string) -> integer", "批量关闭当前 Mod 打开的全部 WebView 实例"),
}

LUA_PAGE_GROUPS: List[Dict[str, Any]] = [
    {
        "file": "lua-core-events.md",
        "title": "Lua SDK：核心、事件与场景",
        "intro": "涵盖运行时基础信息（版本号、Build-ID、沙箱状态）、生命周期与帧事件订阅、场景对象与句柄管理、注册表自省、Hook 仲裁、跨 Mod 通信以及安全 JSON 编解码。",
        "namespaces": ["", "events", "scenes", "registry", "hooks", "dispatch", "reflect", "json", "wasm"],
        "example": """```lua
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
```""",
    },
    {
        "file": "lua-gameplay.md",
        "title": "Lua SDK：玩法、时间轴与输入",
        "intro": "涵盖打歌实时遥测与时间轴控制（`ark.game`）、程序化启动游玩（`ark.play`）、独立结算场景（`ark.results`）、多点触控手势与动态判定区（`ark.input_pipeline`）以及 SpecialScene 异常演出钩子（`ark.anomaly`）。",
        "namespaces": ["game", "play", "results", "input_pipeline", "anomaly"],
        "example": """```lua
-- 监听逐音符实时判定与毫秒误差
ark.events.on_note_judged(function(ev, stats)
    ark.log("debug", string.format(
        "judge=%d delta=%.2fms combo=%d UR=%.2f",
        ev.judge_type, ev.delta_ms, stats.current_combo, stats.unstable_rate
    ))
end)

-- 离线模式下设置 0.8x 倍速并保持视觉流速不变
if ark.get_sandbox_mode() == "offline" and ark.game.timeline_ready() then
    ark.game.set_clock_rate(0.8)
    ark.game.set_preserve_scroll_speed(true)
end
```""",
    },
    {
        "file": "lua-charts-notes.md",
        "title": "Lua SDK：曲库、谱面、解析器扩展与自定义音符",
        "intro": "涵盖曲库/曲包查询与热注册（`ark.catalog`）、自制曲注册（`ark.charts`）、AFF 谱面 AST 解析与序列化（`ark.aff`）、通用解析器接管与统一 IR（`ark.parser`）、受控对象生命周期（`ark.object`）、4 阶段谱面编译钩子（`ark.chart_pipeline`）、自定义音符管线（`ark.notes`）、选曲视图控制（`ark.song_select`）及自制曲解锁规则（`ark.unlocks`）。",
        "namespaces": ["catalog", "charts", "aff", "parser", "object", "chart_pipeline", "notes", "song_select", "unlocks"],
        "example": """```lua
-- 解析并检查 AFF 谱面 AST
local doc = ark.aff.parse("AudioOffset:0\\n-\\ntiming(0,180.00,4.00);\\n(1000,1);\\n")
if doc then
    local serialized = ark.aff.serialize(doc)
    ark.log("info", "AFF serialized bytes: " .. tostring(#serialized))
end

-- 查询曲库曲目列表
local songs = ark.catalog.list_songs()
ark.log("info", "Loaded songs: " .. tostring(songs and #songs or 0))
```""",
    },
    {
        "file": "lua-ui-graphics.md",
        "title": "Lua SDK：UI、WebView、图形特效与立绘",
        "intro": "涵盖托管式 Cocos2d-x 节点与矢量 DrawNode（`ark.ui`）、离线原生 WebView 前端界面与双向 JSON-RPC（`ark.webview`）、`.csb` 拦截补丁（`ark.ui.csb`）、全场景树检查与改造（`ark.ui.tree`）、动态 GLSL 着色器与 3D 精灵四边形（`ark.gfx`）、帧驱动 Tween 动画（`ark.fx`）、动态立绘与 Sprite3D（`ark.live_art`）、多 Mod 主题（`ark.theme`）与 `.mo` 本地化（`ark.i18n`）。",
        "namespaces": ["ui", "webview", "ui.csb", "ui.tree", "gfx", "fx", "live_art", "theme", "i18n"],
        "example": """```lua
-- 在打歌 UILayer 上绘制自适应屏幕分辨率的矢量覆盖层
ark.events.on_scene_enter(function(scene_name)
    if scene_name ~= "GameScene" then return end
    local ui = ark.game.get_ui_layer()
    if ui == 0 or not ark.ui.is_valid(ui) then return end
    local ox, oy, vw, vh = ark.ui.get_visible_rect()
    local dn = ark.ui.create_draw_node(ui, 30)
    ark.ui.draw_solid_rect(dn, ox + vw * 0.5 - 100, oy + 40, 200, 12, 20, 24, 42, 200)
end)
```""",
    },
    {
        "file": "lua-audio-storage.md",
        "title": "Lua SDK：音频、VFS 与存储设置",
        "intro": "涵盖 FMOD BGM/SFX 播放与音效路径解析器（`ark.audio`）、虚拟文件系统挂载与解析（`ark.vfs`）、每 Mod 沙箱键值与文件存储（`ark.storage`）、统一 Mod/原生配置系统（`ark.settings`，默认当前 Mod 作用域，支持可选 `mod_id` 及 `\"@native\"` 原生设置页）、离线成绩历史（`ark.history`）及离线玩家档案（`ark.profile`）。",
        "namespaces": ["audio", "vfs", "storage", "settings", "history", "profile"],
        "example": """```lua
-- 统一 ark.settings 注册当前 Mod 私有 2 级配置项（自动出现在 Mod Manager「配置」界面）
ark.settings.add_category("general", "常规选项", 10)
ark.settings.add_slider("alpha", "general", "不透明度", "调整 HUD 透明度", 0.2, 1.0, 0.8)

-- 注册 FMOD 特殊天键音效解析器
ark.audio.add_sfx_resolver(function(raw_path)
    local vpath = raw_path:gsub("^file:///android_asset/", "")
    return ark.vfs.resolve_host_path(vpath)
end, 50)
```""",
    },
    {
        "file": "lua-extensions.md",
        "title": "Lua SDK：剧情、世界、搭档、段位与回放",
        "intro": "由 5 个独立第一方 C-ABI 扩展通过 `ark:lua_bridge` 暴露的高级内容域：自定义剧情路线与 VN 命令钩子（`ark.story`）、离线自定义 World 章节与地图（`ark.world`）、自定义搭档与多态技能（`ark.partners`）、自定义段位与可组合修饰符（`ark.modes`）、自动回放录制与 Ghost 竞速（`ark.replay`）。",
        "namespaces": ["story", "world", "partners", "modes", "replay"],
        "example": """```lua
-- 注册离线自定义段位（需 ark.modes 扩展处于激活状态）
if ark.modes and ark.get_sandbox_mode() == "offline" then
    ark.modes.register_course({
        id = "demo:dan_1",
        title = "Custom Trial I",
        songs = { { song_id = "sayonarahatsukoi", difficulty = 2 } }
    })
end
```""",
    },
    {
        "file": "lua-system-net.md",
        "title": "Lua SDK：平台、网络、更新诊断、IPC 与管理器",
        "intro": "涵盖 Android/iOS 原生弹窗/多字段表单/SAF 文件选择与安全 ZIP（`ark.platform`）、沙箱 HTTP/流式下载/社区服路由与官方服实时检测（`ark.net`）、可选第一方诊断日志与崩溃上报（`ark.diagnostics`）、可选第一方 Ed25519 签名社区自更新（`ark.updater`）、回环 JSON-RPC 2.0 IPC 调试服务（`ark.ipc`）以及内置 Mod 管理器控制与崩溃诊断接口（`ark.manager`）。",
        "namespaces": ["platform", "net", "diagnostics", "updater", "ipc", "manager"],
        "example": """```lua
-- 检测当前连接的服务器类型（official / community / offline）
local srv = ark.net.server_info()
ark.log("info", "Server mode=" .. tostring(srv.mode) .. " official=" .. tostring(srv.is_official))

-- 弹出原生多字段配置表单
ark.platform.show_form("连接社区服", {
    { key = "url", label = "服务器地址", kind = "text", default_value = "https://example.org" },
    { key = "remember", label = "记住配置", kind = "toggle", default_value = "1" }
}, function(ok, values)
    if ok and values then
        ark.log("info", "Submitted URL: " .. tostring(values.url))
    end
end)
```""",
    },
]

C_ABI_PAGE_GROUPS: List[Dict[str, Any]] = [
    {
        "file": "c-abi-host.md",
        "title": "C-ABI v2.2：宿主内核接口表 (12 表)",
        "intro": "ArkModLoader 核心层导出的 12 张接口表：包含 18 个引导方法的 `ArkHostAPI`，以及通过 ModBus 按需获取的 Shadow VTable（v1.2，含 `canonical_vtable_of` 与类型化 Around 回调）、同步 Dispatch、Event v2、VFS、生命周期（v1.1 含场景初始化事件）、原生挂钩、绑定档案、只读绑定与桥接元数据、原生-Lua 桥接、宿主统一 JSON 解析器（`ark:json`）与字符串能力表。",
        "domains": [
            "core",
            "host_vfs",
            "host_lifecycle",
            "host_hook",
            "host_binding",
            "host_binding_meta",
            "host_lua_bridge",
            "host_json",
            "capabilities",
        ],
    },
    {
        "file": "c-abi-runtime.md",
        "title": "C-ABI v2.2：运行时服务接口表 (12 表)",
        "intro": "ArkModLoader 模块化运行时宿主通过 ModBus 导出的 12 张领域服务接口表，涵盖玩法遥测、3D 几何、谱面管线、曲库、输入管线、UI 树、图形媒体、平台桥接、离线 WebView UI（`ArkWebViewAPI`）、本地化/主题、综合运行时服务与沙箱网络。",
        "domains": [
            "gameplay",
            "geometry",
            "chart_pipeline",
            "live_catalog",
            "input_pipeline",
            "ui_tree",
            "graphics_media",
            "platform_bridge",
            "webview",
            "i18n_theme",
            "runtime_services",
            "net",
        ],
    },
    {
        "file": "c-abi-extensions.md",
        "title": "C-ABI v2.2：第一方扩展接口表 (7 表)",
        "intro": "8 个独立第一方扩展中对外通过 ModBus 导出 C-ABI 服务的 7 张接口表（动态立绘、搭档技能、剧情/VN、段位修饰符、回放与 Ghost，以及可选运维网络组的诊断上报与社区自更新），第三方原生 Mod 可直接导入复用。",
        "domains": [
            "live_art",
            "partners",
            "story_vn",
            "modes",
            "replay",
            "diagnostics",
            "updater",
        ],
    },
]


def esc_cell(text: Optional[str]) -> str:
    """Escape text for Markdown table cells and Vue SFC template safety."""
    if not text:
        return "-"
    s = str(text).replace("\r\n", " ").replace("\n", " ").strip()
    s = s.replace("|", "\\|")
    # Escape raw angle brackets / braces outside backticks so VitePress Vue compiler never parses them as HTML/mustache
    s = s.replace("<", "&lt;").replace(">", "&gt;")
    s = s.replace("{", "&#123;").replace("}", "&#125;")
    return s


def esc_code_inline(text: Optional[str]) -> str:
    """Wrap signature/identifier in inline code safely inside a Markdown table cell."""
    if not text:
        return "-"
    s = str(text).replace("\r\n", " ").replace("\n", " ").strip()
    s = s.replace("|", "\\|")
    if "`" in s:
        return f"`` {s} ``"
    return f"`{s}`"


def stability_badge(stability: str) -> str:
    st = (stability or "stable").lower()
    cls = {
        "stable": "ark-badge-stable",
        "experimental": "ark-badge-experimental",
        "deprecated": "ark-badge-deprecated",
    }.get(st, "ark-badge-stable")
    return f'<span class="ark-badge {cls}">{st}</span>'


def tier_badge(tier: str) -> str:
    t = (tier or "standard").lower()
    if t == "offline":
        return '<span class="ark-badge ark-badge-offline">offline</span>'
    if t == "privileged":
        return '<span class="ark-badge ark-badge-privileged">privileged</span>'
    return "`standard`"


def load_all_idl() -> Tuple[Dict[str, Any], Dict[str, Dict[str, Any]]]:
    manifest = mini_yaml.load_yaml((IDL_DIR / "manifest.yaml").read_text(encoding="utf-8"))
    domains: Dict[str, Dict[str, Any]] = {}
    for filename in manifest.get("modules") or []:
        doc = mini_yaml.load_yaml((IDL_DIR / filename).read_text(encoding="utf-8"))
        domains[str(doc["domain"])] = doc
    return manifest, domains


def collect_lua_namespaces(domains: Dict[str, Dict[str, Any]]) -> Dict[str, Dict[str, Any]]:
    ns_map: Dict[str, Dict[str, Any]] = {}
    for dom_name, dom in domains.items():
        # Build reverse map from lua_equiv -> "Table.method"
        lua_to_c: Dict[str, str] = {}
        c_api = dom.get("c_api") or {}
        for decl in c_api.get("declarations") or []:
            if decl.get("kind") == "api_table":
                tname = decl["name"]
                for m in decl.get("methods") or []:
                    if m.get("lua_equiv"):
                        lua_to_c[str(m["lua_equiv"])] = f"{tname}.{m['name']}"
        for ns in (dom.get("lua") or {}).get("namespaces") or []:
            path = str(ns.get("path") or "")
            entry = ns_map.setdefault(
                path,
                {
                    "path": path,
                    "full_name": "ark" if not path else f"ark.{path}",
                    "since": str(ns.get("since") or "0.1"),
                    "doc": str(ns.get("doc") or ""),
                    "domain": dom_name,
                    "functions": [],
                },
            )
            if not entry["doc"] and ns.get("doc"):
                entry["doc"] = str(ns["doc"])
            for fn in ns.get("functions") or []:
                full_fn = f"{entry['full_name']}.{fn['name']}"
                c_equiv = fn.get("c_equiv") or lua_to_c.get(full_fn)
                fb_sig, fb_doc = CURATED_LUA_FALLBACKS.get(full_fn, ("", ""))
                raw_sig = str(fn.get("signature") or "").strip()
                raw_doc = str(fn.get("doc") or "").strip()
                entry["functions"].append(
                    {
                        "name": str(fn["name"]),
                        "full_name": full_fn,
                        "signature": raw_sig or fb_sig or "(...)",
                        "doc": raw_doc or fb_doc,
                        "stability": str(fn.get("stability") or ns.get("stability") or "stable"),
                        "tier": str(fn.get("tier") or "standard"),
                        "capability": str(fn.get("capability") or "ARK_CAP_NONE"),
                        "thread": str(fn.get("thread") or "any"),
                        "since": str(fn.get("since") or entry["since"]),
                        "c_equiv": str(c_equiv) if c_equiv else "",
                    }
                )
    # Cross-domain lua_equiv scan (e.g., host_vfs -> ark.vfs.*)
    global_lua_to_c: Dict[str, str] = {}
    for dom in domains.values():
        c_api = dom.get("c_api") or {}
        for decl in c_api.get("declarations") or []:
            if decl.get("kind") == "api_table":
                tname = decl["name"]
                for m in decl.get("methods") or []:
                    if m.get("lua_equiv"):
                        global_lua_to_c[str(m["lua_equiv"])] = f"{tname}.{m['name']}"
    for entry in ns_map.values():
        for fn in entry["functions"]:
            if not fn["c_equiv"] and fn["full_name"] in global_lua_to_c:
                fn["c_equiv"] = global_lua_to_c[fn["full_name"]]
    return ns_map


def render_lua_page(group: Dict[str, Any], ns_map: Dict[str, Dict[str, Any]]) -> str:
    total_fns = sum(len(ns_map[p]["functions"]) for p in group["namespaces"] if p in ns_map)
    lines: List[str] = [
        f"# {group['title']}",
        "",
        f"> 本文档由 `wiki/scripts/sync_api_docs.py` 从 `sdk/idl/*.yaml` 同步生成（当前版本为内部测试版，接口细节仍可能调整）。本页包含 **{len(group['namespaces'])} 个命名空间 / {total_fns} 个 Lua 函数**。",
        "",
        group["intro"],
        "",
        "## 本页命名空间速览",
        "",
        "| 命名空间 | 函数数 | 引入版本 | 功能简介 |",
        "| :--- | :---: | :---: | :--- |",
    ]
    for p in group["namespaces"]:
        ns = ns_map.get(p)
        if not ns:
            continue
        anchor = ns["full_name"].replace(".", "")
        lines.append(
            f"| [`{ns['full_name']}`](#{anchor}) | {len(ns['functions'])} | `{ns['since']}` | {esc_cell(ns['doc'])} |"
        )

    lines.extend(["", "## 常用代码示例", "", group["example"], ""])

    for p in group["namespaces"]:
        ns = ns_map.get(p)
        if not ns:
            continue
        lines.extend(
            [
                "---",
                "",
                f"## `{ns['full_name']}`",
                "",
                f"{esc_cell(ns['doc'])} *（引入版本：`{ns['since']}`，所属契约域：`{ns['domain']}`，共 {len(ns['functions'])} 个函数）*",
                "",
                "| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |",
                "| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |",
            ]
        )
        for fn in ns["functions"]:
            cap = CAP_SHORT_NAMES.get(fn["capability"], f"`{fn['capability']}`")
            c_eq = f"`{fn['c_equiv']}`" if fn["c_equiv"] else "-"
            lines.append(
                f"| `{fn['full_name']}` "
                f"| {esc_code_inline(fn['signature'])} "
                f"| {stability_badge(fn['stability'])} "
                f"| {tier_badge(fn['tier'])} "
                f"| {cap} "
                f"| `{fn['thread']}` "
                f"| {c_eq} "
                f"| {esc_cell(fn['doc'])} |"
            )
        lines.append("")

    return "\n".join(lines) + "\n"


def render_c_abi_page(group: Dict[str, Any], domains: Dict[str, Dict[str, Any]]) -> str:
    # Gather stats
    table_rows: List[str] = []
    total_methods = 0
    for dname in group["domains"]:
        dom = domains.get(dname)
        if not dom or not dom.get("c_api"):
            continue
        c_api = dom["c_api"]
        header = str(c_api.get("header") or "")
        for decl in c_api.get("declarations") or []:
            if decl.get("kind") == "api_table":
                mod_id, api_name, version = c_api_table_metadata(c_api, decl)
                bus_id = f"`{mod_id}:{api_name}`" if api_name is not None else "core (`ark_get_host_api`)"
                tname = str(decl["name"])
                mcount = len(decl.get("methods") or [])
                total_methods += mcount
                anchor = tname.lower()
                table_rows.append(
                    f"| [`{tname}`](#{anchor}) | `{header}` | {bus_id} | `{version}` | {mcount} |"
                )

    lines: List[str] = [
        f"# {group['title']}",
        "",
        f"> 本文档由 `wiki/scripts/sync_api_docs.py` 从 `sdk/idl/*.yaml` 同步生成（当前版本为内部测试版，部分接口仍在完善中）。本页包含 **{len(table_rows)} 张接口表 / {total_methods} 个 C 方法**。",
        "",
        group["intro"],
        "",
        "## 接口表索引",
        "",
        "| 接口表 | 头文件 (`sdk/c_api/`) | ModBus ID | 版本 | 方法数 |",
        "| :--- | :--- | :--- | :---: | :---: |",
        *table_rows,
        "",
    ]

    for dname in group["domains"]:
        dom = domains.get(dname)
        if not dom or not dom.get("c_api"):
            continue
        c_api = dom["c_api"]
        header = str(c_api.get("header") or "")
        decls = c_api.get("declarations") or []

        tables = [d for d in decls if d.get("kind") == "api_table"]
        structs = [d for d in decls if d.get("kind") == "struct"]
        enums = [d for d in decls if d.get("kind") == "enum"]
        macros = [d for d in decls if d.get("kind") == "macro"]
        callbacks = [d for d in decls if d.get("kind") in ("fn_typedef", "callback", "typedef")]

        for tbl in tables:
            mod_id, api_name, version = c_api_table_metadata(c_api, tbl)
            tname = str(tbl["name"])
            lines.extend(
                [
                    "---",
                    "",
                    f"## `{tname}`",
                    "",
                    f"- **头文件**：`sdk/c_api/{header}`",
                    f"- **版本**：`v{version}`",
                    f"- **说明**：{esc_cell(dom.get('summary') or '')}",
                ]
            )
            if api_name is None:
                lines.append("- **获取方式**：`ark_mod_init(const ArkHostAPI* host, ...)` 入参，或导出符号 `ark_get_host_api()`")
            else:
                lines.append(
                    f"- **ModBus 发现**：`host->import_mod_api(\"{mod_id}\", \"{api_name}\", min_ver, &exp)`"
                )
            lines.append("")

            if tbl.get("doc"):
                lines.extend([str(tbl["doc"]).strip(), ""])
            methods = tbl.get("methods") or []
            lines.extend(
                [
                    f"### 方法列表（{len(methods)} 项）",
                    "",
                    "| 方法名 | 返回类型 | 参数列表 | 对应 Lua API |",
                    "| :--- | :--- | :--- | :--- |",
                ]
            )
            for m in methods:
                ret = str(m.get("return_type") or "void")
                params = str(m.get("params") or "void")
                lua_eq = f"`{m['lua_equiv']}`" if m.get("lua_equiv") else "-"
                lines.append(
                    f"| `{m['name']}` | {esc_code_inline(ret)} | {esc_code_inline(params)} | {lua_eq} |"
                )
            lines.append("")

        if enums:
            lines.extend([f"### `{header}` 枚举定义（{len(enums)} 项）", ""])
            for en in enums:
                lines.append(f"#### `enum {en['name']}`")
                lines.append("")
                lines.append("```c")
                lines.append(f"typedef enum {en['name']} {{")
                for ev in en.get("values") or []:
                    val = f" = {ev['value']}" if ev.get("value") is not None else ""
                    lines.append(f"    {ev['name']}{val},")
                lines.append(f"}} {en['name']};")
                lines.append("```")
                lines.append("")

        if structs:
            lines.extend([f"### `{header}` 结构体定义（{len(structs)} 项）", ""])
            for st in structs:
                lines.append(f"#### `struct {st['name']}`")
                lines.append("")
                lines.append("```c")
                lines.append(f"typedef struct {st['name']} {{")
                for fld in st.get("fields") or []:
                    ftype = str(fld.get("type") or "")
                    fname = str(fld.get("name") or "")
                    arr = str(fld.get("array") or "")
                    if arr:
                        lines.append(f"    {ftype} {fname}[{arr}];")
                    else:
                        lines.append(f"    {ftype} {fname};")
                lines.append(f"}} {st['name']};")
                lines.append("```")
                lines.append("")

        if callbacks:
            lines.extend([f"### `{header}` 回调与类型定义", "", "```c"])
            for cb in callbacks:
                if cb.get("kind") == "fn_typedef":
                    ret = cb.get("return_type", "void")
                    params = cb.get("params", "void")
                    lines.append(f"typedef {ret} (*{cb['name']})({params});")
                elif cb.get("decl"):
                    lines.append(str(cb["decl"]))
            lines.extend(["```", ""])

        # Important topic / version / API ID macros
        key_macros = [
            m for m in macros
            if any(k in str(m.get("name") or "") for k in ("_MOD_ID", "_API_NAME", "_API_VERSION", "_TOPIC_", "_TAG_"))
        ]
        if key_macros:
            lines.extend(
                [
                    f"### `{header}` 关键常量宏",
                    "",
                    "| 宏名 | 值 |",
                    "| :--- | :--- |",
                ]
            )
            for m in key_macros:
                lines.append(f"| `{m['name']}` | {esc_code_inline(str(m.get('value') or ''))} |")
            lines.append("")

    return "\n".join(lines) + "\n"


def render_events_page(domains: Dict[str, Dict[str, Any]]) -> str:
    events: List[Tuple[str, Dict[str, Any]]] = []
    for dname, dom in domains.items():
        for ev in dom.get("events") or []:
            events.append((dname, ev))

    lines: List[str] = [
        "# 统一领域事件目录",
        "",
        f"> 本文档由 `wiki/scripts/sync_api_docs.py` 从 `sdk/idl/*.yaml` 同步生成。当前共定义 **{len(events)} 个领域事件**。",
        "",
        "ArkModLoader 使用 `TypedEventBus` 与 `CAbiEventProjection`（ModBus 二进制事件通道）在 C++ 运行时模块、独立原生扩展与 Lua 5.4 Mod 之间分发事件。",
        "",
        "## 频率分类说明",
        "",
        "- `frame_hot`：每帧触发（60–120fps），运行于 `main_gl` 线程，回调务必极简且避免大量临时分配。",
        "- `high`：高频玩法事件（如每次音符判定、异常更新），运行于 `main_gl` 线程。",
        "- `lifecycle`：低频生命周期事件（场景切换、沙箱变化、Mod 卸载、谱面就绪等）。",
        "",
        "## 全量事件一览表",
        "",
        "| 事件 ID | 契约域 | 频率 | 线程 | C++ 类型 | C ModBus 结构体 / 主题 | Lua 钩子 | 说明 |",
        "| :--- | :---: | :---: | :---: | :--- | :--- | :--- | :--- |",
    ]
    for dname, ev in events:
        cpp_t = f"`{ev['cpp_type']}`" if ev.get("cpp_type") else "-"
        if ev.get("c_struct") and ev.get("modbus_topic"):
            c_col = f"`{ev['c_struct']}` (`{ev['modbus_topic']}`)"
        elif ev.get("c_struct"):
            c_col = f"`{ev['c_struct']}`"
        else:
            c_col = "-"
        lua_ev = f"`{ev['lua_event']}`" if ev.get("lua_event") else "-"
        lines.append(
            f"| `{ev['id']}` | `{dname}` | `{ev.get('frequency', '-')}` | `{ev.get('thread', '-')}` "
            f"| {cpp_t} | {c_col} | {lua_ev} | {esc_cell(ev.get('doc'))} |"
        )
    lines.append("")
    return "\n".join(lines) + "\n"


def main() -> int:
    OUT_API_DIR.mkdir(parents=True, exist_ok=True)
    _, domains = load_all_idl()
    ns_map = collect_lua_namespaces(domains)

    # Verify all Lua namespaces are covered by LUA_PAGE_GROUPS
    covered_ns = {ns for g in LUA_PAGE_GROUPS for ns in g["namespaces"]}
    missing_ns = sorted(set(ns_map.keys()) - covered_ns)
    if missing_ns:
        print(f"[WARN] Unmapped Lua namespaces: {missing_ns}", file=sys.stderr)

    written = 0
    for group in LUA_PAGE_GROUPS:
        out = OUT_API_DIR / group["file"]
        out.write_text(render_lua_page(group, ns_map), encoding="utf-8", newline="\n")
        written += 1

    for group in C_ABI_PAGE_GROUPS:
        out = OUT_API_DIR / group["file"]
        out.write_text(render_c_abi_page(group, domains), encoding="utf-8", newline="\n")
        written += 1

    ev_out = OUT_API_DIR / "events-catalog.md"
    ev_out.write_text(render_events_page(domains), encoding="utf-8", newline="\n")
    written += 1

    total_lua_fns = sum(len(v["functions"]) for v in ns_map.values())
    print(
        f"[OK] Synced {written} API wiki pages under wiki/api/ "
        f"({len(ns_map)} Lua namespaces / {total_lua_fns} functions, {len(domains)} IDL domains)"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
