# 更新日志 (Changelog)

本文档记录 **ArkModLoader** 内部测试阶段的主要变更。

> **版本递增约定**：凡涉及加载器代码变动均需同步递增版本号——小规模修复递增修订位（`x.x.o`），较大规模功能或架构改动递增次版本位（`x.o.x`）。

---

## [3.2.0-beta] — 2026-12-15

### 内核原生离线 WebView UI 子系统（Android / iOS）
- **零联网安全沙箱与内核服务（`runtime/webview_service/`）**：新增纯 C++ 无 Lua 依赖的 `WebViewService`（`IWebViewPort`，运行时端口增至 **31** 个；内核模块增至 **28** 个；SDK 契约域增至 **30** 个）。双端原生复用系统 WebView（Android `android.webkit.WebView` + `ArkWebViewBridge.java`，iOS `WKWebView` + `WKURLSchemeHandler` + `WKContentRuleList`），零第三方引擎体积膨胀；采用虚拟协议拦截（`ark-mod://<mod_id>/...` / `https://ark-mod.invalid/<mod_id>/...`）与强离线 CSP（`connect-src 'none'`），彻底阻断外网与官方服务器访问、跨 Mod 目录穿越及 `.lua`/`.so`/`.dylib`/`.dex` 等可执行脚本扩展名；支持受控 `/_data/` 只读数据访问与受控 `/_ark/vfs/` 媒体白名单路由（需 `ARK_CAP_VFS_OVERLAY` 能力，双端优先探测 `cb/active/` 热更包内容目录再回落原生包资产，修复 iOS 7.x 曲包封面与曲绘读取）。
- **双端时序、音频共存与安全区适配**：放宽 WebView 单次消息载荷上限至 `4 MiB` 与并发槽位上限，并在回包超限或失败时向前端显式回传错误避免静默悬挂；Android 侧通过 `postVisualStateCallback` + `postOnAnimation` 对齐合成帧提交后派发 `ark:revealed` 消除闪屏与二次进入掉转场；iOS 侧以零额外 dylib 依赖的动态 Objective-C 运行时配置 `AVAudioSession`（`Playback` + `MixWithOthers`）及中断恢复监听（解决 WKWebView WebAudio 与 FMOD 互斥静音），修复 GL 线程 `get_safe_area()` 缓存并直接向 WebView 注入 `--ark-safe-*` px CSS 变量以适配灵动岛与异形屏。
- **C-ABI v2.2 & Lua 5.4 SDK 扩展（49 命名空间 / 846 函数）**：
  - 新增 `ArkWebViewAPI`（`ark:webview` v1.0，11 个 C 函数；C-ABI v2.2 保持严格向后兼容 `v2.0`，增至 **28** 头文件 / **31** 张接口表 / **528** 个 C 函数 / **21** 枚举）与 `ark.webview.*`（12 个 Lua 函数），内建 `window.arkWeb.{invoke,emit,on,ready,close,safeArea,initialData}` 异步 JSON-RPC 桥、游戏开局自动隐藏/防挡打歌、Safe Mode 熔断及渲染进程崩溃自动回调。
  - **官方曲包隐藏、原版排序同步与持久化恢复**：新增 `ark.catalog.{set_pack_hidden,is_pack_hidden,list_hidden_packs,set_pack_order,get_pack_order,get_difficulty_unlocks}` 并在 `live_status()` 中暴露 `hidden_packs`；隐藏仅从原生 `packs_order` 安全摘除而完整保留 `packs_by_id`（支持多 Mod 引用计数、最后可见包保护与卸载还原）；修复真机启动期 `SongDatabase` 未就绪时延迟恢复队列化挂载，解决导入自制曲重启后丢失。
  - **BGM 独占接管与 iOS 音频修复**：新增 `ark.audio.{acquire_bgm_control,release_bgm_control,stop_all_bgm}` 彻底消除多音轨叠加与回退残留；修复 iOS 静态链接 FMOD 在 `play_bgm()` / `resolve_bgm_provider()` 阶段通道尚未建立时误拦截导致试听与菜单 BGM 静音的问题。
  - **UI 节点触控拦截、字体定制、原生最佳成绩与资产修补**：新增 `ark.ui.{set_font,tap_node,intercept_node_tap,remove_node_interceptor}`、`ark.history.list_native_bests` 与 `ark.platform.{copy_import_file,store_patch_file}`，并将导入白名单安全扩展至调用 Mod 自身的 `ark.storage.data_dir()`（强制 256 MiB 上限、符号链接/可执行魔数拦截与 SHA-256 清单重算）。
- **内置 Mod 管理器（v1.2.1）与声明式设置页**：默认保持稳定经典的原生 **CocosUI** 入口（`SettingsUiInjector` 默认优先原生 CocosUI），并在工具箱提供一键切换至**与原生 `Dialog.csb` 色系对齐的离线 WebView 现代管理界面**及 `WebSettingsRenderer` 声明式设置页（完整支持 8 类控件、导入 Mod、已隔离重试、详细诊断信息与无闪烁二级菜单叠加）。
- **自定义 / 混合场景与开发者工具链**：支持 `mode = "scene" | "hybrid_scene"` 与 `ark.scenes` 生命周期对称联动；新增桌面离线预览服务器 `tools/webview_dev_preview.py`（`ark preview-web`，内置与真机一致的离线 CSP、`preview.mocks.json` 与调试检查器）、`ark dev --watch` Web 静态资源热同步、`examples/ark.webview_demo/` 及 [`docs/WEBVIEW_UI_GUIDE.md`](docs/WEBVIEW_UI_GUIDE.md)。

### 星曜曲库 (`examples/ark.chart_studio/` v1.3.0) 现代音游 WebView 曲库工坊
- **纯 WebView 双层音游视觉与交互架构**：移除不稳定的旧 CocosUI 渲染路径，全量采用离线 WebView 双层音游舞台（清透珠光浅色默认主题 + 暮光静谧暗色切换、中英双语一键切换），并针对手机小屏横屏（`max-height: 520px`）与灵动岛安全区完成全分辨率响应式适配：
  - **Level 1 曲包画廊**：3:4 切角艺术铭牌、可编辑/新增/改名/隐藏/排序的顶部分类标签（不影响原版 `packlist`）、快捷合集卡片（`全部曲目` / `自制谱` / `星标收藏`）、长按悬浮操作栏（编辑/隐藏/二次确认删除）与手机桌面式 FLIP 拖动排序（防抖无回弹并实时同步原版选包顺序），以及官方包原生隐藏加灰提示与左下角返回主菜单。
  - **Level 2 曲目舞台**：左侧悬浮钻石曲绘展台（兼容全 Side 边条与 Arcaea 7.3 `INS` 深蓝紫特殊难度标签、本地最佳成绩读取、未解锁/未下载曲目锁定标识置底、无对应难度时点击难度栏位自动跨曲跳转至当前排序首曲且空难度自动禁用）、AFF 遥测分布条与交互式 FMOD 试听进度条、可自定义别名的快捷拓展坞及顶栏栏位显隐开关；右侧高对比度曲目轨条。
- **对称场景转场、音效与高兼容智能导入**：完善主菜单 ↔ 曲库对角晶体幕帘（封窗渲染 + 150ms 栅格化保持，修复 Android 二次进入掉动效）、音量可调的 8 类晶莹合成/原生音效及平滑循环 FMOD 试听；支持 ZIP / ARCPKG、单曲确认弹窗（可选非隐藏目标曲包并自动处理 `base` 冲突）与多曲/聚合 `songlist`/`packlist` 兼容修复、残缺曲目待补全队列、单文件热替换与序列化归一化（彻底修复稀疏整数键导致重启后导入曲目无法持久化保存的问题）。
- **质量门禁与验证**：新增 `test_webview`（7 项）与 `test_chart_studio_webview_frontend_end_to_end` 等集成用例，宿主机 CTest 增至 **276/276**（262 独立用例 + 14 同进程套件）全部通过，5 大域静态/ABI 审计与 11/11 生成物漂移门禁 0 错误。

## [3.1.0-beta] — 2026-12-14

### 曲库数据编辑、原子事务与 `ark_stdlib.data`（E1）
- 新增 `ark.catalog.{get_revision,hot_update_song,validate_changes,apply_changes,undo_changes,invalidate}` 与内置只读标准库 `ark_stdlib.data`（`open`/`schema`/`query`/`begin_transaction`/`insert`/`update`/`patch`/`remove`/`validate`/`commit`/`rollback`/`undo`/`recover`/`reload`/`invalidate`），以 `data.DELETE` 与 `data.NULL` 区分缺省、删除与 JSON null，保留未知嵌套字段。
- 支持同 ID 原地安全替换原生 `Song*`（防游玩中悬空指针）、两阶段校验+原子提交、中途失败全量回滚、父包环与精确 JSON Pointer 校验、`reject`/`cascade`/`reassign` 删包策略、按所有者撤销及 `CatalogChangedEvent` 选曲缓存失效。

### 解析器完整接管、统一 IR、受控对象生命周期与 `ark_stdlib.parser_kit`（E2）
- 新增纯 C++ 无 Lua 依赖的 `ParserExtensionService`（`IParserExtensionPort`，按职责拆分为 `service`/`pipeline`/`objects`/`consumers` 四单元）、Lua 投影层 `ark.parser.*`（24 项）与 `ark.object.*`（8 项），以及内置只读标准库 `ark_stdlib.parser_kit`（`ark_stdlib` 增至 **9** 个模块；Lua SDK 增至 **48** 个命名空间 / **818** 个函数；运行时端口增至 **30** 个）。
- 实现 `observe` / `transform` / `extend` / `replace` 四种解析模式（`replace` 零原生解析调用、失败显式拒绝不静默回退）、`call_next`/`call_original` 防递归守卫、统一 IR（支持非 JSON 自定义格式直接构造发布）、代次句柄对象生命周期与 7 层诚实能力诊断；接入 `LiveCatalogService`、`SongSelectService`、`ark.play.launch` 与 `ChartCompilationService` 真实消费端。

### 授权资源监听、资产来源查询、作用域缓存失效与主题/6K 同步恢复（E3）
- 新增 `ark.platform.{watch_store,unwatch_store,poll_store_watches}`（`platform_store_watcher.cpp` + `FrameTickEvent` O(1) 快路径，仅限调用 Mod 自身授权目录、按 `key` 去重防热重载重复触发、Mod 卸载自动注销）。
- 新增 `ark.vfs.describe_asset`（资产来源、归属校验、大小、mtime 与 `mount_generation`，非己方宿主路径自动脱敏）与 `ark.vfs.invalidate_scope`（按作用域刷新 VFS、`FileUtils` 路径缓存及 Cocos2d-x `TextureCache`）。
- 主题切换/清理/恢复自动清理 `TextureCache` 与重定向规则，新增 `ark.theme.restore(opts?)` 同步校验并还原 4K/6K 附加轨道（`img/track_extra_l*.png`、`img/track_extra_r*.png`）与判定线（`img/judgeline*.png`、`img/track_judgeline.png`）。

