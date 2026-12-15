# ArkModLoader Mod 作者入门

> 提示：ArkModLoader 当前处于 `3.2.0-beta` 测试阶段（新增内核离线 WebView UI 子系统，Android `arm64-v8a` 主力测试，iOS `arm64` 已提供初步可用性），SDK 行为与部分边缘接口仍可能微调。Lua Mod 可直接 `require("ark_stdlib.event_helpers")` / `layout_presets` / `ui_components` / `theme_kit` / `practice_kit` / `text_edits` / `data` / `parser_kit` 复用内置只读标准库；现代前端弹窗/配置/场景开发请参考 [WebView UI 开发指南](WEBVIEW_UI_GUIDE.md)；跨端高性能算力可优先选用纯解释态 [Wasm Mod](WASM_MODS.md)。

仓库提供了 Lua、WebAssembly（C++20 / Rust）与 C++ 原生模板。Lua 与 Wasm Mod 均支持免重签部署与无线热重载（`ark dev --watch`）；C++ 模板使用公开的 `ark_sdk_cpp`，适合需要原生 C-ABI 的 Mod。

| 模板 | 清单 | 入口 |
| --- | --- | --- |
| [Lua](../tests/fixtures/mods/starter_lua_mod/) | Manifest v2，`loader_api: ^1.2.0` | `main.lua` |
| [WebAssembly (C++20 / Rust)](WASM_MODS.md) | Manifest v2，`loader_api: ^1.2.0`（`ark new --wasm-cpp` / `--wasm-rust`） | `mod.wasm`（`wasm_entry`） |
| [C++20](../tests/fixtures/starter_cpp_mod/) | Manifest v3，`loader_api: ^1.2.0`，`abi_min: 2.0` | `libark_starter_cpp.so` |

仓库 [`examples/`](../examples/) 目录保留了 9 个示例 Mod（含星曜曲库 `ark.chart_studio` v1.3.0、离线 WebView 示例 `ark.webview_demo`、6 个 v2.0.0 Lua 示例及 1 个 Wasm 示例 `ark.wasm_visualizer`），可作为开发参考。

需要先准备一个已集成 ArkModLoader 的 Android 测试包。启动后可用 `adb logcat -s 'ArkModLoader/Bootstrap:I'` 查看 `Ready` 行中的 `dir=`，即下文所说的加载器数据目录。

Lua Mod 清单可将 `lua_memory_limit_mb` 设为 `32`，将独立 Lua VM 的堆上限从默认 16 MiB 提高至 32 MiB。跨 Mod 消息使用 `ark.events` 或值序列化的 `ark.dispatch`。

## Lua

1. 把 [mod.json](../tests/fixtures/mods/starter_lua_mod/mod.json) 和 [main.lua](../tests/fixtures/mods/starter_lua_mod/main.lua) 复制到加载器数据目录的 `mods/example.starter_lua/`。编写自己的 Mod 时，修改清单中的 `id`、`name` 和 `version`，保持 `entry_script` 与实际文件名一致。
2. 启动测试包，或在 Mod 管理器中选择「热重载」。查看日志中的 `Lua starter loaded`，切换场景后应看到 `Lua starter entered` 和场景名。
3. 修改 `main.lua` 后再次热重载，加载器会清理旧 Mod 的事件回调。

```text
adb logcat -s "ArkModLoader/LuaHost:I"
```

可以将 [`ark.meta.lua`](../sdk/lua_meta/ark.meta.lua) 加入 LuaLS 的 `workspace.library` 以获取补全。请查阅 [API 参考](API_REFERENCE.md) 中的 `Stability`、`Capability` 和线程要求。模板仅使用基础接口且无需申请权限；添加受限功能时，请在 `permissions` 中声明相应能力并做好未授权或能力降级处理。实验接口需要显式设置 `experimental_apis: true`（参见 [Lua API 稳定性约定](adr/ADR-003-lua-api-stability-policy.md)）。

### 自定义扩展界面

