# 常见问题 (FAQ)

## 安装与启动

### Q1：游戏启动后看不到 Mod 管理器入口，如何排查？
1. 通过 `adb logcat -s "ArkModLoader/Bootstrap:I" "ArkModLoader/LuaHost:I"` 确认加载器是否已启动，正常日志中会包含 `version=3.2.0-beta` 与 `dir=<数据目录>`。
2. 检查 APK 是否已集成 DEX Bootstrap（`ArkLoaderInitProvider`）：
   ```powershell
   python tools/patcher/ark_patcher.py inspect <your.apk>
   ```
3. 确认 `libarkloader.so` 已放入 APK 的 `lib/arm64-v8a/` 且通过 `verify-loader` 16KB 页对齐校验。

### Q2：提示进入了安全模式（Safe Mode），怎么处理？
若连续启动发生崩溃，`CrashGuard` 会尝试将可疑 Mod 或扩展加入隔离列表，并在当前进程内进入安全模式（仅加载内置 `ark.mod_manager`）：
1. 打开主界面的 **Mod 管理器**，查看安全模式提示与被隔离项的原因。
2. 禁用或移除故障 Mod，点击 **退出安全模式**。
3. **完全关闭并重新启动游戏进程**即可按正常模式尝试启动。

### Q3：升级新版 Arcaea 后部分功能失效？
当新版本 `libcocos2dcpp.so` 的 Build-ID 未命中内嵌档案，或部分序言校验失败时，加载器会对受影响能力执行降级：
- 在 Lua 中调用 `ark.registry.host_profile()`，查看 `binding_profile_id` 与 `capability_statuses` 中的降级原因。
- 如当前 Build-ID 尚无对应档案，可参考 [Arcaea 版本升级流程](/guide/version-upgrade) 完成迁移核对，并将 `.profile.json` 放入 `<base_files_dir>/profiles/` 下重启测试。