### 自选目录日志导出修复、模拟器自动化套件与一键发布打包脚本
- **`ArkPlatformBridgeAPI` v1.5 & `ArkDiagnosticsAPI` v1.1**（C-ABI v2.2 共 30 张接口表 / **517** 个 C 函数，严格向后兼容 `v2.0`）：新增 `ark.platform.export_file_to_directory` 与 `ark.diagnostics.{export_logs(dest_dir?),set_export_dir,get_export_dir,export_logs_to_picked_dir}`。Android 通过 SAF（`ACTION_OPEN_DOCUMENT_TREE` + `ACTION_CREATE_DOCUMENT` 回退，零 `AndroidManifest.xml` 修改）、iOS 通过 `UIDocumentPickerViewController` 导出模式，同时覆盖诊断拓展、安全恢复面板与内置管理器工具箱，解决受限系统禁止访问 `Android/data` 或 `/data/data` 目录的问题。
- 新增模块化自动化测试 Mod（`tests/fixtures/sdk_310_emulator_test_mod/`）、跨端运行器（`tools/run_emulator_test_suite.py`，支持 Android 多虚拟屏与 iOS `xcrun simctl`）及说明文档（`docs/EMULATOR_TESTING.md`）；宿主机 CTest 增至 **263** 项（250 独立用例 + 13 同进程套件），并在 Android 15 模拟器（Arcaea 7.3.1c）通过全部 5 阶段 **18/18** 自动化实测（0 失败 / 0 崩溃）。
- 新增一键发布打包脚本 `tools/package_release.py`：统一产出双端 Release 组件压缩包与散文件、`AMLoader` 品牌 + Patcher 默认图标预打包 APK/IPA、社区更新扩展格式（`release-manifest.json` + Ed25519 `.sig` + `.pub.json`）及 `SHA256SUMS.txt`。

## [3.0.0-beta] — 2026-12-13

### 初步的 iOS 可用性（Arcaea 7.3.1）
- **iOS 17–27+ 免越狱静态虚表桥与镜像识别**：修复注入框架或模拟器环境下的宿主主程序识别问题；扩展 AOT 静态桥接 ABI v2，在打包期为只读虚表槽生成离线静态分发桩，兼容硬件 TPRO 只读数据页保护，免越狱实现全场景、VFS、触控与全部第一方扩展运行。
- **iOS 音频引擎与练习模式支持**：补全 iOS 静态链接音频引擎绑定与生命周期钩子，修正音频参数传递、暂停状态兼容性及退出曲目时的句柄告警，正式在 iOS 端支持练习模式音频倍速、音高补偿、A–B 循环回跳/重建、菜单背景音乐隔离、波形提取及特殊天键音效覆盖。
- **iOS 绑定核验与多模块稳定性修复**：集中修复一批 iOS 7.3.1 绑定偏差引发的问题，解决启动/曲包检查闪退、暂停页练习按钮中文字体失效、谱面编译与渲染管线异常、自定义着色器与变形精灵创建异常、选曲列表刷新与自制曲热注册失败以及剧情视图读取错位等缺陷。
- **iOS 导入与品牌定制**：对齐 iOS 系统文件选择器暂存目录命名与取消状态处理，修复自制曲导入后无法自动清理暂存目录的报错；`ark_patcher.py patch-ipa` 与 ArkPatcher 便携图形打包器新增 `--app-name` / `--app-icon` 支持，自动生成多尺寸不透明应用图标并脱离原版图标索引。

### 跨端玩法修饰符、沙盒校准与示例 Mod 修复
- **校准沙盒兼容性修复**：改进影子虚表与静态桥接环境下的场景校验及待启动沙盒消费逻辑，修复判定条校准沙盒误退化为普通游玩场景并反复重试的问题。
- **`ark.modes` 配置同步与 `Hidden+` 无法关闭修复**：`ArkRuntimeServicesAPI` 升级至 **v1.8**（C-ABI v2.2 共 30 张接口表 / **513** 个 C 函数，严格向后兼容 `v2.0`），新增 Mod 设置项读写接口；修复离线状态晚于初始化时修饰符开关与滑块未自动恢复、互斥或复位操作未同步刷新设置页、练习重建等重叠切场后 `Hidden+` 无法正常取消以及音符不透明度基线未还原的问题。
- **示例 Mod 屏幕适配**：修复练习模式面板暗化背景在 iOS 刘海/底部安全区留白的问题，并放开判定条校准在宽屏/灵动岛设备上的左右边缘拖拽限制。

### 核心运行时解耦、并发安全与双语文档
- **窄接口解耦与实时谱面编辑保护**：拆分实时谱面与沙箱窄接口（运行时端口增至 **29** 个），统一谱面/滚速/BPM 独占写入与场景代次校验，防止切场或复用场景时误写并拒绝非法数值谱头。
- **生命周期串行化与曲库一致提交**：`HotReloadManager` 引入无锁持有的 `LifecycleGate` 串行化安装、删除、整机备份/恢复与重载操作，并在操作占用时提供 `busy` 忙碌提示；`LiveCatalogService` 将磁盘/封面回调移出数据锁并统一曲包提交流程，模组卸载经主线程 GL 调度器清理资源。
- **IDL 整数校验、模块瘦身与双语文档**：扩展 IDL 自动封送覆盖至 **678/764**（88.7%）并加固 Lua 整数边界校验；内置管理器字体与脚本独立编译打包（字体严格限定在管理器作用域）；多个大型运行时/扩展文件按职责拆分至千行以内；宿主机 CTest 增至 **253** 项（240 独立用例 + 13 同进程套件）；新增英文版 [`README_EN.md`](README_EN.md) 并在默认中文 [`README.md`](README.md) 顶部提供语言切换，同步更新 VitePress Wiki 与工程文档。

## [2.9.0-beta] — 2026-12-12

### C-ABI v2.2、独立 Lua VM 隔离与默认 AOT 静态桥接
- 发布 **C-ABI v2.2**（30 张接口表 / 510 个 C 函数，严格向后兼容 `abi_v2.0.lock.json`）：Shadow VTable v1.2 支持类型化 Around 回调，退役虚表保留三个 Director 帧周期；`ArkHostLifecycleAPI` v1.1 新增场景初始化事件，`partners` 与 `live_art` 改用原 `init()` 成功后的生命周期事件替代轮询；在 IDL 与 Wiki 中明确标注 `register_lua_scene_role` / `unregister_lua_scene_role` 保留槽位语义。
- 内置 `ark.mod_manager` 使用独立 16 MiB Lua VM；用户 Mod 各持独立 Lua VM（默认 16 MiB，可通过 `lua_memory_limit_mb` 声明 32 MiB，用户合计上限 80 MiB），跨 Mod Event 与 Dispatch 统一由宿主投递。
- APK 与 IPA 打包默认启用共享 **AOT 静态桥接 ABI v2** 并自动尝试适配未知 Build-ID / UUID；动态文本页回退仅在开发者构建选项 `ARK_DEBUG_ALLOW_DYNAMIC_TEXT_PATCH=ON` 下开启。
- 强制要求原生扩展在进入 `ark_mod_init()` 前导出 `ark_mod_min_api_version`，不兼容或缺失入口时在加载前拒绝并在诊断中同时报告所需与实际宿主 ABI；新增 `docs/adr/ADR-006-runtime-compatibility.md` 与 `docs/MIGRATION_3_0.md` 明确暂缓破坏性 C-ABI v3.0 升级及迁移回退契约。

### 事务型整机备份恢复、可选 v2 SHA-256 与写入暂停一致性
- 将完整备份导出与恢复重构至 `runtime/mod_discovery/full_backup.cpp`：恢复采用两阶段暂存与版本化原子日志（`.ark_restore/pending/plan.json`），提交失败自动回滚保留原文件与存活 Lua 环境；宿主启动先于目录创建与配置读取执行 `recover_interrupted_restore()` 收敛中断事务。
- 备份导出改用受检目录收集（`SecureZipWriter::collect_directory_entries_checked`），显式区分策略排除、合法空目录与 I/O 或符号链接错误，导出失败自动清理临时文件并保留已有归档。
- 新增可选 `schema_version = 2` 备份格式（规范见 `docs/BACKUP_FORMAT.md`），记录逐文件字节数与 SHA-256 摘要，恢复时强制校验完整性与无未声明额外文件；默认导出仍保持 `v1` 以兼容旧版退回，遇到未来备份或内部 `ARKDOC` 版本时保留原件并透传明确版本诊断。
- 备份导出与恢复接入 `ModStorageService` / `SettingsRegistry` 落盘与 RAII 写入暂停钩子（出错必恢复且在执行用户脚本前解除），并修复 `SettingsRegistry::reload_from_disk()` 恢复时缺失配置项残留旧内存值的问题；跨设备恢复按本机策略脱敏 `allow_unbundled_native_extensions` 并清理过期原生证明缓存。

### 纯快照重载计划、生命周期收拢与实例隔离
- 提取无副作用的 `runtime/mod_discovery/reload_plan.cpp`，单项重载按运行版本结合新旧依赖图计算影响范围、按逆依赖顺序卸载与隔离；识别受影响集合中的损坏清单避免误判为删除；管理器区分保存、激活失败与需重启状态，单项重载同步声明式设置。
- 拆分 `RuntimeHost` 装配路径与 UI 绘制；选曲、场景与异常服务状态归属实例并支持同进程多实例切换与接管。
- 平台异步任务在服务关闭时解绑回调、重建后丢弃旧请求并安全等待后台线程退出；Android 窗口按键转交已绑定的 GL 线程（未绑定、队列满或等待 50 ms 超时则交还系统）；扩大 Lua 原生回调与 IPC 保护调用边界，修复参数/结果显式报错被忽略与大浮点转整数越界。

