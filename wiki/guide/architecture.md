# 项目架构与实现说明

ArkModLoader 在代码组织上划分为四层单向依赖，并通过 `tools/audit_sdk_static.py` 对常见越层引用进行静态检查，尽量减少游戏偏移、底层 Hook、运行时服务与脚本引擎之间的耦合。

> 注：本项目处于 `3.2.0-beta` 测试阶段，以下文档描述的是当前仓库的实现结构；Android `arm64-v8a` 为主力测试平台，iOS `arm64` 已提供初步可用性（完成核心架构、原生离线 WebView 子系统、静态 FMOD 音频引擎、AOT 静态虚表桥、免越狱 IPA 注入打包流程与 vPhone iOS 27.0.1 联调验证）。

## 一、四层单向依赖结构

```text
┌─────────────────────────────────────────────────────────────────────────┐
│  生态层：用户 Lua/Wasm Mod · 内置 ark.mod_manager v1.2.1 · 8 个 C-ABI 扩展 │
├─────────────────────────────────────────────────────────────────────────┤
│  双端 SDK 层：ark_lua_projection (49 NS / 846 API) │ C-ABI v2.2 + ark_sdk_cpp │
│              LuaScriptHost + ark_stdlib + WAMR 解释器│ (仅依赖 sdk/c_api/)      │
├─────────────────────────────────────────────────────────────────────────┤
│  运行时宿主层 (runtime/)：RuntimeHost · ModuleRegistry (DAG) · TypedEventBus │
│  三层领域治理 (mechanism / game_adaptation / composition) · 31 个接口 Port   │
├─────────────────────────────────────────────────────────────────────────┤
│  版本适配层 (bindings/)：ark_arcaea_bindings                                  │
│  ArkBind 生成布局与视图 · Schema v3.1 BindingProfile · ResolvedBindings      │
├─────────────────────────────────────────────────────────────────────────┤
│  核心底层库 (core/)：ark_loader (编排/句柄表/补丁) + ark_fabric (通用原语)      │
│  RttiResolver · SignatureResolver · Arm64Trampoline · HookRegistry · VFS   │
├─────────────────────────────────────────────────────────────────────────┤
│  宿主游戏进程：Android libcocos2dcpp.so + libfmodProvider.so / iOS Arc-mobile │
└─────────────────────────────────────────────────────────────────────────┘
```

静态检查脚本（`tools/audit_sdk_static.py`）关注以下约束：

1. **`core/` 与游戏布局解耦**：`ark_fabric` 与 `ark_loader` 不存放具体 Arcaea 结构体偏移或内嵌 Profile。
2. **`bindings/` 集中维护偏移与符号**：`runtime/` 与 `extensions/` 开启 `ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS`，避免业务代码中直接硬编码 `base + 0x...`。
3. **内核服务模块不依赖 Lua**：28 个内核模块不直接 `#include <lua.h>`，Lua 绑定统一放在组合层 `ark_lua_projection`。
4. **独立第一方扩展不链接内核库**：`extensions/` 下的 8 个扩展仅引用 `sdk/c_api/` 与 `sdk/cpp/ark_sdk.hpp`，经 `ModBus` 调用宿主能力，仅导出 3 个 C 符号。

---

## 二、核心底层库 (`core/`)

### 1. Itanium RTTI 与虚表解析 (`RttiResolver`)
- 同时支持 Android ELF64 节区与 iOS Mach-O 节区（兼容 7.3.1+ `__DATA_CONST,__const` 与 6.15.0 `__DATA,__const`，并自动屏蔽 Apple ARM64 `libc++abi` 非唯一 RTTI 名称指针的 bit 63 标志位 `_LIBCXXABI_NON_UNIQUE_RTTI_BIT`），解析 Itanium C++ ABI 的 `__class_type_info` / `__si_class_type_info` / `__vmi_class_type_info` 信息与虚表指针数组。
- 对多继承次虚表检查 `offset_to_top` 与 thunk 调整偏移，降低跨版本虚表误判风险。

