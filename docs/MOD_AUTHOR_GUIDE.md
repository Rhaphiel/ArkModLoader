# ArkModLoader Mod 作者入门

> 提示：ArkModLoader 当前处于 `3.0.0-beta` 测试阶段（Android `arm64-v8a` 主力测试，iOS `arm64` 已提供初步可用性），SDK 行为与部分边缘接口仍可能微调。Lua Mod 可直接 `require("ark_stdlib.event_helpers")` / `layout_presets` / `ui_components` / `theme_kit` / `practice_kit` 复用内置只读标准库；跨端高性能算力可优先选用纯解释态 [Wasm Mod](WASM_MODS.md)。

仓库提供了 Lua、WebAssembly（C++20 / Rust）与 C++ 原生模板。Lua 与 Wasm Mod 均支持免重签部署与无线热重载（`ark dev --watch`）；C++ 模板使用公开的 `ark_sdk_cpp`，适合需要原生 C-ABI 的 Mod。

| 模板 | 清单 | 入口 |
| --- | --- | --- |
| [Lua](../tests/fixtures/mods/starter_lua_mod/) | Manifest v2，`loader_api: ^1.2.0` | `main.lua` |
| [WebAssembly (C++20 / Rust)](WASM_MODS.md) | Manifest v2，`loader_api: ^1.2.0`（`ark new --wasm-cpp` / `--wasm-rust`） | `mod.wasm`（`wasm_entry`） |
| [C++20](../tests/fixtures/starter_cpp_mod/) | Manifest v3，`loader_api: ^1.2.0`，`abi_min: 2.0` | `libark_starter_cpp.so` |

仓库 [`examples/`](../examples/) 目录保留了 7 个示例 Mod（6 个 v2.0.0 Lua 示例：判定条、判定框、修复特殊天键音频、练习模式、自制曲导入、极其星穹主题；以及 1 个 Wasm 示例：`ark.wasm_visualizer`），可作为开发参考。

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