### 离线 CLI 工具包、性能基准与静态/测试治理
- Python 工具包（`pyproject.toml`）随附清单 JSON Schema 资源，支持源码树外、中文/空格路径与只读 `site-packages` 离线安装；`ark` CLI 与 `tools/validate_schemas.py` 区分安装资源损坏（`ToolInstallationError`，退出码 `3`）与用户清单错误（退出码 `1`）；C++ `ModScanner` 与 Python 校验共享 14 份清单样本。
- 新增常驻基准程序 `ark_bench_mod_lifecycle`（独立进程多 VM 重载与峰值内存、大曲库直接曲包聚合 5.0×–7.4× 加速等价性对照、目录扫描与重载计划耗时）；减少局部重载时的无关全局 GC 与重复沙箱广播，`get_visible_packs()` 跳过完整歌曲行构造排序，`HotReloadManager::disable_most_recent_mod()` 复用当次目录扫描快照。
- 新增真实 Clang AST 边界与架构契约检查及 ASan/UBSan、TSan、只读 `installed_cli` CI 任务；拆分备份综合测试中不相关场景，清理无用旧代码与 4 条已有行为测试覆盖的重复 C++ 源码文本正则检查。

## [2.8.1-beta] — 2026-12-11

- 修复 `LuaVmCore::bounded_pattern_call()` 对普通字面量子串 `string.find` / `match` / `gsub` / `gmatch` 按每次调用固定扣除 `2,000` 指令导致视觉/UI 树遍历类 Mod（如 `ark.theme.gemini_hakimi` 在 `SongSelectScene` 轮询场景树）超过 250 次短子串匹配即误触发看门狗隔离的问题：无量词模式改为按实际长度计费（`16 + input_size / 32 + pattern_size`），带量词模式按复杂度缩放计费并保留 ReDoS 上限拦截。
- 修复不重建场景的原位 Practice Mode A-B 循环回退时 `Hold` 长条保持 50% 半透明虚化的问题：`LogicLongNoteView` 新增 `clear_started_flag()` 并在 `GameplayContext::rewind_long_notes_and_arc_groups()` 重置 `LogicHoldNote` 锁存的 `started_flag`（`0x91`/`0x99`），同时在 `seek_to_ms_impl()` 中将未开始 `RenderHoldNote` 不透明度恢复至默认 `220` 并同步刷新 `NotePipelineService::rebase_render_state()` 基线。
- 修复内置 `ark.mod_manager` 字体溢出到原版游戏内部的问题：移除 `HotReloadManager::mount_mod_assets()` 中优先级 `INT32_MAX - 100` 的 `ark:system_fonts` 12 路径全局字体覆写，并将 `ark.mod_manager` 的 `Fonts/L2-Semibold.ttf` 严格限定在 `ark.mod_manager/*` 命名空间内（仅服务于 Mod 管理器与加载器原生 UI），不再污染原版游戏 `Fonts/*` 路径，同时 `CocosNodeOps::set_text()` 尊重皮肤 Mod 已通过 VFS 提供的自定义字体。

## [2.8.0-beta] — 2026-12-11

### C-ABI v2.1 宿主原语与第一方扩展清理
- 新增宿主统一 JSON 解析器接口表 `ArkHostJsonAPI`（`ark:json` v1.0，12 个 RFC 8259 UTF-8 解析、arena 查询与字符串转义方法，配合 `ark/core/json.hpp` 精确 `int64_t` 解析）与 `ArkShadowVTableAPI` v1.1 `canonical_vtable_of()`；C-ABI 升级至 `v2.1`（30 张接口表 / 506 个 C 函数 / 20 个枚举，严格向后兼容 `abi_v2.0.lock.json`）。
- `extensions/partners` 与 `extensions/story` 迁移至 `canonical_vtable_of()`（彻底移除跨 DSO 裸 `vptr[-1]` 读取）；`extensions/updater` 删除内嵌 `MiniJson`/`MiniJsonParser` 私有实现并统一复用宿主 `ark:json`；全部 8 个第一方扩展及测试夹具按实际 ABI 需求精确对齐 `mod.json` `abi_min` 与 `ark_mod_min_api_version()`（`partners`/`story`/`updater` 为 `2.1`，其余保持 `2.0`）。

### 三层领域治理、大服务拆分与冗余审计/测试精简
- `schemas/runtime_module.schema.json`、`tools/gen_module_topology.py` 与全部 36 份 `runtime/**/module.yaml` 接入三层 `domain_tier`（`mechanism` / `game_adaptation` / `composition`）依赖治理，校验 `mechanism` 层不依赖 `ark_arcaea_bindings`，并清理 `registry_service` / `platform_bridge` 残留死依赖。
- 解耦 `RuntimeHost` 与 `wasm_host_imports` 对具体 `UiTreeService` 的直接依赖，统一经由 `IUiTreePort` 交互。
- 拆分巨石服务：`LiveCatalogService` 拆出 `bindings/game/catalog_tree_adapter.{hpp,cpp}` 与 `runtime/chart_service/live_catalog_hooks.cpp`；`HotReloadManager` 拆出 `install_transaction_engine.cpp`、`mod_trust_verifier.cpp` 与 `system_bundle_provisioner.cpp`。
- 清理 `tools/audit_sdk_static.py` 中机械性的模块数/行数上限与伪操作码正则，替换为高信号架构门禁（禁止 `extensions/` 裸 `vptr[-1]` 读取、全仓单一 JSON 解析器约束与 `RuntimeHost`/`UiTreeService` 解耦约束）；移除冗余重复的 C++ 测试用例与重复临时目录脚手架；移除无用 `.github/workflows/ci.yml`。

### VFS 非阻塞 I/O、两代缓存与全仓 UTF-8 路径
- 重构 `VirtualFileSystem`：以极短持锁 `shared_mutex` 仅在内存中收集挂载候选，将全部宿主文件系统探测（`directory_iterator` / `file_exists`）移至锁外执行；场景挂载拆分独立锁与代次计数；引入两代有界解析缓存（8,192 轮转）与目录索引缓存（2,048 轮转）、目录命中零二次 `stat` 以及 `VfsMountOptions::dynamic_host_dir`（已接入 `LiveCatalogService` 热导入目录）。
- 新增 `core/include/ark/core/fs_utf8.hpp`（`path_from_utf8` / `path_to_utf8` / `path_to_generic_utf8`），将 `core/` 与 `runtime/` 全部窄字符串路径构造与转换迁移至 UTF-8 安全接口并清理 3 处重复私有实现，补充 CJK + Emoji UTF-8 路径往返与高并发 VFS 读写压力测试。

### 文档与 Wiki 同步
- 同步全部 Wiki 页面（`wiki/api/*`、`wiki/guide/*`、`wiki/.vitepress/config.mts`、`wiki/index.md`）与 `README.md` 至 `2.8.0-beta` / C-ABI `v2.1` / Schema `v3.1`。
- 将早期历史规划与可行性研究文档归档至 `docs/archive/`，并将本地代码审查与交接文档移出版本库追踪并纳入 `.gitignore`。

## [2.7.4-beta]

- `BindingProfile` Schema v3.1 新增可选 `network_environment` 元数据（官方 API/Auth 源、精确路径前缀与版本标签），同步写入 5 份内置绑定档案。`NetService` 直接消费激活档案并支持未来 `8.x+` 版本，移除 Build-ID 与固定路径硬编码及无差别 `/词/数字` 截断。
- `LiveCatalogService` 移除 25 项硬编码官方曲包表，改为通过 `CatalogService::list_original_pack_ids()` 从原包 `songs/packlist` 动态提取官方曲包保护集（保留 `base`/`single`/`favorite` 兜底种子）；移除 `RuntimeHost::summary()` 中的 `"story"` 专项硬编码。
- 加固 Android 与 iOS HAL：Android 虚表写回改为原子写并按 `/proc/self/maps` 原始权限仅对 RELRO 恢复只读，支持多 ELF xOM 安全文件读、`read_mapped_text = q.rx_readable` 及多 Note 遍历；iOS 补齐 `extract_macho_uuid` 的 `sizeofcmds` 边界检查与 `__ARK_TEXT`/`__ARK_DATA` 权限区间校验；双端补齐动态 Hook 冲突拦截、`change.expected` 指令核对与回写失败时跳板页保全。
- `CrashBreadcrumb` 引入 `lease_state` 四态原子租约与无锁静态断言，消除高并发下空闲槽抢占导致的崩溃归因串味。

## [2.7.3-beta]

- Lua 宿主调用共享指令预算，限制协程、回收器和字符串模式的资源开销。Wasm 按批量内存操作大小计费，并限制模块累计局部变量数。
- 内置管理器从编译进加载器的清单和脚本启动。用户目录中与管理器或第一方扩展同名的 Mod 会收到 `ReservedIdConflict`。VFS 使用独立的系统字体作用域，Mod 按逆依赖顺序卸载。
- 收紧 HTTP 重定向、签名原生 Mod 验证、Updater 版本与渠道检查、Android 安装回调及 ZIP 解包校验。Android 桥接支持标准 UTF-8，便携打包器限制 WebView2 导航和 SDK 工具路径。

## [2.7.2-beta]

- 修复 ARM64 虚调用跳板的 SIMD 参数保全和帧展开。C-ABI `ArkVCallFrame` 仍为 184 字节。
- 修复 Android/iOS 主线程平台调用卡顿、iOS HTTP 超时后的状态生命周期和回环连接的 `SIGPIPE` 处理。
- Android `--no-assets` 保留本次注入的 Profile 和 Updater 配置。
- Android 与 iOS 构建校验全部 8 个第一方独立扩展，宿主 CTest 增加整套同进程运行。
- `ark.updater` 在关停时排空飞行中回调；Safe Mode 按实际 VFS 挂载状态放行必要音频重定向，内核 Hook 在生效前绑定转发槽。
- 修正 `wp230a` 测试中的合成 FMOD provider 生命周期，移除空转的 Boot-2 异步诊断和对应测试断言。

## [2.7.1-beta] — 2026-12-07

### 关键缺陷修复
- **修复自定义导入 `custom` 曲包内游玩 BYD 曲目提示「需要登录解锁」**：在 `LiveCatalogService` 中新增仅作用于自定义曲目的 `getSongDownloadStatus` 钩子，配合 `examples/ark.custom_importer` 启用 `byd_local_unlock = true`，彻底消除离线游玩自定义 BYD 曲目时触发远端下载校验弹窗的问题。
- **完善 Android `--no-assets` 存储权限声明与启动授权引导**：`tools/patcher/android_manifest.py` 与 `ark_patcher.py` 在 `--no-assets` 打包时自动补齐 `MANAGE_EXTERNAL_STORAGE`、`READ/WRITE_EXTERNAL_STORAGE` 及 `requestLegacyExternalStorage="true"`；`ArkPlatformBridge.java` 在启动阶段主动引导申请存储权限并在授权返回后派发 `ark.android.storage_permission_granted` 事件。
- **修复安全模式下的必要音频 VFS 重定向机制**：在 `NativeHookRegistry`、`FmodAudioService`、`AudioModule` 与 `RuntimeHost` 中引入安全模式必要内联 Hook 通道，当安全模式下存在必需 VFS 挂载时放行并保留 FMOD 音频 VFS 重定向必要钩子，避免剥离内置资源包在安全模式下触发音频加载死循环。
- **社区服默认路由自动剥离官方 API 旋转版本后缀**：`NetService` 在默认官方 API 路由转发社区服时自动剥离随游戏版本轮换的双段路径前缀（如 `/steeptennis/40`、`/concentrateavailable/43`），并兼容版本化官方主机（`arcapi-*`、`auth-*`），避免游戏小版本更新后转发路径失效。
- **早期 Application 上下文回落**：`ArkPlatformBridge.getHostAppInfoJson()` 增加 `ActivityThread.currentApplication()` 回落，确保启动早期即可正确读取 `app_version` 与 `package_id`。

