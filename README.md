<div align="center">

**简体中文** | [English](README_EN.md)

# ArkModLoader

面向 Arcaea（Cocos2d-x 3.12 + FMOD）的跨版本进程内 Mod 加载器与双端 SDK 框架

声明：本项目完全由 Gemini 4 Neon、GPT-6.2 Sol/Astra、Claude opus 5.5 合作完成  
可能存在：表述不准确/代码BUG/乱七八糟的无用代码/AI幻觉等问题，欢迎合作改善

[![Status](https://img.shields.io/badge/status-beta-3b82f6.svg)](#安全准则与免责声明)
[![Version](https://img.shields.io/badge/version-3.2.0--beta-6366f1.svg)](#版本与适配状态)
[![Platform](https://img.shields.io/badge/platform-Android%20arm64--v8a%20%7C%20iOS%20arm64%20(Beta)-3b82f6.svg)](#版本与适配状态)
[![C++20](https://img.shields.io/badge/C%2B%2B-20%20%7C%20C11-00599C.svg)](#构建与验证)
[![Lua](https://img.shields.io/badge/Lua-5.4.7-2C2D72.svg)](#4-双端-sdk-与沙箱机制-sdk--runtimescript_host--runtimewasm_host)
[![WAMR](https://img.shields.io/badge/Wasm-WAMR%202.4.6-654FF0.svg)](#4-双端-sdk-与沙箱机制-sdk--runtimescript_host--runtimewasm_host)
[![Wiki](https://img.shields.io/badge/Wiki-GitHub%20Pages-7c5cff.svg)](https://yueliforever.github.io/ArkModLoader/)

[在线 Wiki 文档](https://yueliforever.github.io/ArkModLoader/) · [API 参考文档](docs/API_REFERENCE.md) · [Mod 作者入门](docs/MOD_AUTHOR_GUIDE.md) · [示例 Mod](#示例-mod) · [更新日志](CHANGELOG.md)

</div>

---

## 目录

- [安全准则与免责声明](#安全准则与免责声明)
- [项目简介](#项目简介)
- [当前已实现的功能概览](#当前已实现的功能概览)
- [版本与适配状态](#版本与适配状态)
- [项目架构与实现说明](#项目架构与实现说明)
  - [总体分层结构](#总体分层结构)
  - [1. 底层核心与挂钩设施 (`core/`)](#1-底层核心与挂钩设施-core)
  - [2. 多版本二进制适配层 (`bindings/`)](#2-多版本二进制适配层-bindings)
  - [3. 模块化运行时宿主 (`runtime/`)](#3-模块化运行时宿主-runtime)
  - [4. 双端 SDK 与沙箱机制 (`sdk/` + `runtime/script_host/` + `runtime/wasm_host/`)](#4-双端-sdk-与沙箱机制-sdk--runtimescript_host--runtimewasm_host)
  - [5. 第一方扩展与内置 Mod 管理器 (`extensions/` + `mods_builtin/`)](#5-第一方扩展与内置-mod-管理器-extensions--mods_builtin)
- [示例 Mod](#示例-mod)
- [仓库目录结构](#仓库目录结构)
- [构建与验证](#构建与验证)
- [在线网页版 Wiki 与本地预览](#在线网页版-wiki-与本地预览)
- [文档导航](#文档导航)
- [第三方依赖](#第三方依赖)

---

## 安全准则与免责声明

> 当前开发版本为 **`3.2.0-beta`**（已提供原生离线 WebView UI 子系统与初步的 iOS 可用性）。各平台的能力覆盖与验证状态见下方适配表。

1. 本项目仅用于技术研究、离线自定义游玩实验与学习参考，与 **lowiro** 无任何官方关联。
2. 本项目**不提供**任何绕过官方付费曲包、搭档、剧情、体力或 DRM / IAP 校验的功能，设计上也不允许将改谱、变速、自制曲等非官方游玩记录提交至官方服务器（`*.lowiro.com`）。
3. 沙箱与联机隔离规则目前仍处于测试与完善阶段，存在误判或覆盖不全的可能；**请勿使用重要官方账号在测试环境中尝试修改玩法类 Mod**，由此产生的账号或数据风险需由使用者自行承担。
4. 本仓库**不包含**任何专有游戏二进制文件（`libcocos2dcpp.so` / `Arc-mobile`）、APK / IPA 安装包或官方游戏资源素材。

---

## 项目简介

**ArkModLoader** 是一个面向 **Arcaea**（基于 Cocos2d-x 3.12、Cocos Studio `.csb`、FMOD 与 Gettext `.mo` 构建）的进程内 Mod 加载器与双端 SDK 实验框架。

当前主力测试平台为 **Android `arm64-v8a`**（免 Root，通过重打包注入加载器，支持与 iOS 共享的 **AOT 静态桥接 ABI v2** 注入 16KB 对齐 RX/RW ELF 段、打包期 `--auto-adapt` 自动适配、Android `--no-assets` 打包选项，以及默认关闭的 Ed25519 签名 **`0400` 只读私有 DCL**），并已接入 **iOS `arm64`（免越狱 W^X 安全模式 + 7.3.1 AOT 静态桥接 + `CS_DEBUGGED` 自适应运行态探测）**：支持原生 macOS AppleClang 及 Windows/Linux Clang + `ld64.lld` 交叉编译 `libarkloader.dylib`（默认启用 `ARK_MONOLITHIC_BUNDLE=ON` 单包聚合第一方扩展，亦可通过 `-DARK_MONOLITHIC_BUNDLE=OFF` 输出 8 个独立 `.dylib`），并可通过 `ark_patcher.py patch-ipa` 或 Windows 绿色便携图形打包器（ArkPatcher）直接注入未加密 `.ipa`。

本项目试图把底层游戏符号/偏移适配、Hook 管理、沙箱约束与业务 Mod 解耦，以支持在游戏进程内加载 **Lua 5.4.7 脚本 Mod**、**纯解释态 WebAssembly（WAMR 2.4.6）Mod**（支持 `Lua + Wasm` 混合调用，详见 [Wasm Mod 开发指南](docs/WASM_MODS.md)）与 **C11 / C++20 原生 Mod**：

- **ArkBind 声明与版本绑定档案（`BindingProfile` Schema v3.1）**：使用 `bindings/arkbind/*.arkbind` 作为布局与符号单源声明生成 `bindings/generated/`，并将与游戏版本相关的符号 RVA、虚表槽位、结构体偏移与网络环境元数据（`network_environment`）集中到 `bindings/profiles/*.profile.json`（内置档案已升级至 **Schema v3.1**，外部 **Schema v2/v3** 档案保持兼容），启动时按 `libcocos2dcpp.so` 的 GNU Build-ID 或 iOS `LC_UUID` 匹配并做 16 字节序言检查；校验未通过的绑定项会按能力粒度降级关闭。
- **沙箱与官方服隔离机制**：为 Mod 区分风险分类（`VIS` / `HELP` / `FIX` / `FUN` / `HACK` / `EDIT`）与权限项，在检测到官方服域名（`*.lowiro.com`）或启用玩法类修改时限制敏感能力并尝试锁存 `NOT SAVED`，同时保留离线与自定义社区服使用路径。
- **单源契约生成双端接口**：通过 `sdk/idl/*.yaml`（30 域）维护并同步生成 Lua 绑定、C-ABI v2.2 头文件（严格兼容 v2.0）、C++20 头文件封装（`ark_sdk.hpp`）、LuaLS 类型存根（`ark.meta.lua`）与参考文档。

---

## 当前已实现的功能概览

> 注：下表列出当前仓库代码已实现并接入宿主机测试的功能范围；在具体设备与新游戏版本上的稳定性仍在持续验证中。

| 维度 | 说明 |
| :--- | :--- |
| **UI、WebView 与图形接口** | **内核原生离线 WebView 子系统（`ark.webview` / `ArkWebViewAPI`，零联网沙箱、`ark-mod://` 与 `/_ark/vfs/` 受控媒体路由、双向 JSON-RPC、声明式 WebView 设置页、自定义/混合场景与桌面预览 `ark preview-web`）**；封装常用 Cocos2d-x 节点操作、`ark.node-ids` 标准语义节点层、`AxisLayout` / `AnchorLayout` 自动布局与 Safe Area、按 Mod 隔离的 `ark.ui.fields`、`.csb` 补丁、矢量 `DrawNode`、动态 GLSL 着色器、声明式 `.plist` 精灵图集、纹理显存 64 MiB 软预算 LRU 治理与 120Hz 帧预算监控 |
| **玩法与谱面接口** | 判定事件与 `delta_ms`/UR 统计回调、4 阶段谱面编译钩子、`AffDocument` AST 读写、自定义音符基础管线、资格快照、可确认暂停预览事务、严格 A/B 截断与 `0.25×–2.50×` 双级保调变速 |
| **内容与生态扩展模块** | **8 个第一方 C-ABI 扩展**：展示组（`live_art`、`world`、`partners`、`story`）、游玩组（`modes`、`replay`）以及**可选网络运维组**（`diagnostics`、`updater`），全部通过公开 C-ABI 与宿主通信，可在打包器中按需勾选或通过 `ARK_MONOLITHIC_BUNDLE` 静态聚合 |
| **音频、曲库与虚拟文件系统** | 按优先级与 `<mod_id>/...` 私有作用域挂载的非阻塞 VFS 路径覆写（锁外磁盘探测、两代有界缓存、资产来源查询 `describe_asset` 与作用域 `FileUtils`/`TextureCache` 刷新 `invalidate_scope`）、授权目录监听 `watch_store`、主题贴图缓存与 4K/6K 轨道/判定线同步恢复 `ark.theme.restore`、曲库原子事务编辑/补丁/撤销（`ark.catalog` + `ark_stdlib.data`）、解析器接管/统一 IR/受控对象（`ark.parser` / `ark.object` + `ark_stdlib.parser_kit`）、管理器私有作用域 CJK 字体、FMOD 音频预载与自定义 BGM/SFX 覆写 |
| **WebAssembly 沙箱运行时** | 内嵌纯解释态 **WAMR 2.4.6**（双端零 JIT/AOT/RWX），默认单次回调 `2,000,000` 指令燃料上限与按 Mod 线性内存硬顶（16 MiB / 进程 64 MiB）；IDL 单源生成 Host Imports，支持 `ark.wasm.call` 与 Lua 共享二进制交换及 `ark new/build/pack/dev` 全套工具链 |
| **脚本隔离与平台安全边界** | 每用户 Mod 独立 Lua VM（默认 16 MiB / 可声明 32 MiB，用户合计上限 80 MiB；内置管理器独立 16 MiB VM）与沙盒 `require()`、50 万指令上限、启动前 3 秒原生逃生门与 `CrashGuard` 安全模式、事务化安装/整机备份恢复（支持可选 v2 SHA-256 完整性清单与写入暂停）；原生扩展加载前强制 `ark_mod_min_api_version` ABI 门禁；Android 默认关闭的 Ed25519 签名 `0400` 只读私有 DCL；iOS `csops(CS_DEBUGGED)` 自适应探测与严格两阶段 W^X 回退（全仓零 RWX） |
| **受控反射与标准库** | `ark.reflect` 白名单驱动受控引擎反射与 Shadow VTable 虚函数钩子（`engine_reflect` 权限，写/Hook 强锁离线沙箱 + 不可逆 `NOT SAVED` + `*.lowiro.com` 阻断）；内置只读 `ark_stdlib`（**9 模块**，含 `text_edits` / `data` / `parser_kit`）与 Event v2 / `ark.dispatch` 同步 RPC |
| **内置工具与图形打包器** | 模块化内置 Mod 管理器（`ark.mod_manager` **v1.2.1**，随加载器更新、随游戏自动切换简/繁体中文、默认隐藏无配置项扩展、含一键备份/恢复、120Hz 性能浮窗、节点树 Inspector 与工具箱）、**ArkPatcher Windows 绿色便携 GUI**（支持导入本地 Release ZIP/目录与可视化勾选 8 个扩展）、统一 `ark` CLI、配对回环 `ark dev --watch`、VS Code 模块化 Lua 断点与脱敏诊断 ZIP v2 |

---

## 版本与适配状态

### 平台支持状态

| 平台 / 架构 | 当前状态 | 说明 |
| :--- | :---: | :--- |
| **Android `arm64-v8a`** | 内部测试中 | 主要开发与真机验证目标，产物按 16KB 页对齐构建（VTable + 去 RWX 两阶段单向冻结跳板 + **ELF AOT 静态桥接 ABI v2** + 可选 Ed25519 签名 **`0400` 只读私有 DCL**） |
| **iOS `arm64`** | **Beta（初步可用）** | 已接入完整 Mach-O / W^X 安全 VTable Hook + **AOT 静态桥接 ABI v2（`__ARK_TEXT` RX + `__ARK_DATA` RW，`inline=84 / gates=6 / imm=3 / vtable=632`）** + **静态链接 FMOD C++ / `AudioProviderFMODiOS` 音频控制** + **`CS_DEBUGGED` 自适应运行态探测** / UIKit / `NSURLSession` / 单包多扩展聚合（`ARK_MONOLITHIC_BUNDLE=ON`）与 IPA 注入打包流程；Arcaea `7.3.1` 全部 8 扩展、练习模式倍速/A–B 循环、自制曲导入、校准沙盒、主题皮肤与修饰符已在 vPhone iOS 27.0.1 联调通过 |
| **Windows / Linux / macOS (Host)** | 仅用于单元测试 | 宿主机离线单元测试、Clang ASan/UBSan、静态审计与 7 个 libFuzzer 目标，不直接运行游戏 |

### 内嵌绑定档案（Android & iOS，Schema v3.1）

加载器在启动时会读取 Android `libcocos2dcpp.so` 的 GNU Build-ID 或 iOS `Arc-mobile` 的 Mach-O `LC_UUID`，并自动匹配以下内嵌 **Schema v3.1** 绑定档案（`bindings/profiles/*.profile.json`，含 ArkBind 类虚表长度、字段类型签名、AOT 桥接需求与 `network_environment` 官方源前缀元数据；外部 **Schema v2/v3** 档案仍兼容加载）：

| Profile ID | 对应 Arcaea 版本 | 平台架构 | 已启用 / 总符号项 | 虚表槽位 | 结构体偏移 | 代码补丁位点 |
| :--- | :--- | :--- | :---: | :---: | :---: | :---: |
| `android-arm64-74c3213a` | `6.x` 基线（含 6.15.0） | Android `arm64-v8a` | 203 / 203 | 169 | 355 | 4 / 4 |
| `android-arm64-831159a0` | `7.3.1` 国际服 | Android `arm64-v8a` | 219 / 219 | 169 | 364 | 5 / 5 |
| `android-arm64-bddf7389` | `7.3.1c` 国服 | Android `arm64-v8a` | 220 / 220 | 169 | 364 | 6 / 6 |
| `ios-arm64-c2e0da47` | `6.15.0` | iOS `arm64` (Mach-O) | 203（VTable 模式） | 169 | 355 | 4（VTable 模式） |
| `ios-arm64-e0598f23` | `7.3.1` | iOS `arm64` (Mach-O) | **258 / 260（含 41 个 FMOD / AudioProvider 静态符号，AOT 静态桥接）** | 169 | 364 | **5（AOT 门控）** |

> **双端 AOT 静态桥接说明**：双端离线插桩现已统一至共享静态桥接 **ABI v2**（`core/include/ark/core/aot_static_bridge.hpp` 与 `tools/patcher/aot_bridge_emitter.py`）：
> - **Android ELF**：`ark_patcher.py patch --aot-bridge auto|on|off`（默认 `on`）在命中已核验或 `--auto-adapt` 生成的 Profile 时，可通过 `elf_aot_bridge.py` 向 `libcocos2dcpp.so` 追加 16KB（`0x4000`）页对齐的 RX + RW `PT_LOAD` 段与 `PT_NOTE`（`NT_ARK_BRIDGE` / `"ARK\0"`）描述符，运行期零可执行页改写；显式传入 `off` 时进入 VTable-only 模式。
> - **iOS Mach-O**：iOS `Arc-mobile` 使用 Apple ARM64 `libc++` 交替字符串布局（`_LIBCPP_ABI_ALTERNATE_STRING_LAYOUT`）、32 字节 `std::function`（`__f_` 位于 `+0x18`，导致 `Node`/`Widget`/`Text`/`Button` 子类偏移相较 Android 前移 `-0x40`/`-0x60`/`-0x90`）、Apple RTTI 非唯一名称位（bit 63），以及 `GLViewImpl` 虚表 `+1` 偏移（插入 `getEAGLView()`）。`ark_patcher.py patch-ipa` 在离线打包阶段向主程序追加 16KB 页对齐的 `__ARK_TEXT`（`r-x` 静态分派桩）与 `__ARK_DATA`（`rw-` 原子控制槽），针对 7.3.1 预埋 **84 个内联函数入口桩**（含 5 路 `AudioProviderFMODiOS` 生命周期钩子）、**6 个门控补丁桩**、**3 个原生设置页动态立即数桩**与 **632 个静态虚表分派槽**（兼容 iOS 17–27+ 硬件 TPRO 只读 `__DATA_CONST`，零运行时代码改写、零 RWX 页、零 dyld rebase 修正；若未注入静态桥接段或传入 `--no-static-bridge`，运行时自动回退至纯 VTable 模式，并继续兼容读取旧版 ABI v1 桥接表）。配合 28 个静态链接 FMOD C++ 符号与 13 个 `AudioProviderFMODiOS` 符号绑定，iOS 7.3.1 已完整支持倍速/音高补偿、A–B 循环回跳、波形提取与特殊天键音效覆盖。

> CLI 与图形打包器默认要求双端静态桥接，未知 Build-ID / UUID 会自动尝试适配。开发者可用 `-DARK_DEBUG_ALLOW_DYNAMIC_TEXT_PATCH=ON` 构建动态诊断版本。改写前须确认进程仅有当前线程，iOS 同时要求 `CS_DEBUGGED`。

> **外部档案覆盖**：如需适配其他游戏版本，可参考 [`docs/GAME_VERSION_UPGRADE_SOP.md`](docs/GAME_VERSION_UPGRADE_SOP.md) 使用 `tools/upgrade_game_version.py`（支持 ELF64 与 Mach-O ARM64）辅助分析并人工核对后，将 `*.profile.json` 放入加载器数据目录 `<base_files_dir>/profiles/` 下重启测试（iOS 可在“文件”App 访问 `我的 iPhone / Arcaea / ArkModLoader / profiles/`）。运行时可通过 `ark.registry.host_profile()` 查看当前生效的 Profile 与各能力状态。

---

## 项目架构与实现说明

### 总体分层结构

仓库在目录组织与静态检查脚本（`tools/audit_sdk_static.py`）中采用单向分层结构，尽量将通用基础设施、游戏版本偏移、运行时服务与脚本绑定分开维护：

```mermaid
flowchart TB
    subgraph Mods["Mod 与扩展层"]
        LuaMods["Lua 5.4.7 / Wasm Mod<br/>(examples/ & 用户 mods/)"]
        BuiltinUI["内置 Mod 管理器<br/>(mods_builtin/ark.mod_manager v1.2.1)"]
        FirstPartyExt["8 个第一方 C-ABI 扩展<br/>(presentation: 4 · play: 2 · ops: 2)"]
        NativeMods["第三方 C++20 原生 Mod<br/>(仅依赖 sdk/cpp + sdk/c_api)"]
    end

    subgraph DualSDK["双端 SDK 与投影层 (IDL: sdk/idl/*.yaml · 30 域)"]
        LuaProj["ark_lua_projection<br/>49 命名空间 / 846 Lua API"]
        ScriptHost["LuaScriptHost (Lua 5.4.7) + WasmHostService (WAMR 2.4.6)<br/>独立 _ENV · 只读代理 · 指令燃料看门狗 · 0 RWX"]
        CAbi["C-ABI v2.2 (sdk/c_api/) + ark_sdk_cpp<br/>31 张接口表 (528 C 函数)"]
    end

    subgraph Runtime["模块化运行时宿主 (runtime/)"]
        Host["RuntimeHost · ModuleRegistry (DAG)<br/>MainThreadDispatcher · TypedEventBus · CapabilityGraph"]
        Services["三层领域治理 (mechanism / game_adaptation / composition)<br/>28 个内核服务模块 · 31 个窄接口 Port"]
    end

    subgraph Adaptation["Arcaea 版本适配层 (bindings/)"]
        Bindings["ark_arcaea_bindings<br/>ArkBind · Schema v3.1 BindingProfile · ResolvedBindings · Native Views"]
    end

    subgraph Core["底层核心库 (core/)"]
        Loader["ark_loader<br/>ArkLoader · HostApiExporter · CodePatchService · SceneHandleTable"]
        Fabric["ark_fabric<br/>RttiResolver · SignatureResolver · Arm64Trampoline · NativeHookRegistry · VFS · ModBus · Crypto · CrashBreadcrumb"]
    end

    subgraph Game["宿主游戏进程 (Arcaea / Cocos2d-x 3.12 + FMOD)"]
        Engine["Android libcocos2dcpp.so / iOS Arc-mobile"]
    end

    LuaMods & BuiltinUI --> ScriptHost
    FirstPartyExt & NativeMods --> CAbi
    ScriptHost <--> LuaProj
    LuaProj --> Services
    CAbi --> Host
    Host <--> Services
    Services --> Bindings
    Services --> Loader
    Bindings --> Fabric
    Loader --> Fabric
    Fabric --> Engine
```

### 1. 底层核心与挂钩设施 (`core/`)

`core/` 拆分为两个尽量不依赖具体游戏布局的静态库：

- **`ark_fabric`（底层原语库）**：
  - **RTTI 与虚表解析（`RttiResolver`）**：解析内存映像中的 Itanium C++ ABI `typeinfo` 与 `vtable`（包含多重继承次虚表的 `offset_to_top` 检查），用于定位游戏内 Cocos2d-x 与业务类。
  - **签名与序言核验（`SignatureResolver`）**：对 `VerifiedEntry` 声明的非虚函数目标执行 16 字节序言比对（或掩码匹配），校验不通过时跳过挂钩并降级对应功能。
  - **Hook 管理与跳板（`NativeHookRegistry` + `Arm64TrampolineBuilder`）**：优先使用虚表槽位或 GOT/PLT 挂钩，必要时再使用 AArch64 内联跳板（处理常见 PC 相对指令重定位），并支持多个 Hook 按优先级串联。
  - **虚拟文件系统（`VirtualFileSystem`）**：按 Mod 优先级与作用域维护虚拟路径到宿主文件的映射；采用短持锁 `shared_mutex` 仅在内存中完成候选匹配并在锁外执行宿主机磁盘探测，配套两代有界解析/目录缓存、`dynamic_host_dir` 热目录标记与 `ark/core/fs_utf8.hpp` 全仓 UTF-8 路径编解码。
  - **进程内总线（`ModBus`）**：按 `(namespace, table_name, version)` 发布和查询版本化 C-ABI 表与二进制事件主题。
  - **加密与崩溃记录**：内嵌 `Monocypher 4.0.3`（Ed25519 + SHA-512）用于 `.amod` 验签；`CrashBreadcrumb` 在带 `lease_state` 四态原子租约的无锁固定缓冲区记录执行阶段，辅助下次启动识别崩溃来源。
- **`ark_loader`（加载编排库）**：管理宿主 API 导出（含 `ark:json` 统一 RFC 8259 JSON 解析器、`ark:shadow_vtable` v1.2（规范虚表查询与 Around 回调）、`ark:binding_meta` 只读绑定元数据、`ark:hook` v1.1 与 `ark:binding` v1.1）、场景句柄表（`SceneHandleTable`）、原生 Mod 生命周期以及基于 Profile 的 `CodePatchService`；`core/include/ark/core/aot_static_bridge.hpp` 统一双端 AOT 静态桥接 ABI v2。

### 2. 多版本二进制适配层 (`bindings/`)

与 Arcaea 具体内存布局相关的定义集中在 `ark_arcaea_bindings` 中：

- **ArkBind 声明与代码生成（`bindings/arkbind/*.arkbind`）**：`cocos312.arkbind`、`gameplay.arkbind`、`ui_game.arkbind`、`systems.arkbind` 经 `python tools/arkbind_codegen.py` 统一生成 `bindings/generated/` 下的 ABI 布局、`targets.generated.hpp`、`node_abi.generated.hpp`、`views/*.generated.hpp`、`reflection_descriptors.generated.hpp`、`binding_profile_keys.generated.json` 以及 `tools/patcher/generated/aot_bridge_manifest.generated.json`。
- **限制原始偏移散落**：`runtime/` 与 `extensions/` 开启 `ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS`，通过 `ResolvedBindings` 与 `bindings/game/views/` 下的类型化视图访问游戏对象。
- **Schema v3.1 档案与兼容**：内嵌 5 份档案均已升级至 **Schema v3.1**（记录 `class_vtable_lengths`、`field_type_signatures`、`aot_bridge_requirements` 与可选 `network_environment` 官方源前缀元数据），运行时继续兼容加载外部 Schema v2/v3 档案。
- **宿主字符串桥接（`GameStdString`）**：按宿主 libc++ `std::string` 布局封装读写，并尽量通过宿主分配器申请/释放内存，降低跨 STL 内存错误风险。
- **半自动版本升级脚本（`tools/upgrade_game_version.py`）**：结合 `.eh_frame` 函数边界、指令指纹与 RTTI 对比生成草稿档案与待人工核对清单，再输出不含专有字节的 `*.facts.json` 用于离线校验。

### 3. 模块化运行时宿主 (`runtime/`)

- **三层领域治理与拓扑声明（`runtime/**/module.yaml`）**：37 个构建目标（6 个基础设施库 [含 `wasm_host`]、28 个内核服务模块 [含 `webview_service`]、3 个组合层）显式声明 `domain_tier`（`mechanism` / `game_adaptation` / `composition`）、依赖、**31 个端口接口**（`I*Port`，含 `IWebViewPort` / `ILiveChartPort` / `IGameplaySandboxPort` / `IParserExtensionPort` 与 `IUiTreePort`）与 Lua 注册入口；由 `tools/gen_module_topology.py` 校验 `mechanism` 层不依赖 `ark_arcaea_bindings` 并生成 CMake 与依赖胶水代码。核心大服务按职责拆分（`LiveCatalogService` 拆出 `CatalogTreeAdapter`、Hook、原子事务引擎与 `packs`/`songs`/`assets` 单元，`ParserExtensionService` 拆分为 `service`/`pipeline`/`objects`/`consumers` 四个纯 C++ 无 Lua 内核单元，`PlatformBridgeService` 拆出 `platform_store_watcher.cpp`，`HotReloadManager` 以无锁持有 `LifecycleGate` 串行化事务与重载并拆出安装事务、整机备份、纯快照重载计划、签名验证与内置包供给单元，`ui_service`/`chart_pipeline`/`net_service` 同步拆分为独立职责单元）。
- **分阶段启动（Boot-0 / Boot-1 / Boot-2）**：
  - `Boot-0`：读取崩溃记录、判断是否进入安全模式、加载 Profile 并尝试恢复中断的安装事务。
  - `Boot-1`：按依赖顺序初始化内核模块，并由 `CapabilityGraph` 评估模块及细分能力的绑定就绪状态。
  - `Boot-2`：在安全模式检查下加载第一方扩展与用户 Mod，稳定运行若干帧后清除启动崩溃计数。
- **线程约束**：Cocos2d-x 场景与节点操作限定在 GL 主线程执行；网络、IPC 等后台线程通过 `MainThreadDispatcher` 投递主线程任务。

### 4. 双端 SDK 与沙箱机制 (`sdk/` + `runtime/script_host/` + `runtime/wasm_host/`)

- **单源 IDL（`sdk/idl/*.yaml`）**：30 个契约域 YAML 文件定义当前公开的 Lua 函数（**49 命名空间 / 846 函数** / 17 根常量）、Wasm Host Imports、C-ABI 表/结构体/枚举及 23 个领域事件；运行 `python tools/sdk_idl.py` 同步生成头文件、桥接代码、Guest Wasm SDK、`ark.meta.lua` 与文档。
- **Lua 5.4.7 与 WAMR 2.4.6 沙箱运行时**：嵌入纯 ANSI C Lua 5.4.7 解释器（每 Mod 独立 Lua VM、16 MiB 默认配额 / 32 MiB 可声明 / 全进程 96 MiB、沙盒 `require()`、只读 `ark.*` 代理表、内置只读 `ark_stdlib` **9 模块**、裁剪 `os`/`io`/`package`/`debug`、50 万指令上限）与纯解释态 WebAssembly Micro Runtime 2.4.6（零 JIT/AOT/RWX、200 万燃料上限、16 MiB 单 Mod / 64 MiB 进程线性内存硬顶、支持 `ark.wasm.call` 混合调用）；Lua 绑定层（`ark_lua_projection`）与内核服务模块分开编译。
- **C-ABI v2.2 与 C++20 封装**：`ArkHostAPI` 固定 18 个基础方法，其余 30 张表通过 ModBus 按需导入（总计 **31 张接口表 / 528 个 C 函数 / 21 个枚举**，含 `ark:webview`、`ark:json`、`ark:binding_meta`、`ark:shadow_vtable` v1.2、`ark:dispatch`、`ark:event_v2`、`ark:platform_bridge` v1.5、`ark:diagnostics` v1.1 与 `ark:runtime_services` v1.8，严格向后兼容 `abi_v2.0.lock.json`）；`sdk/cpp/ark_sdk.hpp` 提供轻量 RAII 包装。
- **Mod 分类与平台原生安全边界**：根据 `mod.json` 中的 `type`（`VIS` / `HELP` / `FIX` / `FUN` / `HACK` / `EDIT`）、16 项权限声明与运行时域名检测决定开放的能力边界；Android 默认关闭的 Ed25519 签名 `0400` 只读私有 DCL 与 iOS `CS_DEBUGGED` 自适应运行态探测详见 [Wiki：沙箱隔离、权限与安全边界](wiki/guide/sandbox-security.md)。

### 5. 第一方扩展与内置 Mod 管理器 (`extensions/` + `mods_builtin/`)

- **8 个独立第一方扩展（`extensions/`）**：分为展示组 `presentation`（`live_art`、`world`、`partners`、`story`）、游玩组 `play`（`modes`、`replay`）以及**可选网络运维组 `ops`**（`diagnostics`、`updater`）。均以仅依赖 `sdk/c_api/` + `sdk/cpp/` 的独立 `.so` / `.dylib` 形式构建，仅导出 `ark_mod_min_api_version`、`ark_mod_init`、`ark_mod_shutdown` 三个符号；**支持在 ArkPatcher 图形打包器中按需可视化勾选，不安装任意扩展均不影响主程序及其他模块正常运行**。
- **可选网络层扩展（`ark.diagnostics` 与 `ark.updater`）**：
  - **`ark.diagnostics`（`libark_diagnostics_ext.{so,dylib}`）**：提供双会话启动日志追踪、CrashGuard + Android `logcat`/`ApplicationExitInfo` + iOS `OSLogStore`/`MetricKit` 崩溃采集、**自选目录日志导出**（Android SAF 目录选择器与零清单修改回退 / iOS 系统「文件」导出，以及持久化自定义导出目录，安全恢复面板同步支持，绕开受限 `Android/data`），以及 **128 KiB 断点续传 HTTPS 崩溃上报**。
  - **`ark.updater`（`libark_updater_ext.{so,dylib}`）**：面向开源社区的 Ed25519 验签自更新扩展（严格禁止托管任何专有游戏文件与指向 `*.lowiro.com`）：支持 L1 `.amod`/Profile 零重打包热更新，以及 L2 本机流式重打包（Android 16KB 对齐 + 纯 Java APK Signature v2 重签安装；iOS 剥离签名与 `ALTBundleIdentifier` 归一化生成未签名 IPA 并通过系统分享或回环交接 SideStore/AltStore/TrollStore）。
  - **Safe Mode 存活与零耦合裁剪**：两者在 CrashGuard 安全模式下保持激活（除非自身触发隔离），且编译期可通过 `-DARK_EXT_OPS=OFF` 完全关闭；打包期若未附带 `libark_updater_ext.so`，Android 打包器**不会**向 `AndroidManifest.xml` 注入 `REQUEST_INSTALL_PACKAGES` 权限、也**不会**在 Bridge DEX 中编入 `ArkApkUpdater`（Android `patch` 与 iOS `patch-ipa` 均默认将包名 / `CFBundleIdentifier` 重命名为 **`gem.arc.aml`** / 国服 `gem.arc.aml.cn` 以避免覆盖官方原包，分别可用 `--keep-package-name` / `--keep-bundle-id` 显式关闭）。
  - **客户端服务器设置**：可在游戏内「Mod 管理器」列表中点击 **「社区自更新（`ark.updater`）」→ 配置**（填入 `manifest_url`、64 位 Ed25519 `public_key_hex`、可选 `mirror_url` 与 iOS 交接方式）与 **「崩溃诊断与日志（`ark.diagnostics`）」→ 配置**（填入接收服务 HTTPS `server_url` 与 `upload_token`）直接配置，或通过 Lua API `ark.updater.configure(...)` / `ark.diagnostics.configure(...)` 设置。**完整的社区更新源发布与崩溃日志接收服务器搭建教程请见 [Wiki：网络扩展与服务器搭建指南](wiki/guide/ops-extensions-and-server.md)**。
- **游玩与展示扩展配置面板（`ark.modes`、`ark.replay`、`ark.live_art`）**：
  - **`ark.modes`**：提供 Autoplay（自动击打 Tap/ArcTap/Hold/Arc 并锁存 `NOT SAVED`）、Mirror、Random、S-Random、天地翻转（Sky Flip）、上隐（Sudden+）/下隐（Hidden+）与段位挑战等玩法修饰符配置。
  - **`ark.replay`**：支持逐键真实记录回放（`.arkrep` v2 同步记录并内存中重建搭档、技能与血条模式）、Ghost 对比、回放内暂停/返回键无阻塞交互，并在内置配置页提供回放管理器（浏览元数据、播放、设幽灵、删除）。
- **内置 Mod 管理器（`mods_builtin/ark.mod_manager/`，v1.2.1）**随加载器从内嵌清单和 Lua 源码启动，字体与脚本独立编译打包并由宿主分块校验解压至私有缓存；内置 `L2-Semibold.ttf` 仅限定在 `ark.mod_manager/Fonts/*` 供管理器与加载器原生 UI 使用，不再覆写原版游戏字体路径（原版游戏字体覆写完全交由皮肤/主题 Mod 通过 VFS 控制）。管理器支持简繁切换、Mod 与扩展管理、远程调试、声明式设置、热重载（含操作占用 `busy` 提示）、安全模式、整机备份和诊断工具箱。

---

## 示例 Mod

仓库 [`examples/`](examples/) 保留了 **9 个示例 Mod**（8 个 Lua / WebView 示例 + 1 个 WebAssembly 示例），供测试使用或作为编写 Lua / WebView / Wasm Mod 的参考：

| 目录 | Mod ID | 名称 | 功能与参考点 |
| :--- | :--- | :--- | :--- |
| [`examples/judgement_bar_mod`](examples/judgement_bar_mod/) | `demo.judgement_bar` | **判定条** | 监听 `ark.events.on_note_judged` 绘制实时误差条与 UR，支持空白校准界面拖拽定位及 `mod.json` 声明式 / 统一 `ark.settings` 配置 |
| [`examples/hitbox_visualizer_mod`](examples/hitbox_visualizer_mod/) | `demo.hitbox_visualizer` | **判定框** | 调用 `ark.game.draw_hitboxes` 实时绘制音符 3D 判定盒与地面轨道区域 |
| [`examples/ark.arctap_sfx_patch`](examples/ark.arctap_sfx_patch/) | `ark.arctap_sfx_patch` | **修复特殊天键音频** | 使用 `ark.audio.add_sfx_resolver` + `ark.vfs.resolve_host_path` 重定向 FMOD 特殊天键音效路径至 VFS 与热更目录，缺失时回退原包资源 |
| [`examples/ark.practice`](examples/ark.practice/) | `ark.practice` | **练习模式** | 离线模式下的 A–B 严格区间循环、可确认暂停预览事务、资格快照校验、3 秒预滚、`0.25×–2.50×` 双级保调倍速与流速保持（开启后锁存 `NOT SAVED`） |
| [`examples/ark.custom_importer`](examples/ark.custom_importer/) | `ark.custom_importer` | **自制曲导入** | 支持通过系统选择器或暂存目录导入自制曲至默认 `custom` 曲包（名称显示 `custom`，默认排在 `Arcaea` 曲包之后、免登录可游玩，默认采用 `base` 曲包封面避免素材缺失）；支持导入/恢复自定义曲包封面，以及可选开启“在自定义曲包中使用收藏功能删除曲目” |
| [`examples/ark.theme.gemini_hakimi`](examples/ark.theme.gemini_hakimi/) | `ark.theme.gemini_hakimi` | **Gemini 娘 · 极其星穹主题** | 全景视觉皮肤与动态搭档综合示例：整合 VFS 贴图/主题覆写、`ark.theme` / `ark.i18n` 文案定制、`ark.live_art` 动态搭档（呼吸/眨眼/陀螺仪视差）、FMOD 互动点击语音与 `0.0–3.0` 增益滑条、`ark.song_select` 实时切歌/难度锐评、`.csb` / 暂停叠加层钩子及弹窗防穿透挂件 |
| [`examples/ark.wasm_visualizer`](examples/ark.wasm_visualizer/) | `ark.wasm_visualizer` | **Wasm 批量顶点可视化** | C++20 Freestanding WebAssembly 示例：使用 `ark build` 编译为 `mod.wasm`，经 `ark_wasm_draw_replace_triangles` 每帧一次性提交 1,020 个顶点至 `ark:main-menu/bottom-actions`，演示免重签 Wasm 构建、打包与无线热替换 |
| [`examples/ark.chart_studio`](examples/ark.chart_studio/) | `ark.chart_studio` | **星曜曲库 (Chart Studio v1.3.0)** | 纯离线 WebView 现代音游风格双层选包/选曲自制谱与曲包管理器：浅色珠光/暮光暗色双主题 + 中英切换、自定义分区标签与曲包拖动排序同步原版、Arcaea 7.3 `INS` 与全 Side/锁定标识、缺失难度跨曲跳转、可调音量晶莹音效与 FMOD 试听进度条、单曲/多包智能导入预览、单文件热替换与小屏横屏/灵动岛安全区适配 |
| [`examples/ark.webview_demo`](examples/ark.webview_demo/) | `ark.webview_demo` | **WebView UI 演示** | 离线系统原生 WebView 综合示例：演示模态弹窗（`ark.webview.open`）、双向 JSON-RPC（`window.arkWeb.invoke`/`emit`/`on`）、内置 WebView 设置页（`ark.webview.open_settings`）与透明混合场景（`ark.webview.open_scene`） |

---

## 仓库目录结构

```text
ArkModLoader/
├── core/                  # 核心底层库：ark_fabric（Hook/RTTI/签名/跳板/VFS/ModBus/加密）与 ark_loader
├── bindings/              # Arcaea 版本适配层：ArkBind 声明 (arkbind/)、生成布局与视图 (generated/)、Schema v3.1 Build-ID Profiles
├── runtime/               # 37 个构建目标（按 domain_tier 三层治理，含 webview_service）、module.yaml 拓扑、Lua 5.4 / WAMR 2.4.6 宿主、内嵌 ark_stdlib 与投影层
├── extensions/            # 8 个独立 C-ABI 第一方扩展（live_art / world / partners / story / modes / replay / diagnostics / updater）
├── mods_builtin/          # 内置 Mod（ark.mod_manager v1.2.1，默认原生 CocosUI 并支持一键切换离线 WebView 现代管理界面、简繁本地化与 CJK 字体资源）
├── examples/              # 9 个示范 Mod（含星曜曲库 ark.chart_studio v1.3.0、ark.webview_demo 与 ark.wasm_visualizer）
├── platforms/             # 平台适配代码（Android JNI/HAL/WebView/0400 私有 DCL/HTTP/Bootstrap；iOS Mach-O/W^X/WKWebView/CS_DEBUGGED/UIKit/NSURLSession）
├── sdk/                   # 双端 SDK：idl/*.yaml (30 域)、c_api/*.h (C-ABI v2.2，31 表)、cpp/ark_sdk.hpp、wasm/ Guest SDK、lua_meta/ark.meta.lua
├── schemas/               # 5 份 JSON Schema (Draft 2020-12) 契约文件
├── tests/                 # 宿主机 CTest 测试套件（276 项，含 262 项独立用例与 14 项同进程套件）、7 个 libFuzzer 目标与基准程序
├── tools/                 # 统一 ark CLI、WebView 桌面预览 (ark preview-web)、IDL/ArkBind/拓扑代码生成、静态审计、版本升级、.amod 打包、IPC/DAP 与 APK/IPA Patcher
├── third_party/           # 嵌入式第三方源码（Lua 5.4.7、miniz 3.1.2、Monocypher 4.0.3、WAMR 2.4.6）与 SBOM
├── docs/                  # 工程文档、生成 API 参考、WebView / Wasm 指南、ADR、SOP 与历史归档 (archive/)
├── wiki/                  # 网页版中文 Wiki（VitePress，包含架构指南与同步自 IDL 的 API 文档）
├── cmake/                 # 生成的运行时模块 CMake 拓扑文件与 iOS 交叉编译工具链
├── CMakeLists.txt         # 顶层构建配置（当前版本：3.2.0-beta）
└── CMakePresets.json      # Windows MSVC / Linux Clang / Android arm64 / iOS arm64（原生与交叉）构建预设
```

---

## 构建与验证

### 环境要求

- **CMake** >= 3.22 与 **Ninja**（或 Visual Studio 2022）
- **Python** >= 3.12（用于代码生成、档案校验与静态检查）
- **Android 目标**：Android NDK `28.2.13676358`（配置 `ANDROID_HOME` 环境变量）
- **iOS 目标**：macOS Xcode (`iphoneos` SDK) 原生编译，或 Windows/Linux 下 Clang + `ld.lld` + 解压的 `iPhoneOS*.sdk`（通过 `IOS_SDK_ROOT` 指定）
- **宿主机测试**：Windows MSVC（C++20）或 Linux/macOS Clang

### 1. 静态检查、生成物一致性与 Python 工具测试

```powershell
python -B tools/audit_sdk_static.py
python -B tools/check_generated_artifacts.py
python -B -m unittest tools/test_tools_suite.py
python -B -m unittest tools/test_offline_toolchain.py
python -B -m unittest tools/test_portable_patcher.py
```

### 2. 宿主机编译与单元测试

Windows（MSVC `/W4`）：

```powershell
cmake --preset host-win64
cmake --build --preset host-win64 -- /m
ctest --preset host-win64 --parallel 8 --output-on-failure

# 纯内核精简组合（不编译第一方扩展）
cmake --preset host-win64-kernel
cmake --build --preset host-win64-kernel -- /m
ctest --preset host-win64-kernel --output-on-failure
```

Linux / macOS（Clang + ASan/UBSan）：

```bash
cmake --preset host-clang-asan
cmake --build --preset host-clang-asan
ctest --preset host-clang-asan --parallel 4 --output-on-failure
```

### 3. 编译 Android `arm64-v8a` 加载器与第一方扩展

```powershell
$env:PATH = "$env:ANDROID_HOME\cmake\3.22.1\bin;$env:PATH"

cmake --preset android-arm64
cmake --build --preset android-arm64

# 校验 16KB 页对齐与导出符号
python tools/patcher/ark_patcher.py verify-loader build/android-arm64/libarkloader.so
```

Windows 用户可使用 [ArkPatcher 绿色便携版](tools/patcher/portable/README.md) 完成 APK/IPA 识别、档案管理、导入本地 Release 压缩包/目录并可视化勾选所需扩展（8 个第一方扩展任意组合）以及图形化注入。便携目录中的 `ui/` 文件可直接编辑。

构建产物位于 `build/android-arm64/`：
- 核心加载器：`libarkloader.so`
- 第一方独立扩展（均完全可选，可通过 CMake 选项按组裁剪或在打包器中按需勾选）：
  - 展示组（`presentation`）：`libark_live_art_ext.so`、`libark_world_ext.so`、`libark_partners_ext.so`、`libark_story_ext.so`
  - 游玩组（`play`）：`libark_modes_ext.so`、`libark_replay_ext.so`
  - 网络运维组（`ops`，可选）：`libark_diagnostics_ext.so`、`libark_updater_ext.so`

> **Android 打包默认规则**：`ark_patcher.py patch` 默认使用 `--aot-bridge on`（可选 `auto` / `off`），遇到未知 Build-ID 时自动尝试生成 Profile。匹配档案后，使用共享 AOT 静态桥接 ABI v2 向 `libcocos2dcpp.so` 注入 16KB 对齐的 RX/RW 段与 `PT_NOTE` 描述符；同时默认将包名重命名为 **`gem.arc.aml`**（国服为 `gem.arc.aml.cn`）以免覆盖官方客户端；未附带 `libark_updater_ext.so` 时不会注入 `REQUEST_INSTALL_PACKAGES` 权限，也不会在 Bridge DEX 中编入 `ArkApkUpdater`。详见 [Wiki：社区更新与崩溃诊断（含服务器搭建）](wiki/guide/ops-extensions-and-server.md)。

源 APK 的游戏 `assets/` 默认随包保留；如需精简源包资源，可传入 `--no-assets`（打包器会保留本次注入的 Profile 与 Updater 配置，并默认补充外部存储权限声明，可通过 `--external-resource-permission auto|on|off` 调整）。

### 4. 编译 iOS `arm64` 加载器与打包未签名注入版 IPA

> **默认单二进制聚合（`ARK_MONOLITHIC_BUNDLE=ON`）**：`ios-arm64` 与 `ios-arm64-cross` 预设默认开启单二进制聚合模式，将选中的第一方扩展静态打包进单个 `libarkloader.dylib` 以大幅降低免越狱侧载签名开销；如需输出 8 个独立 `.dylib` 扩展供打包器自由勾选，配置时追加 `-DARK_MONOLITHIC_BUNDLE=OFF` 即可。

#### 方式 A：macOS 原生编译（Xcode / AppleClang + Ninja）

```bash
# 默认单二进制聚合构建（仅产出 libarkloader.dylib）
cmake --preset ios-arm64 -DPython3_EXECUTABLE="$(which python3)"
cmake --build --preset ios-arm64
python3 tools/patcher/ark_patcher.py verify-loader build/ios-arm64/libarkloader.dylib

# 可选：独立动态库模式（额外输出 8 个第一方扩展 .dylib）
cmake --preset ios-arm64 -B build/ios-arm64-standalone -DARK_MONOLITHIC_BUNDLE=OFF -DPython3_EXECUTABLE="$(which python3)"
cmake --build build/ios-arm64-standalone
for ext in live_art world partners story modes replay diagnostics updater; do
  python3 tools/patcher/ark_patcher.py verify-extension "build/ios-arm64-standalone/libark_${ext}_ext.dylib"
done
```

#### 方式 B：Windows / Linux 交叉编译（Clang + `ld.lld -flavor darwin` + iPhoneOS SDK）

准备一份解压后的 iPhoneOS SDK（例如 Theos `iPhoneOS16.5.sdk`，通过 `-DIOS_SDK_ROOT=...`、环境变量 `IOS_SDK_ROOT` 指定，或放入已忽略目录 `Others/local_tools/ios_sdk/iPhoneOS16.5.sdk`），并确保可找到 LLVM `clang++` 与 `ld.lld`（Windows 下工具链会自动探测 Android NDK 28.2 内置 LLVM）：

```powershell
$env:PATH = "$env:ANDROID_HOME\cmake\3.22.1\bin;$env:PATH"

# 默认单二进制聚合构建（产出单个 libarkloader.dylib）
cmake --preset ios-arm64-cross
cmake --build --preset ios-arm64-cross
python tools/patcher/ark_patcher.py verify-loader build/ios-arm64-cross/libarkloader.dylib
```

#### 注入已砸壳（`cryptid == 0`）IPA 生成未签名安装包

`tools/patcher/ark_patcher.py` 提供纯 Python 跨平台 `inspect-ipa` / `patch-ipa` 命令（无需 macOS 或外部 `optool`/`insert_dylib`）：向 `Payload/Arc-mobile.app/Arc-mobile` 写入 `LC_LOAD_DYLIB @rpath/libarkloader.dylib`、自动按 `LC_UUID` 匹配内嵌 Profile（或配合 `--auto-adapt` 自动重定位）并注入 **AOT 静态桥接段（`__ARK_TEXT` RX + `__ARK_DATA` RW，可通过 `--profile <path>` 显式指定或 `--no-static-bridge` 切回纯 VTable 模式）**、默认将 `CFBundleIdentifier` 重命名为 `gem.arc.aml`（国服 `gem.arc.aml.cn`，可用 `--keep-bundle-id` 关闭）、移除失效的 `LC_CODE_SIGNATURE` 与 `_CodeSignature/`/`SC_Info/`、自动识别单包加载器（仅打包单个 `libarkloader.dylib`，或按需附带 `--mod-dylib` 打包独立扩展）入 `Frameworks/`，并开启 `UIFileSharingEnabled` / `UISupportsDocumentBrowser` 以便通过 iOS “文件” App 管理 `Documents/ArkModLoader/`：

```powershell
# 1. 检查原始 IPA（确认 cryptid == 0、LC_UUID 命中内嵌 Profile）
python tools/patcher/ark_patcher.py inspect-ipa <decrypted-Arcaea.ipa>

# 2. 使用默认单包聚合 libarkloader.dylib 注入，设置应用名与图标并输出未签名 IPA
python tools/patcher/ark_patcher.py patch-ipa `
  --ipa <decrypted-Arcaea.ipa> `
  --loader build/ios-arm64-cross/libarkloader.dylib `
  --app-name AMLoader `
  --app-icon tools/patcher/portable/ui/icon.png `
  --out build/Arcaea-7.3.1-AMLoader-3.2.0-beta-unsigned.ipa
```

> **签名与安装说明**：生成的未签名 `.ipa` 可使用 **TrollStore**、**AltStore / SideStore**、**Sideloadly**、**Feather / ESign** 或 Xcode `codesign` 自行重签安装（如使用个人免费 Apple ID 受 3 个 App Extension 限制，可在 `patch-ipa` 时追加 `--strip-plugins`）。首次启动后可在 iOS “文件” App 中查看 `我的 iPhone / Arcaea / ArkModLoader / logs / arkloader.log` 与 `mods/` 目录。

---

## 在线网页版 Wiki 与本地预览

完整网页版文档已通过 GitHub Actions 自动同步 IDL 并静态部署至 **GitHub Pages**（每次推送 `main` 分支自动更新）：

- **在线访问地址**：[https://yueliforever.github.io/ArkModLoader/](https://yueliforever.github.io/ArkModLoader/)

源码位于 [`wiki/`](wiki/) 目录（基于 VitePress），如需本地预览或调试文档：

```bash
cd wiki
npm install
npm run dev      # 启动本地开发预览
npm run build    # 构建静态页面至 wiki/.vitepress/dist
```

修改 `sdk/idl/*.yaml` 后，可运行以下命令同步 Wiki API 文档：

```bash
python wiki/scripts/sync_api_docs.py
```

---

## 文档导航

- **入门与开发**：[Mod 作者入门指南](docs/MOD_AUTHOR_GUIDE.md) · [WebView UI 开发指南](docs/WEBVIEW_UI_GUIDE.md) · [Wasm Mod 开发指南](docs/WASM_MODS.md) · [VSCode IPC / DAP 调试说明](docs/VSCODE_DEBUGGING.md) · [`.amod` 签名包规范](docs/AMOD_PACKAGE_SPEC.md) · [完整备份格式规范](docs/BACKUP_FORMAT.md)
- **API 与仓库指标**：[双端 SDK API 参考](docs/API_REFERENCE.md) · [Lua ↔ C-ABI 对等报告](docs/SDK_PARITY_REPORT.md) · [API 绑定维护成本图](docs/API_BINDING_COST_GRAPH.md) · [仓库指标快照](docs/REPO_METRICS.md) · [LuaLS 类型存根 (`ark.meta.lua`)](sdk/lua_meta/ark.meta.lua)
- **维护与测试 SOP**：[测试与修复流程说明](docs/SDK_TESTING_AND_FIX_SOP.md) · [模拟器与真机自动化测试指南](docs/EMULATOR_TESTING.md) · [Arcaea 版本升级流程](docs/GAME_VERSION_UPGRADE_SOP.md) · [兼容性与 3.0 迁移预备指南](docs/MIGRATION_3_0.md) · [历史规划归档](docs/archive/)
- **架构决策记录 (ADR)**：
  - [`ADR-001`](docs/adr/ADR-001-lua-isolation-and-hot-reload.md)：Lua 沙箱隔离与热重载
  - [`ADR-002`](docs/adr/ADR-002-c-abi-v1-stability.md)：C-ABI v1 演进历史
  - [`ADR-003`](docs/adr/ADR-003-lua-api-stability-policy.md)：Lua API 稳定性策略（`1.2.0`）
  - [`ADR-004`](docs/adr/ADR-004-layered-host-api-and-capabilities.md)：分层宿主 API 与能力模型
  - [`ADR-005`](docs/adr/ADR-005-c-abi-v2-convergence-and-cpp-sdk.md)：C-ABI v2.0 收敛与 `ark_sdk_cpp`
  - [`ADR-006`](docs/adr/ADR-006-runtime-compatibility.md)：运行时兼容边界与 3.0 破坏性变更立项门禁

---

## 第三方依赖

详见 [`third_party/VENDOR_LEDGER.md`](third_party/VENDOR_LEDGER.md) 与 [`third_party/SBOM.json`](third_party/SBOM.json)：

- **[Lua 5.4.7](third_party/lua54/)** (`MIT`) — 纯 ANSI C 嵌入式脚本解释器
- **[miniz 3.1.2](third_party/miniz/)** (`MIT`) — 轻量级流式 ZIP 解压库
- **[Monocypher 4.0.3](third_party/monocypher/)** (`BSD-2-Clause OR CC0-1.0`) — Ed25519 与 SHA-512 密码学实现
- **[WebAssembly Micro Runtime (WAMR) 2.4.6](third_party/wamr/)** (`Apache-2.0 WITH LLVM-exception`) — 纯解释态燃料计量 WebAssembly 运行时（双端零 JIT/AOT/RWX）