### Q4：目前支持 iOS 吗？
**已提供初步的 iOS `arm64` 可用性（免越狱 W^X 安全模式 + 7.3.1 AOT 静态桥接 ABI v2 + 静态 FMOD 音频引擎 + `CS_DEBUGGED` 自适应运行态探测）**。仓库已内嵌 iOS `7.3.1`（`ios-arm64-e0598f23`，258 个核验符号含 41 个 FMOD/AudioProvider 静态入口 + `inline=84 / gates=6 / imm=3 / vtable=632` AOT 静态桥接）与 `6.15.0`（`ios-arm64-c2e0da47`，VTable 模式）两份实测 Mach-O 绑定档案，提供 macOS 原生编译（`ios-arm64`）与 Windows/Linux 交叉编译（`ios-arm64-cross`）预设（默认开启 `ARK_MONOLITHIC_BUNDLE=ON` 单包多扩展聚合，或使用 `-DARK_MONOLITHIC_BUNDLE=OFF` 输出 8 个独立 `.dylib`），以及 `tools/patcher/ark_patcher.py patch-ipa` 与 ArkPatcher Windows 便携版一键注入未加密 `.ipa` 生成待签名安装包。常规免越狱下严格零运行时改码；探测到 `CS_DEBUGGED`（如 SideStore JIT / StikDebug / LiveContainer）时以严格两阶段 W^X 解锁未覆盖位点动态回退。详见 [构建与验证指南 — 编译 iOS 与打包 IPA](/guide/quickstart#五、编译-ios-arm64-加载器与打包未签名注入版-ipa)。

### Q4.1：iOS 注入包安装后如何查看日志和放置 Mod？
`patch-ipa` 会确保开启 `UIFileSharingEnabled` 与 `UISupportsDocumentBrowser`。首次打开应用后，在 iOS 自带 **“文件” App → 我的 iPhone → Arcaea → ArkModLoader** 中即可直接管理 `mods/`、`profiles/` 与查看 `logs/arkloader.log`。原生 C++ 扩展（`.dylib`）因 iOS 代码签名约束不可从 `Documents/` 动态加载，需随 IPA 打包进 `Frameworks/`（通过 `patch-ipa --mod-dylib`）。

---

## Mod 开发与调试

### Q5：调用某些 `ark.*` API 返回 `nil` 和 `Permission denied`？
1. 在 [API 文档](/api/) 查看该函数的 `所需权限`，在 `mod.json` 的 `permissions` 数组中声明并在 Mod 管理器中授权。
2. 若函数标记为 `experimental`，需要在 Manifest v2/v3 中显式添加 `"experimental_apis": true`。
3. 若沙箱层级为 `offline`，则仅在离线沙箱下允许调用。

### Q6：为什么在官方服环境下练习模式或自定义音符不生效，或者结算显示 `NOT SAVED`？
设计上，任何修改谱面、判定、倍速或注册自制曲的功能都不应用于 `*.lowiro.com` 官方服在线计分；判定条、判定框和修复特殊天键音频等不修改游玩逻辑的 Mod 则在 `standard` 模式下运行。

### Q7：为什么 Android 10+ 不能从外部目录加载 `.so`？
受 Android API 29+ SELinux 与 Android 14+ Safer DCL 限制，无法直接对可写外部目录中的二进制执行 `dlopen`。标准做法是将原生 C++ Mod 的 `.so` 随 APK 打包到 `lib/arm64-v8a/`（使用 `ark_patcher.py patch --mod-so ...`），并在 `mods/<id>/mod.json` 中填写对应文件名。自 `2.6.0-alpha` 起，对于通过受信 Ed25519 公钥签名（`allow_native_code == true` 且未吊销）的 `.amod` 原生扩展，亦可在内置管理器工具箱经二次确认显式开启「允许未内置签名原生扩展（高风险）」，由宿主校验 SHA-256 并以 `0400` 只读权限落盘至应用私有 `native_cache/<sha256>.so` 后加载（默认严格关闭）。若需跨端免重签高性能扩展，推荐使用纯解释态 **Wasm Mod**。

### Q8：为什么 `on_frame` 里不能执行耗时操作或死循环？
`on_frame` 运行于游戏渲染主线程，且受 **500,000 Lua 指令上限**限制，超限会中止本次回调并记录错误。HTTP 请求与下载应使用异步的 `ark.net.*` 接口。

---

## 构建与检查

### Q9：本地运行 `audit_sdk_static.py --require-so` 提示找不到 `libcocos2dcpp.so`？
仓库不跟踪专有游戏二进制文件。可将本地基线 `libcocos2dcpp.so` 放入已忽略的 `Others/game_binaries/baseline/libcocos2dcpp.so`（或仓库根目录），检查脚本与宿主机测试会自动识别；无 `.so` 时直接运行 `python tools/audit_sdk_static.py` 即可基于 `*.facts.json` 完成离线检查。

### Q10：整机备份恢复中断或提示未来版本 / ABI 不兼容怎么处理？
- **恢复中途进程退出**：请勿手动删除 `<base_files_dir>/.ark_restore/` 目录；使用当前版本冷启动会自动按 `.ark_restore/pending/plan.json` 完成回滚并归还原文件。
- **未来备份或配置版本**：遇到高版本备份（`schema_version > 2`）或高版本配置文档时，加载器会保留现有文件并拒绝覆盖；如需退回旧版，请在当前版本使用默认 `v1` 格式重新导出备份（详见仓库 `docs/BACKUP_FORMAT.md` 与 `docs/MIGRATION_3_0.md`）。
- **原生扩展 ABI 不兼容**：原生扩展必须在进入 `ark_mod_init()` 前导出 `ark_mod_min_api_version()` 并匹配宿主 C-ABI（当前 `v2.2`）；不兼容的二进制会在初始化前被安全拒绝并给出所需与实际版本。

### Q11：Android 11+ / 15 系统禁止文件管理器访问 `Android/data` 目录，怎么导出崩溃日志？
- **诊断拓展（`ark.diagnostics`）**：进入 Mod 管理器 → `ark.diagnostics` → 配置，点击 **「获取日志」** 或 **「自选目录导出」**，系统会通过 Android SAF 目录选择器（或 iOS「文件」导出面板）让你直接选择 `Download/` 等任意外部可访问目录；也可在「自定义导出目录」填入固定外部路径持久保存。
- **启动崩溃安全恢复面板**：启动前连击逃生门或在崩溃后呼出「ArkModLoader 安全恢复面板」，选择「导出崩溃与启动日志」同样默认弹出系统目录选择器（并保留手动输入目录与系统分享回退），无需任何额外存储权限或 `AndroidManifest.xml` 修改。