---

## [2.7.0-beta] — 2026-12-06

### 跨端打包工作流
- **ArkPatcher Windows 绿色便携 GUI 与可视化扩展自选（`tools/patcher/portable/`）**：
  - 全新 WebView2 图形化打包器（`ArkModLoader.exe`），支持 APK/IPA 识别、偏移档案同步/导入/自动生成、社区更新源公钥与 APK 签名管理、自定义应用名与启动图标。
  - 新增**本地 Release 压缩包（`arkmodloader-{android,ios}-arm64.zip`）与本地 Release 目录导入**（与 GitHub Release 同步并列），自动识别全部 8 个第一方扩展，提供带中文名称、简介与实时计数的**可视化勾选卡片**及「全选 / 推荐核心 / 清空」快捷操作；本地手动添加的扩展同样支持逐项勾选启停。
  - 新增 Android **`--no-assets`（移除源 APK 内置 `assets/`）** 打包选项与按需 `MANAGE_EXTERNAL_STORAGE` 权限声明（`--external-resource-permission auto|on|off`）。

### 内置 Mod 管理器、中文字体与本地化
- **`ark.mod_manager` 升级至 `v1.2.1`**：
  - 随新版加载器启动自动原位升级（`HotReloadManager` 对比内置版本号自动覆盖旧版解压副本）。
  - **自动跟随游戏简体中文 / 繁体中文切换**：`I18nThemeService` 实时探测游戏当前语言（`zh-Hans` / `zh-Hant`），内置 Mod 管理器（`ui/l10n.lua` 及全部 6 个 UI 模块）与原生设置页注入配置弹窗（`SettingsUiInjector`）同步切换简/繁体文案。
  - 补齐 `ark.modes`、`ark.replay`、`ark.diagnostics`、`ark.updater` 等扩展配置入口，并默认隐藏无配置项的第一方扩展（`ark.world`、`ark.partners`、`ark.story`）。
- **彻底修复繁体中文缺字与 Mod Manager 字重**：
  - 保留 `ark.mod_manager` 完整 30,890 字形原版 `Fonts/L2-Semibold.ttf`（移除冗余的 `L2-Regular.ttf`，节省 10.56 MB 磁盘占用），并通过 `HotReloadManager` 为游戏内置全部 9 个子集化 CJK 字体路径（含 `NotoSansCJKtc-*.otf`、`NotoSansCJKsc-*.otf`、`L2-*.ttf` 等）统一建立高优先级 VFS 覆写，彻底消除繁体中文方块/缺字并保持粗细一致的 UI 字重。

### 关键稳定性、兼容性与性能优化
- **修复自制谱实时导入闪退（`SongListLayer` 单元格池越界）**：新增 `SongListLayerView::cell_pool_size()` 探测原生单元格池容量，`LiveCatalogService::refresh_song_list_gl()` 按当前难度过滤曲目并在 `ListUpdateTag::invoke` 中对超出池上限的行执行保护性截断（优先保留新导入自定义曲目），彻底消除导入大批自制曲触发原生列表重排导致的 `SIGSEGV`。
- **完善主题皮肤示例与结算状态读取**：完善 `ark.theme.gemini_hakimi` 独立「音符按键皮肤」开关、Cut-in/气泡自适应换行与结算页状态读取（支持 `ParallelGameResultScene` 与原生 `ResultDataView` 血条枚举对齐）。
- **修复部分 BYD 曲目异常钩子与空白沙盒退出闪退**：修正 `AnomalyHookService` `slot[161]`/`slot[162]` ABI 签名与返回值；修复空白沙盒退出后 `FMOD_ERR_INVALID_HANDLE` 崩溃（保留 `AudioManager` BGM 槽位所有权并在 `unload_bgm` / `unloadBGM` 增加空指针双层守卫）；FMOD 音频预载与 BGM 全面接入 VFS。
- **显著优化 VFS 与运行时热路径性能**：为 `VirtualFileSystem` 新增按目录懒索引、正负解析缓存、零分配路径规范化与 `**/suffix` 重写快路径；`AndroidStorageProvider::file_exists` 先检 `access(R_OK)`；为 `ChartCompilationService`、`LiveCatalogService`、`I18nThemeService`、`AnomalyHookService`、`FmodAudioService`、`VfsHookService` 及 `UiTreeService` 补齐无锁原子快路径。
- **离线沙盒策略调整**：离线游戏沙盒仅阻断官方服（`*.lowiro.com`）成绩与数据同步，不再将第三方社区服/ModNet 请求强制降级为 mock。

## [2.6.4-alpha] — 2026-12-04

- 修复流式下载误用 16 MiB 内存响应限制的问题。Android 和 iOS 的单文件流式下载上限统一为 128 MiB，社区更新按签名清单中的产物大小限制下载。

## [2.6.3-alpha] — 2026-12-04

- 修复练习模式 A–B 原地循环中，实心 Arc 在漏击后回跳到判定面前仍保持淡化的问题。回跳恢复原生透明度，同时刷新渲染流水线缓存。

## [2.6.2-alpha] — 2026-12-04

- 修复练习模式在出现 LOST 后执行 A–B 循环回跳会闪退的问题。重置计分时同步清零 LOST 影子值，区间判定与渲染抑制只处理可判定音符。
- 修复练习模式从第二轮起音符无法触摸判定的问题。回跳保留谱面定义的音符输入标记，区间外音符继续由判定状态屏蔽。
- 从主菜单或选曲界面启动空白校准时直接进入加载场景，禁用搭档技能弹窗。退出后恢复原界面，并保留选曲状态。
- 修复练习预览重复取消时的死锁、关闭 A–B 后区间外音符仍被屏蔽，以及校准返回后选曲状态和备用 Mod 管理按钮的恢复问题。
- Android 崩溃标记使用信号安全的方式记录 ARM64 寄存器，应用重启时输出记录。
- Android 已核实的 FMOD Provider 构建使用独立静态桥接四个音频生命周期钩子。
- 回放暂停菜单新增「回放进度」。支持反复前后跳转，并恢复该位置的判定、分数、连击和回放触控游标。
- 回放记录 Modes 修改器的参数，在隔离的回放场景中临时应用。默认关闭保存 NOT SAVED 回放，启用后这些回放带标记且不参与 PB。
- 回放沙盒顶部新增可切换的七类判定统计。Lua Mod 可以读取统计、单独隐藏内置 HUD 并绘制自己的界面。
- 练习模式的 A–B 循环默认重建原生场景，可开启实验设置在同一场景内回跳。重建使用原生中途起播，跳过技能入场动画和音效。回跳与暂停预览恢复 timinggroup 的渲染活动状态、原生活动音符列表和 Arc 网格，保留暂停前的镜头与 6K 轨道状态。

- **全仓规范虚表（`ShadowVTableManager::canonical_vtable`）残留排查与修复**：
  - 修复 `runtime/graphics_service/graphics_media_service.cpp`（`set/get_sprite_quad_vertices`）、`runtime/gameplay_service/gameplay_context.cpp`（`resolve_chart_identity_locked`）、`runtime/gameplay_service/gameplay_seek.cpp`（`VisualControlHandler`、`LogicNote`、`ScoreState`、`UILayer` 虚表校验）、`runtime/gameplay_service/gameplay_track.cpp`（`classify_logic_note`）与 `runtime/ui_service/ui_tree_service.cpp`（`read_vptr`）中残留的裸对象首字 `vptr` 比较，统一经由 `ShadowVTableManager::canonical_vtable()` 查表，防止 v2 Mod 调用 `ark.ui.fields()` 或 `ark.reflect` 实例 Hook 后导致 Sprite 顶点修改、HUD 曲目识别、空白沙盒隐藏暂停键及音符分类静默失效。
  - 修复 `extensions/partners/plugin.cpp`（`VtableNextTable::lookup`）与 `extensions/story/plugin.cpp`（`VnCmdNextTable::find`）直接比对裸 `vptr` 的隐患：利用 `ArkRttiClassInfo::typeinfo_addr` 在非 MSVC Itanium ABI 上按影子虚表保留的 `vtable[-1]`（`std::type_info*`）回退匹配，实现零 C-ABI 变更的跨 DSO 影子虚表兼容。
  - 修复 `core/src/shadow_vtable_manager.cpp` 中对已追踪实例二次调用 `track()` 补挂 `on_destroy` 回调时未立即 `refresh()` 刷新影子虚表的问题。
- **真机 `onEnter()` 早于 `init()` 延迟初始化时序隐患排查与修复**：
  - 修复 `GameplayContext::get_eligibility()` 在 Arcaea `GameLoadingScene` 触发 `GameScene::onEnter()`（早于 `GameScene::init()` 构造 `GameModel` 约 1.3s）期间将合法单人局误判为 `mode_degraded` 导致练习模式暂停菜单缺失的问题，并同步增强 `examples/ark.practice/main.lua` 双阶段（`on_scene_enter` + `on_scene_init`）激活与复核。
  - 修复 `extensions/partners` 在 `on_scene_enter` 早于 `init()` 时 `apply_native_display()` 仅尝试一次即放弃的问题：在 `on_frame_tick` 中增加有界延迟重试（最多 180 帧）直至目标场景标签创建完成；同步将 `extensions/live_art` 非主菜单场景（`SongSelectScene` / `PartnerSelectDialog`）的延迟重试窗口从 90 帧扩大至 180 帧。
- **示例 Mod 体验优化**：
  - `examples/ark.practice`（`mod.json` / `main.lua`）将「变速音高补偿（`pitch_preserve`）」改为独立配置项并默认关闭（支持局内热切换）。
  - `examples/ark.theme.gemini_hakimi` 新增 `sync_songselect_overlay_visibility()`，在 `SongSelectScene` 内切换至曲包选择（`PackListLayer`）或打开设置/搭档/筛选弹窗时自动隐藏选歌锐评条与左下角星星挂件，消除曲包界面穿模残留。