- 用 `ark.replay.get_playback_state()` 读取进度、分数和触控轨迹，用 `ark.replay.get_judgement_counts()` 读取七类判定的累计数量。可调用 `ark.replay.set_judgement_hud_enabled(false)` 隐藏内置顶部统计，再通过 `ark.ui` 绘制自己的界面。
- 用 `ark.replay.get_ghost_pace()` 读取 PB 幽灵数据，或用 `ark.replay.on_ghost_update(callback)` 订阅变化。关闭 `set_ghost_hud_enabled` 后，幽灵计算和订阅继续工作。
- 用 `ark.modes.is_modifier_enabled(id)` 读开关，`ark.modes.set_modifier_enabled(id, enabled, false)` 改开关。第三个参数设为 `false` 时保留其他正在运行的修改器，并在冲突时返回错误。参数通过 `get_modifier_config` 和 `set_modifier_config` 读写，快捷按钮可订阅 `on_modifiers_changed` 更新状态。Lua 接口设置当前运行值，跨启动的偏好由调用方保存。改谱类修改器在下次构建谱面时生效。

### 文本与结构化编辑

`ark.aff.parse` 的事件包含源文件行号 `source_line` 和从 1 起算的字节闭区间 `source_start`、`source_end`，可直接用于 `string.sub`。同样的范围可从 `source_audio_offset`、`source_density_factor`、`source_headers` 各条目和显式 `timing_groups` 声明读取。范围只对应传入的原文，游戏内快照不提供。解析警告见 `doc.warnings`。需要规范化输出时编辑 `headers` 或事件并调用 `ark.aff.serialize`。同名头修改最后一项，删除键移除所有同名项。Arc 的 `arctype` 支持任意原始类型，显式修改优先于 `is_skyline`。保留 `source_headers`、`source_arctype` 供比较。

若希望保留未编辑的源字节，可加载 `ark_stdlib.text_edits` 并使用 `apply(source, edits)`。每个编辑项提供 `first`、`last` 和替换字符串 `text`，也可以用 `range` 指向带位置的事件。所有位置基于同一原文。令 `last = first - 1` 表示插入，空替换字符串表示删除。可用 `expected` 核对原文，范围冲突或匹配失败时返回 `nil`、错误信息和可定位的编辑序号。对返回的新文本应重新解析再继续使用位置。此工具同样适用于配置、翻译和其他纯文本。

`ark.chart_pipeline.status()` 反映各编译挂钩与控制入口是否可用。配置请求可以用 `get_extended_chart_rules()` 单独查看。自建内容的 `ark.unlocks` 规则可用 `rating_class` 限定解锁难度，`target_rating_class` 限定进度来源难度。调用 `remove_rule` 撤销自己的规则时保留已保存的解锁标志。手动更新只作用于调用者的规则。

### 完整曲库记录与原子事务

使用 `ark.catalog.read_record_json(kind, id)` 读取单条歌曲（`song`）或曲包（`pack`）的 JSON 字符串，再用 `ark.json.decode` 读取嵌套数据或扩展字段。活跃热注册条目优先，未找到时回退到目录索引。未知类型或缺失条目返回 `nil`。结果是供读取的规范化副本，保留未知字段，原始空白和数字格式可能变化。

对自制曲和自制包的可写变更可通过底层事务接口完成：
- `ark.catalog.get_revision()` 返回单调递增的目录修订号，供并发冲突检测。
- `ark.catalog.hot_update_song(song_id, patch)` 在 GL 线程原子原地更新单条自制曲元数据、曲包归属与 VFS 资源，失败保留原对象、索引与挂载，且不释放游戏中仍被引用的旧原生指针。
- `ark.catalog.validate_changes(req)` 与 `ark.catalog.apply_changes(req)` 支持跨记录的 `insert` / `update` / `patch` / `remove`，提供 `expected_revision` 乐观并发检查、嵌套 `json_ops`（`set`/`delete`/`merge`，以 `ark.json.null` 区分显式 `null` 与删除，保留未知字段）、父包环检测、引用校验、`verify_media` 媒体路径检查及曲包删除策略（`reject`/`cascade`/`reassign`）。提交失败自动回滚。
- `ark.catalog.undo_changes(revision?)` 撤销调用者最近一次（或指定修订）已提交事务，恢复原记录与 VFS 挂载（磁盘文件默认保留）。
- `ark.catalog.invalidate(opts?)` 按依赖作用域（`metadata`、`covers`、`assets`、`song_select`、`song_ids`、`pack_ids`）失效元数据、封面贴图、资源挂载与选曲缓存。

