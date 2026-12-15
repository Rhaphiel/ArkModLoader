# 构建与验证指南

本页介绍如何编译 ArkModLoader 的宿主机测试套件、Android `arm64-v8a` 加载器与 **iOS `arm64` 加载器**，以及如何运行仓库检查脚本、单元测试与 APK / IPA 注入打包。

> 平台提示：**Android `arm64-v8a`** 为主力真机测试目标；**iOS `arm64`** 已完成完整原生/交叉编译链路与免越狱未签名 IPA 注入打包流程（Alpha 阶段，待真机全面验证）。

## 环境准备

| 组件 | 版本要求 | 用途 |
| :--- | :--- | :--- |
| **CMake** | `>= 3.22` | 构建配置（配合 `CMakePresets.json`） |
| **Ninja** | 常见版本即可 | Android / iOS / Linux / macOS 并行构建 |
| **Python** | `>= 3.12` | IDL / 拓扑 / Profile 生成、静态检查与 APK / IPA Patcher |
| **宿主编译器** | MSVC 2022 (`C++20`) 或 Clang 16+ | 宿主机单元测试与 ASan/UBSan |
| **Android NDK** | `28.2.13676358` | 编译 Android `arm64-v8a` `.so`（Windows 下其内置 LLVM 也可用于 iOS 交叉编译） |
| **iOS SDK**（iOS 目标可选） | Xcode `iphoneos` SDK 或解压版 `iPhoneOS16.5.sdk` | 编译 iOS `arm64` `.dylib`（原生 macOS 或 Windows/Linux 交叉编译） |
| **Node.js**（可选） | `>= 20` | 本地预览或构建网页版 Wiki |

Windows PowerShell 下如使用 Android SDK 自带的 CMake/Ninja，可先加入 `PATH`：

```powershell
$env:PATH = "$env:ANDROID_HOME\cmake\3.22.1\bin;$env:PATH"
```

---

## 一、静态检查、生成物一致性与 Python 工具单测

```powershell
# 1. 架构与绑定静态检查（本地有基线 libcocos2dcpp.so 时可追加 --require-so）
python tools/audit_sdk_static.py

# 2. 生成物与 Schema 漂移检查
python tools/check_generated_artifacts.py

# 3. Python 工具脚本单元测试（全部三套）
python -B -m unittest tools/test_tools_suite.py
python -B -m unittest tools/test_offline_toolchain.py
python -B -m unittest tools/test_portable_patcher.py
```

::: tip 修改单源文件后的同步命令
- 修改 `runtime/**/module.yaml` 后：`python tools/gen_module_topology.py`
- 修改 `bindings/arkbind/*.arkbind` 后：`python tools/arkbind_codegen.py`（若需同步更新 Schema v3 Profile 元数据，运行 `python tools/migrate_binding_profile_v3.py --in-place`）
- 修改 `sdk/idl/*.yaml` 后：`python tools/sdk_idl.py`（并运行 `python wiki/scripts/sync_api_docs.py` 同步 Wiki）
- 增删测试、清单或 Schema 后：`python tools/gen_repo_stats.py` 与 `python tools/gen_api_binding_cost_graph.py`
:::

---

## 二、宿主机编译与 CTest 单元测试

### Windows (MSVC `/W4`)

```powershell
# 全量宿主机测试组合（内核 + 第一方扩展）
cmake --preset host-win64
cmake --build --preset host-win64 -- /m
ctest --preset host-win64 --parallel 8 --output-on-failure

# 按标签运行指定套件
ctest --preset host-win64 -L runtime_contracts --output-on-failure

# 纯内核组合（不启用第一方扩展）
cmake --preset host-win64-kernel
cmake --build --preset host-win64-kernel -- /m
ctest --preset host-win64-kernel --output-on-failure
```

### Linux / macOS (Clang + ASan/UBSan)

```bash
cmake --preset host-clang-asan -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build --preset host-clang-asan
python3 tools/audit_runtime_ast.py build/host-clang-asan/compile_commands.json
ctest --preset host-clang-asan --parallel 4 --output-on-failure
```

---

## 三、编译 Android `arm64-v8a` 加载器与扩展

```powershell
cmake --preset android-arm64
cmake --build --preset android-arm64
```

主要构建产物位于 `build/android-arm64/`：