## [2.6.1-alpha] — 2026-12-03

- **Android AOT 静态桥接与模拟器兼容性修复**：
  - 修复 `tools/patcher/elf_aot_bridge.py` 向 `libcocos2dcpp.so` 追加 `PT_LOAD` / `PT_PHDR` 段后未重定位 ELF64 Section Header 表（`e_shoff`）的问题：将 Section Header 表搬迁至新文件末尾并同步校验所有 `PT_LOAD` / `PT_PHDR` 位于 `new_shoff` 之前，消除 MuMu / Houdini ARM64 翻译层启动 `dlopen` 闪退。
  - 修复 `platforms/android/android_hal.cpp` 读取 `PT_GNU_RELRO` 映射范围时未按实际可读 `PT_LOAD` 截断导致页对齐尾边界越界（`relro_` 初始化失败、RTTI 索引 `total_classes=0`、9/27 模块降级）的问题，恢复 1099/1099 RTTI 类解析与 27/27 全模块就绪。
- **v2 范式 Mod（`ark.ui.fields` / `ShadowVTableManager`）黑屏修复**：
  - 在 `core/include/ark/core/shadow_vtable_manager.hpp` 与 `core/src/shadow_vtable_manager.cpp` 新增零锁快路径 `ShadowVTableManager::canonical_vtable()`，并在 `SceneLifecycleService`、`CocosNodeOps`、`CocosBridge::find_child_by_vtable` 与 `AnomalyHookService` 中统一使用规范原始虚表指针查表。修复 v2 皮肤/玩法 Mod（如 `ark.theme.gemini_hakimi` v2、`ark.practice` v2）在 `MainMenuScene::onEnter()` 提前调用 `ark.ui.fields(root)` 挂接影子虚表后导致后续 `MainMenuScene::init()` / `onExit()` / `cleanup()` 因 `vptr_map` 未命中而被跳过、进入主菜单全黑屏的问题。
- **主菜单「Mod 管理」按钮与「个性化设置」重合修复**：
  - 修正 Arcaea `7.3.1` / `7.3.1c`（Android `android-arm64-831159a0` / `android-arm64-bddf7389` 与 iOS `ios-arm64-e0598f23`）中 `MainMenuScene::customizeButton_` 偏移 `+8B` 漂移（Android `0x368`/`872` → `0x370`/`880`，iOS `0x328`/`808` → `0x330`/`816`）并同步刷新 `.facts.json` 与 `docs/API_BINDING_COST_GRAPH.md`。
  - 修复 `UiTreeService` 中 `MainMenu.csb` 钩子重复创建 `ark:main-menu/bottom-actions` 覆盖 `ark:main-menu/root`、预初始化回退横坐标（`28.0` → `148.0`）与早创建容器渲染顺序落后于 `customizeButton` 的问题，补充无名左下 `ui::Button` 结构回退识别；修复 `LayoutEngine` 在子节点显式调用 `set_scale()` 后被 `update_layout()` 重置回初始缩放的问题。

## [2.6.0-alpha] — 2026-12-03

- **Android `0400` 只读私有 DCL（`WP-3.0.0-A`，顺延 `2.6.0-alpha` 发布）**：
  - 新增 `PrivateNativeDclStore`（`runtime/data/private_native_dcl.{hpp,cpp}`）与 Android `getFilesDir()` 私有目录解析（`/data/user/0/<pkg>/files`）：对通过 Ed25519 签名校验（含 `allow_native_code == true` 与本地吊销清单 `amod_revocations.json`）、`loader_api`、`native_abi`、ELF64 AArch64 头校验及 SHA-256 核验的 `.amod` 原生扩展，按 `open(O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC, 0600)` → `fsync` → `close` → `chmod(0400)` → 原子 `rename` → `lstat` 严苛校验落盘至 `native_cache/<sha256>.so`，并由 `AndroidNativePlugins::load_private_dcl` 在 `dlopen` 前复验只读 `0400` 权限、UID 与 SHA-256 完整性，严守 Android 14+ Safer DCL 约束。
  - 新增默认关闭的高风险授权开关 `allow_unbundled_native_extensions`（持久化于 `mods_state.dat`，无签名备份导出自动排除原生二进制载荷、备份恢复严禁静默提权并清理过期证明），同步开放受 `ark.mod_manager` 专属门控的 `ark.manager.{allow_unbundled_native_extensions,set_allow_unbundled_native_extensions,platform_security_status}`（Lua SDK 扩充至 46 命名空间 / 764 函数）与内置工具箱二次确认入口。
- **非越狱 iOS `CS_DEBUGGED` 自适应运行态探测（`WP-3.0.0-A`）**：
  - 新增跨平台策略头 `core/include/ark/core/ios_debug_mode.hpp` 并在 `platforms/ios/ios_hal.mm` 中通过 `dlsym(RTLD_DEFAULT, "csops")` 探测进程 `CS_DEBUGGED` 标志（零私有 `.tbd` 链接依赖、探针失败默认 fail-closed）：常规免越狱环境保持 `wx-static-bridge` / `wx-vtable-only`（零运行时改码 + 纯解释态 Wasm）；探测到 `CS_DEBUGGED`（如 SideStore JIT / StikDebug / LiveContainer）时切入 `cs-debugged-hybrid` / `cs-debugged-dynamic`，AOT 静态桥接继续优先处理已覆盖位点，未覆盖位点以严格两阶段 W^X（`RW` → `sys_icache_invalidate` → 单向 `RX`，全仓 0 RWX）解锁动态回退，WAMR 始终保持纯解释态。
  - 诊断 ZIP v2 新增导出 `platform_security.json`，记录 Android 私有 DCL 开关/缓存计数与 iOS `CS_DEBUGGED` 模式及标志位。

## [2.5.0-alpha] — 2026-12-03

- Wasm Mod 使用 WAMR 纯解释器运行，支持燃料、线性内存与 Trap 隔离。通过同一 Mod 的 `ark.wasm.call` 可在 Lua 和 Wasm 之间传递二进制。
- `ark new`、`ark build`、`ark pack` 和 `ark dev --watch` 支持 Wasm。新增绘制 1,020 顶点的示例和解释器模糊测试。参见 [Wasm Mod 开发指南](docs/WASM_MODS.md)。

## [2.4.0-alpha] — 2026-12-03

- **WP-2.4.0-A** 新增 `ark dev --watch`，配对后可将通过 Schema 和 Lua 5.4 语法检查的文件增量提交到设备。远程 Inspector 查看节点语义 ID、设计坐标包围盒和 Event v2 监听链。VS Code 的 `modRoot` 将 `require()` 子文件及入口断点映射到本地源码，热重载保留断点。
- **WP-2.4.0-B** 重定位联合评分使用规范化 ARM64 控制流、RTTI 继承图、虚表邻居、字符串及浮点引用。多个合格候选会保持禁用，迁移报告记录禁用原因。
- **WP-2.4.0-C** `.amod` 支持本地 Ed25519 信任锚轮换和吊销。诊断 ZIP v2 导出结构化启动与崩溃状态、CapabilityGraph、ArkBind Profile 与 AOT 覆盖，以及最耗时的五个 Mod 回调统计。Mod 以包内编号关联，原始日志和配置由本地保留。

## [2.3.0-alpha] — 2026-12-03

- **玩法资格快照、可确认预览事务、严格 A/B 截断与 `2.50×` 保调管线（`WP-2.3.0-A`）**：
  - `ArkGameplayAPI` 升级至 v1.6（`0x00010006u`，strict append-only）：新增只读 `ArkGameplayEligibilitySnapshot`（`get_eligibility` / `ark.game.get_eligibility()`，统一上报 `normal_single` / `world` / `course` / `linkplay` / `special_scene` / `challenge` / `degraded` / `inactive` 与拒绝原因码）、可确认暂停预览事务 `ArkGameplayPreviewRequest` / `ArkGameplayPreviewResult`（`execute_preview_transaction` / `cancel_preview` / `ark.game.preview_seek` / `ark.game.cancel_preview`，基于单调 `(preview_id, scene_generation, chart_revision)` 拒绝过期乱序请求、失败原子回滚、音频保持暂停并不可逆锁存 `NOT SAVED`）以及 `prepare_segment_strict`。
  - 原地 `prepare_segment` 升级支持 A 前判定跳过与可选严格 B 截断（`strict_end_ms` / `ark.game.set_note_hide_after_ms`，覆盖 Tap、ArcTap 及跨 A/B 的 Hold/Arc 判定点，精确保留 `t == A` 与 `t == B`），并在低 FPS 帧越界时通过运行时判定门控阻断 `t > B` 的结算/爆发/音效。
  - 统一放开 `0.25×–2.50×` 变速保调管线：FMOD `compute_pitch_dsp_stages` 对 `(2.00×, 2.50×]` 与 `< 0.50×` 级联双级等比 `sqrt(1/rate)` PitchShift DSP；当 Stage-2 DSP 创建失败时自动原子回滚音频与谱面时钟至 `2.00×` 并经 `ark.audio.get_rate_status()` 上报诊断码 `pitch_dsp_stage2_failed`。`examples/ark.practice` 同步升级至 `2.50×`、`get_eligibility()` 与可确认预览事务。
- **搭档世界步数倍率与合规原生展示桥接（`WP-2.3.0-B`）**：
  - `ArkPartnerSkillAPI` 升级至 v1.1（`0x00010001u`），新增 `get_active_world_step_multiplier`、`get_display_override`、`get_selected_custom_display` 与 `ArkPartnerDisplayInfo`；`ark.world` 在 `ARK_SANDBOX_OFFLINE` 自定义世界地图结算中按需经 ModBus 动态导入并生效搭档世界步数倍率，标准模式/无激活技能/Mod 卸载时严格归零回落 `1.0×`，绝不触碰官方服世界进度。
  - 在 `bindings/arkbind/ui_game.arkbind` 补齐 `SongSelectScene`、`SelectedSongLayer`、`PartnerSelectDialog`、`PartnerSelectExpandedViewLayer` 只读反射元数据（`UserData` / `ScorePolicy` / `HttpClient` 保持编译期 `reflect(forbidden)`），`UiTreeService` 注入 `ark:partner/*` 与 `ark:song-select/partner-*` 语义节点 ID，`ark.partners.{get_world_step_multiplier,get_active_display,apply_native_display,restore_native_display}` 支持 `display_name`、`flavor_quote`、`skill_description` 与离线专属自定义三维数值展示，且在注销、取消选择、切换回标准模式、场景退出或 Mod 卸载时 100% 还原原文本。
