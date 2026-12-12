# ArkModLoader 兼容性与 3.0 迁移预备指南

> **当前兼容决策**：根据 [`ADR-006`](adr/ADR-006-runtime-compatibility.md)，在 `2.9.0-beta` 基线上**暂不启动破坏性的 C-ABI `v3.0` 或 `loader_api` `2.0` 升级**；现有版本化 ModBus 服务表、能力图谱与可选备份格式已足以支撑当前路线。本文档记录所有兼容轴、已弃用/历史入口的迁移对照、用户数据升级与回退演练步骤，以及未来若正式立项 `3.0.0` 时必须满足的验收清单。

## 1. 独立版本轴现状（`2.9.0-beta` 基线）

产品版本号不等于二进制接口或数据格式版本。排查兼容问题时请分别核对以下版本轴：

| 维度 | 当前版本 | 兼容策略 | 参考契约 |
| :--- | :--- | :--- | :--- |
| 加载器产品版本 | `2.9.0-beta` | `2.x` 内保持向后兼容，不因产品升级破坏脚本或存档 | [`CHANGELOG.md`](../CHANGELOG.md) |
| 原生 C-ABI | `v2.2`（`ArkHostAPI` 冻结在 `v2.0` / 18 方法） | 仅允许在分层/域 ModBus 表尾部追加并递增次版本；加载前校验 `ark_mod_min_api_version` | [`ADR-005`](adr/ADR-005-c-abi-v2-convergence-and-cpp-sdk.md) · [`abi_v2.0.lock.json`](../sdk/c_api/abi_v2.0.lock.json) |
| Lua / Loader API | `1.2.0`（46 命名空间 / 767 函数） | `stable` 整个 `1.x` 保持兼容；`experimental` 需 `experimental_apis: true`；`deprecated` 持续可用并仅首次告警 | [`ADR-003`](adr/ADR-003-lua-api-stability-policy.md) · [`API_REFERENCE.md`](API_REFERENCE.md) |
| Mod 清单 (`mod.json`) | `manifest_version` `1` / `2` / `3` | 运行时兼容 `v1`–`v3`；CLI 校验要求显式 `version`，`.amod` 要求 `v2+` 与 `loader_api`；`> 3` 拒收且不改写原文件 | [`mod.manifest.schema.json`](../schemas/mod.manifest.schema.json) · [`MOD_AUTHOR_GUIDE.md`](MOD_AUTHOR_GUIDE.md) |
| Wasm 沙箱导入 | WAMR `2.4.6` 纯解释态 | IDL 单源生成 Host Imports；缺能力或超内存上限在加载/调用前明确报错 | [`WASM_MODS.md`](WASM_MODS.md) |
| 完整备份归档 | `schema_version` `1`（默认导出）/ `2`（可选 SHA-256） | 读端同时支持 `v1`/`v2`；默认继续写 `v1` 以支持退回旧版；`> 2` 拒收并保留本地数据 | [`BACKUP_FORMAT.md`](BACKUP_FORMAT.md) |
| 持久化文档 (`ARKDOC`) | 信封 `ark_doc: 1`，载荷 `schema_version: 1` | IEEE CRC-32 校验 + 原子替换；兼容旧纯文本读取；未来 `schema_version > 1` 返回 `UnsupportedSchema` 并保留原件 | [`atomic_document_store.cpp`](../runtime/data/atomic_document_store.cpp) |
| 游戏绑定档案 | `BindingProfile` Schema `v3.1` | 内置档案 `v3.1`，外部目录兼容读取 `v2`/`v3` 档案 | [`GAME_VERSION_UPGRADE_SOP.md`](GAME_VERSION_UPGRADE_SOP.md) |

---

## 2. 历史与已弃用接口迁移对照

下表汇总所有已弃用、保留占位或处于过渡期的公开入口，供 Mod 作者在 `2.x` 阶段平滑迁移：

| 类别 | 旧用法 | 推荐替代用法 | 当前运行时行为与诊断 | 计划移除时机 |
| :--- | :--- | :--- | :--- | :--- |
| Lua 动画接口 | `ark.anim.*`（15 个函数） | `ark.live_art.*` | 整个 `loader_api` `1.x` 保持可用；每个 `(mod_id, api)` 首次调用输出一次 `WARN`，`ark.meta.lua` 标注 `---@deprecated` | 不早于 `loader_api` `2.0.0` |
| 原生场景角色槽位 | `ArkHostLuaBridgeAPI::register_lua_scene_role` / `unregister_lua_scene_role` | 使用 `ark:lifecycle` 场景事件与显式命名空间注册 | 自 `2.3.0` 起固定返回 `false`，槽位冻结以保持 `v2.x` 二进制布局 | 仅在正式开启 C-ABI `v3.0` 时移除 |
| 清单旧入口字段 | `mod.json` 顶层 `"entry": "main.lua"` | `"entry_script": "main.lua"` | 运行时与 CLI 均兼容读取，建议新项目统一写 `entry_script` | 不早于 Manifest `v4` 弃用周期 |
| 清单缺省版本 | `manifest_version: 1` 省略 `"version"` | 显式声明 `"manifest_version": 2`（或 `3`）、`"version"` 与 `"loader_api": "^1.2.0"` | 运行时回退 `0.1.0`；`ark verify` / `ark pack` 要求显式 `version` | 不早于 `loader_api` `2.0.0` |
| 备份导出格式 | 仅清单标志的 `v1` ZIP | 需要逐文件防篡改/防截断校验时调用 `export_full_backup(path, 2)` | 默认仍写 `v1` 以允许退回 `2.8.x` 旧版本；读端无缝支持 `v1` 与 `v2` | 移动端回退演练通过后再评估切换默认写端 |
| 原生扩展启动入口 | 未导出 `ark_mod_min_api_version` 或 ABI 不匹配的二进制 | 导出 `ark_mod_min_api_version()` 并匹配 `mod.json` `abi_min`（`2.0`–`2.2`） | **在调用 `ark_mod_init()` 前强制拒绝**，关闭库句柄并在诊断中同时给出所需与实际宿主 ABI（如 `host ABI 2.2`） | 已于 `2.9.0-beta` 强制生效 |

