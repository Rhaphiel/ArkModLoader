# ArkModLoader SDK 标准化修复与三层自动化测试规范 (SOP)

> 本文档固化了 ArkModLoader 从开发、静态审计、主机回归测试到真机无头自检的标准化质量闭环，旨在**在打包与实机试错之前自动拦截 95%+ 的 ABI、生命周期、并发死锁、沙盒越权与数值边界缺陷**。

---

## 1. 三层验证流水线总览 (3-Tier Verification Gate)

任何修改 `core/`、`bindings/`、`runtime/`、`platforms/` 或 `tools/` 的提交，必须按以下顺序通过全部三层门禁（CI / 本地开发必过 Tier 1 + Tier 2，发布前或涉及原生 Hook / 引擎交互的修改必过 Tier 3）：

| 层级 | 耗时 | 依赖 | 入口命令 | 覆盖不变量与缺陷类型 |
| :--- | :--- | :--- | :--- | :--- |
| **Tier 1: 静态与二进制 ABI 审计** | `< 3s` | Python 3 + 基线 `libcocos2dcpp.so`（无 `.so` 时由事实快照补盲） | `python tools/audit_sdk_static.py --require-so` | **二进制与绑定**：序言声明、Inline Hook 安全性、RTTI 完整性、ARM64 重定位种子、编译期原始偏移守卫与非专有事实快照；<br>**契约与双端 SDK**：单源 IDL（`sdk/idl/*.yaml` → C11 头文件 / Lua 绑定 / LuaLS / API 文档 / 对等报告）、冻结 C-ABI v2.0 锁文件门禁（`ADR-005`）、Lua API 稳定性策略（`ADR-003`）、Mod 清单校验；<br>**结构与隔离**：五大不变量域（ABI、分层/DI、版本适配、沙盒信任、生成物/卫生），覆盖单源分层拓扑、纯生命周期 `IRuntimeModule` / `TypedEventBus` / W^X 跳板槽位池、独立 C-ABI 扩展与 Lua 投影隔离、跨平台边界（`runtime/` 零 Android 符号）、沙盒/热重载/持久化/崩溃归因/IPC/Ed25519 `.amod` 信任链与 `*.lowiro.com` 隔离；<br>**工程卫生**：单一 JSON 解析器、逐用例 CTest 注册、Vendor/注释卫生与活跃文档链接校验 |
| **Tier 2: 主机构建 + 回归/审计单测 + Android/iOS 门禁** | `~10–30s` | MSVC / Clang + CMake + Android NDK（+ CI QEMU ARM64 / macOS iOS） | `ctest --preset host-win64 --parallel 8` 或 `python tools/run_device_sdk_suite.py`（不含 `--device`） | MSVC `/W4` 与 NDK/Apple Clang `-Wall -Wextra -Wpedantic` 0 警告、C11/C++20 `ark_abi_assertions.h` 编译期布局锁、13 组领域测试可执行文件 / 21 个测试套件（184 项逐用例 CTest 并行执行，含 `SKIP_RETURN_CODE 77` 诚实跳过上报、`ARK_TESTS_REQUIRE_BASELINE_SO=1` 严格模式、独立外置插件动态加载、Clang ASan/UBSan、7 个 libFuzzer 冒烟、QEMU AArch64 跳板真机执行、iOS `arm64` 编译与纯内核组合测试）、Android 16KB 页对齐与导出符号卫生 |
| **Tier 3: 真机 ARM64 自动化自检套件** | `~30–60s` | 已连接的 ARM64 真机（ADB） | `python tools/run_device_sdk_suite.py --device <serial> [--include-gameplay]` | 真实 Cocos2d-x / GL / FMOD / RTTI / VFS / UI / FX / Touch / Settings / Audio / Catalog / LiveArt / I18n / Gameplay 活体运行态、非 16:9 屏幕 `visible_rect`、原生节点增删改与失效句柄防护、崩溃信号 (`SIGSEGV`/`SIGABRT`/`FATAL`/`Lua error`) 零容忍扫描 |

---

## 2. 一键执行命令速查