- **移动端纹理内存治理与 120Hz 帧预算监控（`WP-2.3.0-C`）**：
  - `CocosBridge` 按 Mod 追踪图集与独立贴图的估算 RGBA8888 显存占用与活跃引用计数（图集多精灵零重复计费），支持软预算（默认 64 MiB）LRU 淘汰零引用纹理，并在场景退出（`cleanup_scene`）与 Mod 卸载（`remove_nodes_for_mod`）时自动回收并调用 `SceneLifecycleService::purge_texture_cache()`（`TextureCache::removeUnusedTextures()`）。`ArkUiTreeAPI` 升级至 v1.5（`0x00010005u`），新增 `get_handle_text`、`find_child_recursive_handle`、`get_texture_memory_stats`、`set_texture_memory_budget`、`purge_unused_textures` 及对应 `ark.ui.*` Lua 接口。
  - `ModResourceMetrics` 新增 `last_frame_time_us` 与 `frame_budget_overruns`（120Hz = `8.33 ms/帧`，单 Mod 帧回调超 `2.0 ms` 自动递增计数并发出 `ark.perf.frame_budget_overrun:<mod_id>` `TraceMarker`）；内置管理器新增 `ui/perf_monitor.lua` 跨场景 Safe-Area 120Hz 性能与纹理显存监控浮窗及工具箱快捷纹理清理入口。
- **Lua 内核破坏性瘦身与死代码清理（`WP-2.3.0-D`，破坏性变更）**：
  - **移除废弃 `ark.anim.*`**（15 函数）→ 统一使用 **`ark.live_art.*`**。
  - **统一 `ark.settings.*` 并移除重复 `ark.mod_settings.*`**（28 函数）→ `ark.settings.*` 默认面向当前 Mod 作用域，并支持可选 `mod_id` 及 `"@native"` 目标操作原生设置页。
  - **移除遗留 `ark.mods.*`**（9 函数及 `mods_lua_bind.cpp`）→ 跨 Mod 通信与模块化统一迁移至 **`ark.dispatch.*`**、**`ark.events.*`**、**`ark.manager.*`** 与沙盒 **`require()`**。
  - **瘦身 `ark.scenes.*` 与顶层场景代理**：移除 10 个顶层魔术场景对象（`ark.GameScene`/`ark.SongSelect`/`ark.Results` 等 24 个闭包代理）、4 个顶层场景别名、`ark.Now`、`ark.scenes.{bind,pop}` 与 `LuaSceneRoleSpec`；业务查询统一走直连域 API（`ark.game.*`、`ark.song_select.*`、`ark.results.*`、`ark.ui.get_by_id`、`ark.reflect.*`）。
  - 消除 `ipc_lua_bind.cpp` 重复 JSON 编解码与工作区确认死代码（`partners` 空 `BackgroundCharacter` 回调与非必要前置键、`modes` 空 `on_results_enter`、`history_service::escape_field`、`song_select_service::read_song_id_from_ptr`）；手写 Lua 编组代码由 `8,196 LOC` 降至 `7,101 LOC`（`audit_sdk_static.py` 上限收紧至 `<= 7,500`），Lua SDK 收敛至 **45 命名空间 / 760 函数**，全部 6 个 `examples/`、`ark.mod_manager`、`ark_stdlib` 与 177 项宿主机 CTest 同步重构并通过。

## [2.2.0-alpha] — 2026-12-03

- **白名单驱动受控引擎反射（`WP-2.2.0-A`）**：
  - 新增 `ark.reflect` 命名空间（`classes` / `describe` / `wrap` / `hook_vmethod` / `unhook`）与 `engine_reflect` / `ARK_CAP_ENGINE_REFLECT` 权限位及 `ark.CAP_ENGINE_REFLECT` 根常量。
  - `tools/arkbind_codegen.py` 在编译期彻底排除全部 `reflect(forbidden)` 类（`UserData`、`ScorePolicy`、`cocos2d::network::HttpClient` 等）并移除 `Access::Forbidden` 运行时枚举；静态审计新增反射红线门禁。
  - `ReflectRef` 托管对象严禁暴露裸指针地址、锁定 metatable 并带代次防 ABA 校验；`set`、非只读 `call` 与 `hook_vmethod` 在宿主层强制要求 `ARK_SANDBOX_OFFLINE`，立即锁存不可逆 `NOT SAVED` 并激活 `OnlineSyncIsolator` 物理阻断所有 `*.lowiro.com` 请求；Mod 卸载时自动回收 Shadow VTable 并完整还原原 `vptr`。
- **内置只读标准库 `ark_stdlib`、内核模块冻结与 6 示例 v2.x 升级（`WP-2.2.0-B`）**：
  - 新增 `runtime/lua_stdlib/`（`init`、`event_helpers`、`layout_presets`、`ui_components`、`theme_kit`、`practice_kit`）及确定性打包工具 `tools/pack_lua_stdlib.py`（接入 `check_generated_artifacts.py` 第 11 项门禁），沙盒 `require("ark_stdlib.*")` 以纯文本隔离加载并递归加挂只读代理表。
  - `tools/audit_sdk_static.py` 新增 `runtime/` 内核模块数量冻结门禁（上限 `<= 27`）。
  - 全部 6 个 `examples/` 示例 Mod 升级至 `2.0.0` 新范式（声明式 `mod.json` `settings`、`ark_stdlib`、`ark.node-ids`、`Safe Area`、`ark.ui.fields`、`Event v2`、`ark.dispatch` RPC 及 `ark.theme.gemini_hakimi` 声明式 `.plist` 精灵图集），同时 `tests/test_legacy_mods.cpp` 持续保持 100% 回归通过。

## [2.1.0-alpha] — 2026-12-03

- WP-2.1.0-A 增加共享 Shadow VTable、静态 ARM64 虚调用转发和虚析构解绑。`ark:shadow_vtable` 在离线隔离就绪时开放 ArkBind 白名单方法。
- WP-2.1.0-B 增加按 Mod 隔离的节点字段。Lua 使用 `ark.ui.fields(node)`，C++ 通过 `ArkUiTreeAPI` v1.4 使用 `ark::Fields<T>`。
- WP-2.1.0-C 增加 Event v2 优先级、过滤、停止传播和否决默认操作，以及支持签名哈希校验和卸载清理的跨 Mod `ark.dispatch` 同步请求。

## [2.0.0-alpha] — 2026-12-03

- 双端 AOT 静态桥接采用 ABI v2。Android APK 打包可使用核验过的 Profile 生成独立的 16 KB 对齐 RX/RW 段，iOS 继续读取旧版静态桥接表。
- ArkBind 统一生成布局、类型化视图字段、反射元数据和打包位点清单。五份内嵌 BindingProfile 迁移到 Schema v3，外部 Schema v2 Profile 继续可用。
- C-ABI v2.0 新增只读 `ark:binding_meta` 服务，可查询桥接 ABI、位点计数及 ArkBind 类元数据。`ark:hook` 与 `ark:binding` 服务表追加等效查询。

## [1.5.0-alpha] — 2026-12-02

交付原定 `WP-1.4.0` 全部触屏可用性、语义节点层、自动布局与声明式设置工作包（按需求保留当前内置双 CJK 字体以维持高版本统一字体风格，不做字体瘦身），并新增每 Mod 沙盒化 `require()` 及 `ark.mod_manager` 模块化拆分：

- **原生视图层主动 Safe Mode 逃生门、系统文件接力与整机备份恢复（WP-1.4.0-A）**。
  - Android (`ArkPlatformBridge.java`) 与 iOS (`ios_platform_bridge.mm`) 在原生窗口层（独立于 Cocos2d-x `Director` 与 Lua 引擎）注入启动前 3 秒逃生手势（三指长按 1.2 秒或左上角安全区快速 5 连击），弹出原生 `AlertDialog` / `UIAlertController` 提供三项急救动作：**本次以安全模式重启**（消费一次性 `force_safe_mode.flag`）、**禁用最近安装的 Mod 并重启**（消费 `disable_recent_mod.flag`）以及**导出崩溃与启动诊断日志**；当 C++ 层已挂死时支持直接落盘标志文件与纯平台日志打包。
  - `macho_ipa.py` 注入 `CFBundleDocumentTypes` 与 `UTImportedTypeDeclarations`（`.amod` / `.zip`，`LSSupportsOpeningDocumentsInPlace = false`）并在 iOS 运行期接管 `application:openURL:options:` 与 `Documents/Inbox/` 扫描直投 `import/`；`android_manifest.py` 为主 `Activity` 注入 `ACTION_SEND` / `ACTION_VIEW`（`application/zip` / `application/octet-stream`）并由 `ArkPlatformBridge.java` 流式拷入 `import/`。
  - `SecureZipWriter`（基于内嵌 `miniz 3.1.2`，原子临时文件替换）驱动 `HotReloadManager::export_full_backup` / `restore_full_backup` / `export_boot_and_crash_logs`，一键打包与校验还原 `mods/`（保留受保护 `ark.mod_manager`）、`mods_state.dat`、`settings.cfg`、`mod_data/` 与 `profiles/`，便于 iOS 7 天续签或覆盖重装迁移；相应接口仅限 `ark.mod_manager` 调用。
- **`ark.node-ids` 标准语义节点标识层与可视化节点树 Inspector（WP-1.4.0-B）**。
  - `UiTreeService` 新增语义 ID 注册表（不覆写既有 Cocos `_name`），在 `MainMenuScene`、`TopBar`、`SongSelectScene`、`PauseLayer`、`SettingsLayerV2`、`NormalGameResultScene` 初始化与 `.csb` 加载时自动注入标准语义 ID（含共享布局槽 `ark:main-menu/bottom-actions`、`ark:top-bar/right-actions`、`ark:pause/button-column` 等），并暴露 `ark.ui.get_by_id` / `set_node_id` / `get_node_id` / `list_node_ids` / `hit_test_node` 及 `ArkUiTreeAPI` v1.3。
  - 内置管理器工具箱新增跨场景持久浮窗「节点树 Inspector」（自动排除 `ark:inspector/*`），点击屏幕任意界面元素即高亮包围盒并实时显示 `node_id`、RTTI 类名、层级与坐标。