| 输出文件 | 说明 | CMake 开关 |
| :--- | :--- | :--- |
| `libarkloader.so` | 核心加载器（16KB 页对齐，仅导出 `JNI_OnLoad` 与 `ark_get_host_api`） | 必选 |
| `libark_live_art_ext.so` | 动态立绘 / Flipbook / Sprite3D 扩展 | `ARK_EXT_PRESENTATION` |
| `libark_world_ext.so` | 离线自定义 World 扩展 | `ARK_EXT_PRESENTATION` |
| `libark_partners_ext.so` | 自定义搭档与技能扩展 | `ARK_EXT_PRESENTATION` |
| `libark_story_ext.so` | 剧情与 VN 脚本扩展 | `ARK_EXT_PRESENTATION` |
| `libark_modes_ext.so` | 自定义段位与玩法修饰符扩展 | `ARK_EXT_PLAY` |
| `libark_replay_ext.so` | 回放录制与 Ghost 扩展 | `ARK_EXT_PLAY` |
| `libark_diagnostics_ext.so` | 可选：双会话日志、系统崩溃采集与断点续传 HTTPS 上报 | `ARK_EXT_OPS` |
| `libark_updater_ext.so` | 可选：Ed25519 验签社区自更新与本机 APK/IPA 重打包 | `ARK_EXT_OPS` |

纯内核精简构建（不含第一方扩展）：

```powershell
cmake --preset android-arm64-kernel
cmake --build --preset android-arm64-kernel
```

### ELF 16KB 页对齐与导出符号校验

```powershell
# 校验核心加载器
python tools/patcher/ark_patcher.py verify-loader build/android-arm64/libarkloader.so

# 校验单个第一方扩展（应仅导出 ark_mod_min_api_version / ark_mod_init / ark_mod_shutdown）
python tools/patcher/ark_patcher.py verify-extension build/android-arm64/libark_story_ext.so
```

---

## 四、APK 集成、便携图形打包器与真机调试

Windows 用户可直接使用 **ArkPatcher 绿色便携版（`ArkModLoader.exe`）**。打开 APK 或 IPA 后，点击「导入 ZIP」或「导入目录」加载本地 Release，也可从 GitHub Release 同步。Android 的 `--no-assets` 会移除源 APK 内置游戏资源并保留本次注入的加载器配置。

命令行打包示例：

```powershell
# 检查 APK 是否包含 DEX Bootstrap（ArkLoaderInitProvider）与 ArkPlatformBridge
python tools/patcher/ark_patcher.py inspect <input.apk>

# 注入 libarkloader.so（默认将包名改为 gem.arc.aml / 国服 gem.arc.aml.cn 以免覆盖官方原包；
# 默认 --aot-bridge on，未知 Build-ID 会自动尝试适配。可选 auto 或 off。
# 仅在 --mod-so 包含 libark_updater_ext.so 时才会自动注入 REQUEST_INSTALL_PACKAGES 与 ArkApkUpdater DEX）
python tools/patcher/ark_patcher.py patch `
  --apk <input.apk> `
  --loader build/android-arm64/libarkloader.so `
  --aot-bridge auto `
  --out build/out-patched.apk `
  --keystore <debug.keystore> --alias androiddebugkey --pass android
```

> 关于两个可选网络层扩展（`ark.diagnostics` / `ark.updater`）的裁剪规则、客户端服务器设置及自建更新源/崩溃接收服务器教程，请参阅 [网络扩展：社区更新与崩溃诊断（含服务器搭建）](/guide/ops-extensions-and-server)。

启动测试包后，可通过 logcat 查看加载器数据目录（`dir=`）与当前版本（`3.2.0-beta`）：

```bash
adb logcat -s "ArkModLoader/Bootstrap:I"
```

如需运行真机测试脚本（连接 ADB 调试设备后）：

```powershell
python tools/run_device_sdk_suite.py --device <serial> --include-gameplay --timeout 60
```

如需运行面向 **Android 模拟器（兼容 MuMu 12 多虚拟屏幕与 Android 15 受限目录）** 与 **iOS 模拟器** 的 3.1.0 自动化测试 Mod 与运行器（覆盖 E1 曲库事务、E2 解析器接管/受控对象、E3 资源监听/主题 6K 恢复、自选目录日志导出与 5 阶段场景穿通，详见仓库 `docs/EMULATOR_TESTING.md`）：

```powershell
# 宿主机自检运行器与测试 Mod 打包
python tools/run_emulator_test_suite.py --self-test