### 2. 签名校验与 Hook 链 (`SignatureResolver` & `NativeHookRegistry`)
- **序言校验**：非虚函数绑定项（`VerifiedEntry`）记录 16 字节预期序言或掩码，安装前比对目标地址字节；不匹配时跳过挂钩并降级对应功能。
- **挂钩优先级与双端 AOT 静态桥接（VTable + ABI v2 静态桥接）**：按 `ShadowVTable > VTableSlot > GotPlt > InlineCode` 选择方式。核心静态桥接格式已统一至共享头文件 `core/include/ark/core/aot_static_bridge.hpp`（**ABI v2**，由 `tools/patcher/aot_bridge_emitter.py` 生成）：
  - **Android ELF64**：`ark_patcher.py patch --aot-bridge auto|on|off` 可通过 `elf_aot_bridge.py` 为命中核验或 `--auto-adapt` 生成的 Profile 注入 16KB（`0x4000`）页对齐的 RX + RW `PT_LOAD` 段与 `PT_NOTE`（`NT_ARK_BRIDGE` / `"ARK\0"`）描述符；`AndroidElfBinaryImage` 与 `AndroidHookBackend` 在检测到有效桥接段后通过原子读写表执行内联与门控，否则自动回退至独立匿名页单向冻结跳板（全仓零 RWX，并兼容 ARM64 xOM 只读映射）；针对未内置的签名 `.amod` 原生扩展，另提供默认关闭的 `0400` 只读私有 DCL（`PrivateNativeDclStore`）。
  - **iOS Mach-O（免越狱 W^X + `CS_DEBUGGED` 自适应）**：`IosHookBackend` 始终支持通过 Mach `vm_protect(VM_PROT_READ | VM_PROT_WRITE)`（回退 `VM_PROT_COPY`）修补数据页虚表槽；当主程序经 `ark_patcher.py patch-ipa` 离线注入 `__ARK_TEXT`（`r-x`）与 `__ARK_DATA`（`rw-`）段时（同时兼容旧版 ABI v1 静态桥接表），`IosHookBackend` 自动启用 `InlineCode`（`hook_inline_indirect`）与 `replace_code_words`，所有内联 Hook 链切换、4 处门控补丁与 3 处 `NativeMenuService` 动态立即数重定位均通过读写 `__ARK_DATA` 原子槽完成，全程不写入可执行代码页、不申请 RWX 内存、无需 dyld rebase 修正；`MachOBinaryImage` 同步覆写 `read_pristine_code()` 与 `read_effective_code_word()` 以还原原始序言。若未注入静态桥接段，常规免越狱环境自动回退至 `wx-vtable-only`；当开发构建启用 `ARK_DEBUG_ALLOW_DYNAMIC_TEXT_PATCH`，且通过 `csops` 探测到 `CS_DEBUGGED` 时可切入 `cs-debugged-hybrid` / `cs-debugged-dynamic`，以严格两阶段 W^X（`RW` → `sys_icache_invalidate` → 单向 `RX`，全仓零 RWX）允许开发探针在单线程静默校验通过后处理未覆盖位点。WAMR 始终保持纯解释态。
  - **运行时状态查询**：C-ABI 原生扩展可通过 `ark:binding_meta`（`ArkHostBindingMetaAPI`）或 `ark:hook` v1.1 的 `get_aot_bridge_status()` 查询当前生效的桥接类型（`NONE` / `MACHO` / `ELF`）、ABI 版本与位点计数。
- **AArch64 内联跳板 (`Arm64TrampolineBuilder`)**：Android 平台需要内联 Hook 时生成 16 字节跳转与间接分派桩，对原始序言中常见的 `ADRP`、`ADR`、`B`、`BL`、`CBZ`/`CBNZ`、`TBZ`/`TBNZ` 指令做重定位。
- **多 Hook 串联**：支持多个模块按优先级挂载到同一 Hook 点，并在卸载时摘除。

### 3. 虚拟文件系统 (`VirtualFileSystem`) 与 `ModBus`
- `VfsHookService` 在 Android 上挂钩 `cocos2d::FileUtilsAndroid`、在 iOS 上通过 `rtti_aliases.file_utils` 自动挂钩 `cocos2d::FileUtilsApple` 虚表槽，按优先级与作用域把逻辑路径映射到宿主文件；核心表采用极短持锁 `shared_mutex` 仅在内存中完成候选匹配并在锁外执行宿主机磁盘 I/O，配合两代有界解析/目录缓存、`dynamic_host_dir` 热目录标记与 `ark/core/fs_utf8.hpp` 全链路 UTF-8 路径编解码；提供 `read_original_string` 读取原包文本，供曲库合并等逻辑使用。
- `ModBus` 负责进程内版本化 C-ABI 接口表注册与二进制事件分发（检查 `type_tag` 与 `struct_size`）。