- **Cocos2d-x `AxisLayout` / `AnchorLayout` 自动布局与异形屏 `Safe Area`（WP-1.4.0-C）**。
  - 新增 `LayoutEngine`（`AxisLayout` 支持 Row/Column、主副轴对齐、间距 `gap`、内边距、换行、自适应撑大与基于基线缩放缓存的幂等 `auto_scale`；`AnchorLayout` 支持 9 宫格锚点、边距、子项偏移与安全区避让），子项增删/改父时自动刷新布局。
  - `PlatformBridgeService` 升级 `ArkPlatformBridgeAPI` 至 v1.4，新增 `ark.platform.get_safe_area_insets()`（Android 读取 `DisplayCutout`，iOS 读取 `UIWindow.safeAreaInsets`，宿主机支持覆盖注入）。
  - `ark.mod_manager` 主菜单入口按钮优先挂载至 `ark:main-menu/bottom-actions` 共享容器，暂停界面扩展按钮接入 `NativeMenuService::compute_pause_button_row_layout()` 弹性防重叠排布，并由 CTest 回归验证多 Mod 并发插钮零重叠。
- **声明式 `mod.json` Settings（对标 `SettingV3`）与 `incompatibilities` 互斥校验（WP-1.4.0-D）**。
  - 扩展 `schemas/mod.manifest.schema.json`、`ModManifest`、`ModResolver` 与 `ModScanner`：新增 `incompatibilities`（SemVer 范围冲突拦截与明确报错）及 `settings`（支持 `bool`/`toggle`、`int`/`float` 步进滑块、`string`、`enum`/`choice`、`file` 文件选择、`title`/`header` 分组与 `requires_restart` 标记）。
  - 重构 `SettingsRegistry` 为统一 `DomainStore` 存储并支持扫描期自动注册声明式设置（已禁用 Mod 亦可在管理器中提前预配置，卸载仅清理运行时回调），完全兼容既有 `ark.settings.*` / `ark.mod_settings.*` 命令式接口；`SettingsUiInjector` 新增分组标题、文件选择器、整数/步进格式化与 `[需重启]` 徽标渲染。
  - 按需求保留 `mods_builtin/ark.mod_manager/assets/Fonts/` 下现用字体文件以保障高版本游戏字体风格统一。
- **每 Mod 沙盒化 `require()` 与内置管理器模块化拆分（`ark.mod_manager` v1.2.0）**。
  - `LuaSandboxEnv` 为每个 Mod 的独立 `_ENV` 注入严格目录隔离、仅限纯文本（拒绝预编译字节码、拒绝路径穿越与循环依赖）的私有 `require()`；`os`/`io`/`dofile`/`loadfile`/`load`/`package` 仍保持禁用。
  - 将原先 2700 行的单文件 `mods_builtin/ark.mod_manager/main.lua` 拆分为 `main.lua` 与 `ui/{common,panel,mod_detail,toolbox,inspector}.lua` 共 6 个高内聚模块，并接入 Safe Area 面板缩放与一键备份/恢复/诊断/Inspector 工具箱视图。

## [1.4.0-alpha] — 2026-12-02

合并交付原定 `WP-1.3.2`（可靠性加固、Android 去 RWX/xOM 防护与单二进制静态聚合）与 `WP-1.5.0`（打包即自适应 `--auto-adapt`、统一离线 `ark` CLI 与 `.plist` 精灵图集合批）全部工作包（原 `WP-1.4.0` 顺延至 `1.5.0`）：

- **供应链换行符锁定（WP-1.3.2-A）**。根目录新增 `.gitattributes`，将 `third_party/{miniz,monocypher,lua54}` 锁定为 `-text` 原始字节检出，确保 Windows 启用 `core.autocrlf=true` 时与 Linux 的 SBOM SHA-256 校验完全一致。
- **错误传播、幂等安装事务、存储防覆盖与 Replay 边界修复（WP-1.3.2-B）**。
  - 引入 `[[nodiscard]] ark::core::Result<T, E>`；`ModStorageService` 遇到未知版本、CRC 损坏或读取错误时阻断普通写盘与退出自动覆盖并保留原件，私有文件写入复用 `data::atomic_write_file` 同目录唯一临时文件原子替换。
  - 抽取统一幂等 `InstallTransaction` 合并单目录导入、归档导入与启动恢复，支持 schema v2 事务日志（持久化 `existed_before`/`orig_dir`/`dst_dir`/`staged_dir`/`backup_dir`）并向下兼容安全恢复 schema v1 遗留日志；启停、权限授予/撤销与提交标记写入失败均通过 `ark.manager` 向 UI 明确传播错误并保留可重试状态。
  - `ark.replay` 的 `stop_recording(true)` 仅在 `.arkrep` 与 `pb_index.dat` 均落盘成功后更新持久 PB 并支持从内存重试；统一录制入口、序列化与反序列化的 `song_id`（256B）与 `modifier_id`（128B）上限并在超限时立即拒绝。
- **主线程代次取消、有界完成保底、单一能力快照与平台桥修补（WP-1.3.2-C）**。
  - `MainThreadDispatcher` 引入单调递增 `ModGenerationId` 与执行前原子取消校验，确保同帧卸载 Mod 后同批次后续回调零执行；`post_and_wait` 在首次绑定主线程前默认拒绝调用（测试通过 `UnboundThreadPolicy::RunInlineForTests` 显式注入）。
  - `NetService` 与 `FmodAudioService` 接入有界预留完成槽（`reserve_completion` / `post_completion`），队列满时延后至下一帧 `drain` 交付，避免异步终态丢失。
  - 宿主通过单一 `CapabilitySnapshot` 原子发布平台能力、模块能力与派生能力（`world_play`）至 `RuntimeHostSummary`、`HostProfile` 与查询接口。
  - `PlatformBridgeService::process_image` 缺少编解码后端时显式返回 `UNSUPPORTED` 错误（移除纯色 PNG 伪造回退）；`ArkPlatformBridge.java` 改为追踪当前 `Window` 与 `Callback` 实例弱引用，修复 `Activity` 重建后丢失按键与弹层拦截的问题。
- **Android Hook 后端彻底去 `RWX` 与 xOM 防护（WP-1.3.2-D）**。
  - `platforms/android/android_hal.cpp` 彻底消除全部 `PROT_READ | PROT_WRITE | PROT_EXEC`（`RWX`），跳板与间接分发桩在独立新鲜匿名页上以 `PROT_READ | PROT_WRITE` 写入并刷新指令缓存后单向冻结为 `PROT_READ | PROT_EXEC`，已冻结活跃跳板页永不再改回可写；`audit_sdk_static.py` 新增 `platforms/` 零 RWX 静态门禁。
  - `AndroidElfBinaryImage` 与 `AndroidHookBackend` 在解析 `PT_LOAD` 时记录 `PF_R` 可读标志，遇到无 `PF_R` 的 ARM64 xOM 仅执行段时通过 `/proc/self/maps` 映射底层只读文件段安全读取序言与符号字节。
- **单二进制静态聚合构建模式（`-DARK_MONOLITHIC_BUNDLE=ON`，WP-1.3.2-E）**。
  - iOS 预设（`ios-arm64` / `ios-arm64-cross`）默认开启 `ARK_MONOLITHIC_BUNDLE=ON`（Android 可选），在不改动任何 `extensions/*` 源码隔离边界的前提下将选定第一方扩展静态链接进 `libarkloader` 内置注册表；`tools/patcher/macho_ipa.py` 自动识别单包加载器并跳过缺失的 8 个独立第一方 `.dylib` 校验与拷贝。
- **打包即自适应 `--auto-adapt` 与运行时捆绑 Profile 加载（WP-1.5.0-A）**。
  - 将 `tools/upgrade_game_version.py` 抽象为可复用内存重定位模块；`ark_patcher.py patch` / `patch-project` / `patch-ipa` 新增 `--auto-adapt`，在目标 Build-ID / `LC_UUID` 未命中内置 Profile 时自动扫描 RTTI 虚表、Node/Widget 偏移与指令指纹，生成 `auto-<short_id>.profile.json`（低置信度项强制 `"disabled": true`）打入 APK `assets/ark_profiles/` 或 IPA `Frameworks/ark_profiles/`，并在 iOS `patch-ipa` 阶段直接消费该 Profile 注入 `__ARK_TEXT` + `__ARK_DATA` AOT 静态桥接。
  - `BindingProfileLoader`、`RuntimeHostConfig` 与 Android/iOS 平台配置同步接入捆绑 Profile 加载（优先级：用户热更 `profiles/` > 编译期内置 > 打包期 `ark_profiles/` > 运行时重定位）。
- **统一离线 `ark` CLI、`.plist + .png` 精灵图集合批与 Mod 私有命名空间（WP-1.5.0-B）**。
  - 新增 `tools/ark_cli.py`（注册 `ark` console script：`new` / `pack` / `verify` / `patch-apk` / `patch-ipa` / `upgrade-profile` / `dev` / `keygen` / `atlas`）与零依赖纯 Python Cocos2d-x Format-2 精灵图集打包器 `tools/sprite_atlas.py`；扩展 `schemas/mod.manifest.schema.json` 支持 `spritesheets` 声明。
  - `HotReloadManager`、`VfsHookService` 与 `CocosBridge` 同步支持 `<mod_id>/...` 私有 VFS 虚拟前缀隔离（消除跨 Mod 同名贴图冲突）与 Mod 激活时自动预注册 `spritesheets.json` / `.plist` 精灵帧表及卸载回收。

## [1.3.1-alpha] — 2026-12-02

启用全部第一方独立扩展的配置面板与管理入口，并集中修复第一方扩展（`ark.mod_manager`、`ark.modes`、`ark.replay`、`ark.live_art`、`ark.diagnostics`、`ark.updater`）与游玩/输入运行时中残存的缺陷：