### 2.1 仅运行离线 PC 门禁（Tier 1 + Tier 2）
```powershell
$py = "$env:ANDROID_HOME\ndk\28.2.13676358\toolchains\llvm\prebuilt\windows-x86_64\python3\python.exe"
& $py tools/run_device_sdk_suite.py
```

### 2.2 全量三层验证（含真机 Boot / GL / MainMenu 自检）
```powershell
& $py tools/run_device_sdk_suite.py --device 53c263a7
```

### 2.3 全量三层验证 + 自动穿透 SongSelect 与 Gameplay 阶段
```powershell
& $py tools/run_device_sdk_suite.py --device 53c263a7 --include-gameplay --timeout 60 --report build/acceptance/tier3_report.json
```

### 2.4 APK 打包前 DEX Bootstrap 与 Loader 校验
```powershell
# 1. 检查 Loader ELF 16KB 页对齐与 2 导出符号卫生
& $py tools/patcher/ark_patcher.py verify-loader build/android-arm64/libarkloader.so

# 2. 检查输入 APK 是否已含 DEX Bootstrap (arkloader / ArkLoaderInitProvider) 与 ArkPlatformBridge
& $py tools/patcher/ark_patcher.py inspect <input.apk>

# 3. 打包签名（若输入 APK 缺少 DEX Bootstrap，patch 会直接报错拦截，避免静默产出无效包）
& $py tools/patcher/ark_patcher.py patch `
    --apk build/acceptance/Arkeda-M6.3-local-test.apk `
    --loader build/android-arm64/libarkloader.so `
    --out build/acceptance/Arkeda-SDK-Audit.apk `
    --keystore "$env:ANDROID_USER_HOME\debug.keystore" `
    --alias androiddebugkey --pass android