高层封装见内置只读标准库 `ark_stdlib.data`：`open`、`schema`、`query`、`begin_transaction`（含声明式 `data.DELETE` / `data.NULL` 补丁编译）、`rollback`、`undo`、`recover`（基于 `ark.storage` 日志的中断恢复）、`reload` 与 `invalidate`。

### 通用解析器接管、统一 IR 与受控对象生命周期

宿主提供与具体 Mod 业务解耦的通用解析器扩展与受控对象接口（`ark.parser` 与 `ark.object`，均记 `since: 1.3`）：

- **四种处理模式与显式委托**：通过 `ark.parser.register(target, mode, cb, opts?)` 或 `ark.parser.replace(target, cb, opts?)` 注册 `observe`（只读观测）、`transform`（原文改写）、`extend`（扩展分词/语句/未知段）与 `replace`（独立产出统一 IR，默认不调用原生解析器，失败绝不静默降级）。处理器内可通过 `ark.parser.call_next(ctx, override_input?)` 按优先级委托下游（禁止重复调用，替换链尾显式报错），或通过 `ark.parser.call_original(ctx, override_input?)` 显式委托原生解析（带递归保护）。`ark.parser.restore(handle_or_target)` 撤销接管。
- **解析过程与格式解码**：`ark.parser.register_decoder` 在词法分析前将自定义源格式（如自定义键值、XML、二进制等）转为文本或统一 IR；`on_tokenize`、`on_statement`、`on_unknown`（明确选择 `keep` / `transform` / `reject` / `delegate`）、`register_grammar`（`reject` / `override` / `priority` 冲突策略）与 `on_error` 覆盖扩展语法和可恢复诊断。
- **扩展字段、校验与真实消费**：`on_before_parse`、`on_after_parse`（变更后自动复验并在非法变更时回滚）、`register_field`（支持类型、默认值、范围/枚举约束、`rename_from` 声明式迁移与 `migrate` 回调）、`register_type`（声明所需宿主能力）、`register_validator`、`on_object_created`（代次受控句柄通知）与 `on_field_apply`（接入 `song_select_display`、`before_launch`、`song_cell_update`、`chart_build` 真实消费端，异常自动隔离回退）。
- **受控对象句柄（`ark.object.*`）**：通过 `create` -> `get_field` / `set_field` -> `construct` -> `validate` -> `publish` / `release` / `inspect` 以代次受控句柄构造并原子发布对象，无需重新拼回原生文本。重建、重新发布或移除对象后旧句柄自动失效；发布失败自动回滚并保留上一有效版本。
- **7 层诚实能力诊断**：`ark.parser.describe(target)` 与 `ark.parser.get_diagnostics()` 分开报告 `lex`、`parse`、`compile_construct`、`logic`、`render`、`judgement`、`lifecycle` 七层支持状态，以及原生调用计数 `native_parse_calls`、替换绕过计数 `replace_bypass_calls`、注册冲突、未消费字段、能力未满足的类型与最近失败记录。
- **Lua 标准库高层封装**：`ark_stdlib.parser_kit` 提供 `make_ir`、`supports_layer`、`define_extension`（组合注册并支持单次 `dispose()` 清理和失败回滚）与 `parse_and_publish`。

### 编译上下文与时钟观测