---

## 3. 用户数据升级、中断恢复与回退演练手册

在升级测试版或演练版本回退时，请始终在**隔离副本目录**中操作，保留一份离线原始备份，勿使用玩家唯一存档。

### 3.1 从 `2.8.x`（v1 备份）升级至 `2.9.0-beta`

1. 在旧版本导出完整备份（`v1` ZIP），确认包含 `ARK_BACKUP_MANIFEST.json` 与预期 `mods/`、`state/mods_state.dat`、`config/settings.cfg`、`mod_data/`、`profiles/`。
2. 在新版目标目录执行恢复或冷启动：
   - 宿主启动时先执行 `HotReloadManager::recover_interrupted_restore()`，在读取配置与加载 Mod 前收敛未完成事务。
   - 跨设备导入不会继承原机的 `allow_unbundled_native_extensions: true` 开关（会在提交前按本机策略重写为 `false`），同时清理目标机 `private_files_dir` 下已恢复 Mod 的旧原生证明缓存。
   - 无签名完整备份不会携带 `.so`/`.dylib`/`.dll`/`.dex` 等原生二进制；原生扩展需通过签名 `.amod` 包重新安装。
3. 升级验证完成后，可按需额外导出 `schema_version = 2` 归档保存逐文件 SHA-256 清单快照。

### 3.2 升级或恢复中断的排查原则

- 事务日志位于 `<base_files_dir>/.ark_restore/`（含 `owner`、`stage/`、`pending/`、`committed/` 与 `plan.json`）。
- 若进程在 `pending/` 阶段终止，**切勿手动删除 `.ark_restore/` 目录**；下次使用支持事务恢复的版本冷启动会自动依据 `plan.json` 将原件从 `pending/old/` 归还，并可对回滚中断安全重试。
- 若日志损坏、路径变更或旧件缺失，宿主会保留现场并拒绝继续写入，排查前应先完整备份 `<base_files_dir>` 目录。

### 3.3 从 `2.9.0-beta` 退回旧版本（`2.8.x`）

1. 先确认目标目录中不存在未收敛的 `.ark_restore/pending`（如有，先用当前版本冷启动完成恢复）。
2. 使用默认 `schema_version = 1` 导出回退备份（`export_full_backup(path)`）；不要将 `v2` 归档交给仅支持 `v1` 的旧版本加载器。
3. 在旧版本恢复该 `v1` 备份，验证设置项、`mod_data` 与 Lua Mod 正常启动，再重启一次确认状态持久化稳定。

### 3.4 遇到未来格式时的 fail-closed 行为

旧版本加载器遇到高版本产物时必须保留现有用户文件并输出明确版本诊断：
- 备份清单 `schema_version > 2`：拒绝恢复，返回 `Unsupported future backup schema_version <N> (supported: 1..2); original files retained`。
- 内部版本化文档（`settings.cfg`、`mods_state.dat`）`schema_version > 1`：拒绝恢复，透传 `Document schema_version <N> exceeds supported version 1`。
- 清单 `manifest_version > 3`：扫描器与 `ark verify` 均拒收且不修改原始 `mod.json`。

---

## 4. 宿主机回归覆盖与未来 3.0.0 准入门禁

### 已接入的宿主机兼容回归

- **原生二进制加载前 ABI 拒绝**：`configuration.test_native_extension_pre_init_abi_rejection`（[`test_runtime_configuration.cpp`](../tests/test_runtime_configuration.cpp)）覆盖缺少 `ark_mod_min_api_version`、`v1.0`/`v3.0`/`v2.99` 不兼容与高于 `mod.json` `abi_min` 五类情形，断言 `ark_mod_init()` 永不执行且错误包含所需与实际宿主 ABI。
- **v1 → v2 升级、未来文档拒收、跨设备授权清理与 v1 回退演练**：`backup_restore.test_backup_upgrade_rollback_future_doc_and_attestation_drill`（[`test_backup_restore.cpp`](../tests/test_backup_restore.cpp)）。
- **双端清单一致性**：14 份共享样本（[`tests/fixtures/manifest_cases.json`](../tests/fixtures/manifest_cases.json)）在 C++ `ModScanner` 与 Python `ark verify` / `ark pack` 同步核验。
- **冻结 C-ABI 锁与 AST 门禁**：[`tools/check_c_abi.py`](../tools/check_c_abi.py)、[`tools/audit_runtime_ast.py`](../tools/audit_runtime_ast.py) 与 [`tools/check_generated_artifacts.py`](../tools/check_generated_artifacts.py)。

### 未来若重新立项 `3.0.0` 的强制门禁

在启动任何不兼容的 `3.0.0-alpha` 之前，必须全部满足：
1. 完成 Linux `ASan/UBSan`、`TSan` 与只读 `installed_cli` CI 验证，并留存日志。
2. 在 Android 与 iOS 真机隔离副本上完成完整备份中断恢复、管理器提示与帧耗时实测。
3. 在 [`ADR-006`](adr/ADR-006-runtime-compatibility.md) 中补充无法通过 `v2.x` 追加表解决的具体技术阻碍；若引入 C-ABI `v3.0`，必须保留 `sdk/c_api/abi_v2.0.lock.json` 并新增独立 `sdk/c_api/abi_v3.0.lock.json`，同时用旧头文件实际编译的二进制样本验证兼容或加载前拒绝路径。
