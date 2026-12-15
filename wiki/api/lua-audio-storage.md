# Lua SDK：音频、VFS 与存储设置

> 本文档由 `wiki/scripts/sync_api_docs.py` 从 `sdk/idl/*.yaml` 同步生成（当前版本为内部测试版，接口细节仍可能调整）。本页包含 **6 个命名空间 / 100 个 Lua 函数**。

涵盖 FMOD BGM/SFX 播放与音效路径解析器（`ark.audio`）、虚拟文件系统挂载与解析（`ark.vfs`）、每 Mod 沙箱键值与文件存储（`ark.storage`）、统一 Mod/原生配置系统（`ark.settings`，默认当前 Mod 作用域，支持可选 `mod_id` 及 `"@native"` 原生设置页）、离线成绩历史（`ark.history`）及离线玩家档案（`ark.profile`）。

## 本页命名空间速览

| 命名空间 | 函数数 | 引入版本 | 功能简介 |
| :--- | :---: | :---: | :--- |
| [`ark.audio`](#arkaudio) | 27 | `0.1` | FMOD BGM/SFX playback, rate control, and SFX resolvers |
| [`ark.vfs`](#arkvfs) | 15 | `0.1` | Virtual file system asset mounting and resolution |
| [`ark.storage`](#arkstorage) | 15 | `0.1` | Per-mod sandboxed persistent key-value storage |
| [`ark.settings`](#arksettings) | 30 | `0.1` | Unified per-mod declarative & imperative configuration API (replaces legacy dual settings/mod_settings) |
| [`ark.history`](#arkhistory) | 9 | `0.2` | Offline play history, best scores, and clear lamps |
| [`ark.profile`](#arkprofile) | 4 | `0.2` | Offline player profile display state |

## 常用代码示例

```lua
-- 统一 ark.settings 注册当前 Mod 私有 2 级配置项（自动出现在 Mod Manager「配置」界面）
ark.settings.add_category("general", "常规选项", 10)
ark.settings.add_slider("alpha", "general", "不透明度", "调整 HUD 透明度", 0.2, 1.0, 0.8)

-- 注册 FMOD 特殊天键音效解析器
ark.audio.add_sfx_resolver(function(raw_path)
    local vpath = raw_path:gsub("^file:///android_asset/", "")
    return ark.vfs.resolve_host_path(vpath)
end, 50)
```

---

## `ark.audio`

FMOD BGM/SFX playback, rate control, and SFX resolvers *（引入版本：`0.1`，所属契约域：`lua_services`，共 27 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.audio.is_ready` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | - | - |
| `ark.audio.play_sfx` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | `ArkGameplayAPI.play_sfx` | - |
| `ark.audio.play_sfx_file` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | - | - |
| `ark.audio.stop_sfx_file` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | - | - |
| `ark.audio.preload_sfx_file` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | - | - |
| `ark.audio.set_sfx_volume` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | - | - |
| `ark.audio.load_bgm` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | - | - |
| `ark.audio.play_bgm` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | - | - |
| `ark.audio.unload_bgm` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | - | - |
| `ark.audio.set_bgm_volume` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | - | - |
| `ark.audio.set_bgm_paused` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | - | - |
| `ark.audio.get_bgm_position` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | - | - |
| `ark.audio.set_bgm_position` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | - | - |
| `ark.audio.set_rate` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | - | - |
| `ark.audio.get_length_ms` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | - | - |
| `ark.audio.get_song_length_ms` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | - | - |
| `ark.audio.add_sfx_resolver` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | - | - |
| `ark.audio.remove_sfx_resolver` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | - | - |
| `ark.audio.has_sfx_hook` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | - | - |
| `ark.audio.set_pitch_preserve` | `(enabled: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | - | Enable or disable FMOD PitchShift DSP pitch preservation (auto-cascades dual DSP below 0.5x and above 2.0x up to 2.50x) |
| `ark.audio.is_pitch_preserve` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | - | Return whether pitch preservation is currently enabled |
| `ark.audio.get_rate_status` | `() -> table` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | - | Return requested and applied timeline rates, source_override, source_rate (source ms per media ms), PitchShift stages and fallback diagnostics |
| `ark.audio.extract_waveform` | `(source: table, opts?: table, callback: fun(res: table)) -> integer?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | - | Asynchronously extract normalized peak/RMS audio waveform envelope on a background worker with LRU caching |
| `ark.audio.set_bgm_source_override` | `(song_id: string, difficulty: integer, rate: number, host_audio_path?: string) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-offline">offline</span> | `audio_control` | `main_gl` | `ArkRuntimeServicesAPI.audio_set_bgm_source_override` | Register or clear a pre-rendered local BGM asset on the original source timeline for a song, difficulty, and playback rate |
| `ark.audio.acquire_bgm_control` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Acquire exclusive BGM control, suppressing native menu/song-select BGM overlaps until released |
| `ark.audio.release_bgm_control` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Release exclusive BGM control held by the calling mod |
| `ark.audio.stop_all_bgm` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Pause and mute all native FMOD BGM slots cleanly without invalidating AudioManager handles |

---

## `ark.vfs`

Virtual file system asset mounting and resolution *（引入版本：`0.1`，所属契约域：`core`，共 15 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.vfs.mount_file` | `(virtual_path: string, host_path: string, priority?: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `vfs_overlay` | `main_gl` | `ArkHostVfsAPI.mount_file` | 按优先级挂载单个虚拟文件路径覆写 |
| `ark.vfs.mount_dir` | `(virtual_prefix: string, host_dir: string, priority?: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `vfs_overlay` | `main_gl` | `ArkHostVfsAPI.mount_directory` | 按优先级挂载虚拟目录前缀覆写 |
| `ark.vfs.mount_file_scoped` | `(scope: string, virtual_path: string, host_file_path: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `vfs_overlay` | `main_gl` | `ArkHostVfsAPI.mount_file_scoped` | Mount a single file under a named sub-scope so it can be unmounted independently via unmount_scoped |
| `ark.vfs.mount_dir_scoped` | `(scope: string, virtual_prefix: string, host_dir_path: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `vfs_overlay` | `main_gl` | `ArkHostVfsAPI.mount_directory_scoped` | Mount a directory under a named sub-scope so it can be unmounted independently via unmount_scoped |
| `ark.vfs.unmount_scoped` | `(scope: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `vfs_overlay` | `main_gl` | `ArkHostVfsAPI.unmount_scoped` | Unmount all file and directory mounts owned by the given sub-scope |
| `ark.vfs.unmount_dir` | `(virtual_prefix: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `vfs_overlay` | `main_gl` | `ArkHostVfsAPI.unmount_directory` | Unmount a single directory mount registered by this mod at virtual_prefix |
| `ark.vfs.resolve_host_path` | `(virtual_path: string) -> string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `vfs_overlay` | `main_gl` | - | 依次通过 VFS 与宿主搜索路径解析逻辑资源对应的本地真实文件路径 |
| `ark.vfs.read_song_text` | `(song_id: string, filename: string) -> string?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `vfs_overlay` | `main_gl` | - | Read authorized text. UTF-16 LE/BE with BOM is converted to UTF-8. NUL is rejected. Input and output limit: 2 MiB. |
| `ark.vfs.find_song_asset` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `vfs_overlay` | `main_gl` | - | - |
| `ark.vfs.add_rewrite_rule` | `(scope: string, pattern: string, target: string, opts?: table) -> integer?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `vfs_overlay` | `main_gl` | `ArkHostVfsAPI.add_rewrite_rule` | Register a scoped glob/prefix/exact VFS rewrite rule (rejects protected catalog/database paths) |
| `ark.vfs.remove_rewrite_rule` | `(rule_id: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `vfs_overlay` | `main_gl` | `ArkHostVfsAPI.remove_rewrite_rule` | Remove a previously registered VFS rewrite rule owned by this mod and purge path caches |
| `ark.vfs.clear_rewrite_scope` | `(scope?: string) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `vfs_overlay` | `main_gl` | `ArkHostVfsAPI.clear_rewrite_scope` | Remove all VFS rewrite rules under a named scope (or all scopes owned by this mod when omitted) |
| `ark.vfs.list_assets` | `(virtual_prefix: string, opts?: table) -> string[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `vfs_overlay` | `main_gl` | `ArkHostVfsAPI.list_assets` | List available canonical virtual asset paths under virtual_prefix from APK and mounted VFS layers |
| `ark.vfs.describe_asset` | `(virtual_path: string) -> table?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `vfs_overlay` | `main_gl` | - | Query canonical provenance, source layer, file metadata, and authorized host path for a virtual asset path |
| `ark.vfs.invalidate_scope` | `(scope?: string, opts?: table) -> table?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `vfs_overlay` | `main_gl` | - | Invalidate VFS resolution caches, optional scoped mounts/rewrites, FileUtils path cache, and Cocos2d-x TextureCache for the caller mod |

---

## `ark.storage`

Per-mod sandboxed persistent key-value storage *（引入版本：`0.1`，所属契约域：`platform_bridge`，共 15 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.storage.get` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.storage.set` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.storage.get_num` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.storage.set_num` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.storage.get_bool` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.storage.set_bool` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.storage.remove` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.storage.save` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.storage.data_dir` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.storage.dir_stats` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.storage.list_files` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.storage.read_file` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.storage.write_file` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.storage.delete_file` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.storage.clear_dir` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |

---

## `ark.settings`

Unified per-mod declarative & imperative configuration API (replaces legacy dual settings/mod_settings) *（引入版本：`0.1`，所属契约域：`ui_tree`，共 30 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.settings.add_category` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.add_toggle` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.add_slider` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.add_action` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.add_text` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.add_text_input` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.add_submenu` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.remove_item` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.update_item` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.clear_items` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.refresh` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.open_submenu` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.go_back` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.get_text` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.set_text` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.get_option` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.set_option` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.get_float` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.set_float` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.on_change` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.off_change` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.trigger_action` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.has_config` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.list_categories` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.list_items` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.open_config` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.close_config` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.is_config_open` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.enable_native_page_injection` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.native_page_status` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |

---

## `ark.history`

Offline play history, best scores, and clear lamps *（引入版本：`0.2`，所属契约域：`lua_services`，共 9 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.history.get_best` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.history.list_bests` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.history.recent_runs` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.history.last_run` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.history.record_run` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.history.clear_chart` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.history.compute_grade` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.history.compute_clear_lamp` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.history.list_native_bests` | `() -> table[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Read native Arcaea local best scores and clear types from ScoreManager SQLite storage |

---

## `ark.profile`

Offline player profile display state *（引入版本：`0.2`，所属契约域：`lua_services`，共 4 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.profile.get` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.profile.set_display_name` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.profile.get_partner` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.profile.set_partner` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |

