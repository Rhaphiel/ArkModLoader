# 免责声明与项目简介

## 安全准则与免责声明

::: warning 内部测试与 AI 协作声明
- 声明：本项目完全由 Gemini 4 Neon、GPT-6.2 Sol/Astra、Claude opus 5.5 合作完成；可能存在表述不准确、代码 BUG、乱七八糟的无用代码或 AI 幻觉等问题，欢迎合作改善。
- 当前对应版本：**ArkModLoader `3.2.0-beta`（测试版，新增内核离线 WebView UI 子系统并提供初步的 iOS 可用性）**，代码、绑定档案与接口仍在持续完善中，请勿用于重要官方账号环境。
:::

1. 本项目仅用于技术研究、离线自定义游玩实验与社区生态学习，与 **lowiro** 无任何官方关联。
2. ArkModLoader 不提供任何绕过官方付费曲包、搭档、剧情、体力或 DRM / IAP 校验的功能，也不支持向官方服务器（`*.lowiro.com`）提交改谱、变速或自制曲记录。
3. 沙箱与联机隔离逻辑仍处于测试与完善阶段，存在遗漏或误判可能；请勿在重要官方账号上使用测试中的玩法修改功能。
4. 仓库不包含任何专有游戏二进制文件、APK / IPA 或官方资源素材。

---

## 项目简介

**ArkModLoader** 是面向 **Arcaea**（引擎：Cocos2d-x 3.12 + Cocos Studio `.csb` + FMOD + moFileLib `.mo`）的进程内 Mod 加载器与双端 SDK 实验框架。

- **Android `arm64-v8a`**：当前主要开发与真机测试目标（免 Root，通过重打包注入，支持与 iOS 共享的 **AOT 静态桥接 ABI v2** 注入 16KB 对齐 RX/RW ELF 段、打包期 `--auto-adapt`，以及默认关闭的 Ed25519 签名 **`0400` 只读私有 DCL**）。
- **iOS `arm64`**：**Beta（初步可用）**，采用免越狱 W^X 安全 VTable Hook + **7.3.1 AOT 静态桥接 ABI v2（`__ARK_TEXT` RX + `__ARK_DATA` RW，`inline=84 / gates=6 / imm=3 / vtable=632`）** + **静态 FMOD C++ / `AudioProviderFMODiOS` 音频控制** + **`CS_DEBUGGED` 自适应运行态探测**架构，默认启用单二进制聚合（`ARK_MONOLITHIC_BUNDLE=ON`），提供原生 macOS 编译与 Windows/Linux 交叉编译支持，并可通过 `ark_patcher.py patch-ipa` 直接注入未加密 `.ipa` 生成待签名安装包；全部 8 扩展、练习模式倍速/A–B 循环、自制曲导入、校准沙盒与主题皮肤已在 vPhone iOS 27.0.1 联调通过。

### 设计方向

相比直接修改 `libcocos2dcpp.so` 字节或手工改 Smali，本项目希望把二进制适配、Hook 管理、脚本沙箱与具体 Mod 逻辑拆分开：

- **游戏内管理**：内置 `ark.mod_manager`（**v1.2.1**）模块化面板（随加载器内嵌源码启动、字体与脚本独立编译、独立 16 MiB Lua VM、自动跟随游戏切换简/繁体中文、默认隐藏无配置项扩展、内置 `L2-Semibold.ttf` 仅限定在 `ark.mod_manager/*` 私有作用域不覆写原版游戏字体），提供 Mod 与第一方扩展列表、启停、热重载（含操作忙碌 `busy` 提示）、权限查看、各扩展与声明式设置页、120Hz 性能浮窗、节点树 Inspector、事务型一键备份/恢复（默认 v1 / 可选 v2 SHA-256）以及启动崩溃时的安全模式与逃生门提示。
- **双端与 Wasm / WebView 开发接口**：支持 **Lua 5.4.7 脚本 Mod**（每 Mod 独立 Lua VM，**49 个命名空间 / 846 个函数**，含 `ark.webview` 离线原生前端 UI、`ark.reflect` 受控反射、`ark.wasm` 混合调用、`ark.parser`/`ark.object` 解析器扩展、曲库原子事务与内置只读 `ark_stdlib` 9 模块）、**纯解释态 WebAssembly（WAMR 2.4.6）Mod**（双端免重签热重载）与 **C11 / C++20 原生 Mod**（C-ABI v2.2 / **31 张接口表 / 528 个 C 函数**，含 `ark:webview`、`ark:json`、`ark:binding_meta`、`ark:shadow_vtable` v1.2、`ark:dispatch`、`ark:event_v2`、`ark:platform_bridge` v1.5、`ark:diagnostics` v1.1 与 `ark:runtime_services` v1.8），并生成 LuaLS 类型补全文件。
- **多版本绑定管理**：使用 `bindings/arkbind/*.arkbind` 单源生成布局与视图字段，并通过 **Schema v3.1** GNU Build-ID / `LC_UUID` 绑定档案（`BindingProfile`，含网络环境元数据，兼容外部 Schema v2/v3）集中管理符号、偏移与 AOT 位点需求，降低随游戏更新时的迁移工作量。