# Android 模拟器全 5 阶段回归（boot / gl_ready / main_menu / song_select / gameplay）
python tools/run_emulator_test_suite.py --platform android --device <serial> `
  --package gem.arc.aml --include-gameplay `
  --test-export-dir /sdcard/Download/ArkEmuLogs `
  --report build/emu_android_report.json --markdown-report build/emu_android_report.md

# iOS 模拟器回归（macOS + Xcode simctl）
python3 tools/run_emulator_test_suite.py --platform ios --bundle-id gem.arc.aml `
  --report build/emu_ios_report.json --markdown-report build/emu_ios_report.md
```

`1.3.1-alpha` 的 MuMu 游玩验证覆盖 Arcaea 7.3.1c，包含内置 Mod 管理器第一方扩展显隐开关与原生配置入口、Autoplay 全键型判定与 `NOT SAVED` 锁存、`ark.modes` 轨道随机/天地翻转/上隐下隐，以及 `ark.replay` 真实记录回放、暂停键无阻塞交互、内置回放管理器与 `.arkrep` v2 搭档/技能/血条重建；同时延续此前版本的动态立绘、选曲同步、离线练习与绑定档案校验。`6.x` 基线及 `7.3.1` 的绑定档案已与本地二进制校验。FMOD 预排程音效的设备验证覆盖钩点安装，实际播放时序待专项验证。

---

## 五、编译 iOS `arm64` 加载器与打包未签名注入版 IPA

ArkModLoader 支持两种 iOS 构建方式，均自动设置 `LC_ID_DYLIB = @rpath/<filename>` 与严格导出符号白名单：
- **默认单二进制聚合模式（`ARK_MONOLITHIC_BUNDLE=ON`，`ios-arm64` / `ios-arm64-cross` 默认启用）**：将选中的第一方扩展静态打包进单个 `libarkloader.dylib`，免越狱侧载只需重签 1 个动态库。
- **独立动态库模式（配置时追加 `-DARK_MONOLITHIC_BUNDLE=OFF`）**：分别产出核心加载器 `libarkloader.dylib` 以及全部 8 个独立第一方扩展（`live_art`、`world`、`partners`、`story`、`modes`、`replay`、`diagnostics`、`updater`），供 ArkPatcher 便携图形打包器自由勾选。

### 方式 A：macOS 原生编译（Xcode / AppleClang + Ninja）

```bash
cmake --preset ios-arm64 -DPython3_EXECUTABLE="$(which python3)"
cmake --build --preset ios-arm64

# 纯内核精简构建（不含第一方扩展）
cmake --preset ios-arm64-kernel -DPython3_EXECUTABLE="$(which python3)"
cmake --build --preset ios-arm64-kernel
```

### 方式 B：Windows / Linux 交叉编译（Clang + `ld.lld -flavor darwin` + iPhoneOS SDK）

无需 macOS 即可在 Windows 或 Linux 上直接产出真实的 iOS `arm64` Mach-O `.dylib`：

1. 获取一份解压后的 iPhoneOS SDK（例如 Theos `iPhoneOS16.5.sdk`，确认其根目录存在 `SDKSettings.plist`），并选择以下任意方式供 `cmake/ios-cross.toolchain.cmake` 定位：
   - 放入仓库已忽略路径 `Others/local_tools/ios_sdk/iPhoneOS16.5.sdk`（工具链自动识别）；或
   - 设置环境变量 `IOS_SDK_ROOT`；或
   - 配置时显式传入 `-DIOS_SDK_ROOT=<path>`。
2. 确保环境中存在 LLVM `clang++` 与 `ld.lld`（Windows 下如已安装 Android NDK 28.2，工具链会自动复用其内置 LLVM 19；也可通过环境变量 `IOS_CROSS_LLVM_BIN` 指定）。
3. 执行交叉编译：

```powershell
$env:PATH = "$env:ANDROID_HOME\cmake\3.22.1\bin;$env:PATH"

cmake --preset ios-arm64-cross
cmake --build --preset ios-arm64-cross
```

### 校验 iOS Mach-O `.dylib` 产物

`ark_patcher.py` 内置纯 Python Mach-O 64-bit 解析器，在 Windows / Linux / macOS 上均可直接校验：

```powershell
# 校验核心加载器（ARM64 MH_DYLIB、iOS 平台、@rpath/libarkloader.dylib、仅导出 _ark_get_host_api）
python tools/patcher/ark_patcher.py verify-loader build/ios-arm64-cross/libarkloader.dylib