### 4. 平台桥接与 ABI 适配 (`platforms/android/` & `platforms/ios/`)
- **Android**：提供 JNI HAL、`HttpURLConnection` 传输、SAF/Dialog/Toast/Bitmap 平台桥接与 `lib*.so` 扩展加载。
- **iOS**：提供 Mach-O `IBinaryImage`、`IosHookBackend`、滚动文件日志（`Documents/ArkModLoader/logs/arkloader.log`）、`NSURLSession` 传输（手动重定向校验与官方域名隔离）、UIKit/CoreGraphics 平台桥接（`UIAlertController` / 悬浮 Toast / `UIDocumentPickerViewController` / 图片缩放与占位封面）、`NSBundle` 资源枚举以及 `@rpath/lib*.dylib` 扩展加载。
- **Apple ARM64 `libc++` ABI 兼容**：`GameStdString` 自动按平台切换 Android 默认布局与 Apple 交替布局（`_LIBCPP_ABI_ALTERNATE_STRING_LAYOUT`）；UI 闭包桩自动适配 Apple 32 字节 `std::function`（`__f_` 位于 `+0x18`），iOS Profile 精确反映 `Node`/`Widget`/`Text`/`Button` 子类偏移前移与 `GLViewImpl` 虚表 `+1` 偏移。

### 5. 崩溃记录 (`CrashBreadcrumb`)
- 使用带 `lease_state` 四态原子租约的固定大小无锁槽位记录当前执行阶段（避免在信号处理器内分配堆内存、加锁或高并发抢占串味），在发生 `SIGSEGV`/`SIGABRT` 时写入 `ARKCRASH1` 记录，供下次启动时由 `CrashGuard` 识别和隔离故障 Mod。

---

## 三、版本适配层 (`bindings/`)

当 Arcaea 更新版本时，函数 RVA、虚表槽位和结构体偏移会发生变化。`ark_arcaea_bindings` 将这些差异集中在三部分：

1. **ArkBind 声明式代码生成（`bindings/arkbind/*.arkbind`）**：`cocos312.arkbind`、`gameplay.arkbind`、`ui_game.arkbind`、`systems.arkbind` 四份声明通过 `python tools/arkbind_codegen.py` 单源生成 `bindings/generated/` 下的 `abi_layout.generated.hpp`、`targets.generated.hpp`、`node_abi.generated.hpp`、`resolved_bindings.generated.{hpp,cpp}`、`views/*.generated.hpp`、`reflection_descriptors.generated.hpp`、`binding_profile_keys.generated.json` 以及 `tools/patcher/generated/aot_bridge_manifest.generated.json`；并支持经 `ark:binding_meta` / `ark:binding` v1.1 的 `query_class_metadata()` 在运行期只读查询类反射与虚表长度元数据。
2. **Schema v3.1 `BindingProfile`**：每份内置档案保留 203–220 个命名符号（RVA + 16B 序言）、169 个虚表槽、355–364 个结构体偏移、数据 RVA 及 `code_patches` 位点描述，并补充 ArkBind `class_vtable_lengths`、`field_type_signatures`、`aot_bridge_requirements` 与可选 `network_environment` 网络环境元数据（供 `NetService` 动态识别官方源前缀，支持 `8.x+`）。外部 Schema v2/v3 档案仍可加载。
3. **只读 `ResolvedBindings`**：启动时按 `.so` / `Arc-mobile` 的 Build-ID / `LC_UUID`（优先加载 `<base_files_dir>/profiles/` 下的外部档案，其次内嵌档案与打包期 `ark_profiles/`）构建解析结果。
4. **Native Views (`bindings/game/views/`)**：通过封装视图（如 `CocosNodeView`、`GameSceneView`、`ScoreStateView` 等）读取游戏对象字段（字段由 `bindings/generated/views/*.generated.hpp` 生成），配合 `GameStdStringBridge` 操作宿主 libc++ 字符串。

---

## 四、模块化运行时宿主 (`runtime/`)

### 1. `module.yaml` 三层领域治理与接口端口
`runtime/` 下共有 **37 个构建目标**（6 个基础设施库 [含 `wasm_host`]、28 个内核服务模块 [含 `webview_service`]、3 个组合层），全部通过 `module.yaml` 显式声明 `domain_tier`（`mechanism` 通用机制层不得依赖 `ark_arcaea_bindings`、`game_adaptation` 游戏适配层可依赖 `ark_arcaea_bindings`、`composition` 组合层负责胶水与投影）以及依赖、端口（**31 个 `I*Port`**，含 `IWebViewPort`、`ILiveChartPort`、`IGameplaySandboxPort`、`IParserExtensionPort` 与 `IUiTreePort`）、绑定键和 Lua 注册入口。核心大服务按职责解耦并拆分为独立单元（`LiveCatalogService` 拆出 `CatalogTreeAdapter`、`live_catalog_hooks.cpp`、`live_catalog_transactions.cpp` 及 `live_catalog_{packs,songs,assets}.cpp`；`ParserExtensionService` 拆分为 `parser_extension_{service,pipeline,objects,consumers}.cpp`；`PlatformBridgeService` 拆出 `platform_store_watcher.cpp`；`HotReloadManager` 通过无锁持有的 `LifecycleGate` 串行化生命周期事务并拆出 `install_transaction_engine.cpp`、`full_backup.cpp`、`reload_plan.cpp`、`mod_trust_verifier.cpp` 与 `system_bundle_provisioner.cpp`；`ui_service`/`chart_pipeline`/`net_service` 及 `ios_platform_bridge` 均已拆分为 `< 1,000` 行职责单元；内置管理器字体与脚本拆分为独立编译单元并由 `runtime/host/builtin_mod_bundle.cpp` 负责缓存与分块解压）。运行 `python tools/gen_module_topology.py` 可生成 `cmake/runtime_modules.generated.cmake` 与依赖注入代码。