`ark.chart_pipeline.on_aff_preprocess` 的回调接收原文和上下文。一次处理链共享 `pass_id`，每个回调收到独立的表。`origin` 为 `native_parse`、`scene_probe`、`rebuild` 或 `unknown`。原生解析通常只有 `parse_mode`，可靠的场景信息可用时才提供 `song_id`、`difficulty`、`scene_generation`、`revision`。探测和重建可能各执行一次，转换应能重复执行且不产生额外副作用。

`ark.audio.get_rate_status()` 中的 `source_rate` 表示每毫秒媒体时间对应的原始音轨毫秒数。`source_override` 可区分 1× 替代文件与普通音轨。播放位置和活动音轨长度使用原始音轨时间。

`ark.game.set_timing_policy` 按字段更新策略，`get_timing_policy` 读回当前值。下表中的时间均以毫秒为单位。

| 字段 | 默认值 | 行为 |
|---|---:|---|
| `sample_interval_ms` | -1 | 自动模式在平滑时每 32 ms 最多查询一次，关闭平滑时逐帧查询。0 表示逐帧，正数为最小采样间隔 |
| `sample_at_unity` | false | 允许 1× 采样，采样本身不调整原速时钟 |
| `deadband_ms` | 12 | 平滑模式忽略绝对值不超过此值的漂移 |
| `max_step_ms` | 24 | 限制单次平滑修正量，必须大于零 |
| `hard_sync_ms` | 180 | 平滑模式达到此阈值直接对齐，必须大于死区 |
| `reject_drift_ms` | 0 | 正数时拒绝超过阈值的样本，优先于纠偏。0 关闭过滤 |

`get_clock_sample()` 返回最近观测的副本，不额外读取音频设备。无有效播放位置或刚重置时返回 `nil`。按 `sequence` 区分样本，`monotonic_ms` 来自宿主单调时钟。`drift_ms` 等于 `audio_ms + audio_origin_ms - chart_ms`。被拒绝的观测保留原始漂移，`rejected` 为真且 `correction_ms` 为零。切换场景、定位、变速和修改策略后请等待新样本。

### 授权资源监听、来源查询、作用域失效与主题恢复（E3）

- **授权目录监听**（需 `file_import` 权限）：`ark.platform.watch_store(spec, callback)` 仅允许监听当前 Mod 自身授权范围（本 Mod 的 `ark.storage.data_dir()`、本 Mod 的 `asset_store` 命名空间，或导入暂存目录）；越界路径或跨 Mod 命名空间会立即拒绝。支持按 `key` 去重以避免热重载重复触发，并在 Mod 卸载时自动注销。返回批处理事件表 `{ watch_id, key, scope_kind, root, added, modified, removed, total_entries, polled_ms }`；可配合 `ark.platform.poll_store_watches(watch_id?)` 主动轮询与 `ark.platform.unwatch_store(watch_id)` 显式释放。
- **资产来源查询与作用域失效**：`ark.vfs.describe_asset(virtual_path)` 返回资产解析来源（`exact_file` / `dir_overlay` / `asset_store` / `unmounted`）、是否覆盖原版、是否归属调用者、`scope`、`size_bytes`、`mtime_ms` 与 `mount_generation`（对非调用者所有的宿主路径自动脱敏）。`ark.vfs.invalidate_scope(scope, opts?)` 刷新指定作用域下的 VFS 路径缓存、`FileUtils` 缓存与 Cocos2d-x `TextureCache`（可选 `unmount = true`、`clear_rewrites = true`）。
- **主题贴图缓存失效与 4K/6K 同步恢复**：主题切换/卸载自动清理旧主题涉及的贴图缓存与重定向规则；`ark.theme.restore(opts?)` 一键还原主题并同步检验与恢复 4K/6K 附加轨道（`img/track_extra_l*.png`、`img/track_extra_r*.png`）和判定线（`img/judgeline*.png`、`img/track_judgeline.png`）。

### 自选目录导出与模拟器自动化测试

