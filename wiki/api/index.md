# 双端 SDK API 总览与约定

ArkModLoader 的公开接口由 **`sdk/idl/*.yaml`**（30 个契约域）统一描述，并通过脚本同步生成 **Lua 5.4.7 SDK**、**原生 C-ABI v2.2 / C++20 头文件**与本 Wiki 文档。

::: warning Beta 测试版说明（`3.2.0-beta`）
以下统计反映仓库 `3.2.0-beta` IDL 中的基线定义；部分接口（尤其是新增扩展域与 `experimental` 接口）的实际运行表现仍可能随反馈微调。
- **Lua SDK（`loader_api 1.2.0`）**：49 个命名空间、846 个函数、17 个根常量（另附内置只读 `ark_stdlib` 9 模块）
- **原生 C-ABI（`v2.2`，严格兼容 `v2.0`）**：31 张接口表、528 个 C 函数、21 个枚举
- **领域事件目录**：23 个跨 C++ / C ModBus / Lua 事件
:::

---

### 3.2.0-beta 原生离线 WebView UI 子系统、曲库/音频/触控 SDK 扩展与星曜曲库 (`ark.chart_studio` v1.3.0)

- **内核离线 WebView 子系统（`ark.webview` / `ArkWebViewAPI` v1.0）**：新增双端零联网系统原生 WebView 引擎（Android `WebView` + iOS `WKWebView`、`ark-mod://` / `https://ark-mod.invalid/` 虚拟路由与严格 `connect-src 'none'` CSP、受控 `/_ark/vfs/` 媒体白名单优先探测 `cb/active/`、4 MiB 载荷上限与显式错误回包、`window.arkWeb` 异步 JSON-RPC 桥、`ark:revealed` 显示同步事件、iOS 动态 `AVAudioSession` 混音共存与 `--ark-safe-*` 安全区注入、打歌自动隐藏与崩溃回退）；[`ArkWebViewAPI`](/api/c-abi-runtime#arkwebviewapi) 纳入运行时服务表（12 表），C-ABI v2.2 共 **31 张表 / 528 个 C 函数**，Lua SDK 增至 **49 命名空间 / 846 函数**。详见 [离线 WebView UI 前端开发](/guide/webview-ui)。
- **曲库隐藏/排序、BGM 接管、节点触控拦截与资产修补**：新增 `ark.catalog.{set_pack_hidden,is_pack_hidden,list_hidden_packs,set_pack_order,get_pack_order,get_difficulty_unlocks}`（含 `SongDatabase` 启动延迟恢复队列化挂载）、`ark.audio.{acquire_bgm_control,release_bgm_control,stop_all_bgm}`（同步修复 iOS 静态 FMOD `play_bgm()` 静音）、`ark.ui.{set_font,tap_node,intercept_node_tap,remove_node_interceptor}`、`ark.history.list_native_bests` 与 `ark.platform.{copy_import_file,store_patch_file}`（`storage.data_dir()` 导入路径扩展）。
- **内置管理器（v1.2.1）、声明式设置与桌面预览**：内置 `ark.mod_manager` 与 `SettingsUiInjector` 默认保持经典原生 CocosUI，同时在工具箱提供一键切换至浅紫/深紫原生风格离线 WebView 现代界面与 `WebSettingsRenderer`；新增 `ark preview-web` 桌面离线预览服务器与 `ark dev --watch` Web 资源热同步。
- **星曜曲库 (`ark.chart_studio` v1.3.0) 纯 WebView 现代音游工坊**：移除旧 CocosUI 绘制，全量采用离线 WebView 双层曲包画廊 → 曲目舞台，支持自定义分区标签、长按悬浮栏与 FLIP 拖放排序同步原版、Arcaea 7.3 `INS` 与全 Side/锁定标识、缺失难度自动跨曲跳转至排序首曲（空难度禁用）、单曲/多包智能导入预览、可调音量晶莹音效 + FMOD 试听进度条以及小屏横屏/灵动岛安全区适配；宿主机 CTest 增至 **276/276**。

### 3.1.0-beta 曲库原子事务、解析器接管/统一 IR、授权资源监听、自选目录导出与模拟器自动化套件

- **数据编辑与原子事务（E1）**：新增 `ark.catalog.{get_revision,hot_update_song,validate_changes,apply_changes,undo_changes,invalidate}` 与内置只读标准库 `ark_stdlib.data`（`open`/`schema`/`query`/`begin_transaction`/`patch` 配合 `data.DELETE` 与 `data.NULL`/`commit`/`undo`/`recover`），支持父包环检测、精确 JSON Pointer 校验、失败全量回滚与原生 `Song*` 安全原地更新。
- **解析器完整接管、统一 IR 与受控对象（E2）**：新增 `ark.parser.*`（24 个函数，覆盖 `observe`/`transform`/`extend`/`replace` 四种模式、`call_next`/`call_original`/防递归与 7 层诚实能力诊断）、`ark.object.*`（8 个函数，代次句柄生命周期管理）及内置只读标准库 `ark_stdlib.parser_kit`，接入 `LiveCatalogService`、`SongSelectService`、`ark.play.launch` 与 `ChartCompilationService` 真实消费端。
- **授权资源监听、资产来源与主题/6K 缓存失效（E3）**：新增 `ark.platform.{watch_store,unwatch_store,poll_store_watches}`（授权目录边界隔离、按 `key` 热重载去重、Mod 卸载自动注销）、`ark.vfs.{describe_asset,invalidate_scope}`（资产来源/脱敏与作用域 `FileUtils`/`TextureCache` 刷新），以及主题切换/恢复自动 `TextureCache` 失效与 `ark.theme.restore`（同步校验并还原 4K/6K 附加轨道与判定线）。
- **自选目录日志导出修复**：[`ArkPlatformBridgeAPI`](/api/c-abi-runtime#arkplatformbridgeapi) 升级至 **v1.5**（`export_file_to_directory`）、[`ArkDiagnosticsAPI`](/api/c-abi-extensions#arkdiagnosticsapi) 升级至 **v1.1**（`export_logs_to_dir` / `set_export_dir` / `get_export_dir`），C-ABI v2.2 共 30 张接口表 / **517** 个 C 函数。Android 通过 SAF（`ACTION_OPEN_DOCUMENT_TREE` + `ACTION_CREATE_DOCUMENT` 回退，零清单修改）、iOS 通过 `UIDocumentPickerViewController` 导出模式，同时覆盖诊断拓展、安全恢复面板与内置管理器工具箱，绕开受限系统禁止访问 `Android/data` 或 `/data/data` 的问题。
- **跨端模拟器自动化验证**：新增模块化测试 Mod（`tests/fixtures/sdk_310_emulator_test_mod/`）与 Android (`adb`) / iOS (`xcrun simctl`) 自动化测试脚本（`tools/run_emulator_test_suite.py`），宿主机 CTest 增至 **263** 项（250 独立用例 + 13 同进程套件），并在 Android 15 模拟器（Arcaea 7.3.1c）上通过全部 5 阶段（`boot` / `gl_ready` / `main_menu` / `song_select` / `gameplay`）**18/18** 实测（0 失败 / 0 崩溃）。

### 3.0.0-beta 初步的 iOS 可用性、静态音频引擎、`ArkRuntimeServicesAPI` v1.8 与运行时加固

- **初步的 iOS 可用性（Arcaea 7.3.1）**：新增离线静态虚表桥接兼容 iOS 17–27+ 硬件 TPRO 只读数据页，补全 iOS 静态链接音频引擎绑定与生命周期钩子（打通练习模式音频倍速、音高补偿、A–B 循环回跳/重建、菜单 BGM 隔离、波形提取与特殊天键音效覆盖），集中修复一批 iOS 7.3.1 绑定偏差引发的启动闪退、暂停页字体、谱面编译/渲染管线、自制曲热注册与文件导入暂存清理问题，并新增 iOS IPA `--app-name` / `--app-icon` 定制支持。
- **`ArkRuntimeServicesAPI` v1.8 与跨端稳定性修复**：[`ArkRuntimeServicesAPI`](/api/c-abi-runtime#arkruntimeservicesapi) 升级至 **v1.8**（C-ABI v2.2 共 30 张接口表 / **513** 个 C 函数，向后兼容 `v2.0`），新增 `settings_mod_get_option` / `settings_mod_get_float` / `settings_mod_set_option`；修复校准沙盒在影子虚表/静态桥接下退化为普通场景、重叠切场导致 `Hidden+` 无法关闭、练习面板安全区亮边与判定条宽屏拖拽边界受限等问题。
- **核心运行时解耦、并发保护与 IDL 加固**：拆分实时谱面与沙箱窄接口（运行时端口增至 **29** 个），引入无锁持有 `LifecycleGate` 串行化管理器事务与忙碌反馈，`LiveCatalogService` 统一曲包一致提交并将资源清理移交主线程；IDL 自动封送覆盖扩至 **678/764**（88.7%）并统一 Lua 整数边界校验，CTest 增至 **253** 项（240 独立用例 + 13 同进程套件）。

### 2.9.0-beta C-ABI v2.2、独立 Lua VM 隔离、事务型整机备份 v2 与默认 AOT 静态桥接

- **C-ABI v2.2 与每 Mod 独立 Lua VM**：发布 **C-ABI v2.2**（30 张接口表 / 510 个 C 函数，向后兼容 `v2.0`）：[`ArkShadowVTableAPI`](/api/c-abi-host#arkshadowvtableapi) v1.2 支持类型化 Around 回调，[`ArkHostLifecycleAPI`](/api/c-abi-host#arkhostlifecycleapi) v1.1 新增场景初始化事件，原生扩展进入 `ark_mod_init()` 前强制校验 `ark_mod_min_api_version`；每用户 Mod 分配独立 Lua VM（16 / 32 MiB，总上限 80 MiB；内置管理器独立 16 MiB VM）；APK/IPA 打包默认启用双端 AOT 静态桥接 ABI v2。
- **事务型整机备份 v2 与纯快照重载计划**：`full_backup.cpp` 实现两阶段原子日志（`.ark_restore/pending/plan.json`）、受检目录收集、存储/设置 RAII 写入暂停、可选 `schema_version = 2` 逐文件 SHA-256 校验（`docs/BACKUP_FORMAT.md`）与未来版本拒收保护；`reload_plan.cpp` 实现无副作用纯快照依赖重载与逆依赖卸载隔离，离线 `ark` CLI wheel 内嵌 Schema 区分安装错误（退出码 `3`）与用户清单错误（退出码 `1`）。

### 2.8.1-beta Lua 看门狗计费、原位 A-B 循环 Hold 虚化与管理器字体作用域修复

- **消除视觉/UI 遍历类 Mod 误触发看门狗**：`LuaVmCore::bounded_pattern_call()` 不再对无量词普通子串查找固定扣除 `2,000` 指令，改为按输入与模式长度线性计费，同时保持带量词模式的复杂度缩放计费与 ReDoS 上限保护。
- **修复原位 A-B 循环 Hold 长条虚化**：不重建场景的 Practice Mode A-B 循环回退时，同步重置 `LogicHoldNote` 锁存的 `started_flag` 并恢复未开始 `RenderHoldNote` 默认不透明度（`220`）与渲染管线基线，避免第二轮起 Hold 保持 50% 虚化。
- **收敛 Mod Manager 字体作用域**：移除 `ark:system_fonts` 对 12 条原版游戏 `Fonts/*` 路径的高优先级全局覆写，并将 `ark.mod_manager` 内置 `L2-Semibold.ttf` 严格限定在 `ark.mod_manager/*` 内供管理器与加载器 UI 使用，原版游戏字体保持原样并完全开放给皮肤/主题 Mod 自由覆写。

### 2.8.0-beta C-ABI v2.1、三层领域治理、大服务拆分与非阻塞 UTF-8 VFS

- **C-ABI v2.1 宿主原语与扩展清理**：新增 [`ArkHostJsonAPI`](/api/c-abi-host#arkhostjsonapi)（`ark:json` v1.0，12 个 RFC 8259 UTF-8 解析与字符串转义方法）与 [`ArkShadowVTableAPI`](/api/c-abi-host#arkshadowvtableapi) v1.1 `canonical_vtable_of()`；`ark.partners` / `ark.story` 全面迁移至规范虚表 API、`ark.updater` 清除内嵌私有 JSON 解析器并改用宿主 `ark:json`；各扩展按实际依赖精确声明 `abi_min`（`2.0` 或 `2.1`）。
- **三层领域治理与核心解耦**：全部 36 份 `module.yaml` 引入 `domain_tier`（`mechanism` / `game_adaptation` / `composition`），废除机械性模块数上限与行数门禁；`RuntimeHost` 与 `wasm_host_imports` 经 `IUiTreePort` 解耦具体 `UiTreeService`；`LiveCatalogService` 拆分为 `CatalogTreeAdapter` + Hook 安装单元，`HotReloadManager` 拆分为事务引擎、签名验证器与内置包供给器。
- **VFS 非阻塞 I/O 与全仓 UTF-8 路径**：`VirtualFileSystem` 引入极短持锁 `shared_mutex`（锁外执行全部磁盘探测）、独立场景映射锁、两代有界解析/目录缓存与 `dynamic_host_dir` 热目录标记；`core/` 与 `runtime/` 全量迁移至 `ark/core/fs_utf8.hpp`（`u8path` UTF-8 路径编解码），兼容含非 ASCII/CJK/Emoji 的跨平台路径。

### 2.7.2–2.7.4-beta 跨端安全边界、Schema v3.1 与 HAL 加固

- **Schema v3.1 网络环境与去硬编码（2.7.4）**：`BindingProfile` 新增可选 `network_environment` 元数据，`NetService` 按激活档案匹配官方 API 路径前缀并兼容未来 `8.x+`；`LiveCatalogService` 改由原包 `songs/packlist` 动态提取官方曲包保护集；Android 虚表原位原子写与 xOM 多 ELF 安全读、iOS `sizeofcmds` / `__ARK_TEXT` 校验及 `CrashBreadcrumb` 四态原子租约落地。
- **沙盒预算与信任边界加固（2.7.3）**：Lua 宿主共享指令预算、Wasm 批量内存操作与局部变量数计量；内置管理器随加载器内嵌启动、冲突 ID 标记 `ReservedIdConflict`、VFS 系统字体独立作用域、逆依赖序卸载及全链路 HTTP/ZIP/APK 更新校验。
- **ARM64 虚调用跳板与跨端稳定性（2.7.2）**：修复 ARM64 虚调用跳板 SIMD 寄存器保全与帧展开、Android/iOS 主线程桥接与 `SIGPIPE` 处理，以及 `--no-assets` 保留注入 Profile/Updater 配置。

### 2.7.1-beta 稳定性修复与打包增强

- **自制 BYD 离线解锁、权限引导、安全模式音频与默认路由修复**：`LiveCatalogService` 增加自定义曲目 `getSongDownloadStatus` 钩子以在离线环境下免登录游玩自制 BYD；`--no-assets` 补齐 `MANAGE_EXTERNAL_STORAGE` / `READ/WRITE_EXTERNAL_STORAGE` 权限与启动引导；安全模式下当存在必需 VFS 挂载时保留 FMOD 必要音频 VFS 重定向钩子消除死循环；默认社区路由自动剥离官方 API 旋转版本前缀；`ArkPlatformBridge.getHostAppInfoJson()` 补齐早期 Application 上下文回落。

### 2.7.0-beta 便携打包器、本地化与全链路稳定性升级

- **Mod Manager v1.2.1、中文字体与本地化**：`I18nThemeService` 实时探测游戏简/繁体中文语言并同步切换内置管理器与原生配置弹窗文案；`HotReloadManager` 自动原位升级内置管理器，并利用完整 30,890 字形 `L2-Semibold.ttf` 覆写游戏全部 CJK 字体路径消除繁体缺字；默认隐藏无配置项的第一方扩展。
- **核心稳定性与性能**：`SongListLayer` 单元格池越界防护（修复自制曲实时导入闪退）、`VirtualFileSystem` 目录懒索引与正负解析缓存、空白沙盒退出 FMOD 句柄双层守卫与 `AnomalyHookService` ABI 修正。
- **ArkPatcher Windows 便携图形打包器**：支持导入本地 Release ZIP / 目录与 GitHub Release 同步，可视化勾选 8 个第一方扩展中的任意子集，以及 Android `--no-assets` 打包选项。

### 2.6.0-alpha Android `0400` 只读私有 DCL 与 iOS `CS_DEBUGGED` 自适应

- **Android `0400` 只读私有 DCL**：新增受 `ark.mod_manager` 专属门控的 `ark.manager.{allow_unbundled_native_extensions,set_allow_unbundled_native_extensions,platform_security_status}`（默认关闭高风险授权）；开启后对 Ed25519 签名（`allow_native_code == true`）与 SHA-256 核验通过的 `.amod` 原生扩展执行 `fsync` → `close` → `chmod(0400)` 落盘至应用私有 `native_cache/<sha256>.so` 再 `dlopen`。
- **iOS `CS_DEBUGGED` 自适应运行态探测**：通过 `csops` 探测进程 `CS_DEBUGGED` 状态；常规免越狱环境保持 `wx-static-bridge` / `wx-vtable-only`，调试态切入 `cs-debugged-hybrid` / `cs-debugged-dynamic` 并以严格两阶段 W^X 解锁未覆盖位点回退（全仓 0 RWX，WAMR 保持纯解释态）。诊断 ZIP v2 同步导出 `platform_security.json`。

### 2.5.0-alpha 纯解释态 WebAssembly（W^X 安全）与混合 Mod

- **WAMR 纯解释器宿主**：双端严格零 JIT/AOT/RWX，默认单次回调 `2,000,000` 指令燃料与按 Mod 线性内存硬顶（默认 16 MiB、进程上限 64 MiB），加载期预检 Wasm 节表与有界运行时分配器抵御畸形字节码 OOM。
- **IDL 单源 Wasm 导入与 `ark.wasm.call`**：由 `sdk/idl/*.yaml` 统一生成 `ark` Host Imports 及 C/C++ Guest SDK（`sdk/wasm/`），支持同一 Mod 内 Lua 与 Wasm 共享二进制交换与批量 `DrawVertex[]` 提交；`ark new --wasm-cpp/--wasm-rust`、`ark build`、`ark pack` 与 `ark dev --watch` 完整打通。

### 2.4.0-alpha 开发工具链与诊断

- `ark dev --watch`、远程 RPC Inspector 与 DAP 源文件映射使用已有的 JSON-RPC 2.0 配对协议。使用步骤见 [打包与调试指南](/guide/packaging-debug)。
- `ark.manager.export_logs()` 生成诊断 ZIP v2，记录匿名 Mod 性能统计以及结构化启动、崩溃、绑定和能力快照。

### 2.3.0-alpha 玩法预览事务、`2.50×` 保调、搭档桥接、纹理/120Hz 治理与 Lua 内核瘦身

- **玩法资格快照、可确认预览事务、严格 A/B 区间与 `2.50×` 保调（`WP-2.3.0-A`）**：[`ArkGameplayAPI`](/api/c-abi-runtime#arkgameplayapi) 升级至 v1.6，新增 `get_eligibility`、`execute_preview_transaction`、`cancel_preview`、`prepare_segment_strict` 与对应 `ark.game.*` 接口；FMOD 级联双级 PitchShift DSP 开放至 `2.50×`，Stage-2 失败原子回滚至 `2.00×` 并经 `ark.audio.get_rate_status()` 诊断。
- **搭档世界步数倍率与合规原生展示桥接（`WP-2.3.0-B`）**：[`ArkPartnerSkillAPI`](/api/c-abi-extensions#arkpartnerskillapi) 升级至 v1.1，`ark.world` 仅在离线自定义世界地图生效搭档步数倍率（标准模式与卸载后严格 `1.0×`）；`ark.partners.{get_active_display,apply_native_display,restore_native_display}` 合规桥接搭档元数据并在卸载/切换模式时 100% 还原原文本。
- **移动端纹理显存治理与 120Hz 帧预算监控（`WP-2.3.0-C`）**：[`ArkUiTreeAPI`](/api/c-abi-runtime#arkuitreeapi) 升级至 v1.5，新增按 Mod 估算显存统计、64 MiB 软预算 LRU 淘汰与场景/卸载自动纹理 GC；`ark.manager.mod_metrics()` 新增 `last_frame_time_us` / `frame_budget_overruns`（单 Mod `> 2.0 ms` 触发 `TraceMarker`），内置管理器新增 `ui/perf_monitor.lua` 120Hz 性能浮窗。
- **Lua 内核破坏性瘦身（`WP-2.3.0-D`）**：移除已废弃 `ark.anim.*`（统一走 `ark.live_art.*`）、重复 `ark.mod_settings.*`（统一收口至 `ark.settings.*`）、遗留 `ark.mods.*`（统一走 `ark.dispatch.*` / `ark.events.*` / `require()`）以及顶层魔术场景代理对象与 `ark.Now`；Lua SDK 收敛至 45 命名空间 / 760 函数。

### 2.2.0-alpha 受控引擎反射 (`ark.reflect`)、内置 `ark_stdlib` 与薄机制内核冻结

- **`ark.reflect` 白名单反射与 Shadow VTable 钩子**：新增 `engine_reflect`（`ARK_CAP_ENGINE_REFLECT` / `ark.CAP_ENGINE_REFLECT`）权限与 `ark.reflect.{classes,describe,wrap,hook_vmethod,unhook}`；编译期彻底排除所有 `reflect(forbidden)` 类（`UserData` / `ScorePolicy` / `HttpClient`），托管 `ReflectRef` 不暴露裸指针地址；任何字段写入、变更方法调用或虚函数 Hook 均强锁 `ARK_SANDBOX_OFFLINE` + 不可逆 `NOT SAVED` + `OnlineSyncIsolator` 物理阻断 `*.lowiro.com`。
- **内置只读 `ark_stdlib`**：沙盒 `require("ark_stdlib.*")` 提供 `event_helpers`、`layout_presets`、`ui_components`、`theme_kit`、`practice_kit`、`text_edits` 六个纯 Lua 组合库及主入口 `ark_stdlib`（递归只读代理保护）；内核 `runtime/` 模块数量冻结于 `<= 27`。
- **6 个 `examples/` 示例升级**：全部示例升级至 `2.0.0` v2.x 范式（声明式 `mod.json` `settings`、`ark_stdlib`、`ark.node-ids`、`Safe Area`、`ark.ui.fields`、`Event v2`、`ark.dispatch` RPC 及 `.plist` 图集）。

### 2.1.0-alpha 节点字段、Event v2 与 Dispatch

- `ark.ui.fields(node)` 为每个 Mod 提供与节点生命周期绑定的 Lua 表。C++20 SDK 提供 `ark::Fields<T>`。
- `ark.events` 支持优先级、事件字段过滤与传播控制。`ark.dispatch` 与 `ArkDispatchAPI` 支持原生和 Lua Mod 之间的同步 JSON 请求。
- `ArkShadowVTableAPI` 提供离线沙箱中 ArkBind 白名单虚方法的实例与类级挂钩。

### 2.0.0-alpha 双端 AOT 静态桥接 ABI v2、ArkBind / Schema v3 与只读元数据导出

- **双端 AOT 静态桥接 ABI v2**：`core/include/ark/core/aot_static_bridge.hpp` 统一双端静态桥接格式，Android APK 打包新增 `--aot-bridge auto|on|off`（命中核验或 `--auto-adapt` 生成的 Profile 时写入 16KB 对齐的 RX/RW 段与 `PT_NOTE`），iOS 继续兼容读取旧版 ABI v1 静态桥接表。
- **ArkBind 与 Schema v3 档案**：`bindings/arkbind/*.arkbind` 单源生成布局、强类型视图字段、反射元数据与 AOT 位点清单；5 份内嵌 `BindingProfile` 迁移至 Schema v3（外部 Schema v2 档案保持兼容）。
- **只读绑定与桥接元数据 C-ABI**：新增只读 [`ArkHostBindingMetaAPI`](/api/c-abi-host#arkhostbindingmetaapi)（`ark:binding_meta` `v1.0`，`get_aot_bridge_status` / `query_class_metadata`），并在 [`ArkHostHookAPI`](/api/c-abi-host#arkhosthookapi)（升级至 `v1.1`）与 [`ArkHostBindingAPI`](/api/c-abi-host#arkhostbindingapi)（升级至 `v1.1`）中追加等效查询方法，同步更新 `sdk/cpp/ark_sdk.hpp` 与 `ArkAotBridgeKind` / `ArkAotBridgeStatus` / `ArkBindingClassMetadata` 类型定义。

### 1.5.0-alpha 逃生门、`ark.node-ids`、自动布局、声明式设置与模块化管理器

- **原生视图层逃生门与整机备份恢复**：启动前 3 秒多指/连击逃生手势与原生急救弹窗；`ark.manager` 新增整机备份/恢复与诊断导出（仅限 `ark.mod_manager` 调用）；Android `ACTION_SEND`/`ACTION_VIEW` 与 iOS `CFBundleDocumentTypes` 接力直投 `import/`。
- **语义节点、自动布局与 Safe Area**：[`ArkUiTreeAPI`](/api/c-abi-runtime#arkuitreeapi) 升级至 v1.3（`ark.ui.{get_by_id,set_node_id,get_node_id,list_node_ids,hit_test_node}` 与 `AxisLayout`/`AnchorLayout`）、[`ArkPlatformBridgeAPI`](/api/c-abi-runtime#arkplatformbridgeapi) 升级至 v1.4（`ark.platform.get_safe_area_insets`）。
- **声明式设置与沙盒 `require()`**：`mod.json` 支持 `settings` 与 `incompatibilities`；每 Mod 注入目录隔离的纯文本私有 `require()`，`ark.mod_manager` 升级至 v1.2.0 并拆分为 6 个模块。

### 1.4.0-alpha 可靠性加固、Android 去 RWX、单包聚合、`--auto-adapt` 与 `ark` CLI

- **可靠性与去 RWX**：`InstallTransaction` 幂等事务日志 v2、`MainThreadDispatcher` 代次取消、单一 `CapabilitySnapshot`；Android Hook 后端彻底消除 RWX 并支持 ARM64 xOM 只读映射。
- **单包聚合、自动适配与离线工具链**：新增 `-DARK_MONOLITHIC_BUNDLE=ON`（iOS 默认开启）、打包期 `--auto-adapt` 自动重定位与捆绑 Profile、统一 `ark` CLI（`tools/ark_cli.py`）、`.plist + .png` 图集打包器及 `<mod_id>/...` 私有 VFS 前缀。

### 1.3.1-alpha 启用第一方扩展配置与游玩/回放缺陷修复

- **第一方扩展配置与显隐控制**：内置 Mod 管理器（`ark.mod_manager` v1.1.0）自动为已加载并声明配置页的第一方扩展提供配置入口，并新增「第一方扩展显示」独立开关。
- **Autoplay、修饰符与谱面管线修复**：修复 Autoplay 自动击打 Tap/ArcTap、Hold/Arc 裁剪衔接与 `NOT SAVED` 锁存；`ArkChartPipelineAPI` 升级至 v1.1（`register_aff_preprocessor` / `register_sky_ranges`），修复 `ark.modes` 中 Mirror / Random / S-Random、天地翻转（`ark:sky_flip`）与上隐（Sudden+）/下隐（Hidden+）。
- **回放真实记录播放、管理页与搭档血条重建**：`ArkInputPipelineAPI` 升级至 v1.2（`ArkReplayJudgeEvent` 与回放时间轴控制）、`ArkGameplayAPI` 升级至 v1.5（`ArkGameplayGaugeContext` 与内存中临时搭档/技能/血条覆写）、`ArkRuntimeServicesAPI` 升级至 v1.6（`settings_ui_refresh` / `settings_ui_go_back` / `settings_ui_close`）。`ark.replay` 支持真实记录回放、暂停/返回键无阻塞交互、内置回放管理器及 `.arkrep` v2 搭档与血条重建。
- **iOS 打包器默认 Bundle ID 重命名**：`ark_patcher.py patch-ipa` 与 Android 对齐，默认将 `CFBundleIdentifier` 重命名为 `gem.arc.aml`（国服 `.cn` 为 `gem.arc.aml.cn`，可用 `--bundle-id` 或 `--keep-bundle-id` 覆写/关闭）。

### 1.3.0-alpha 新增网络运维扩展与打包改进

- **可选网络运维第一方扩展（`ark.diagnostics` / `ark.updater`）**：新增 `ark.diagnostics.*` / `ArkDiagnosticsAPI`（双会话日志、跨平台系统崩溃采集、本地导出分享与 128 KiB 断点续传 HTTPS 上报）与 `ark.updater.*` / `ArkUpdaterAPI`（Ed25519 验签社区自更新、L1 `.amod`/Profile 热更与 L2 本机 APK/IPA 重打包）。两者均完全可选并在 CrashGuard 安全模式下保持可用，详见 [社区更新与崩溃诊断（含服务器搭建）](/guide/ops-extensions-and-server)。
- **Android 打包器与底层表增量升级**：`ArkPlatformBridgeAPI` 升级至 v1.3、`ArkRuntimeServicesAPI` 升级至 v1.5（严格向后兼容 C-ABI v2.0）；`ark_patcher.py patch` 默认改包名为 `gem.arc.aml`，未打包 `libark_updater_ext.so` 时不注入 `REQUEST_INSTALL_PACKAGES` 与 `ArkApkUpdater` DEX。

### 1.2.0-alpha 运行时与扩展改进

- **动态立绘（`ark.live_art`）**：支持主菜单搭档容器自动识别与延迟自动挂载、呼吸/眨眼/陀螺仪视差及容器子节点存活校验；配套综合示例见 [`ark.theme.gemini_hakimi`](/guide/examples)。
- **选曲实时同步（`ark.song_select`）**：在 `SceneInitEvent` 后读取 `SongSelectState` 实时浏览态，使 `get_selection()` 与 `on_selection_changed()` 在切歌与切换难度时即时更新。
- **UI 树与音频加固（`ark.ui.tree` / `ark.audio`）**：对借用节点句柄增加存活树可达性检查以防止原生弹窗关闭后的 UAF 崩溃；`ark.audio.play_sfx_file()` / `set_sfx_volume()` 音量上限提升至 `4.0`。

### 1.1.0-alpha 新增接口

- 离线练习可用 `ark.game.set_no_fail()`、`ark.game.set_judgement_suppressed()`、`ark.game.prepare_segment()` 和 `ark.game.quit_to_song_select()`。可通过 `ark.registry.host_profile().capability_statuses` 检查当前 Profile 的原生能力。[玩法、时间轴与输入](/api/lua-gameplay)
- 曲库支持 `ark.catalog.set_pack_cover()`、`hot_update_pack()`、`hot_unregister_pack()` 和 `move_custom_song()`。UI 模态面板支持返回键回调和触点白名单。[曲库接口](/api/lua-charts-notes) · [UI 接口](/api/lua-ui-graphics)
- 高保真变速扩展可通过 `ark.audio.set_bgm_source_override()` 或 `ArkRuntimeServicesAPI` v1.4 的 `audio_set_bgm_source_override` 注册 BGM 源。替代音频须保留原音频的逻辑时长和跳转坐标。[Lua 音频接口](/api/lua-audio-storage) · [运行时 C ABI](/api/c-abi-runtime)

## 一、API 导航索引

### Lua 5.4.7 SDK（按功能域分组）

| 文档页面 | 包含命名空间 | 说明 |
| :--- | :--- | :--- |
| [核心、事件与场景](/api/lua-core-events) | `ark`, `ark.events`, `ark.scenes`, `ark.registry`, `ark.hooks`, `ark.dispatch`, `ark.reflect`, `ark.json`, `ark.wasm` | 版本与沙箱查询、生命周期事件、场景句柄、注册表自省、Hook 仲裁、跨 Mod 同步 RPC、受控引擎反射、JSON 与 Wasm 混合调用 |
| [玩法、时间轴与输入](/api/lua-gameplay) | `ark.game`, `ark.play`, `ark.results`, `ark.input_pipeline`, `ark.anomaly` | 打歌遥测、Seek/倍速/A-B 练习、3D 轨道与相机、判定框绘制、输入手势、异常演出 |
| [曲库、谱面与自定义音符](/api/lua-charts-notes) | `ark.catalog`, `ark.charts`, `ark.aff`, `ark.chart_pipeline`, `ark.notes`, `ark.song_select`, `ark.unlocks` | 自制曲注册、AFF AST 读写、4 阶段谱面编译钩子、自定义音符、选曲视图控制 |
| [UI、WebView、图形特效与立绘](/api/lua-ui-graphics) | `ark.ui`, `ark.webview`, `ark.ui.csb`, `ark.ui.tree`, `ark.gfx`, `ark.fx`, `ark.live_art`, `ark.theme`, `ark.i18n` | Cocos2d-x 节点与 DrawNode、原生离线 WebView 前端与 JSON-RPC、CSB 补丁、GLSL 着色器、Tween 动效、动态立绘、主题与 `.mo` 本地化 |
| [音频、VFS 与存储设置](/api/lua-audio-storage) | `ark.audio`, `ark.vfs`, `ark.storage`, `ark.settings`, `ark.history`, `ark.profile` | FMOD 音频与 SFX 解析器、VFS 挂载、每 Mod 存储、统一 Mod/原生配置页、离线历史与档案 |
| [剧情、世界、搭档、段位与回放](/api/lua-extensions) | `ark.story`, `ark.world`, `ark.partners`, `ark.modes`, `ark.replay` | 由独立第一方扩展提供的剧情/VN、离线 World、搭档技能、段位/修饰符与回放接口 |
| [平台、网络、更新诊断、IPC 与管理器](/api/lua-system-net) | `ark.platform`, `ark.net`, `ark.diagnostics`, `ark.updater`, `ark.ipc`, `ark.manager` | Android/iOS 弹窗/表单/SAF/ZIP、沙箱 HTTP/下载/社区服路由、诊断日志与自更新、本地回环 IPC、管理器接口 |

### 原生 C-ABI v2.2 & C++20 SDK

| 文档页面 | 涵盖内容 |
| :--- | :--- |
| [C-ABI v2.2 与 C++20 指南](/api/c-abi-overview) | 三导出入口、`HostClient`、`import_api<T>`、RAII 订阅、`ArkValue` 封送与二进制事件解包 |
| [宿主内核接口表 (12 表)](/api/c-abi-host) | `ArkHostAPI`、`ArkShadowVTableAPI`、`ArkDispatchAPI`、`ArkEventV2API`、`ArkHostVfsAPI`、`ArkHostLifecycleAPI`、`ArkHostHookAPI`、`ArkHostBindingAPI`、`ArkHostBindingMetaAPI`、`ArkHostLuaBridgeAPI`、`ArkHostJsonAPI`、`ArkCapabilitiesAPI` |
| [运行时服务接口表 (12 表)](/api/c-abi-runtime) | `ArkGameplayAPI`、`ArkGeometryAPI`、`ArkChartPipelineAPI`、`ArkLiveCatalogAPI`、`ArkInputPipelineAPI`、`ArkUiTreeAPI`、`ArkGraphicsMediaAPI`、`ArkPlatformBridgeAPI`、`ArkWebViewAPI`、`ArkI18nThemeAPI`、`ArkRuntimeServicesAPI`、`ArkNetAPI` |
| [第一方扩展接口表 (7 表)](/api/c-abi-extensions) | `ArkLiveArtAPI`、`ArkPartnerSkillAPI`、`ArkStoryVnAPI`、`ArkModesAPI`、`ArkReplayAPI`、`ArkDiagnosticsAPI`、`ArkUpdaterAPI` |
| [领域事件目录 (23 事件)](/api/events-catalog) | 全部跨 C++ / C ModBus / Lua 事件的频率、线程要求与数据结构 |

---

## 二、通用标记说明

### 1. 稳定性等级 (`Stability`, ADR-003)
- <span class="ark-badge ark-badge-stable">stable</span> **stable**：常规接口，尽量在 `loader_api ^1.x` 内保持向后兼容（内测期间仍建议留意更新日志）。
- <span class="ark-badge ark-badge-experimental">experimental</span> **experimental**：实验接口，需在 `mod.json` 显式声明 `"experimental_apis": true`。
- <span class="ark-badge ark-badge-deprecated">deprecated</span> **deprecated**：预留给计划退役的兼容接口，不建议新代码使用（原 `ark.anim.*` 等历史冗余接口已于 `2.3.0-alpha` 彻底移除，当前版本 `deprecated` 计数为 `0`）。

### 2. 沙箱层级 (`Tier`)
- `standard`：标准模式与离线模式均可调用。
- <span class="ark-badge ark-badge-offline">offline</span>：仅在离线沙箱（`ARK_SANDBOX_OFFLINE`）下生效。
- <span class="ark-badge ark-badge-privileged">privileged</span>：需在 `permissions` 中声明并获授权。

### 3. 线程亲和性 (`Thread`)
- `main_gl`：需在 Cocos2d-x GL 主线程调用。
- `any`：可在任意回调中调用。

### 4. 运行时能力探测示例

```lua
local ver = ark.get_version()         -- "3.2.0-beta"
local bid = ark.get_build_id()
local mode = ark.get_sandbox_mode()   -- "standard" 或 "offline"

local hp = ark.registry.host_profile()
if hp and hp.capability_statuses and hp.capability_statuses.gameplay_camera then
    local cam = hp.capability_statuses.gameplay_camera
    if not cam.active then
        ark.log("warn", "3D 相机能力已降级: " .. tostring(cam.reason))
    end
end

local meta = ark.registry.api_metadata("ark.game", "stable")
```

---

## 三、Lua 根常量 (`ark.*`)

| 常量名 | 类型 | 语义说明 |
| :--- | :---: | :--- |
| `ark.JUDGE_MAX_PURE` | `integer` (`0`) | 音符判定：大 Pure（±25ms） |
| `ark.JUDGE_PURE` | `integer` (`1`) | 音符判定：小 Pure（±50ms） |
| `ark.JUDGE_FAR` | `integer` (`2`) | 音符判定：Far（±100ms） |
| `ark.JUDGE_LOST` | `integer` (`3`) | 音符判定：Lost（漏击） |
| `ark.EARLY_LATE_NONE` | `integer` (`0`) | 偏差方向：无（精确或 Lost） |
| `ark.EARLY_LATE_EARLY` | `integer` (`1`) | 偏差方向：Early（偏早） |
| `ark.EARLY_LATE_LATE` | `integer` (`2`) | 偏差方向：Late（偏晚） |
| `ark.CAP_LOCAL_IPC` | `integer` | 权限位标志：`local_ipc` |
| `ark.CAP_AUDIO_CONTROL` | `integer` | 权限位标志：`audio_control` |
| `ark.CAP_SONG_SELECT` | `integer` | 权限位标志：`song_select` |
| `ark.CAP_NET_ROUTE` | `integer` | 权限位标志：`net_route` |
| `ark.CAP_NATIVE_HOOK` | `integer` | 权限位标志：`native_hook` |
| `ark.CAP_PLATFORM_UI` | `integer` | 权限位标志：`platform_ui` |
| `ark.CAP_FILE_IMPORT` | `integer` | 权限位标志：`file_import` |
| `ark.CAP_TIMELINE_CONTROL` | `integer` | 权限位标志：`timeline_control` |
| `ark.CAP_COMMUNITY_SERVER` | `integer` | 权限位标志：`community_server` |
| `ark.CAP_ENGINE_REFLECT` | `integer` | 权限位标志：`engine_reflect`（白名单引擎反射；写入/Hook 强锁离线沙箱与 `NOT SAVED`） |
