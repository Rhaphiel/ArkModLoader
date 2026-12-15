---
layout: home

hero:
  name: ArkModLoader
  text: Arcaea 进程内 Mod 加载器与双端 SDK（Beta 测试版）
  tagline: 面向 Cocos2d-x 3.12 + FMOD 的模块化扩展框架 · 当前版本 v3.2.0-beta（离线 WebView UI · Android arm64-v8a & iOS arm64）
  actions:
    - theme: brand
      text: 安全说明与项目简介
      link: /guide/
    - theme: alt
      text: 浏览 API 文档
      link: /api/
    - theme: alt
      text: 查看示例 Mod
      link: /guide/examples

features:
  - icon: 🧬
    title: ArkBind 与多平台 Schema v3.1 档案
    details: 通过 bindings/arkbind/*.arkbind 单源生成布局、视图字段与反射元数据；启动时按 Android GNU Build-ID 或 iOS LC_UUID 自动匹配内嵌 Schema v3.1 BindingProfile（含网络环境元数据，兼容外部 Schema v2/v3），经 RTTI 与 16B 序言核验后按能力粒度降级启用。
  - icon: 🧩
    title: 单源 IDL 双端接口
    details: 从 sdk/idl/*.yaml（30 个契约域）同步生成 Lua 5.4.7 沙箱接口（49 命名空间 / 846 函数，含 ark.webview、ark.reflect、ark.wasm、ark.parser 与 ark.object）、内置只读 ark_stdlib（9 模块）、Wasm Host Imports、C-ABI v2.2 接口表（31 表 / 528 函数）、C++20 头文件封装与 LuaLS 类型存根。
  - icon: 🛡️
    title: 沙箱分类与官方服隔离设计
    details: 通过 VIS / HELP / FIX / FUN / HACK / EDIT 分类、权限声明与连接域名检测隔离高危玩法修改，尝试避免影响官方服务器（*.lowiro.com）；当前处于内测完善阶段。
  - icon: 🔄
    title: 崩溃归因、安全模式与热重载
    details: 为每个用户 Mod 分配独立 Lua VM（默认 16 MiB / 可声明 32 MiB，内置管理器独立 16 MiB VM）与 50 万指令上限，配合启动崩溃记录（CrashBreadcrumb）、安全模式、纯快照重载计划以及事务型安装与整机备份恢复（支持可选 v2 SHA-256 校验）降低故障影响。
  - icon: 🎨
    title: 原生离线 WebView UI 与引擎钩子
    details: 内置双端零联网系统 WebView 子系统（ark.webview / ArkWebViewAPI，支持声明式设置页、自定义/混合场景、/_ark/vfs/ 媒体路由与桌面预览 ark preview-web），结合 DrawNode、CSB 补丁、GLSL 着色器、FMOD 覆写与 8 个独立第一方扩展。
  - icon: 🛠️
    title: 内置管理面板与图形便携打包器
    details: 内置游戏内 Mod 管理器（ark.mod_manager v1.2.1，内嵌源码启动、字体与脚本独立编译且字体仅限定在 ark.mod_manager/* 私有作用域不覆写原版游戏字体、简繁随游戏切换、120Hz 性能浮窗、节点树 Inspector 与整机备份恢复）、ArkPatcher Windows 绿色便携 GUI（支持本地 Release ZIP/目录导入与 8 个扩展可视化勾选）、统一 ark CLI 与 VSCode Lua DAP 调试。
---

::: warning 测试版与免责声明
- **本项目完全由 Gemini 4 Neon、GPT-6.2 Sol/Astra、Claude opus 5.5 合作完成**，可能存在表述不准确、代码 BUG、冗余无用代码或 AI 幻觉等问题，欢迎共同排查与改善。
- 当前版本为 **`3.2.0-beta` 测试版**（新增内核原生离线 WebView UI 子系统，并提供初步的 iOS 可用性），仅供技术研究与离线/社区扩展实验，与 **lowiro** 无任何官方关联；不提供任何绕过官方付费内容、体力或 DRM/IAP 校验的功能，也不建议在重要官方账号上使用测试功能。
:::

## 当前状态与规格概览

| 维度 | 当前状态（`v3.2.0-beta`） |
| :--- | :--- |
| **目标平台** | Android `arm64-v8a`（16KB 页对齐 + ELF AOT 静态桥接 ABI v2 + 系统原生离线 WebView + `--no-assets` 打包选项 + 可选 Ed25519 签名 `0400` 只读私有 DCL） · **iOS `arm64`（初步可用：免越狱 W^X 安全模式 + WKWebView 离线沙箱 + 7.3.1 AOT 静态桥接 `inline=84/gates=6/imm=3/vtable=632` + 静态 FMOD 音频控制 + `CS_DEBUGGED` 自适应探测）** |
| **内嵌绑定档案** | Schema v3.1（兼容外部 Schema v2/v3）：Android `6.x`（`74c3213a`）/ `7.3.1`（`831159a0`）/ `7.3.1c`（`bddf7389`） · iOS `6.15.0`（`c2e0da47`）/ `7.3.1`（`e0598f23`，含 41 个 FMOD/AudioProvider 静态符号） |
| **运行时模块** | 37 个 `module.yaml` 构建目标（按 `domain_tier` 分层治理：mechanism / game_adaptation / composition） · 28 个内核服务（含 `webview_service`） · **31 个窄接口 Port** · **8 个独立 C-ABI 第一方扩展** |
| **Lua / Wasm SDK** | Lua 5.4.7（纯 ANSI C） · `loader_api 1.2.0` · **49 个命名空间 / 846 个函数** / 17 个根常量 · 内嵌只读 `ark_stdlib`（**9 模块**，含 `text_edits` / `data` / `parser_kit`） · WAMR 2.4.6 纯解释态 Wasm 宿主 |
| **原生 SDK** | C-ABI `v2.2`（向后兼容 `v2.0`，加载前强制 `ark_mod_min_api_version` 校验，见 `ADR-005` / `ADR-006`） · **31 张接口表 / 528 个 C 函数** / 21 个枚举（含 `ArkWebViewAPI` v1.0、`ArkPlatformBridgeAPI` v1.5、`ArkDiagnosticsAPI` v1.1） · 纯头文件 C++20 `ark_sdk.hpp` |
| **事件、备份与权限** | 23 个领域事件 · 16 项权限能力（含 `engine_reflect`） · 5 份 JSON Schema (Draft 2020-12) · 事务型整机备份 v1（默认）/ v2（可选逐文件 SHA-256） |
