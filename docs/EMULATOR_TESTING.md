# Android 模拟器 / iOS 模拟器自动化测试流程

本文说明如何使用模块化测试 Mod（`tests/fixtures/sdk_310_emulator_test_mod`）与跨平台调度脚本（`tools/run_emulator_test_suite.py`）在 **Android 模拟器/真机** 和 **iOS 模拟器/设备** 上验证 ArkModLoader 3.1.0 能力与自选目录日志导出修复。

## 一、覆盖范围

测试 Mod 按职责拆分为四个独立套件：
- `suites/suite_core_and_parser.lua`：A1/A2/A4 AFF 解析与字节保真编辑（`ark_stdlib.text_edits`）、编译能力状态、E2a/E2b/E2c 解析器四模式接管、`replace` 零原生解析旁路、7 层诚实能力报告、统一 IR、受控对象生命周期与 `ark_stdlib.parser_kit`。
- `suites/suite_catalog_and_data.lua`：E1 目录事务校验（`pack_parent` 环检测、JSON Pointer 错误）、`ark_stdlib.data` 原子插入/嵌套 Patch（`DELETE`/`NULL`）/撤销回滚与 C1/C2 难度解锁规则。
- `suites/suite_resources_and_export.lua`：E3 `ark.platform.watch_store`（权限边界、热重载去重、外部变更合并）、`ark.vfs.describe_asset`（权限隔离与元数据）、`ark.vfs.invalidate_scope`（封面刷新与贴图缓存失效）、`ark.theme.restore`（4K/6K 附加轨与判定线同步恢复），以及自定义目录日志导出验证。
- `suites/suite_live_scenes.lua`：实时 GL / `MainMenuScene` / `SongSelectScene` / `GameScene` 场景节点、安全区、消费端钩子、离线成绩隔离与时钟采样。

## 二、Android 模拟器自动化测试

1. 启动 Android ARM64 / x86_64（带 Houdini）模拟器并确认 `adb devices` 在线。
2. 运行自动化脚本（自动备份/恢复 `mods_state.dat` 与 `settings.cfg`，并验证日志写入 `/sdcard/Download/ArkEmuLogs` 而非受限 `Android/data`）：

```bash
python tools/run_emulator_test_suite.py \
  --platform android \
  --test-export-dir /sdcard/Download/ArkEmuLogs \
  --report build/emu_android_report.json \
  --markdown-report build/emu_android_report.md
```

如需连同选曲与游玩场景一并自动推进，追加 `--include-gameplay`；如需顺带安装新打包 APK，追加 `--install-apk <path.apk>`。

## 三、iOS 模拟器自动化测试（macOS + Xcode）

1. 启动目标 iOS 模拟器并安装含 `libarkloader.dylib` 的应用包。
2. 运行自动化脚本（通过 `xcrun simctl` 自动定位沙盒 `Documents/ArkModLoader/`、抓取统一日志与持久化 JSON 报告并在结束后恢复原状态）：

```bash
python3 tools/run_emulator_test_suite.py \
  --platform ios \
  --bundle-id moe.low.arc \
  --report build/emu_ios_report.json \
  --markdown-report build/emu_ios_report.md
```

如在自签/外挂容器环境中手动拉起应用，可传 `--ios-container <AppDataContainerDir>` 跳过 `simctl`。

## 四、手动导入 `.zip` 与交互式自选导出目录验收

如希望直接通过文件导入运行测试 Mod：

```bash
python tools/run_emulator_test_suite.py --package-mod build/ark.sdk_310_emulator_test.zip
```

导入并启用后，可在游戏内手动验收以下两条依赖系统 UI 选择器的交互路径：
1. **日志诊断拓展自选目录导出**：进入 Mod 设置 -> **诊断与日志** -> 点击 **获取日志** 或 **自选目录导出**（也可进入 **3.1.0 自动化测试** -> **测试自选目录日志导出**），确认弹出 Android SAF 目录选择器或 iOS「文件」导出面板，选择 `Download` / 「我的 iPhone」等外部目录后文件可正常读取。
2. **安全恢复面板自选目录导出**：重启游戏后 3 秒内三指长按 1.2 秒或左上角连点 5 次唤起 **ArkModLoader 安全恢复面板** -> 点击 **导出崩溃与启动日志** -> 在系统目录选择器中选择非 `data/` 的外部目录，确认 `.zip` 日志包成功写入所选位置（取消选择时可重试或手动指定路径/使用分享面板）。

## 五、主机离线自检（无需真机/模拟器）

```bash
python tools/run_emulator_test_suite.py --self-test
```