# 若以 -DARK_MONOLITHIC_BUNDLE=OFF 构建独立扩展，可逐一校验 8 个独立第一方扩展
foreach ($ext in @("live_art","world","partners","story","modes","replay","diagnostics","updater")) {
  python tools/patcher/ark_patcher.py verify-extension "build/ios-arm64-cross-release/libark_${ext}_ext.dylib"
}
```

### 注入已砸壳 IPA 并生成未签名安装包

1. **检查原始 IPA**：确认目标主程序（`Payload/Arc-mobile.app/Arc-mobile`）已砸壳（`cryptid == 0`），且其 `LC_UUID` 命中内嵌 Profile（如 7.3.1 的 `e0598f23...` 或 6.15.0 的 `c2e0da47...`）：

```powershell
python tools/patcher/ark_patcher.py inspect-ipa <Arcaea-7.3.1-Original.ipa>
```

2. **执行注入打包**：自动完成 `LC_LOAD_DYLIB @rpath/libarkloader.dylib` 注入、按 `LC_UUID` 自动匹配内嵌 Profile（或配合 `--auto-adapt` 自动重定位）注入 **AOT 静态桥接段**（`__ARK_TEXT` RX + `__ARK_DATA` RW，7.3.1 预埋 **84 个内联桩** + **6 个门控桩** + **3 个动态立即数桩** + **632 个静态虚表分派槽**；可用 `--profile <path>` 显式指定或 `--no-static-bridge` 切回纯 VTable 模式）、**默认将 `Info.plist` 中的 `CFBundleIdentifier` 重命名为 `gem.arc.aml`**（国服为 `gem.arc.aml.cn`，以免覆盖官方原包，可用 `--bundle-id <id>` 自定义或 `--keep-bundle-id` 保留原标识）、清除失效 `LC_CODE_SIGNATURE` 与 `_CodeSignature/`/`SC_Info/`/`embedded.mobileprovision`、自动识别单包加载器（仅打包单个 `libarkloader.dylib`，或按需附带 `--mod-dylib` 打包独立扩展）入 `Frameworks/`（保留 `0755` 可执行权限），并确保 `Info.plist` 开启 `UIFileSharingEnabled` 与 `UISupportsDocumentBrowser`：

```powershell
# 推荐：使用默认单二进制聚合（ARK_MONOLITHIC_BUNDLE=ON），可选 --app-name / --app-icon 替换显示名与主图标
python tools/patcher/ark_patcher.py patch-ipa `
  --ipa <Arcaea-7.3.1-Original.ipa> `
  --loader build/ios-arm64-cross/libarkloader.dylib `
  --app-name AMLoader `
  --app-icon tools/patcher/portable/ui/icon.png `
  --out build/Arcaea-7.3.1-AMLoader-3.2.0-beta-unsigned.ipa

# 可选：若以 -DARK_MONOLITHIC_BUNDLE=OFF 构建独立扩展，可按需传入 --mod-dylib（或在 ArkPatcher 便携版勾选）
python tools/patcher/ark_patcher.py patch-ipa `
  --ipa <Arcaea-7.3.1-Original.ipa> `
  --loader build/ios-arm64-cross-release/libarkloader.dylib `
  --mod-dylib build/ios-arm64-cross-release/libark_live_art_ext.dylib `
  --mod-dylib build/ios-arm64-cross-release/libark_world_ext.dylib `
  --mod-dylib build/ios-arm64-cross-release/libark_partners_ext.dylib `
  --mod-dylib build/ios-arm64-cross-release/libark_story_ext.dylib `
  --mod-dylib build/ios-arm64-cross-release/libark_modes_ext.dylib `
  --mod-dylib build/ios-arm64-cross-release/libark_replay_ext.dylib `
  --mod-dylib build/ios-arm64-cross-release/libark_diagnostics_ext.dylib `
  --mod-dylib build/ios-arm64-cross-release/libark_updater_ext.dylib `
  --out build/Arcaea-7.3.1-AMLoader-3.2.0-beta-standalone-unsigned.ipa