---

## 当前包含的功能域

> 说明：以下功能已在仓库代码与宿主机单测中接入，但真机覆盖范围和边界兼容性仍在持续测试中。

| 领域 | 说明 |
| :--- | :--- |
| **打歌与遥测** | 判定事件与 `delta_ms`/UR 统计、3D 投影坐标、活跃音符查询、判定框批量绘制、输入手势辅助 |
| **谱面与时间轴** | `AffDocument` AST 读写、4 阶段谱面编译钩子、自定义音符管线、A–B 循环练习、Seek、倍速与流速补偿 |
| **UI、WebView 与图形** | 内核离线原生 WebView 子系统（`ark.webview` / `ArkWebViewAPI`，零联网沙箱、`/ _ark/vfs/` 媒体路由与声明式设置页）、托管式 Cocos2d-x 节点操作、`.csb` 加载拦截与补丁、`DrawNode` 矢量绘制、GLSL 着色器、主题与 `.mo` 本地化覆写 |
| **曲库、解析与资源** | 优先级 VFS 路径覆写、资产来源查询与作用域缓存失效（`describe_asset` / `invalidate_scope`）、授权目录监听（`watch_store`）、主题贴图缓存与 4K/6K 同步恢复（`ark.theme.restore`）、曲库原子事务与撤销（`ark.catalog` / `ark_stdlib.data`）、解析器接管与统一 IR（`ark.parser` / `ark.object` / `ark_stdlib.parser_kit`）、FMOD 音频与特殊天键音效解析器 |
| **独立扩展模块** | **8 个独立编译的 C-ABI 第一方扩展**：展示组（`live_art`、`world`、`partners`、`story`）、游玩组（`modes`、`replay`）与可选网络运维组（`diagnostics`、`updater`），可在 ArkPatcher 便携图形打包器中按需勾选 |
| **安全与故障保护** | 6 类 Mod 分类（`VIS`/`HELP`/`FIX`/`FUN`/`HACK`/`EDIT`）、官方服域名检测、启动崩溃记录与安全模式、事务化更新回滚、Ed25519 签名 `.amod` 包工具 |

---

## 当前内嵌的绑定档案（Android & iOS，Schema v3.1）

启动时加载器会读取 Android `libcocos2dcpp.so` 的 GNU Build-ID 或 iOS `Arc-mobile` 的 Mach-O `LC_UUID`，并匹配 `bindings/profiles/*.profile.json`（内置 5 份档案均已升级至 Schema v3.1，含网络环境元数据，运行时继续兼容外部 Schema v2/v3）：

| Profile ID | 对应版本 | 目标架构 | 已核验符号项 | 虚表槽 | 结构体偏移 | 代码补丁 |
| :--- | :--- | :--- | :---: | :---: | :---: | :---: |
| `android-arm64-74c3213a` | `6.x` 基线（含 6.15.0） | Android `arm64-v8a` | 203 | 169 | 355 | 4 |
| `android-arm64-831159a0` | `7.3.1` 国际服 | Android `arm64-v8a` | 219 | 169 | 364 | 5 |
| `android-arm64-bddf7389` | `7.3.1c` 国服 | Android `arm64-v8a` | 220 | 169 | 364 | 6 |
| `ios-arm64-c2e0da47` | `6.15.0` | iOS `arm64` (Mach-O) | 203（VTable 模式） | 169 | 355 | 4（VTable 模式） |
| `ios-arm64-e0598f23` | `7.3.1` | iOS `arm64` (Mach-O) | **258 / 260（含 41 个 FMOD/AudioProvider 静态符号，AOT 静态桥接）** | 169 | 364 | **5（AOT 门控）** |

::: info 本地档案覆盖
若需测试其他游戏版本，可将经人工核对后的 `*.profile.json` 放入加载器数据目录 `<base_files_dir>/profiles/` 下重启测试。可在 Lua 中调用 `ark.registry.host_profile()` 查看当前生效的 Profile 与能力状态。
:::

## 下一步阅读

- 了解分层设计与内部模块组织：[项目架构与实现说明](/guide/architecture)
- 从源码编译并运行测试：[构建与验证指南](/guide/quickstart)
- 编写 Lua 或 C++20 Mod：[Mod 开发入门与清单规范](/guide/mod-development)
- 查阅 Lua 与 C-ABI 接口列表：[双端 SDK API 总览](/api/)
