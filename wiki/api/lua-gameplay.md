# Lua SDK：玩法、时间轴与输入

> 本文档由 `wiki/scripts/sync_api_docs.py` 从 `sdk/idl/*.yaml` 同步生成（当前版本为内部测试版，接口细节仍可能调整）。本页包含 **5 个命名空间 / 107 个 Lua 函数**。

涵盖打歌实时遥测与时间轴控制（`ark.game`）、程序化启动游玩（`ark.play`）、独立结算场景（`ark.results`）、多点触控手势与动态判定区（`ark.input_pipeline`）以及 SpecialScene 异常演出钩子（`ark.anomaly`）。

## 本页命名空间速览

| 命名空间 | 函数数 | 引入版本 | 功能简介 |
| :--- | :---: | :---: | :--- |
| [`ark.game`](#arkgame) | 77 | `0.1` | Live GameScene state, telemetry, timeline seek/rewind, and 3D tracks |
| [`ark.play`](#arkplay) | 6 | `0.1` | Programmatic play launch, intro cutscene hooks, and result listeners |
| [`ark.results`](#arkresults) | 5 | `0.2` | Independent Results scene snapshot and return routing |
| [`ark.input_pipeline`](#arkinput_pipeline) | 14 | `0.5` | Multi-touch gesture recognizers and dynamic hitboxes |
| [`ark.anomaly`](#arkanomaly) | 5 | `0.1` | SpecialSceneModifier policies and timeline events |

## 常用代码示例

```lua
-- 监听逐音符实时判定与毫秒误差
ark.events.on_note_judged(function(ev, stats)
    ark.log("debug", string.format(
        "judge=%d delta=%.2fms combo=%d UR=%.2f",
        ev.judge_type, ev.delta_ms, stats.current_combo, stats.unstable_rate
    ))
end)

-- 离线模式下设置 0.8x 倍速并保持视觉流速不变
if ark.get_sandbox_mode() == "offline" and ark.game.timeline_ready() then
    ark.game.set_clock_rate(0.8)
    ark.game.set_preserve_scroll_speed(true)
end
```

---

## `ark.game`

Live GameScene state, telemetry, timeline seek/rewind, and 3D tracks *（引入版本：`0.1`，所属契约域：`gameplay`，共 77 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.game.is_active` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.get_time_ms` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.get_hp` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.get_state` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGameplayAPI.get_gameplay_snapshot` | - |
| `ark.game.set_hp` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGameplayAPI.set_hp` | - |
| `ark.game.add_hp` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.end_game` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGameplayAPI.end_game` | - |
| `ark.game.set_not_saved` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.get_not_saved_state` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.get_ui_layer` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGameplayAPI.get_ui_layer_handle` | - |
| `ark.game.get_hp_bar` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGameplayAPI.get_hp_bar_handle` | - |
| `ark.game.get_track_layer` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.get_track_camera_mask` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.register_track_lane` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGeometryAPI.register_track_lane` | - |
| `ark.game.unregister_track_lane` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGeometryAPI.unregister_track_lane` | - |
| `ark.game.set_track_lane_mesh` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGeometryAPI.set_track_lane_mesh` | - |
| `ark.game.register_mesh_3d` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.set_mesh_3d` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.unregister_mesh_3d` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.pick_track_lane` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGeometryAPI.pick_track_lane` | - |
| `ark.game.get_track_lane_quad` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGeometryAPI.get_track_lane_quad` | - |
| `ark.game.read_track_touches` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGeometryAPI.read_track_touches` | - |
| `ark.game.project_world_to_screen` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGeometryAPI.project_world_to_screen` | - |
| `ark.game.get_active_notes` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.get_scene` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGameplayAPI.get_scene_handle` | - |
| `ark.game.draw_hitboxes` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.seek` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGameplayAPI.seek_to_ms` | - |
| `ark.game.set_time_frozen` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.is_time_frozen` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.set_finish_suppressed` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.is_finish_suppressed` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.set_blank_sandbox` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.is_blank_sandbox` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.exit_sandbox` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.spawn_sandbox` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.has_pending_sandbox` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.set_side` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.set_background` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.set_metadata` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.get_chart_revision` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.get_chart_aff` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.get_chart_doc` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.apply_chart_aff` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGameplayAPI.apply_chart_aff` | - |
| `ark.game.edit_chart` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.add_note` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.update_note` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.remove_note` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.get_scroll_speed` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.get_track_depth_at` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.set_scroll_speed` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.set_bpm_base` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.has_hot_rebuild` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.timeline_ready` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.get_telemetry` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.set_clock_rate` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.get_clock_rate` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.set_preserve_scroll_speed` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.get_preserve_scroll_speed` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.get_chart_time_ms` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.set_note_hide_before_ms` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.seek_to` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.restart_at` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.is_relaunching` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.prepare_segment` | `(start_ms: integer, opts?: table) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGameplayAPI.prepare_segment` | Prepare a practice segment with real-time wall-clock lead-in, 6K enwiden freeze, in-place pre-A suppression, and optional strict_end_ms B cutoff |
| `ark.game.set_timing_policy` | `(opts: table) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGameplayAPI.set_timing_policy` | Patch clock policy: sample_interval_ms (-1 auto, 0 every tick), deadband_ms, max_step_ms, hard_sync_ms, reject_drift_ms (0 disabled), sample_at_unity (read-only at 1x), scale_device_offset and smooth_audio_sync. |
| `ark.game.set_no_fail` | `(enabled: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGameplayAPI.set_no_fail` | Override the active offline game's native No-Fail flag or restore its original value |
| `ark.game.is_no_fail` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGameplayAPI.is_no_fail` | Read the active offline game's native No-Fail flag |
| `ark.game.quit_to_song_select` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGameplayAPI.quit_to_song_select` | Exit an active offline game through the native quit route and latch NOT SAVED |
| `ark.game.set_judgement_suppressed` | `(enabled: boolean, opts?: table) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGameplayAPI.set_judgement_suppressed` | Independently suppress judgement settlement, visual feedback, and hit sounds in an offline session |
| `ark.game.get_clock_sample` | `() -> table?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | Read the last cached audio clock observation without polling. Reports sequence, monotonic_ms, chart_ms, audio_ms, audio_origin_ms, drift_ms, correction_ms and rejected. Nil until sampled or after reset. |
| `ark.game.get_timing_policy` | `() -> table` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | Query the active GameplayTimingService offset scaling and smooth audio sync policy |
| `ark.game.set_note_hide_after_ms` | `(cutoff_ms?: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | Set or clear optional strict B upper-bound cutoff so notes and judgements strictly after B are suppressed |
| `ark.game.get_note_hide_after_ms` | `() -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | Return the active strict B upper-bound cutoff timestamp in milliseconds (INT32_MAX when disabled) |
| `ark.game.get_scene_generation` | `() -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `timeline_control` | `main_gl` | - | Return the monotonic GameScene generation counter incremented on each scene attach |
| `ark.game.get_eligibility` | `() -> table` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `timeline_control` | `main_gl` | `ArkGameplayAPI.get_eligibility` | Return a read-only GameplayEligibilitySnapshot classifying current session mode and practice or preview eligibility |
| `ark.game.preview_seek` | `(req: table\|integer) -> table` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGameplayAPI.execute_preview_transaction` | Execute a confirmable paused preview seek transaction with stale-ID rejection, atomic rollback, and irreversible NOT SAVED latch |
| `ark.game.cancel_preview` | `(restore_ms?: integer) -> table` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGameplayAPI.cancel_preview` | Cancel an active preview session, restoring timeline to the original anchor while keeping BGM paused and NOT SAVED latched |

---

## `ark.play`

Programmatic play launch, intro cutscene hooks, and result listeners *（引入版本：`0.1`，所属契约域：`lua_services`，共 6 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.play.launch` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | `ArkGameplayAPI.launch_song` | - |
| `ark.play.retry` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | - |
| `ark.play.on_before_launch` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | - |
| `ark.play.on_intro_cutscene` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | - |
| `ark.play.on_result` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | - |
| `ark.play.get_last_session` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | - |

---

## `ark.results`

Independent Results scene snapshot and return routing *（引入版本：`0.2`，所属契约域：`lua_services`，共 5 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.results.is_active` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | - | - |
| `ark.results.get_last_run` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | - | - |
| `ark.results.retry` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | - | - |
| `ark.results.set_return_route` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | - | - |
| `ark.results.get_return_route` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | - | - |

---

## `ark.input_pipeline`

Multi-touch gesture recognizers and dynamic hitboxes *（引入版本：`0.5`，所属契约域：`input_pipeline`，共 14 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.input_pipeline.is_ready` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | `ArkInputPipelineAPI.is_ready` | - |
| `ark.input_pipeline.status` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | - | - |
| `ark.input_pipeline.register_gesture_rule` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | `ArkInputPipelineAPI.register_gesture_rule` | - |
| `ark.input_pipeline.register_dynamic_area` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | `ArkInputPipelineAPI.register_dynamic_area` | - |
| `ark.input_pipeline.set_arctap_horizontal_span` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | `ArkInputPipelineAPI.set_arctap_horizontal_span` | - |
| `ark.input_pipeline.on_touch_move` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | - | - |
| `ark.input_pipeline.get_active_fingers` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | - | - |
| `ark.input_pipeline.on_continuous_tick` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | - | - |
| `ark.input_pipeline.set_autoplay` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | `ArkInputPipelineAPI.set_autoplay` | - |
| `ark.input_pipeline.set_timing_windows` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | - | - |
| `ark.input_pipeline.clear_timing_windows` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | - | - |
| `ark.input_pipeline.unregister` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | - | - |
| `ark.input_pipeline.set_game_input_blocked` | `(blocked: boolean, opts?: table) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkInputPipelineAPI.set_game_input_blocked` | Block or unblock underlying game touch, back key, and keyboard input (scoped per mod_id) |
| `ark.input_pipeline.is_game_input_blocked` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Return whether any mod is currently blocking underlying game input |

---

## `ark.anomaly`

SpecialSceneModifier policies and timeline events *（引入版本：`0.1`，所属契约域：`gameplay`，共 5 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.anomaly.set_policy` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `anomaly_visual` | `main_gl` | - | - |
| `ark.anomaly.on_event` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `anomaly_visual` | `main_gl` | - | - |
| `ark.anomaly.load_specialscene_json` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `anomaly_visual` | `main_gl` | - | - |
| `ark.anomaly.unregister_specialscene` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `anomaly_visual` | `main_gl` | - | - |
| `ark.anomaly.on_specialscene_action` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `anomaly_visual` | `main_gl` | - | - |