- **系统自选目录导出**（绕开受限 `Android/data` 或 `/data/data` 目录）：`ark.platform.export_file_to_directory(src_path, suggested_name, mime_type, callback)` 在 Android 上通过 SAF（`ACTION_OPEN_DOCUMENT_TREE` + `ACTION_CREATE_DOCUMENT` 回退，无需修改 `AndroidManifest.xml`）弹出系统目录选择器，在 iOS 上通过系统文件面板（`UIDocumentPickerViewController`）导出文件。诊断拓展亦提供 `ark.diagnostics.export_logs(dest_dir?)`、`ark.diagnostics.set_export_dir(dir)`、`ark.diagnostics.get_export_dir()` 与 `ark.diagnostics.export_logs_to_picked_dir()`，安全恢复面板同样默认支持自选导出目录。
- **Android 模拟器 / iOS 模拟器自动化回归**：参见 [模拟器与真机自动化测试指南](EMULATOR_TESTING.md)，使用 `tests/fixtures/sdk_310_emulator_test_mod/` 与 `tools/run_emulator_test_suite.py` 执行端到端验证并生成 JSON / Markdown 测试报告。

## C++

安装 CMake 3.22 或更高版本、Ninja 和仓库预设使用的 Android NDK 28.2。以下命令从仓库根目录运行，假设 `ANDROID_HOME` 指向 Android SDK。将 [C++ 模板目录](../tests/fixtures/starter_cpp_mod/) 复制到其他项目时，把 `-DARK_SDK_ROOT` 指向含 `cpp/` 和 `c_api/` 的 `sdk/` 目录即可。

```powershell
cmake -S tests/fixtures/starter_cpp_mod -B build/starter-cpp -G Ninja `
  -DCMAKE_TOOLCHAIN_FILE="$env:ANDROID_HOME/ndk/28.2.13676358/build/cmake/android.toolchain.cmake" `
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-24 -DANDROID_STL=c++_static `
  -DCMAKE_BUILD_TYPE=Release
cmake --build build/starter-cpp
python tools/patcher/ark_patcher.py verify-extension build/starter-cpp/libark_starter_cpp.so
```

1. 在测试包的打包命令中加入 `--mod-so build/starter-cpp/libark_starter_cpp.so`，使 Android 能在 APK 的 `lib/arm64-v8a/` 中找到库（见 [测试包打包步骤](SDK_TESTING_AND_FIX_SOP.md#24-apk-打包前-dex-bootstrap-与-loader-校验)）。
2. 将 [mod.json](../tests/fixtures/starter_cpp_mod/mod.json) 放入加载器数据目录的 `mods/example.starter_cpp/`。清单中 `entry_script` 要与 APK 内的库名一致。基于模板开发时同步修改清单和 [plugin.cpp](../tests/fixtures/starter_cpp_mod/plugin.cpp) 中的 ID、版本及权限。
3. 完整重启测试包。原生 Mod 在启动时加载，启用和停用也在重启后生效。查看 `C++ starter loaded`，切换场景后应看到场景名。

```text
adb logcat -s "ArkModLoader/example.starter_cpp:I"
```

`ark_mod_min_api_version`、`ark_mod_init` 和 `ark_mod_shutdown` 是原生插件的三个入口。模板在 `ark_mod_init` 绑定 `HostClient` 并持有 `ScopedSceneEnterSub`，在 `ark_mod_shutdown` 释放订阅后再重置客户端（参见 [C-ABI v2.0 约定](adr/ADR-005-c-abi-v2-convergence-and-cpp-sdk.md)）。

本地目录适合开发迭代；如需打包 `.amod` 安装包，可参考 [`.amod` 包规范](AMOD_PACKAGE_SPEC.md)。含原生库的 `.amod` 需要由具备原生代码授权（`allow_native_code == true`）的发布者密钥签名（Android 端除随 APK `--mod-so` 打包外，`2.6.0-alpha` 起在内置管理器工具箱二次确认授权后亦支持 `0400` 只读私有 DCL 加载受信签名 `.amod` 原生扩展）。