```

3. **重签与真机安装**：
   - **TrollStore**：直接导入生成的未签名 `.ipa` 安装（推荐，无需重签与 7 天续签）。
   - **AltStore / SideStore / Sideloadly / Feather / ESign**：直接导入未签名 `.ipa` 由工具使用个人/开发者证书对主程序及 `Frameworks/*.dylib` 统一重签安装；如使用免费个人 Apple ID 且遇 App Extension 数量限制，可在上一步追加 `--strip-plugins`。
   - **数据目录与日志查看**：首次启动后打开系统 **“文件” App → 我的 iPhone → Arcaea → ArkModLoader**：
     - `logs/arkloader.log`：查看启动诊断、Profile 匹配、VFS/场景 Hook 状态与崩溃归因；
     - `mods/`：放置 Lua Mod 目录；
     - `profiles/`：放置外部覆写 `*.profile.json`（如需测试新版本）。

::: tip 免越狱 iOS W^X 与 AOT 静态桥接说明
免越狱 iOS 禁止运行时修改 `__TEXT` 可执行代码页，且 iOS 17–27+ 对 `__DATA_CONST` 启用硬件 TPRO 只读保护。针对 **7.3.1（`ios-arm64-e0598f23`）**，`patch-ipa` 默认会在离线重打包阶段向主程序追加 16KB 页对齐的 `__ARK_TEXT`（`r-x` 静态分派桩）与 `__ARK_DATA`（`rw-` 原子控制槽），预埋 84 路内联桩（含 5 路 `AudioProviderFMODiOS` 音频生命周期钩子）、6 处门控补丁、3 处设置页动态立即数与 632 个静态虚表分派槽，并配合 28 个静态链接 FMOD C++ 入口与 13 个 `AudioProviderFMODiOS` 入口绑定，在不违反任何 Apple W^X / 代码签名规则的前提下解锁联机上传隔离（`isolation`）、内存自制曲库（`live_catalog`）、4 阶段谱面管线与门控（`chart_pipeline`）、输入/音符/时间轴与完整 FMOD 倍速/A–B 循环音频控制、`SettingsLayerV2` 原生菜单页、`story` 隐藏锁门控与 `live_art` 陀螺仪等核心功能。若使用 `--no-static-bridge` 或未适配静态桥接的旧版本（如 `6.15.0`），加载器会自动回退至纯 VTable 模式并按能力粒度安全降级。
:::

## 五、一键脚本化打包 Release / 社区更新包 / 品牌 APK & IPA

当需要同时发布 GitHub Releases 压缩包、`ark.updater` 社区自更新清单，以及以 `AMLoader` 品牌名与 Patcher 默认图标打包 Android APK 和 iOS 未签名 IPA 时，可直接使用仓库内置的统一脚本 `tools/package_release.py`（自动读取 `CMakeLists.txt` 版本号、`llvm-strip` 裁剪、校验 ELF/Mach-O 导出卫生、生成并验签 Ed25519 社区更新清单及 `SHA256SUMS.txt`）：

```powershell
# 一键生成 release/（GitHub Releases）、updater/（静态社区更新目录）、apk/ 与 ios/ 品牌包
python tools/package_release.py `
  --version 3.2.0-beta `
  --channel beta `
  --android-build-dir build/android-arm64 `
  --ios-standalone-dir build/ios-arm64-standalone `
  --ios-monolithic-dir build/ios-arm64-cross `
  --source-apk <Arcaea-7.3.1c-Original.apk> `
  --source-ipa <Arcaea-7.3.1-Original.ipa> `
  --app-name AMLoader `
  --app-icon tools/patcher/portable/ui/icon.png `
  --out-dir Others/3.2.0-beta
```

- **默认品牌与隔离**：脚本默认使用 `--app-name AMLoader`、`--app-icon tools/patcher/portable/ui/icon.png`、Android `--package-name gem.arc.aml` 与 iOS `--bundle-id gem.arc.aml`，避免覆盖官方正版应用。
- **合规边界**：生成的 `release/release-manifest.json`（GitHub Releases 平铺布局）与 `updater/release-manifest.json` + `updater/artifacts/`（独立静态站布局）均通过 `tools/release_packager.py` 严格校验并附带 Ed25519 签名，**仅包含开源的 `.so` / `.dylib` / `.dex` 产物**，绝不包含专有游戏 APK/IPA 或引擎二进制。
- **仅打开源 Release + 社区更新包**：省略 `--source-apk` 与 `--source-ipa` 即可跳过本地安装包生成；运行 `python tools/package_release.py --self-test` 可执行离线自检。