```

> **真机现场保护机制**：`tools/run_device_sdk_suite.py` 在执行 Tier 3 前会自动备份真机上的 `mods_state.dat` 与 `settings.cfg`，测试结束后在 `finally:` 块中**无条件恢复**用户原始配置，并清理临时部署的 `mods/ark.sdk_self_test` 与 `mod_data/ark.sdk_self_test.dat`。

### 2.5 WP 3.0.0 生命周期回归

- 用 `cmake --preset host-clang -DCMAKE_EXPORT_COMPILE_COMMANDS=ON` 导出编译数据库，再执行 `python tools/audit_runtime_ast.py build/host-clang/compile_commands.json --boundaries-only` 检查第一方扩展调用和 JSON 扫描边界。
- Linux 分别使用 `host-clang-asan` 与带 `-DARK_ENABLE_TSAN=ON` 的 `host-clang` 构建。用 `ctest -L in_process_stress --output-on-failure --no-tests=error` 执行同进程三轮乱序测试。可用 `<test_binary> --stress=<seed>` 重放失败时打印的种子。
- 双端真机验证原始 `init()` 返回后的搭档与 Live Art 子树注入、虚表还原，以及用户 Mod 达到内存上限后管理器能否打开并禁用该 Mod。

### M11.3.2 7.3.1c 实机验收矩阵

目标版本为 Android 7.3.1c，Build-ID 以 `bddf7389` 开头。用含本轮加载器的测试包执行 Tier-3，然后记录以下场景、设备 ABI、Profile 来源、相关日志和结果。

| 场景 | 验收结果 |
| --- | --- |
| 冷启动、主菜单、选曲、进谱面、重复暂停及恢复 | 判定条同时收到击中和漏击事件。暂停与练习按钮在场景复用后可再次点击。 |
| `SettingsLayerV2` 的设置页与弹窗 | 设置项可打开、提交及返回，进入同页后仍可再次操作。 |
| 自定义谱面、LiveCatalog、FMOD | 扩展谱面和曲库可进入、播放及退出。变速后恢复默认速度。禁用补丁时 API 报不可用。 |
| 离线结算与本地记录 | 逐项检查可达结果场景和本地 SQLite 清理。通过隔离测试环境的日志核对成绩未安排上报。 |
| 8 个第一方独立扩展 | 逐项验证展示/游玩组（Live Art、World、搭档技能、Story/VN、模式修饰符、Replay 录制与回放）以及可选运维组（Diagnostics 诊断与 Updater 更新）。 |
| ARM64 与 Houdini | 分别记录原生设备和转译环境的启动、谱面加载与回到主菜单结果。 |

---

## 3. 缺陷分类排查与修复清单 (7 Defect Classes)

每当新增 SDK 服务、Lua 绑定或修复 Bug 时，按以下 7 类检查表逐项自检：

### (A) ABI 与二进制接缝安全
1. **`GameStdString` 边界**：长字符串（`is_long() == true`）必须判空 `l.ptr`，防止损坏/未初始化对象触发越界读取；传给游戏原生 API 的栈字符串必须使用带 `'\0'` 结尾的 `StackGameString`；覆写已有长字符串前必须先调用 `GameStdStringBridge::destroy()` 释放宿主堆内存。
2. **跨分配器一致**：向游戏内部容器（如 `TimingGroup` 事件向量、原生字符串）注入堆对象时，必须通过 `image.find_exported_symbol("_Znwm")` / `GameStdStringBridge::bound_delete_fn()` 使用宿主分配器，禁止混用 Loader 侧 `new`/`delete`。
3. **RTTI 类型校验**：任何基于固定偏移写入原生对象字段的操作（如 `Sprite::set_sprite_quad_vertices` 写入 `+0x2B0`），必须先比对对象虚表指针（fail-closed），禁止对任意 `Node*` 盲写造成堆溢出。
4. **原生函数签名反汇编核实**：直接调用或 Hook 游戏未导出函数前，必须通过 `llvm-objdump` 核对参数寄存器（`x0`–`x7`、`s0`–`s7`）与函数体长度（Inline Hook 目标前 3 条指令不得包含 `RET`/`B`/`BR`）。

### (B) 并发安全与锁顺序
1. **禁止持锁调用外部回调**：调用 Lua 回调、Cocos2d-x 场景/纹理 API、FMOD 音频 API 或外部插件回调前，必须先拷贝快照并释放服务自身 `mutex_`，防止重入死锁（典型案例：`LiveArtService`、`PartnerSkillService`）。
2. **原子化链式函数指针**：Hook 安装与卸载期间，所有跨线程读取的 `next_*` / `orig_*` 函数指针与单例指针必须使用 `std::atomic`（`acquire`/`release` 语义），并在 `uninstall()` 中显式清零。

### (C) 生命周期与热重载对称性
1. **三点清理铁律**：凡是 Mod 可注册的资源（VFS 挂载、UI 节点、原生点击回调、模态触控栈 `TouchRouter::push_modal`、Tween 动画、Anomaly 策略、SpecialScene 清单、3D 轨道网格、SFX 路径解析器、暂停页按钮、主题/翻译、自定义搭档/技能），必须同时支持：
   - `unregister_mod(mod_id)`（热重载/禁用/隔离回滚）
   - `cleanup_scene(scene_ptr)` / `on_gameplay_exit()` / `on_pause_overlay_exit()`（场景退出防 UAF）
   - `uninstall()`（Loader 退出）
2. **Lua 闭包防泄漏与防重入**：所有存入 C++ 服务的 Lua 回调必须使用 `std::shared_ptr<LuaRefGuard>` 并校验 `vm_token`；`LuaScriptHost::dispatch_*` 与 `ark.events` / `ark.dispatch` 遍历回调快照时必须复查目标 `ref` 仍存活且 `vm_token_` 未变化。
3. **用户设置跨重载保持**：`SettingsRegistry::unregister_mod()` 仅卸载条目定义，必须保留 `persisted_options_`/`persisted_floats_` 缓存，避免热重载或临时禁用 Mod 冲掉用户偏好。

### (D) 沙盒隔离与防作弊边界 (Fail-Closed)
1. **离线门控 + `NOT SAVED` 锁存**：任何改变玩法判定、谱面时间轴、动态判定区、宽天键判定、自动游玩、异常屏蔽或对局中实时修改 BGM/流速的操作，必须严格要求 `ARK_SANDBOX_OFFLINE` 并立即调用 `OnlineSyncIsolator::latch_chart_not_saved()`。
2. **平台存储与文件导入隔离**：`ark.platform.store_*` 必须按闭包词法绑定的 `ModIdentityUserdata`（`mod_id`）限定命名空间（`ark.mod_manager` 除外）；`extract_zip_secure` 与 `sha256_file` 必须限定路径位于导入暂存目录或 Mod 专属资产库内。
3. **回滚同步更新沙盒**：`HotReloadManager::rollback_and_quarantine()` 卸载故障 Mod 后必须重算有效 `sandbox_mode_` 并通知所有订阅服务。

### (E) 输入、类型与数值消毒
1. **浮点有限性检查**：Tween 参数、滑条范围与设置值、节点变换与 `dt` 必须通过 `std::isfinite` 校验，拒绝 `NaN`/`Inf` 污染渲染矩阵或持久化配置。
2. **Lua 严格类型检查**：区分字符串与数字参数时必须使用 `lua_type(L, idx) == LUA_TSTRING`，禁用会将数字隐式转为字符串的 `lua_isstring()`（典型陷阱：`set_shader_vec2/vec4`）。
3. **有符号整数溢出防护**：时间轴比较（如 `SpecialSceneTimelineEngine::tick_song` 初始 `last_time_ms_ == INT32_MIN`）禁止直接做 `last_time_ms_ - delta` 产生 UB。

### (F) 原生 Cocos2d-x / 布局兼容
1. **非 16:9 屏幕适配**：所有自绘 HUD / 弹窗坐标必须基于 `ark.ui.get_visible_rect()`（含 `origin_x`/`origin_y`），禁止硬编码 `1280x720` 原点。
2. **旁路守卫**：Loader 内部借用原生 `.csb`（如 `Dialog.csb` 克隆标签）或创建原生设置页标签内容时，必须包裹 `UiTreeService::ScopedCsbBypass` / `SettingsRegistry::ScopedTabHookBypass`，防止触发 Mod 钩子递归或计数错位。

### (G) 回归固化铁律 (Regression Locking)
每一次修复 P0/P1 缺陷，**必须在对应层级追加至少一条自动化断言**后才算完成闭环：
- 静态可判定的结构/接线问题 -> 追加检查到 [`tools/audit_sdk_static.py`](../tools/audit_sdk_static.py)
- 逻辑、ABI、Trampoline、热重载泄漏或负向契约问题 -> 追加用例到 [`tests/test_sdk_contracts.cpp`](../tests/test_sdk_contracts.cpp) 或对应领域测试套件
- 真实引擎/GL/音频/场景行为问题 -> 追加用例到 [`tests/fixtures/sdk_self_test_mod/main.lua`](../tests/fixtures/sdk_self_test_mod/main.lua)

---

## 4. 关键工具与测试资产索引

- **Tier 1 静态与 C-ABI 审计器**：[`tools/audit_sdk_static.py`](../tools/audit_sdk_static.py) 与 [`tools/check_c_abi.py`](../tools/check_c_abi.py)
- **APK 打包与 ELF/DEX 校验器**：[`tools/patcher/ark_patcher.py`](../tools/patcher/ark_patcher.py)
- **Tier 2 C++ 领域与不变量套件**：`tests/` 下 13 组领域可执行文件（184 项逐用例 CTest 注册，支持 `SKIP_RETURN_CODE 77`）、7 个 libFuzzer 目标与独立 AArch64 执行套件 [`tests/arm64_trampoline_exec_test.cpp`](../tests/arm64_trampoline_exec_test.cpp)
- **Tier 3 真机自动化自检 Mod**：[`tests/fixtures/sdk_self_test_mod/main.lua`](../tests/fixtures/sdk_self_test_mod/main.lua) 与 [`tests/fixtures/sdk_self_test_mod/mod.json`](../tests/fixtures/sdk_self_test_mod/mod.json)
- **全流程三层编排器**：[`tools/run_device_sdk_suite.py`](../tools/run_device_sdk_suite.py)