### 2. Boot-0 / Boot-1 / Boot-2 启动流程
- **Boot-0**：先恢复中断的整机备份事务（`recover_interrupted_restore`，早于目录创建与配置读取），再初始化日志与配置、读取崩溃记录决定是否进入安全模式、加载 `BindingProfile` 并恢复中断的安装事务（`recover_interrupted_installs`）。
- **Boot-1**：按拓扑顺序初始化 28 个内核模块，并通过 `CapabilityGraph` 逐项评估绑定满足情况，缺失非关键绑定时对相关能力做局部降级。
- **Boot-2**：在安全模式门控下加载 8 个第一方扩展与用户 Mod（原生扩展在进入 `ark_mod_init()` 前强制校验 `ark_mod_min_api_version` 与宿主 ABI；单 Mod 依赖不满足时仅跳过该 Mod 及其下游；声明 `safe_mode_required` 的扩展与 `ops` 扩展组在安全模式下保持存活，除非自身被隔离）；进入稳定帧循环后调用 `CrashGuard::mark_boot_stable()`。

### 3. 线程与生命周期约定
- **GL 主线程限制**：Cocos2d-x 场景与节点读写限制在 GL 主线程；后台线程（网络、IPC、音频回调）通过 `MainThreadDispatcher` 投递任务到主线程执行，并在对应 Mod 卸载时取消未执行任务。
- **资源回收**：Mod 可注册状态需在 `unregister_mod(mod_id)`、`cleanup_scene(scene)` 与 `uninstall()` 路径中配对清理。

---

## 五、双端 SDK 与 IDL (`sdk/`)

公开接口集中在 `sdk/idl/*.yaml`（30 个领域文件），通过 `python tools/sdk_idl.py` 同步生成：

| 生成文件 | 路径 | 说明 |
| :--- | :--- | :--- |
| C11 ABI 头文件 | `sdk/c_api/*.h`（31 张接口表 / 528 C 函数 / 21 枚举） | C-ABI v2.2 声明（严格向后兼容 `abi_v2.0.lock.json` 与布局检查宏） |
| 胶水与绑定代码 | `runtime/**/generated/`、`extensions/**/generated/` | Lua 绑定注册表、封送代码、Wasm Host Imports 与 ModBus 适配器 |
| Wasm Guest SDK | `sdk/wasm/c/ark_wasm.h`、`sdk/wasm/cpp/ark_wasm_sdk.hpp` | 供 Freestanding C/C++20 与 Rust Wasm Mod 调用的宿主导入声明与二进制交换封装 |
| IDE 类型存根 | `sdk/lua_meta/ark.meta.lua` | 供 LuaLS (`sumneko.lua`) 提供补全与类型提示 |
| 参考文档 | `docs/API_REFERENCE.md`、`docs/SDK_PARITY_REPORT.md` | 本 Wiki API 页面同样从该 IDL 同步生成 |

脚本与字节码宿主包含两套纯解释态运行时：
- **`runtime/script_host/`**：内嵌纯 ANSI C 实现的 **Lua 5.4.7** 解释器（无 JIT），为每个用户 Mod 创建独立 Lua VM（默认 16 MiB，可通过 `lua_memory_limit_mb` 声明 32 MiB，用户合计上限 80 MiB；内置 `ark.mod_manager` 使用独立 16 MiB VM）、沙盒 `require()`、只读 `ark.*` 代理表、内置只读 `ark_stdlib`（9 模块，含 `text_edits` / `data` / `parser_kit`）与 50 万指令执行上限。
- **`runtime/wasm_host/`**：内嵌纯解释态 **WebAssembly Micro Runtime (WAMR) 2.4.6**（严格关闭 JIT/AOT/WASI，零可执行内存页），为每个 Wasm Mod 提供燃料计量看门狗（默认 200 万指令）、按 Mod 线性内存硬顶（默认 16 MiB、进程上限 64 MiB）、Trap 隔离以及与同一 Mod Lua 脚本共享的 `ark.wasm.call` 二进制交换通道。