- **第一方扩展配置面板启用与 Mod 管理器可见性控制（`ark.mod_manager` v1.1.0）**。内置 Mod 管理器新增「第一方扩展显示」配置分类，支持逐一控制各已加载第一方扩展在 Mod 列表中的显示/隐藏状态，并自动为所有已激活且声明配置页的第一方扩展暴露原生配置入口；同步补全并修复 `ark.diagnostics`、`ark.updater`、`ark.live_art`、`ark.modes`、`ark.replay` 的配置项注册与持久化回调。
- **Autoplay 游玩表现与离线沙箱（`NOT SAVED`）修复**。修复 `AdvancedInputService` 在 Autoplay 下不会自动触发 Tap / ArcTap 判定、以及 Hold / Arc 漏过判定线后方且连接 Arc 断裂未按整体呈现的问题；确保启用 Autoplay 或回放模式时在 `OnlineSyncIsolator` 与成绩状态上可靠锁存 `NOT SAVED`。
- **游玩模式扩展（`ark.modes`）修饰符与谱面管线修复**。`ChartCompilationService` 在 `on_init()` 导出 `ark:chart_pipeline`（`ArkChartPipelineAPI` 增量升级至 v1.1，新增 `register_aff_preprocessor` 与 `register_sky_ranges`），修复 **Mirror**、**Random**、**S-Random** 轨道随机失效的问题；新增内置 **天地翻转（Sky Flip，`ark:sky_flip`）** 修饰符；按 Arcaea 实际轨道深度（`kLaneFarZ = -8700.0`）重新校准 **上隐（Sudden+）** 与 **下隐（Hidden+）** 遮罩区间并保存恢复基线透明度，修复上隐无效的问题。
- **回放扩展（`ark.replay`）真实记录回放、管理界面、暂停修复与搭档血条重建**。
  - **真实记录回放**：`ArkInputPipelineAPI` 升级至 v1.2（新增 `ArkReplayJudgeEvent`、`start_replay_playback`、`seek_replay_playback`、`stop_replay_playback`），回放播放时直接按录制好的逐键判定时间轴（`tick_replay_playback`）还原当年真实击打、偏差与断连，不再错误退化为 Autoplay 全连。
  - **暂停键与返回键修复**：移除播放回放时对全局游戏输入的粗暴屏蔽，改为在 `AdvancedInputService` 挂钩 `InputPipeline::touch_start` 并在回放期仅抑制游玩判定输入（`touch_start` / `touch_move_active` / `on_touch_begin`），确保原生暂停按钮、暂停菜单、返回键与 Mod 管理器面板在回放中完全可交互。
  - **回放管理设置页**：`ArkRuntimeServicesAPI` 升级至 v1.6（新增 `settings_ui_refresh`、`settings_ui_go_back`、`settings_ui_close`），在 `ark.replay` 配置页新增回放管理器，支持浏览全部本地 `.arkrep` 录像的基本信息（曲目、难度、分数、准确率、搭档与血条），并一键 **播放回放 / 设为幽灵（Ghost）/ 删除**。
  - **搭档、技能与血条模式记录与重建（`.arkrep` v2）**：`ArkGameplayAPI` 升级至 v1.5（新增 `ArkGameplayGaugeContext`、`get_gauge_context`、`set_next_launch_gauge_override`、`clear_gauge_override`），在录制时保存实际生效的搭档 ID、技能封锁/激活状态与血条模式（Normal / Easy / Hard / Tempest / Fatalis 等，向下兼容 v1 录像），并在回放启动时通过 `GameScene::init` 虚表钩子在内存中临时重建对应搭档、技能与血条表现（退出后自动还原，不修改用户持久化存档）。同步修正 Hard / Tempest / Fatalis 血条在归零（Track Lost）时的 `cleared` 判定。
- **iOS 打包器默认修改 Bundle ID（`gem.arc.aml`）**。`tools/patcher/ark_patcher.py patch-ipa` 与 Android 打包器保持一致，默认将 `Info.plist` 中的 `CFBundleIdentifier` 重命名为 `gem.arc.aml`（国服 `.cn` 为 `gem.arc.aml.cn`，并同步清理历史 `ALTBundleIdentifier` 与重写嵌套 `PlugIns/` / `Watch/` 扩展前缀），以免与官方客户端冲突；支持 `--bundle-id <id>` 自定义或 `--keep-bundle-id` 显式保留原标识。
- **编译警告清理与文档/Wiki 同步**。清理测试中的 `-Wrange-loop-construct` 与 `-Wmissing-field-initializers` 警告，同步更新双端 SDK 生成产物、`README.md` 与中文 VitePress Wiki。

## [1.3.0-alpha] — 2026-12-02

- **可选网络运维第一方扩展组（`ops`：`ark.diagnostics` & `ark.updater`）**。新增独立 C-ABI v2.0 扩展 `libark_diagnostics_ext.{so,dylib}`（双会话启动追踪、CrashGuard + Android `logcat`/`ApplicationExitInfo` + iOS `OSLogStore`/`MetricKit` 崩溃采集、本地日志原子导出/分享、128 KiB 断点续传 HTTPS 上报）与 `libark_updater_ext.{so,dylib}`（Fail-Closed Ed25519 验签社区发布清单、L1 `.amod`/Profile 零重打包热更新、L2 本机流式重打包：Android 16KB 对齐 + 纯 Java APK Signature v2 重签安装、iOS 剥离签名与 `ALTBundleIdentifier` 归一化生成未签名 IPA 并支持分享/回环交接）；两者均完全可选（`-DARK_EXT_OPS=OFF` 或打包期省略均不影响主程序与其他模块），并在 CrashGuard 安全模式下保持激活（除非自身触发隔离）。
- **Android 打包器默认改包名与按需裁剪**。`tools/patcher/ark_patcher.py patch` 默认将 Android 包名改为 `gem.arc.aml`（国服 `gem.arc.aml.cn`）以免覆盖官方客户端，同步更新 `AndroidManifest.xml`、`resources.arsc`、`res/xml/*.xml` 并保持 DEX/JNI 类名不变；未附带 `libark_updater_ext.so` 时不注入 `REQUEST_INSTALL_PACKAGES` 权限，也不在 Bridge DEX 中编入 `ArkApkUpdater`。新增零依赖社区发布清单签名脚本 `tools/release_packager.py`，并在 README 与 Wiki 新增客户端配置与自建更新源/崩溃接收服务器搭建指南。

## [1.2.0-alpha] — 2026-12-02

- **动态立绘与全景主题示例**。在 [`examples/ark.theme.gemini_hakimi`](examples/ark.theme.gemini_hakimi/) 新增综合视觉主题与动态搭档示例 Mod（覆盖 VFS 贴图/主题、`ark.theme` / `ark.i18n` 文案、`ark.live_art` 分层动态搭档、FMOD 原声点击语音与实时选歌难度锐评）。`ark.live_art` 扩展支持主菜单搭档容器自动识别与持续延迟挂载、姿态镜像子节点存活校验；同步修正 `ark.partners` 扩展 `BackgroundCharacter` 虚表钩子返回值签名。
- **选曲实时状态与 UI / 音频稳定性**。`SongSelectService` 新增基于 `SongSelectState` 的浏览态曲目与难度读取（在 `SceneInitEvent` 后生效并附带指针存活校验），解决浏览切换难度/曲目时状态未即时更新的问题；`UiTreeService` 对借用句柄增加存活树可达性校验（`resolve_live_raw`）以避免原生弹窗释放后的 UAF 崩溃；`FmodAudioService` 将自定义音效播放/音量上限提升至 `4.0`。

## [1.1.0-alpha] — 2026-11-29
- **离线练习**。新增原生 No-Fail、判定与打击反馈门控，以及直接返回选曲。跳转会恢复 Arc 网格和长条状态，分段练习支持按实际时间计时的预备段。修改游玩状态会锁存 `NOT SAVED`。
- **音频与输入**。新增异步波形、低倍速保调，以及 FMOD 预排程音效的倍速同步和跳转清理。打开模态面板时会取消已交给游戏的活跃触点。
- **自制曲库与示例**。新增多难度谱面、独立曲绘与音频的导入，支持自定义曲包封面和仅含高难度的曲包。练习与导入示例使用新版 SDK 接口。
- **扩展与文档**。Lua 和 C ABI 均可注册指定曲目、难度与倍率的 BGM 源，供可选的高保真时域拉伸扩展使用。已同步 [Wiki API 文档](wiki/api/) 和 [示例指南](wiki/guide/examples.md)。

## [1.0.0-alpha] — 2026-11-27

当前处于内部测试版本（`1.0.0-alpha`），完成了版本号修正、模块化目录整理、示例 Mod 精简及网页版 Wiki 搭建，部分能力仍在持续测试和修正中。

### 主要变更

- **版本号修正**：
  - 将加载器版本号从之前遗留的 `0.2.0` 修正为 **`1.0.0-alpha`**（同步更新 `CMakeLists.txt`、`ARK_LOADER_VERSION`、`ark.get_version()` 与内置 Mod 管理器界面显示）。
- **核心架构与版本档案**：
  - 整理四层代码结构：`core/`（`ark_fabric` + `ark_loader`）→ `bindings/`（`ark_arcaea_bindings`）→ `runtime/`（27 个 `module.yaml` 内核模块与 26 个接口端口）→ 双端 SDK（`ark_lua_projection` + `sdk/c_api/` C-ABI v2.0 + `sdk/cpp/ark_sdk.hpp`）。
  - 当前内嵌 3 份 Android `arm64-v8a` 绑定档案：`6.x` 基线（`74c3213a`）、`7.3.1` 国际服（`831159a0`）与 `7.3.1c` 国服（`bddf7389`），各含 193 个符号项（新增 `UserData::isPackOwned`、`UserData::isPackOwnedByPtr` 与 `UserData::isSongOwned` 以支持自定义非官方曲包与曲目免登录游玩）。iOS 平台标注为待支持。
  - 6 个第一方扩展（`live_art`、`world`、`partners`、`story`、`modes`、`replay`）以独立 C-ABI 共享库形式构建。
- **双端 SDK 与安全机制**：
  - 通过 `sdk/idl/*.yaml` 同步维护 44 个 Lua 命名空间（720 个函数，Lua API `1.2.0`）、23 张 C-ABI v2.0 接口表（397 个 C 函数）、23 个事件与 `ark.meta.lua`。
  - 实现 6 类 Mod 分类（`VIS` / `HELP` / `FIX` / `FUN` / `HACK` / `EDIT`）、官方服域名检测（`*.lowiro.com`）、启动崩溃归因与安全模式、事务化更新回滚等保护机制（仍处测试完善阶段）。
- **示例 Mod 精简与更新**：
  - [`examples/`](examples/) 精简保留 5 个示例 Mod：判定条（`judgement_bar_mod`）、判定框（`hitbox_visualizer_mod`）、修复特殊天键音频（`ark.arctap_sfx_patch`）、练习模式（`ark.practice`）、自制曲导入（`ark.custom_importer`），其余历史示例归档至本地忽略目录。
  - `ark.custom_importer` 默认将自定义曲包（ID 与名称均为 `custom`）注册在 `Arcaea`（`base`）曲包之后，曲包内自制内容默认免费且无需登录即可游玩；新增“自定义曲包图片导入/恢复默认”与“允许在自定义曲包中使用收藏功能删除曲目”（默认关闭）配置项。
- **文档、测试整理与网页版 Wiki**：
  - 移除了部分不必要的测试项（如 Mod 管理器字体文件体积断言与冗余启动检查）。
  - 重写中文 [`README.md`](README.md) 并在 [`wiki/`](wiki/) 新增基于 VitePress 的网页版中文 Wiki 及自动同步的 API 文档。
