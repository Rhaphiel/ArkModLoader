# C-ABI v2.2：运行时服务接口表 (12 表)

> 本文档由 `wiki/scripts/sync_api_docs.py` 从 `sdk/idl/*.yaml` 同步生成（当前版本为内部测试版，部分接口仍在完善中）。本页包含 **12 张接口表 / 326 个 C 方法**。

ArkModLoader 模块化运行时宿主通过 ModBus 导出的 12 张领域服务接口表，涵盖玩法遥测、3D 几何、谱面管线、曲库、输入管线、UI 树、图形媒体、平台桥接、离线 WebView UI（`ArkWebViewAPI`）、本地化/主题、综合运行时服务与沙箱网络。

## 接口表索引

| 接口表 | 头文件 (`sdk/c_api/`) | ModBus ID | 版本 | 方法数 |
| :--- | :--- | :--- | :---: | :---: |
| [`ArkGameplayAPI`](#arkgameplayapi) | `ark_gameplay_api.h` | `ark:gameplay` | `1.6` | 32 |
| [`ArkGeometryAPI`](#arkgeometryapi) | `ark_geometry_api.h` | `ark:geometry` | `1.0` | 16 |
| [`ArkChartPipelineAPI`](#arkchartpipelineapi) | `ark_chart_pipeline_api.h` | `ark:chart_pipeline` | `1.1` | 24 |
| [`ArkLiveCatalogAPI`](#arklivecatalogapi) | `ark_live_catalog_api.h` | `ark:live_catalog` | `1.2` | 19 |
| [`ArkInputPipelineAPI`](#arkinputpipelineapi) | `ark_input_pipeline_api.h` | `ark:input_pipeline` | `1.3` | 20 |
| [`ArkUiTreeAPI`](#arkuitreeapi) | `ark_ui_tree_api.h` | `ark:ui_tree` | `1.5` | 70 |
| [`ArkGraphicsMediaAPI`](#arkgraphicsmediaapi) | `ark_graphics_media_api.h` | `ark:graphics_media` | `1.1` | 25 |
| [`ArkPlatformBridgeAPI`](#arkplatformbridgeapi) | `ark_platform_bridge_api.h` | `ark:platform_bridge` | `1.5` | 26 |
| [`ArkWebViewAPI`](#arkwebviewapi) | `ark_webview_api.h` | `ark:webview` | `1.0` | 11 |
| [`ArkI18nThemeAPI`](#arki18nthemeapi) | `ark_i18n_theme_api.h` | `ark:i18n_theme` | `1.0` | 11 |
| [`ArkRuntimeServicesAPI`](#arkruntimeservicesapi) | `ark_runtime_services_api.h` | `ark:runtime_services` | `1.8` | 60 |
| [`ArkNetAPI`](#arknetapi) | `ark_net_api.h` | `ark:net` | `1.0` | 12 |

---

## `ArkGameplayAPI`

- **头文件**：`sdk/c_api/ark_gameplay_api.h`
- **版本**：`v1.6`
- **说明**：Gameplay State Snapshot, Telemetry, Timing, Custom Note Pipeline & Anomalies
- **ModBus 发现**：`host->import_mod_api("ark", "gameplay", min_ver, &exp)`

### 方法列表（32 项）

| 方法名 | 返回类型 | 参数列表 | 对应 Lua API |
| :--- | :--- | :--- | :--- |
| `get_gameplay_snapshot` | `bool` | `ArkGameplaySnapshot* out_snapshot` | `ark.game.get_state` |
| `subscribe_note_judged` | `uint64_t` | `ArkNoteJudgedCallback cb, void* user_data` | `ark.events.on_note_judged` |
| `unsubscribe_note_judged` | `void` | `uint64_t handle` | - |
| `play_sfx` | `bool` | `int32_t sfx_id` | `ark.audio.play_sfx` |
| `launch_song` | `bool` | `const char* song_id, int32_t difficulty, int32_t game_mode` | `ark.play.launch` |
| `apply_chart_aff` | `bool` | `const char* aff_text` | `ark.game.apply_chart_aff` |
| `seek_to_ms` | `bool` | `int32_t target_ms, bool pause_after, bool keep_combo` | `ark.game.seek` |
| `latch_chart_not_saved` | `bool` | `const char* reason` | - |
| `set_hp` | `bool` | `float new_hp` | `ark.game.set_hp` |
| `end_game` | `bool` | `bool track_lost` | `ark.game.end_game` |
| `get_hp_bar_handle` | `uint64_t` | `void` | `ark.game.get_hp_bar` |
| `get_ui_layer_handle` | `uint64_t` | `void` | `ark.game.get_ui_layer` |
| `get_scene_handle` | `uint64_t` | `void` | `ark.game.get_scene` |
| `get_telemetry_elapsed_ms` | `double` | `void` | - |
| `is_isolation_inline_hooks_installed` | `bool` | `void` | - |
| `launch_song_ex` | `bool` | `const char* song_id, int32_t difficulty, const ArkPlayLaunchOptions* options, char* out_err, size_t out_err_cap` | - |
| `get_selected_partner` | `int32_t` | `void` | - |
| `add_note_render_transform` | `uint64_t` | `const char* owner_mod_id, int32_t priority, ArkGlobalNoteRenderTransformFn fn, void* user_data` | `ark.notes.add_render_transform` |
| `remove_note_render_transform` | `bool` | `const char* owner_mod_id, uint64_t transform_id` | `ark.notes.remove_render_transform` |
| `prepare_segment` | `bool` | `int32_t start_ms, int32_t lead_real_ms, bool freeze_enwiden, bool suppress_until_start, bool pause_after, bool keep_combo` | `ark.game.prepare_segment` |
| `set_timing_policy` | `bool` | `bool scale_device_offset, bool smooth_audio_sync` | `ark.game.set_timing_policy` |
| `set_no_fail` | `bool` | `bool enabled` | `ark.game.set_no_fail` |
| `is_no_fail` | `bool` | `void` | `ark.game.is_no_fail` |
| `quit_to_song_select` | `bool` | `void` | `ark.game.quit_to_song_select` |
| `set_judgement_suppressed` | `bool` | `bool suppress_judge, bool suppress_burst, bool suppress_hit_sfx` | `ark.game.set_judgement_suppressed` |
| `get_gauge_context` | `bool` | `ArkGameplayGaugeContext* out_ctx` | - |
| `set_next_launch_gauge_override` | `bool` | `const ArkGameplayGaugeContext* override_ctx` | - |
| `clear_gauge_override` | `void` | `void` | - |
| `get_eligibility` | `bool` | `ArkGameplayEligibilitySnapshot* out_snapshot` | `ark.game.get_eligibility` |
| `execute_preview_transaction` | `bool` | `const ArkGameplayPreviewRequest* req, ArkGameplayPreviewResult* out_result` | `ark.game.preview_seek` |
| `cancel_preview` | `bool` | `bool has_restore_ms, int32_t restore_ms, ArkGameplayPreviewResult* out_result` | `ark.game.cancel_preview` |
| `prepare_segment_strict` | `bool` | `int32_t start_ms, bool has_strict_end_ms, int32_t strict_end_ms, int32_t lead_real_ms, bool freeze_enwiden, bool suppress_until_start, bool pause_after, bool keep_combo` | `ark.game.prepare_segment` |

### `ark_gameplay_api.h` 结构体定义（15 项）

#### `struct ArkGameplaySnapshot`

```c
typedef struct ArkGameplaySnapshot {
    uint8_t active;
    uint8_t paused;
    uint8_t finished;
    uint8_t _pad0;
    int32_t time_ms;
    float hp;
    int32_t score;
    int32_t combo;
    int32_t max_pure;
    int32_t pure;
    int32_t far;
    int32_t lost;
} ArkGameplaySnapshot;
```

#### `struct ArkNoteJudgedInfo`

```c
typedef struct ArkNoteJudgedInfo {
    int32_t judge_type;
    int32_t early_late;
    uint8_t note_kind;
    uint8_t has_timing_delta;
    uint16_t _pad0;
    int32_t note_id;
    int32_t timing_group;
    int32_t note_time_ms;
    int32_t note_end_ms;
    int32_t hit_time_ms;
    int32_t delta_ms;
    float lane;
    float x;
    float y;
    double mean_delta_ms;
    double unstable_rate;
} ArkNoteJudgedInfo;
```

#### `struct ArkGameplayChartReadyEvent`

```c
typedef struct ArkGameplayChartReadyEvent {
    uint64_t root_node_handle;
    uint64_t chart_revision;
    int32_t difficulty;
    uint32_t _pad0;
    char song_id[128];
} ArkGameplayChartReadyEvent;
```

#### `struct ArkGameplayFrameEvent`

```c
typedef struct ArkGameplayFrameEvent {
    ArkGameplaySnapshot snapshot;
} ArkGameplayFrameEvent;
```

#### `struct ArkGameplayNoteJudgedEvent`

```c
typedef struct ArkGameplayNoteJudgedEvent {
    ArkNoteJudgedInfo note;
    ArkGameplaySnapshot snapshot;
    uint32_t _pad0;
} ArkGameplayNoteJudgedEvent;
```

#### `struct ArkGameplayTouchSampleEvent`

```c
typedef struct ArkGameplayTouchSampleEvent {
    int64_t touch_id;
    int32_t time_ms;
    uint32_t phase;
    float design_x;
    float design_y;
} ArkGameplayTouchSampleEvent;
```

#### `struct ArkGameplayExitEvent`

```c
typedef struct ArkGameplayExitEvent {
    uint64_t root_node_handle;
    ArkGameplaySnapshot final_state;
    uint8_t has_final_state;
    uint8_t has_telemetry;
    uint16_t _pad0;
    double mean_delta_ms;
    double unstable_rate;
} ArkGameplayExitEvent;
```

#### `struct ArkGameplaySettleEvent`

```c
typedef struct ArkGameplaySettleEvent {
    uint64_t root_node_handle;
    uint8_t active_game;
    uint8_t has_result;
    uint8_t cleared;
    uint8_t track_lost;
    int32_t chart_difficulty;
    int32_t result_difficulty;
    int32_t score;
    float hp;
    int32_t max_combo;
    int32_t max_pure;
    int32_t pure;
    int32_t far;
    int32_t lost;
    char chart_song_id[128];
    char result_song_id[128];
} ArkGameplaySettleEvent;
```

#### `struct ArkGameplayActiveSceneEvent`

```c
typedef struct ArkGameplayActiveSceneEvent {
    uint64_t root_node_handle;
    uint8_t active_game;
    uint8_t reserved[7];
} ArkGameplayActiveSceneEvent;
```

#### `struct ArkPlayLaunchOptions`

```c
typedef struct ArkPlayLaunchOptions {
    int32_t game_mode;
    uint8_t has_scroll_speed;
    uint8_t reserved[3];
    float scroll_speed;
    uint32_t _pad0;
    const char* aff_override;
    const char* title_override;
} ArkPlayLaunchOptions;
```

#### `struct ArkNoteRenderTransformCtx`

```c
typedef struct ArkNoteRenderTransformCtx {
    int32_t time_ms;
    uint8_t kind;
    uint8_t flipped_sky;
    uint8_t hidden;
    uint8_t reserved;
    float pos_x;
    float pos_y;
    float pos_z;
    float offset_x;
    float offset_y;
    float offset_z;
    float rot_x;
    float rot_y;
    float rot_z;
    float scale_x;
    float scale_y;
    float scale_z;
    float alpha;
    uint32_t _pad0;
} ArkNoteRenderTransformCtx;
```

#### `struct ArkGameplayGaugeContext`

```c
typedef struct ArkGameplayGaugeContext {
    int32_t partner_id;
    int32_t scene_gauge_type;
    int32_t effective_gauge_type;
    int32_t gauge_visual;
    int8_t skill_sealed;
    int8_t skill_active;
    uint8_t valid;
    uint8_t _pad0;
} ArkGameplayGaugeContext;
```

#### `struct ArkGameplayEligibilitySnapshot`

```c
typedef struct ArkGameplayEligibilitySnapshot {
    uint8_t active;
    uint8_t offline_sandbox;
    uint8_t isolation_ready;
    uint8_t timeline_ready;
    uint8_t practice_eligible;
    uint8_t preview_eligible;
    uint16_t _pad0;
    int32_t mode;
    uint32_t _pad1;
    uint64_t scene_generation;
    uint64_t chart_revision;
    char mode_name[32];
    char deny_code[64];
    char deny_reason[192];
} ArkGameplayEligibilitySnapshot;
```

#### `struct ArkGameplayPreviewRequest`

```c
typedef struct ArkGameplayPreviewRequest {
    uint64_t preview_id;
    uint64_t expected_scene_generation;
    uint64_t expected_chart_revision;
    int32_t target_ms;
    uint8_t keep_audio_paused;
    uint8_t reset_notes;
    uint16_t _pad0;
} ArkGameplayPreviewRequest;
```

#### `struct ArkGameplayPreviewResult`

```c
typedef struct ArkGameplayPreviewResult {
    uint8_t ok;
    uint8_t stale_rejected;
    uint8_t rolled_back;
    uint8_t audio_paused;
    uint8_t not_saved_latched;
    uint8_t _pad0[3];
    uint64_t preview_id;
    uint64_t scene_generation;
    uint64_t chart_revision;
    int32_t settled_ms;
    uint32_t _pad1;
    char error_code[64];
    char error[192];
} ArkGameplayPreviewResult;
```

### `ark_gameplay_api.h` 回调与类型定义

```c
```

### `ark_gameplay_api.h` 关键常量宏

| 宏名 | 值 |
| :--- | :--- |
| `ARK_GAMEPLAY_API_MOD_ID` | `"ark"` |
| `ARK_GAMEPLAY_API_NAME` | `"gameplay"` |
| `ARK_GAMEPLAY_API_VERSION` | `0x00010006u` |
| `ARK_GAMEPLAY_TOPIC_CHART_READY` | `"ark.gameplay.chart_ready"` |
| `ARK_GAMEPLAY_TAG_CHART_READY` | `0x41474352u` |
| `ARK_GAMEPLAY_TOPIC_FRAME` | `"ark.gameplay.frame"` |
| `ARK_GAMEPLAY_TAG_FRAME` | `0x41474652u` |
| `ARK_GAMEPLAY_TOPIC_NOTE_JUDGED` | `"ark.gameplay.note_judged"` |
| `ARK_GAMEPLAY_TAG_NOTE_JUDGED` | `0x41474E4Au` |
| `ARK_GAMEPLAY_TOPIC_TOUCH_SAMPLE` | `"ark.gameplay.touch_sample"` |
| `ARK_GAMEPLAY_TAG_TOUCH_SAMPLE` | `0x41475453u` |
| `ARK_GAMEPLAY_TOPIC_EXIT` | `"ark.gameplay.exit"` |
| `ARK_GAMEPLAY_TAG_EXIT` | `0x41474558u` |
| `ARK_GAMEPLAY_TOPIC_SETTLE` | `"ark.gameplay.settle"` |
| `ARK_GAMEPLAY_TAG_SETTLE` | `0x41475354u` |
| `ARK_GAMEPLAY_TOPIC_ACTIVE_ENTER` | `"ark.gameplay.active_enter"` |
| `ARK_GAMEPLAY_TAG_ACTIVE_ENTER` | `0x41474145u` |
| `ARK_GAMEPLAY_TOPIC_ACTIVE_EXIT` | `"ark.gameplay.active_exit"` |
| `ARK_GAMEPLAY_TAG_ACTIVE_EXIT` | `0x41474158u` |

---

## `ArkGeometryAPI`

- **头文件**：`sdk/c_api/ark_geometry_api.h`
- **版本**：`v1.0`
- **说明**：3D Camera Projection, Tilted Track Lanes, Meshes & Custom Note Types
- **ModBus 发现**：`host->import_mod_api("ark", "geometry", min_ver, &exp)`

### 方法列表（16 项）

| 方法名 | 返回类型 | 参数列表 | 对应 Lua API |
| :--- | :--- | :--- | :--- |
| `project_world_to_screen` | `bool` | `const ArkVec3* world, ArkProjectedPoint* out_point` | `ark.game.project_world_to_screen` |
| `unproject_screen_ray` | `bool` | `float x, float y, ArkWorldRay* out_ray` | - |
| `get_gameplay_track_node` | `uint64_t` | `void` | - |
| `set_node_transform_3d` | `bool` | `uint64_t node, ArkNodeTransform3D transform, const ArkVec3* value` | - |
| `register_track_lane` | `uint64_t` | `uint64_t track, const char* mod_id, const char* lane_id, const ArkTrackLaneSpec* spec` | `ark.game.register_track_lane` |
| `unregister_track_lane` | `bool` | `const char* mod_id, uint64_t lane` | `ark.game.unregister_track_lane` |
| `pick_track_lane` | `bool` | `float x, float y, ArkTrackLaneHit* out_hit` | `ark.game.pick_track_lane` |
| `get_track_lane_quad` | `bool` | `uint64_t lane, ArkVec3 out_corners[4]` | `ark.game.get_track_lane_quad` |
| `read_track_touches` | `size_t` | `uint64_t after, ArkTrackTouch* out, size_t capacity` | `ark.game.read_track_touches` |
| `set_track_lane_mesh` | `bool` | `const char* mod_id, uint64_t lane, const ArkTrackMeshVertex* vertices, size_t count` | `ark.game.set_track_lane_mesh` |
| `register_custom_note_type` | `bool` | `const char* mod_id, const ArkCustomNoteTypeDesc* desc` | - |
| `unregister_mod_note_types` | `void` | `const char* mod_id` | - |
| `apply_chart_aff` | `bool` | `const char* aff_text` | `ark.game.apply_chart_aff` |
| `register_track_mesh_3d` | `uint64_t` | `uint64_t track, const char* mod_id, const char* mesh_id` | - |
| `set_track_mesh_3d` | `bool` | `const char* mod_id, uint64_t mesh, const ArkTrackMesh3DVertex* vertices, size_t count` | - |
| `unregister_track_mesh_3d` | `bool` | `const char* mod_id, uint64_t mesh` | - |

### `ark_geometry_api.h` 枚举定义（3 项）

#### `enum ArkNodeTransform3D`

```c
typedef enum ArkNodeTransform3D {
    ARK_NODE_POSITION_3D = 0,
    ARK_NODE_ROTATION_3D = 1,
    ARK_NODE_SCALE_3D = 2,
} ArkNodeTransform3D;
```

#### `enum ArkTrackTouchPhase`

```c
typedef enum ArkTrackTouchPhase {
    ARK_TRACK_TOUCH_BEGIN = 0,
    ARK_TRACK_TOUCH_MOVE = 1,
    ARK_TRACK_TOUCH_END = 2,
} ArkTrackTouchPhase;
```

#### `enum ArkCustomNoteCarrier`

```c
typedef enum ArkCustomNoteCarrier {
    ARK_NOTE_CARRIER_TAP = 0,
    ARK_NOTE_CARRIER_HOLD = 1,
    ARK_NOTE_CARRIER_ARC = 2,
    ARK_NOTE_CARRIER_ARCTAP = 3,
} ArkCustomNoteCarrier;
```

### `ark_geometry_api.h` 结构体定义（15 项）

#### `struct ArkVec3`

```c
typedef struct ArkVec3 {
    float x;
    float y;
    float z;
} ArkVec3;
```

#### `struct ArkProjectedPoint`

```c
typedef struct ArkProjectedPoint {
    float x;
    float y;
    float ndc_z;
    float clip_w;
    uint8_t visible;
    uint8_t reserved[3];
} ArkProjectedPoint;
```

#### `struct ArkWorldRay`

```c
typedef struct ArkWorldRay {
    ArkVec3 origin;
    ArkVec3 direction;
} ArkWorldRay;
```

#### `struct ArkTrackLaneSpec`

```c
typedef struct ArkTrackLaneSpec {
    ArkVec3 origin;
    float width;
    float tilt_deg;
    float min_z;
    float max_z;
} ArkTrackLaneSpec;
```

#### `struct ArkTrackMeshVertex`

```c
typedef struct ArkTrackMeshVertex {
    float lane_x;
    float lane_z;
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t a;
} ArkTrackMeshVertex;
```

#### `struct ArkTrackMesh3DVertex`

```c
typedef struct ArkTrackMesh3DVertex {
    float x;
    float y;
    float z;
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t a;
} ArkTrackMesh3DVertex;
```

#### `struct ArkTrackLaneHit`

```c
typedef struct ArkTrackLaneHit {
    uint64_t lane;
    ArkVec3 world;
    float lane_x;
    float lane_z;
    float distance;
} ArkTrackLaneHit;
```

#### `struct ArkTrackTouch`

```c
typedef struct ArkTrackTouch {
    uint64_t sequence;
    int64_t touch_id;
    ArkTrackTouchPhase phase;
    float x;
    float y;
    ArkTrackLaneHit hit;
} ArkTrackTouch;
```

#### `struct ArkNoteHitboxSpec`

```c
typedef struct ArkNoteHitboxSpec {
    uint8_t plane;
    uint8_t valid;
    uint16_t reserved;
    float min_x;
    float max_x;
    float min_v;
    float max_v;
    float depth;
} ArkNoteHitboxSpec;
```

#### `struct ArkCustomAffParseInput`

```c
typedef struct ArkCustomAffParseInput {
    const char* keyword;
    const char* const* args;
    size_t arg_count;
    int32_t line_number;
    int32_t default_time_ms;
} ArkCustomAffParseInput;
```

#### `struct ArkCustomAffParseOutput`

```c
typedef struct ArkCustomAffParseOutput {
    int32_t time_ms;
    int32_t end_ms;
    int32_t carrier_lane;
    float x;
    float y;
    float x_end;
    float y_end;
    uint8_t has_x_end;
    uint8_t has_y_end;
    uint16_t reserved;
    ArkNoteHitboxSpec hitbox;
    char track_lane_id[128];
} ArkCustomAffParseOutput;
```

#### `struct ArkNoteRenderContext`

```c
typedef struct ArkNoteRenderContext {
    int32_t time_ms;
    uint8_t kind;
    uint8_t flipped_sky;
    uint8_t hidden;
    uint8_t reserved;
    const char* custom_type;
    const char* track_lane_id;
    int32_t note_time_ms;
    int32_t note_end_ms;
    float pos_x;
    float pos_y;
    float pos_z;
    float offset_x;
    float offset_y;
    float offset_z;
    float rot_x;
    float rot_y;
    float rot_z;
    float scale_x;
    float scale_y;
    float scale_z;
    float alpha;
} ArkNoteRenderContext;
```

#### `struct ArkNoteJudgeContext`

```c
typedef struct ArkNoteJudgeContext {
    int32_t note_time_ms;
    int32_t note_end_ms;
    int32_t hit_time_ms;
    int32_t delta_ms;
    uint8_t kind;
    uint8_t reserved[3];
    uint64_t track_lane_handle;
    const char* custom_type;
    const char* track_lane_id;
    ArkVec3 hit_world;
} ArkNoteJudgeContext;
```

#### `struct ArkNoteJudgeDecision`

```c
typedef struct ArkNoteJudgeDecision {
    int32_t judge_type;
    int32_t early_late;
    uint8_t consume_touch;
    uint8_t reserved[3];
} ArkNoteJudgeDecision;
```

#### `struct ArkCustomNoteTypeDesc`

```c
typedef struct ArkCustomNoteTypeDesc {
    const char* id;
    const char* aff_keyword;
    ArkCustomNoteCarrier carrier;
    int32_t early_ms;
    int32_t late_ms;
    ArkCustomAffParseFn parse;
    ArkNoteRenderTransformFn render;
    ArkNoteCustomJudgeFn judge;
    void* user_data;
} ArkCustomNoteTypeDesc;
```

### `ark_geometry_api.h` 回调与类型定义

```c
```

### `ark_geometry_api.h` 关键常量宏

| 宏名 | 值 |
| :--- | :--- |
| `ARK_GEOMETRY_API_MOD_ID` | `"ark"` |
| `ARK_GEOMETRY_API_NAME` | `"geometry"` |
| `ARK_GEOMETRY_API_VERSION` | `0x00010000u` |

---

## `ArkChartPipelineAPI`

- **头文件**：`sdk/c_api/ark_chart_pipeline_api.h`
- **版本**：`v1.1`
- **说明**：4-Stage Native Chart Compilation Pipeline, AFF AST & Unlocks
- **ModBus 发现**：`host->import_mod_api("ark", "chart_pipeline", min_ver, &exp)`

### 方法列表（24 项）

| 方法名 | 返回类型 | 参数列表 | 对应 Lua API |
| :--- | :--- | :--- | :--- |
| `is_ready` | `bool` | `void` | `ark.chart_pipeline.is_ready` |
| `set_extended_ast_mode` | `bool` | `const char* mod_id, bool enabled` | `ark.chart_pipeline.set_extended_ast_mode` |
| `register_note_parser` | `uint64_t` | `const char* mod_id, const char* keyword, ArkNativeNoteParserFn fn, void* user_data` | - |
| `register_directive` | `uint64_t` | `const char* mod_id, const char* keyword, ArkNativeDirectiveFn fn, void* user_data` | `ark.chart_pipeline.register_directive` |
| `register_timinggroup_hook` | `uint64_t` | `const char* mod_id, ArkTimingGroupAttrFn fn, void* user_data` | - |
| `register_logic_pre_build` | `uint64_t` | `const char* mod_id, int32_t priority, ArkLogicPreBuildFn fn, void* user_data` | - |
| `register_logic_post_build` | `uint64_t` | `const char* mod_id, int32_t priority, ArkLogicPostBuildFn fn, void* user_data` | - |
| `register_ast_destroy` | `uint64_t` | `const char* mod_id, ArkChartLifetimeFn fn, void* user_data` | - |
| `register_chart_destroy` | `uint64_t` | `const char* mod_id, ArkChartLifetimeFn fn, void* user_data` | - |
| `register_render_arctap_hook` | `uint64_t` | `const char* mod_id, ArkRenderArcTapBuiltFn fn, void* user_data` | - |
| `register_note_opacity_hook` | `uint64_t` | `const char* mod_id, ArkNoteOpacityFn fn, void* user_data` | - |
| `unregister_callback` | `bool` | `const char* mod_id, uint64_t handle` | - |
| `unregister_mod` | `void` | `const char* mod_id` | - |
| `set_ast_flag` | `bool` | `void* ast_chart, const char* flag_key, bool value` | - |
| `get_chart_flag` | `bool` | `void* logic_chart, const char* flag_key` | - |
| `set_note_props` | `bool` | `void* logic_chart, void* logic_note, const ArkTimingGroupProps* props` | - |
| `set_note_maya_hidden` | `bool` | `void* logic_chart, void* logic_note, bool hidden` | - |
| `set_note_arctap_scale_x` | `bool` | `void* logic_chart, void* logic_arctap, float scale_x` | - |
| `inject_timing_events` | `bool` | `void* logic_chart, const ArkTimingInjectionEvent* events, size_t count` | - |
| `resolve_note_position` | `bool` | `void* ast_lane_num, bool mirror, float* out_x, float* out_y, float* out_lane` | - |
| `parse_synthetic_aff` | `void*` | `const char* aff_text, uint32_t parse_mode` | - |
| `destroy_synthetic_ast` | `void` | `void* ast_chart` | - |
| `register_aff_preprocessor` | `uint64_t` | `const char* mod_id, int32_t priority, ArkAffPreprocessFn fn, void* user_data` | `ark.chart_pipeline.on_aff_preprocess` |
| `register_sky_ranges` | `uint64_t` | `const char* mod_id, ArkSkyRangesFn fn, void* user_data` | `ark.chart_pipeline.sky_ranges` |

### `ark_chart_pipeline_api.h` 结构体定义（4 项）

#### `struct ArkTokenStreamOps`

```c
typedef struct ArkTokenStreamOps {
     peek_token_text;
     read_ident;
     read_int;
     read_float;
     expect_lparen;
     expect_rparen;
     expect_comma;
     expect_semicolon;
} ArkTokenStreamOps;
```

#### `struct ArkTimingGroupProps`

```c
typedef struct ArkTimingGroupProps {
    int32_t anglex_tenths;
    int32_t angley_tenths;
    uint8_t has_trace_color;
    uint8_t trace_r;
    uint8_t trace_g;
    uint8_t trace_b;
    uint8_t override_solid_arc_color;
    uint8_t reserved[3];
} ArkTimingGroupProps;
```

#### `struct ArkTimingInjectionEvent`

```c
typedef struct ArkTimingInjectionEvent {
    int32_t timing_group;
    int32_t time_ms;
    float raw_bpm;
    float beats_per_bar;
    float scroll_speed;
} ArkTimingInjectionEvent;
```

#### `struct ArkChartTimeRange`

```c
typedef struct ArkChartTimeRange {
    int32_t start_ms;
    int32_t end_ms;
} ArkChartTimeRange;
```

### `ark_chart_pipeline_api.h` 回调与类型定义

```c
```

### `ark_chart_pipeline_api.h` 关键常量宏

| 宏名 | 值 |
| :--- | :--- |
| `ARK_CHART_PIPELINE_API_MOD_ID` | `"ark"` |
| `ARK_CHART_PIPELINE_API_NAME` | `"chart_pipeline"` |
| `ARK_CHART_PIPELINE_API_VERSION` | `((1u << 16) \| 1u)` |

---

## `ArkLiveCatalogAPI`

- **头文件**：`sdk/c_api/ark_live_catalog_api.h`
- **版本**：`v1.2`
- **说明**：Live SongDatabase & PackList Hot Registration
- **ModBus 发现**：`host->import_mod_api("ark", "live_catalog", min_ver, &exp)`

### 方法列表（19 项）

| 方法名 | 返回类型 | 参数列表 | 对应 Lua API |
| :--- | :--- | :--- | :--- |
| `get_status` | `void` | `ArkLiveCatalogStatus* out_status` | - |
| `hot_register_pack` | `int32_t` | `const char* owner_mod_id, const ArkLivePackSpec* spec, char* out_err, size_t out_err_cap` | `ark.catalog.hot_register_pack` |
| `hot_register_song` | `int32_t` | `const char* owner_mod_id, const ArkLiveSongSpec* spec, char* out_err, size_t out_err_cap` | `ark.catalog.hot_register_song` |
| `hot_unregister_song` | `int32_t` | `const char* song_id, char* out_err, size_t out_err_cap` | `ark.catalog.hot_unregister_song` |
| `refresh_song_list` | `int32_t` | `void` | `ark.catalog.refresh_song_list` |
| `check_and_purge_collisions` | `size_t` | `const char* const* candidate_ids, size_t count, char* out_summary, size_t out_summary_cap` | - |
| `on_custom_favorite_click` | `uint64_t` | `const char* owner_mod_id, ArkCustomFavoriteClickFn cb, void* user_data, int32_t priority` | - |
| `unregister_favorite_click` | `int32_t` | `uint64_t handle` | - |
| `on_custom_cell_update` | `uint64_t` | `const char* owner_mod_id, ArkCustomCellUpdateFn cb, void* user_data, int32_t priority` | `ark.catalog.on_custom_cell_update` |
| `unregister_cell_update` | `int32_t` | `uint64_t handle` | - |
| `on_collision_notice` | `uint64_t` | `const char* owner_mod_id, ArkCollisionNoticeFn cb, void* user_data` | `ark.catalog.on_collision_notice` |
| `unregister_collision_notice` | `int32_t` | `uint64_t handle` | `ark.catalog.unregister_collision_notice` |
| `unregister_mod` | `void` | `const char* owner_mod_id` | - |
| `hot_register_songs_batch` | `size_t` | `const char* owner_mod_id, const ArkLiveSongSpec* specs, size_t count, char* out_first_err, size_t out_first_err_cap` | - |
| `hot_unregister_songs_batch` | `size_t` | `const char* const* song_ids, size_t count, char* out_first_err, size_t out_first_err_cap` | - |
| `hot_unregister_pack` | `int32_t` | `const char* owner_mod_id, const char* pack_id, int32_t cascade_songs, char* out_err, size_t out_err_cap` | `ark.catalog.hot_unregister_pack` |
| `hot_update_pack` | `int32_t` | `const char* owner_mod_id, const ArkLivePackSpec* spec, const char* cover_path, const char* custom_category, char* out_err, size_t out_err_cap` | `ark.catalog.hot_update_pack` |
| `move_custom_song` | `int32_t` | `const char* owner_mod_id, const char* song_id, const char* target_pack_id, char* out_err, size_t out_err_cap` | `ark.catalog.move_custom_song` |
| `set_pack_cover` | `int32_t` | `const char* owner_mod_id, const char* pack_id, const char* host_image_path, char* out_err, size_t out_err_cap` | `ark.catalog.set_pack_cover` |

### `ark_live_catalog_api.h` 结构体定义（3 项）

#### `struct ArkLivePackSpec`

```c
typedef struct ArkLivePackSpec {
    const char* pack_id;
    const char* pack_json;
    const char* after_pack_id;
    const char* before_pack_id;
} ArkLivePackSpec;
```

#### `struct ArkLiveSongSpec`

```c
typedef struct ArkLiveSongSpec {
    const char* song_id;
    const char* pack_id;
    const char* song_json;
    const char* directory;
    const char* aff_filename;
    const char* jacket_filename;
    const char* small_jacket_filename;
    const char* audio_filename;
    const char* background_filename;
    const char* revision;
    int32_t rating_class;
    uint32_t declared_class_mask;
} ArkLiveSongSpec;
```

#### `struct ArkLiveCatalogStatus`

```c
typedef struct ArkLiveCatalogStatus {
    int32_t hooks_installed;
    int32_t file_utils_hooked;
    int32_t catalogue_ready;
    int32_t has_active_list_view;
    uint32_t active_custom_songs;
    uint32_t active_custom_packs;
    uint32_t live_song_count;
    uint32_t live_pack_count;
    uint64_t retired_index_bytes;
    uint32_t collision_count;
} ArkLiveCatalogStatus;
```

### `ark_live_catalog_api.h` 回调与类型定义

```c
```

### `ark_live_catalog_api.h` 关键常量宏

| 宏名 | 值 |
| :--- | :--- |
| `ARK_LIVE_CATALOG_API_MOD_ID` | `"ark"` |
| `ARK_LIVE_CATALOG_API_NAME` | `"live_catalog"` |
| `ARK_LIVE_CATALOG_API_VERSION` | `0x00010002u` |

---

## `ArkInputPipelineAPI`

- **头文件**：`sdk/c_api/ark_input_pipeline_api.h`
- **版本**：`v1.3`
- **说明**：Multi-Touch Gestures, Dynamic Hitboxes & Input Arbitration
- **ModBus 发现**：`host->import_mod_api("ark", "input_pipeline", min_ver, &exp)`

### 方法列表（20 项）

| 方法名 | 返回类型 | 参数列表 | 对应 Lua API |
| :--- | :--- | :--- | :--- |
| `is_ready` | `bool` | `void` | `ark.input_pipeline.is_ready` |
| `is_input_bypassed` | `bool` | `void* game_model` | - |
| `register_touch_move_hook` | `uint64_t` | `const char* mod_id, ArkActiveTouchMoveFn fn, void* user_data` | - |
| `register_continuous_hook` | `uint64_t` | `const char* mod_id, ArkContinuousTickFn fn, void* user_data` | - |
| `register_gesture_rule` | `uint64_t` | `const char* mod_id, const ArkGestureRuleSpec* spec, ArkGestureTriggeredFn on_trigger, void* user_data` | `ark.input_pipeline.register_gesture_rule` |
| `register_dynamic_area` | `uint64_t` | `const char* mod_id, void* logic_note, ArkDynamicAreaEvalFn evaluator, void* user_data` | `ark.input_pipeline.register_dynamic_area` |
| `set_arctap_horizontal_span` | `bool` | `const char* mod_id, void* logic_arctap, float center_x, float half_width_px` | `ark.input_pipeline.set_arctap_horizontal_span` |
| `set_autoplay` | `bool` | `const char* mod_id, bool enabled, int32_t target_delta_ms` | `ark.input_pipeline.set_autoplay` |
| `set_timing_window_override` | `bool` | `const char* mod_id, const ArkTimingWindowOverride* win` | - |
| `clear_timing_window_override` | `bool` | `const char* mod_id` | - |
| `settle_note_judge` | `bool` | `void* game_model, void* logic_note, int32_t judge_type, int32_t early_late, int32_t hit_time_ms` | - |
| `settle_note_miss` | `bool` | `void* game_model, void* logic_note` | - |
| `unregister_callback` | `bool` | `const char* mod_id, uint64_t handle` | - |
| `unregister_mod` | `void` | `const char* mod_id` | - |
| `set_game_input_blocked` | `bool` | `const char* mod_id, bool blocked, bool allow_ui_overlays` | `ark.input_pipeline.set_game_input_blocked` |
| `start_replay_playback` | `bool` | `const char* mod_id, const ArkReplayJudgeEvent* events, size_t count, int32_t start_ms` | - |
| `seek_replay_playback` | `bool` | `const char* mod_id, int32_t target_ms` | - |
| `stop_replay_playback` | `bool` | `const char* mod_id` | - |
| `restore_replay_playback` | `bool` | `const char* mod_id, int32_t target_ms, const ArkReplaySeekState* state` | - |
| `set_playfield_participants` | `bool` | `const char* owner_mod_id, const char* const* participants, size_t count` | - |

### `ark_input_pipeline_api.h` 结构体定义（6 项）

#### `struct ArkActiveFingerSample`

```c
typedef struct ArkActiveFingerSample {
    int32_t touch_id;
    uint32_t reserved;
    void* native_touch;
    float screen_x;
    float screen_y;
    float sky_x;
    float sky_y;
    float ground_x;
    float ground_z;
    uint8_t has_sky;
    uint8_t has_ground;
    uint8_t pad[2];
} ArkActiveFingerSample;
```

#### `struct ArkGestureRuleSpec`

```c
typedef struct ArkGestureRuleSpec {
    void* logic_note;
    int32_t timing_ms;
    int32_t early_ms;
    int32_t late_ms;
    float min_x;
    float max_x;
    float min_y;
    float max_y;
    float dir_x;
    float dir_y;
    float max_angle_deg;
    float min_displacement;
    uint8_t auto_settle;
    uint8_t judge_type;
    uint8_t reserved[2];
} ArkGestureRuleSpec;
```

#### `struct ArkDynamicAreaBounds`

```c
typedef struct ArkDynamicAreaBounds {
    uint8_t active;
    uint8_t plane;
    uint8_t reserved[2];
    float min_x;
    float max_x;
    float min_v;
    float max_v;
} ArkDynamicAreaBounds;
```

#### `struct ArkTimingWindowOverride`

```c
typedef struct ArkTimingWindowOverride {
    int32_t max_pure_ms;
    int32_t pure_ms;
    int32_t far_ms;
    int32_t lost_ms;
} ArkTimingWindowOverride;
```

#### `struct ArkReplayJudgeEvent`

```c
typedef struct ArkReplayJudgeEvent {
    int32_t time_ms;
    int32_t note_time_ms;
    int32_t delta_ms;
    int32_t judge_type;
    int32_t early_late;
    uint8_t note_kind;
    uint8_t reserved[3];
    int32_t lane;
    float x;
    float y;
} ArkReplayJudgeEvent;
```

#### `struct ArkReplaySeekState`

```c
typedef struct ArkReplaySeekState {
    int32_t score;
    int32_t combo;
    int32_t max_combo;
    int32_t max_pure;
    int32_t pure;
    int32_t far;
    int32_t lost;
    float hp;
    int32_t pure_early;
    int32_t pure_late;
    int32_t far_early;
    int32_t far_late;
} ArkReplaySeekState;
```

### `ark_input_pipeline_api.h` 回调与类型定义

```c
```

### `ark_input_pipeline_api.h` 关键常量宏

| 宏名 | 值 |
| :--- | :--- |
| `ARK_INPUT_PIPELINE_API_MOD_ID` | `"ark"` |
| `ARK_INPUT_PIPELINE_API_NAME` | `"input_pipeline"` |
| `ARK_INPUT_PIPELINE_API_VERSION` | `((1u << 16) \| 3u)` |

---

## `ArkUiTreeAPI`

- **头文件**：`sdk/c_api/ark_ui_tree_api.h`
- **版本**：`v1.5`
- **说明**：Cocos2d-x UI Tree Inspector, .csb Patcher, Overlay HUD, FX & Native Settings
- **ModBus 发现**：`host->import_mod_api("ark", "ui_tree", min_ver, &exp)`

### 方法列表（70 项）

| 方法名 | 返回类型 | 参数列表 | 对应 Lua API |
| :--- | :--- | :--- | :--- |
| `is_ready` | `bool` | `void` | `ark.ui.tree.is_ready` |
| `is_csb_hook_installed` | `bool` | `void` | - |
| `get_running_scene` | `void*` | `void` | - |
| `inspect_node` | `bool` | `void* cocos_node, ArkUiNodeInfo* out_info` | - |
| `find_by_path` | `void*` | `void* root_node, const char* path_expr` | - |
| `find_by_tag` | `void*` | `void* root_node, int32_t tag, int32_t max_depth` | - |
| `find_by_rtti` | `void*` | `void* root_node, const char* rtti_substr, int32_t max_depth` | - |
| `reparent_node` | `bool` | `void* cocos_node, void* new_parent, int32_t z_order` | - |
| `clone_widget` | `void*` | `void* cocos_widget` | `ark.ui.tree.clone_widget` |
| `set_name` | `bool` | `void* cocos_node, const char* name` | `ark.ui.tree.set_name` |
| `set_tag` | `bool` | `void* cocos_node, int32_t tag` | `ark.ui.tree.set_tag` |
| `set_skew` | `bool` | `void* cocos_node, float skew_x, float skew_y` | `ark.ui.tree.set_skew` |
| `set_widget_enabled` | `bool` | `void* cocos_widget, bool enabled` | `ark.ui.tree.set_widget_enabled` |
| `set_widget_touch_enabled` | `bool` | `void* cocos_widget, bool enabled` | `ark.ui.tree.set_widget_touch_enabled` |
| `set_layout_clipping` | `bool` | `void* cocos_layout, bool enabled` | `ark.ui.tree.set_layout_clipping` |
| `create_node` | `void*` | `void` | - |
| `create_layout` | `void*` | `float width, float height, bool clipping` | `ark.ui.tree.create_layout` |
| `create_clipping_node` | `void*` | `void* stencil_node` | `ark.ui.tree.create_clipping_node` |
| `create_scale9_sprite` | `void*` | `void` | `ark.ui.tree.create_scale9_sprite` |
| `register_csb_callback` | `uint64_t` | `const char* mod_id, const char* path_pattern, int32_t priority, ArkCsbLoadCallback cb, void* user_data` | `ark.ui.csb.on_load` |
| `unregister_csb_callback` | `bool` | `const char* mod_id, uint64_t handle` | - |
| `unregister_mod` | `void` | `const char* mod_id` | - |
| `get_visible_rect` | `bool` | `ArkUiVisibleRect* out_rect` | `ark.ui.get_visible_rect` |
| `is_handle_valid` | `bool` | `uint64_t node_handle` | `ark.ui.is_valid` |
| `create_draw_node` | `uint64_t` | `const char* mod_id, uint64_t parent_handle, int32_t z_order` | `ark.ui.create_draw_node` |
| `draw_solid_rect` | `bool` | `uint64_t draw_node_handle, float x, float y, float w, float h, uint8_t r, uint8_t g, uint8_t b, uint8_t a` | `ark.ui.draw_solid_rect` |
| `draw_rect` | `bool` | `uint64_t draw_node_handle, float x, float y, float w, float h, float border_width, uint8_t r, uint8_t g, uint8_t b, uint8_t a` | `ark.ui.draw_rect` |
| `create_label` | `uint64_t` | `const char* mod_id, uint64_t parent_handle, const char* text, float font_scale, int32_t z_order` | `ark.ui.create_label` |
| `set_handle_position` | `bool` | `uint64_t node_handle, float x, float y` | - |
| `set_handle_text` | `bool` | `uint64_t label_handle, const char* text` | `ark.ui.set_text` |
| `remove_handle_node` | `bool` | `uint64_t node_handle` | `ark.ui.remove` |
| `create_container_handle` | `uint64_t` | `const char* mod_id, uint64_t parent_handle, int32_t z_order` | - |
| `create_sprite_handle` | `uint64_t` | `const char* mod_id, uint64_t parent_handle, const char* texture_path, int32_t z_order` | `ark.ui.create_sprite` |
| `create_native_button_handle` | `uint64_t` | `const char* mod_id, uint64_t parent_handle, const char* normal_tex, const char* pressed_tex, int32_t z_order, ArkUiButtonClickFn on_click, void* user_data` | `ark.ui.create_native_button` |
| `draw_line` | `bool` | `uint64_t draw_node_handle, float x1, float y1, float x2, float y2, float thickness, uint8_t r, uint8_t g, uint8_t b, uint8_t a` | `ark.ui.draw_line` |
| `set_handle_scale` | `bool` | `uint64_t node_handle, float sx, float sy` | `ark.ui.set_scale` |
| `set_handle_rotation` | `bool` | `uint64_t node_handle, float degrees` | `ark.ui.set_rotation` |
| `set_handle_anchor` | `bool` | `uint64_t node_handle, float ax, float ay` | `ark.ui.set_anchor` |
| `set_handle_opacity` | `bool` | `uint64_t node_handle, uint8_t opacity` | `ark.ui.set_opacity` |
| `set_handle_visible` | `bool` | `uint64_t node_handle, bool visible` | `ark.ui.set_visible` |
| `is_handle_visible` | `bool` | `uint64_t node_handle, bool* out_visible` | - |
| `set_handle_skew` | `bool` | `uint64_t node_handle, float skew_x, float skew_y` | - |
| `set_handle_sprite_texture` | `bool` | `uint64_t node_handle, const char* texture_path` | `ark.ui.set_sprite_texture` |
| `size_handle_sprite` | `bool` | `uint64_t node_handle, float width, float height` | `ark.ui.size_sprite` |
| `set_handle_transform_3d` | `bool` | `uint64_t node_handle, uint32_t transform_kind, float x, float y, float z` | - |
| `get_handle_children` | `size_t` | `uint64_t parent_handle, uint64_t* out_handles, size_t capacity` | - |
| `raw_node_of` | `void*` | `uint64_t node_handle` | - |
| `owner_scene_of` | `void*` | `uint64_t node_handle` | - |
| `wrap_mod_node` | `uint64_t` | `const char* mod_id, void* native_ptr, void* owner_scene, uint64_t parent_handle` | - |
| `wrap_borrowed_node` | `uint64_t` | `void* native_ptr, void* owner_scene` | - |
| `add_child_raw` | `bool` | `void* parent_ptr, void* child_ptr, int32_t z_order` | - |
| `start_tween` | `uint64_t` | `const ArkTweenHandleSpec* spec` | - |
| `cancel_tween` | `bool` | `uint64_t tween_handle` | - |
| `fx_fade` | `uint64_t` | `uint64_t node_handle, uint8_t from_alpha, uint8_t to_alpha, float duration_sec, uint32_t ease` | - |
| `fx_move` | `uint64_t` | `uint64_t node_handle, float target_x, float target_y, float duration_sec, uint32_t ease` | - |
| `get_by_id` | `uint64_t` | `const char* node_id, uint64_t root_handle` | `ark.ui.get_by_id` |
| `set_node_id` | `bool` | `uint64_t node_handle, const char* node_id` | `ark.ui.set_node_id` |
| `get_node_id` | `size_t` | `uint64_t node_handle, char* out_buf, size_t out_cap` | `ark.ui.get_node_id` |
| `set_axis_layout` | `bool` | `uint64_t container_handle, const ArkAxisLayoutSpec* spec` | `ark.ui.set_axis_layout` |
| `set_anchor_layout` | `bool` | `uint64_t container_handle, const ArkAnchorLayoutSpec* spec` | `ark.ui.set_anchor_layout` |
| `set_anchor_layout_child` | `bool` | `uint64_t container_handle, uint64_t child_handle, uint8_t anchor, float offset_x, float offset_y` | `ark.ui.set_anchor_layout_child` |
| `clear_layout` | `bool` | `uint64_t container_handle` | `ark.ui.clear_layout` |
| `update_layout` | `bool` | `uint64_t container_handle` | `ark.ui.update_layout` |
| `get_or_create_field_blob` | `void*` | `uint64_t node, const char* owner_mod_id, const char* key, size_t size, size_t alignment, ArkNodeFieldConstruct construct, ArkNodeFieldDestroy destroy, void* context` | - |
| `erase_field_blob` | `bool` | `uint64_t node, const char* owner_mod_id, const char* key` | - |
| `get_handle_text` | `bool` | `uint64_t label_handle, char* out_buf, size_t out_cap, size_t* out_len` | - |
| `find_child_recursive_handle` | `uint64_t` | `uint64_t parent_handle, const char* name, int32_t max_depth` | `ark.ui.find_child_recursive` |
| `get_texture_memory_stats` | `bool` | `const char* mod_id_or_null, ArkUiTextureMemoryStats* out_stats` | `ark.ui.get_texture_stats` |
| `set_texture_memory_budget` | `bool` | `uint64_t budget_bytes` | `ark.ui.set_texture_memory_budget` |
| `purge_unused_textures` | `uint32_t` | `void` | `ark.ui.purge_unused_textures` |

### `ark_ui_tree_api.h` 结构体定义（6 项）

#### `struct ArkUiVisibleRect`

```c
typedef struct ArkUiVisibleRect {
    float origin_x;
    float origin_y;
    float width;
    float height;
} ArkUiVisibleRect;
```

#### `struct ArkUiNodeInfo`

```c
typedef struct ArkUiNodeInfo {
    void* node_ptr;
    void* parent_ptr;
    char rtti_class[128];
    char name[128];
    int32_t tag;
    int32_t local_z;
    uint32_t child_count;
    float x;
    float y;
    float z;
    float scale_x;
    float scale_y;
    float scale_z;
    float rotation;
    float skew_x;
    float skew_y;
    float anchor_x;
    float anchor_y;
    float width;
    float height;
    uint8_t opacity;
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t visible;
    uint8_t is_widget;
    uint8_t is_layout;
    uint8_t touch_enabled;
} ArkUiNodeInfo;
```

#### `struct ArkTweenHandleSpec`

```c
typedef struct ArkTweenHandleSpec {
    uint64_t node_handle;
    uint32_t prop;
    uint32_t ease;
    float from_x;
    float from_y;
    float to_x;
    float to_y;
    float duration_sec;
    float delay_sec;
    int32_t repeat_count;
    uint8_t ping_pong;
    uint8_t has_from;
    uint8_t reserved[2];
    ArkTweenCompleteFn on_complete;
    void* user_data;
} ArkTweenHandleSpec;
```

#### `struct ArkAxisLayoutSpec`

```c
typedef struct ArkAxisLayoutSpec {
    uint32_t struct_size;
    uint8_t axis;
    uint8_t main_align;
    uint8_t cross_align;
    uint8_t flags;
    float gap;
    float padding_left;
    float padding_right;
    float padding_top;
    float padding_bottom;
    float max_main_extent;
    float default_child_w;
    float default_child_h;
} ArkAxisLayoutSpec;
```

#### `struct ArkAnchorLayoutSpec`

```c
typedef struct ArkAnchorLayoutSpec {
    uint32_t struct_size;
    uint8_t default_anchor;
    uint8_t flags;
    uint8_t reserved[2];
    float margin_top;
    float margin_bottom;
    float margin_left;
    float margin_right;
} ArkAnchorLayoutSpec;
```

#### `struct ArkUiTextureMemoryStats`

```c
typedef struct ArkUiTextureMemoryStats {
    uint64_t total_bytes;
    uint64_t budget_bytes;
    uint32_t texture_count;
    uint32_t atlas_count;
    uint32_t active_ref_textures;
    uint32_t evictions;
    uint32_t gc_runs;
    uint32_t reserved;
} ArkUiTextureMemoryStats;
```

### `ark_ui_tree_api.h` 回调与类型定义

```c
```

### `ark_ui_tree_api.h` 关键常量宏

| 宏名 | 值 |
| :--- | :--- |
| `ARK_UI_TREE_API_MOD_ID` | `"ark"` |
| `ARK_UI_TREE_API_NAME` | `"ui_tree"` |
| `ARK_UI_TREE_API_VERSION` | `0x00010005u` |

---

## `ArkGraphicsMediaAPI`

- **头文件**：`sdk/c_api/ark_graphics_media_api.h`
- **版本**：`v1.1`
- **说明**：GLSL Shaders, Framebuffer Passes, Video & SpecialScene Timeline
- **ModBus 发现**：`host->import_mod_api("ark", "graphics_media", min_ver, &exp)`

### 方法列表（25 项）

| 方法名 | 返回类型 | 参数列表 | 对应 Lua API |
| :--- | :--- | :--- | :--- |
| `is_ready` | `bool` | `void` | `ark.gfx.is_ready` |
| `compile_shader_source` | `bool` | `const char* key, const char* fragment_source` | - |
| `apply_shader_to_node` | `bool` | `void* cocos_node, const char* key` | - |
| `apply_screen_shader` | `bool` | `const char* key` | `ark.gfx.apply_screen_shader` |
| `clear_screen_shader` | `bool` | `void` | `ark.gfx.clear_screen_shader` |
| `set_node_uniform_float` | `bool` | `void* cocos_node, const char* uniform_name, float value` | - |
| `set_node_uniform_vec2` | `bool` | `void* cocos_node, const char* uniform_name, float x, float y` | - |
| `set_node_uniform_vec4` | `bool` | `void* cocos_node, const char* uniform_name, float x, float y, float z, float w` | - |
| `set_node_uniform_texture` | `bool` | `void* cocos_node, const char* uniform_name, const char* vfs_path` | - |
| `set_screen_uniform_float` | `bool` | `const char* uniform_name, float value` | - |
| `set_screen_uniform_vec2` | `bool` | `const char* uniform_name, float x, float y` | - |
| `set_screen_uniform_vec4` | `bool` | `const char* uniform_name, float x, float y, float z, float w` | - |
| `set_screen_uniform_texture` | `bool` | `const char* uniform_name, const char* vfs_path` | - |
| `set_sprite_quad_vertices` | `bool` | `void* cocos_sprite, const ArkQuadVertex3D verts[4]` | - |
| `get_sprite_quad_vertices` | `bool` | `void* cocos_sprite, ArkQuadVertex3D out_verts[4]` | - |
| `play_video` | `bool` | `const char* resource_id, int32_t offset_ms` | `ark.gfx.play_video` |
| `set_track_display` | `bool` | `bool visible` | `ark.gfx.set_track_display` |
| `mask_song_info` | `bool` | `bool masked` | `ark.gfx.mask_song_info` |
| `set_ui_group_opacity` | `bool` | `void* cocos_node, uint8_t opacity` | `ark.gfx.set_ui_group_opacity` |
| `register_render_pass` | `uint64_t` | `const char* mod_id, ArkRenderPassStage stage, int32_t priority, ArkRenderPassFn fn, void* user_data` | - |
| `unregister_render_pass` | `bool` | `const char* mod_id, uint64_t handle` | - |
| `unregister_mod` | `void` | `const char* mod_id` | - |
| `play_video_on_node` | `uint64_t` | `const char* mod_id, uint64_t parent_handle, const char* resource_id, int32_t offset_ms, int32_t z_order` | - |
| `apply_shader_to_handle` | `bool` | `uint64_t node_handle, const char* key` | `ark.gfx.apply_node_shader` |
| `get_capabilities_status` | `bool` | `bool* out_video_ready, bool* out_shader_ready` | - |

### `ark_graphics_media_api.h` 枚举定义（1 项）

#### `enum ArkRenderPassStage`

```c
typedef enum ArkRenderPassStage {
    ARK_RENDER_PASS_PRE_FRAME = 0,
    ARK_RENDER_PASS_POST_FRAME = 1,
} ArkRenderPassStage;
```

### `ark_graphics_media_api.h` 结构体定义（1 项）

#### `struct ArkQuadVertex3D`

```c
typedef struct ArkQuadVertex3D {
    float x;
    float y;
    float z;
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t a;
    float u;
    float v;
} ArkQuadVertex3D;
```

### `ark_graphics_media_api.h` 回调与类型定义

```c
```

### `ark_graphics_media_api.h` 关键常量宏

| 宏名 | 值 |
| :--- | :--- |
| `ARK_GRAPHICS_MEDIA_API_MOD_ID` | `"ark"` |
| `ARK_GRAPHICS_MEDIA_API_NAME` | `"graphics_media"` |
| `ARK_GRAPHICS_MEDIA_API_VERSION` | `((1u << 16) \| 1u)` |

---

## `ArkPlatformBridgeAPI`

- **头文件**：`sdk/c_api/ark_platform_bridge_api.h`
- **版本**：`v1.5`
- **说明**：Native OS Dialogs, SAF Pickers, Asset Import & Key-Value Storage
- **ModBus 发现**：`host->import_mod_api("ark", "platform_bridge", min_ver, &exp)`

### 方法列表（26 项）

| 方法名 | 返回类型 | 参数列表 | 对应 Lua API |
| :--- | :--- | :--- | :--- |
| `get_status` | `void` | `ArkPlatformBridgeStatus* out_status` | - |
| `show_alert` | `uint64_t` | `const char* owner_mod_id, const char* title, const char* message, const char* ok_label, ArkDialogResultFn cb, void* user_data` | `ark.platform.show_alert` |
| `show_confirm` | `uint64_t` | `const char* owner_mod_id, const char* title, const char* message, const char* ok_label, const char* cancel_label, ArkDialogResultFn cb, void* user_data` | `ark.platform.show_confirm` |
| `show_text_input` | `uint64_t` | `const char* owner_mod_id, const char* title, const char* hint, const char* initial_text, const char* ok_label, const char* cancel_label, ArkDialogResultFn cb, void* user_data` | - |
| `pick_directory` | `uint64_t` | `const char* owner_mod_id, ArkPickerResultFn cb, void* user_data` | `ark.platform.pick_directory` |
| `pick_file` | `uint64_t` | `const char* owner_mod_id, const char* mime_type, ArkPickerResultFn cb, void* user_data` | `ark.platform.pick_file` |
| `extract_zip_secure` | `int32_t` | `const char* zip_path, const char* dest_dir, uint32_t* out_file_count, uint64_t* out_total_bytes, char* out_err, size_t out_err_cap` | `ark.platform.extract_zip_secure` |
| `sha256_file` | `int32_t` | `const char* file_path, char out_hex[65], char* out_err, size_t out_err_cap` | `ark.platform.sha256_file` |
| `store_commit` | `int32_t` | `const char* ns, const char* item_id, const char* staged_dir, ArkAssetStoreRecord* out_record, char* out_err, size_t out_err_cap` | `ark.platform.store_commit` |
| `store_get` | `int32_t` | `const char* ns, const char* item_id, ArkAssetStoreRecord* out_record` | `ark.platform.store_get` |
| `store_delete` | `int32_t` | `const char* ns, const char* item_id, char* out_err, size_t out_err_cap` | `ark.platform.store_delete` |
| `store_gc` | `uint32_t` | `const char* ns, const char* item_id` | `ark.platform.store_gc` |
| `unregister_mod` | `void` | `const char* owner_mod_id` | - |
| `show_form` | `uint64_t` | `const char* owner_mod_id, const char* title, const char* message, const ArkFormFieldSpec* fields, size_t field_count, const char* ok_label, const char* cancel_label, ArkDialogResultFn cb, void* user_data` | `ark.platform.show_form` |
| `show_toast` | `int32_t` | `const char* message, int32_t long_duration` | `ark.platform.show_toast` |
| `process_image` | `uint64_t` | `const char* owner_mod_id, const ArkImageProcessSpec* spec, ArkImageResultFn cb, void* user_data` | `ark.platform.process_image` |
| `render_placeholder_cover` | `uint64_t` | `const char* owner_mod_id, const ArkPlaceholderCoverSpec* spec, ArkImageResultFn cb, void* user_data` | `ark.platform.render_placeholder_cover` |
| `ed25519_verify_hex` | `int32_t` | `const char* signature_hex, const char* message, size_t message_len, const char* public_key_hex` | - |
| `get_host_app_info` | `int32_t` | `ArkHostAppInfo* out_info` | - |
| `copy_text_to_clipboard` | `int32_t` | `const char* text_utf8, size_t text_len, char* out_err, size_t out_err_cap` | - |
| `share_file` | `int32_t` | `const char* file_path, const char* mime_type, const char* title, char* out_err, size_t out_err_cap` | - |
| `open_url` | `int32_t` | `const char* url, char* out_err, size_t out_err_cap` | - |
| `collect_platform_diagnostics` | `int32_t` | `const char* session_dir, int64_t prev_pid, int64_t prev_start_ms, int64_t cur_start_ms, int32_t* out_prev_crash, char* out_err, size_t out_err_cap` | - |
| `repackage_and_install_update` | `uint64_t` | `const char* owner_mod_id, const char* spec_json, ArkPackageUpdateProgressFn on_progress, ArkPackageUpdateResultFn on_complete, void* user_data` | - |
| `get_safe_area_insets` | `int32_t` | `ArkSafeAreaInsets* out_insets` | `ark.platform.get_safe_area_insets` |
| `export_file_to_directory` | `uint64_t` | `const char* owner_mod_id, const char* src_path, const char* suggested_name, const char* mime_type, ArkPickerResultFn cb, void* user_data` | `ark.platform.export_file_to_directory` |

### `ark_platform_bridge_api.h` 结构体定义（7 项）

#### `struct ArkFormFieldSpec`

```c
typedef struct ArkFormFieldSpec {
    const char* key;
    const char* label;
    const char* hint;
    const char* initial_value;
    uint8_t is_password;
    uint8_t reserved[7];
} ArkFormFieldSpec;
```

#### `struct ArkPlatformBridgeStatus`

```c
typedef struct ArkPlatformBridgeStatus {
    int32_t jni_bridge_available;
    int32_t zlib_deflate_available;
    uint32_t pending_requests;
    char store_root[256];
    char staging_root[256];
} ArkPlatformBridgeStatus;
```

#### `struct ArkAssetStoreRecord`

```c
typedef struct ArkAssetStoreRecord {
    char ns[64];
    char item_id[128];
    char revision[64];
    char sha256[65];
    char root_dir[512];
    uint32_t file_count;
    uint64_t total_bytes;
} ArkAssetStoreRecord;
```

#### `struct ArkHostAppInfo`

```c
typedef struct ArkHostAppInfo {
    uint32_t struct_size;
    uint32_t reserved0;
    int64_t pid;
    uint64_t available_storage_bytes;
    uint8_t can_request_package_installs;
    uint8_t has_static_bridge;
    uint8_t reserved1[6];
    char platform[32];
    char arch[32];
    char package_id[128];
    char original_bundle_id[128];
    char app_version[64];
    char app_build[64];
    char source_path[512];
    char signing_cert_sha256[65];
    uint8_t reserved2[7];
    char data_root[512];
} ArkHostAppInfo;
```

#### `struct ArkImageProcessSpec`

```c
typedef struct ArkImageProcessSpec {
    uint32_t struct_size;
    int32_t width;
    int32_t height;
    int32_t quality;
    uint64_t max_input_pixels;
    const char* src_path;
    const char* dst_path;
    const char* fit;
    const char* format;
    const char* bg_color;
} ArkImageProcessSpec;
```

#### `struct ArkPlaceholderCoverSpec`

```c
typedef struct ArkPlaceholderCoverSpec {
    uint32_t struct_size;
    int32_t width;
    int32_t height;
    uint32_t reserved;
    const char* dst_path;
    const char* title;
    const char* subtitle;
    const char* bg_top_color;
    const char* bg_bottom_color;
    const char* accent_color;
    const char* style;
} ArkPlaceholderCoverSpec;
```

#### `struct ArkSafeAreaInsets`

```c
typedef struct ArkSafeAreaInsets {
    float top;
    float bottom;
    float left;
    float right;
} ArkSafeAreaInsets;
```

### `ark_platform_bridge_api.h` 回调与类型定义

```c
```

### `ark_platform_bridge_api.h` 关键常量宏

| 宏名 | 值 |
| :--- | :--- |
| `ARK_PLATFORM_BRIDGE_API_MOD_ID` | `"ark"` |
| `ARK_PLATFORM_BRIDGE_API_NAME` | `"platform_bridge"` |
| `ARK_PLATFORM_BRIDGE_API_VERSION` | `0x00010005u` |

---

## `ArkWebViewAPI`

- **头文件**：`sdk/c_api/ark_webview_api.h`
- **版本**：`v1.0`
- **说明**：Sandboxed Offline OS WebView Surfaces for Mod Popups, Config UIs & Custom Scenes
- **ModBus 发现**：`host->import_mod_api("ark", "webview", min_ver, &exp)`

### 方法列表（11 项）

| 方法名 | 返回类型 | 参数列表 | 对应 Lua API |
| :--- | :--- | :--- | :--- |
| `get_status` | `bool` | `ArkWebViewStatus* out_status` | `ark.webview.status` |
| `open` | `uint64_t` | `const ArkWebViewOpenSpec* spec, const ArkWebViewCallbacks* callbacks, char* out_err, size_t out_err_cap` | `ark.webview.open` |
| `close` | `bool` | `uint64_t handle, const char* reason` | `ark.webview.close` |
| `post_message` | `bool` | `uint64_t handle, const char* event_name, const char* payload_json, char* out_err, size_t out_err_cap` | `ark.webview.post_message` |
| `reply` | `bool` | `uint64_t handle, uint64_t req_id, bool ok, const char* payload_or_error_json, char* out_err, size_t out_err_cap` | `ark.webview.reply` |
| `set_visible` | `bool` | `uint64_t handle, bool visible` | `ark.webview.set_visible` |
| `reload` | `bool` | `uint64_t handle` | `ark.webview.reload` |
| `is_open` | `bool` | `uint64_t handle` | `ark.webview.is_open` |
| `close_all_for_mod` | `uint32_t` | `const char* owner_mod_id, const char* reason` | `ark.webview.close_all` |
| `mount_virtual_file` | `bool` | `uint64_t handle, const char* rel_path, const char* content_utf8, size_t content_len, const char* mime_type` | - |
| `unregister_mod` | `void` | `const char* owner_mod_id` | - |

### `ark_webview_api.h` 枚举定义（1 项）

#### `enum ArkWebViewMode`

```c
typedef enum ArkWebViewMode {
    ARK_WEBVIEW_MODE_MODAL = 0,
    ARK_WEBVIEW_MODE_FULLSCREEN = 1,
    ARK_WEBVIEW_MODE_PANEL = 2,
    ARK_WEBVIEW_MODE_SCENE = 3,
    ARK_WEBVIEW_MODE_HYBRID_SCENE = 4,
} ArkWebViewMode;
```

### `ark_webview_api.h` 结构体定义（3 项）

#### `struct ArkWebViewStatus`

```c
typedef struct ArkWebViewStatus {
    uint32_t struct_size;
    uint32_t active_count;
    uint32_t max_concurrent;
    uint8_t backend_available;
    uint8_t in_gameplay;
    uint8_t safe_mode;
    uint8_t reserved0;
} ArkWebViewStatus;
```

#### `struct ArkWebViewOpenSpec`

```c
typedef struct ArkWebViewOpenSpec {
    uint32_t struct_size;
    uint32_t mode;
    float width_ratio;
    float height_ratio;
    uint8_t transparent;
    uint8_t backdrop_dismiss;
    uint8_t close_on_back;
    uint8_t close_on_gameplay;
    uint8_t allow_vfs_assets;
    uint8_t push_scene;
    uint8_t reserved0[2];
    const char* owner_mod_id;
    const char* mod_root_dir;
    const char* entry_path;
    const char* inline_html;
    const char* title;
    const char* initial_data_json;
} ArkWebViewOpenSpec;
```

#### `struct ArkWebViewCallbacks`

```c
typedef struct ArkWebViewCallbacks {
    uint32_t struct_size;
    uint32_t reserved0;
    ArkWebViewMessageFn on_message;
    ArkWebViewInvokeFn on_invoke;
    ArkWebViewCloseFn on_close;
    ArkWebViewReadyFn on_ready;
    void* user_data;
} ArkWebViewCallbacks;
```

### `ark_webview_api.h` 回调与类型定义

```c
```

### `ark_webview_api.h` 关键常量宏

| 宏名 | 值 |
| :--- | :--- |
| `ARK_WEBVIEW_API_MOD_ID` | `"ark"` |
| `ARK_WEBVIEW_API_NAME` | `"webview"` |
| `ARK_WEBVIEW_API_VERSION` | `0x00010000u` |

---

## `ArkI18nThemeAPI`

- **头文件**：`sdk/c_api/ark_i18n_theme_api.h`
- **版本**：`v1.0`
- **说明**：.mo Localization, Translation Overrides, Fonts & Themes
- **ModBus 发现**：`host->import_mod_api("ark", "i18n_theme", min_ver, &exp)`

### 方法列表（11 项）

| 方法名 | 返回类型 | 参数列表 | 对应 Lua API |
| :--- | :--- | :--- | :--- |
| `is_ready` | `bool` | `void` | `ark.i18n.is_ready` |
| `is_mo_hooked` | `bool` | `void` | - |
| `is_bin_loc_hooked` | `bool` | `void` | - |
| `set_locale` | `void` | `const char* locale` | `ark.i18n.set_locale` |
| `set_translation` | `bool` | `const char* mod_id, const char* locale, const char* key, const char* value, int32_t priority` | `ark.i18n.set` |
| `load_mo_bytes` | `bool` | `const char* mod_id, const char* locale, const uint8_t* data, size_t size, int32_t priority` | `ark.i18n.load_mo` |
| `lookup_translation` | `bool` | `const char* key, char* out_buf, size_t out_cap` | - |
| `register_font_override` | `bool` | `const char* mod_id, const char* target_vfs_path, const char* host_file_path, int32_t priority` | - |
| `activate_theme` | `bool` | `const char* theme_id` | `ark.theme.activate` |
| `deactivate_theme` | `bool` | `void` | `ark.theme.deactivate` |
| `unregister_mod` | `void` | `const char* mod_id` | - |

### `ark_i18n_theme_api.h` 关键常量宏

| 宏名 | 值 |
| :--- | :--- |
| `ARK_I18N_THEME_API_MOD_ID` | `"ark"` |
| `ARK_I18N_THEME_API_NAME` | `"i18n_theme"` |
| `ARK_I18N_THEME_API_VERSION` | `0x00010000u` |

---

## `ArkRuntimeServicesAPI`

- **头文件**：`sdk/c_api/ark_runtime_services_api.h`
- **版本**：`v1.8`
- **说明**：Kernel Storage, Descriptor Registry, Hook Arbitration, Settings, Catalog, Audio & Game String Services
- **ModBus 发现**：`host->import_mod_api("ark", "runtime_services", min_ver, &exp)`

### 方法列表（60 项）

| 方法名 | 返回类型 | 参数列表 | 对应 Lua API |
| :--- | :--- | :--- | :--- |
| `storage_get_string` | `bool` | `const char* bucket_id, const char* key, char* out_buf, size_t out_cap, size_t* out_len` | - |
| `storage_set_string` | `bool` | `const char* bucket_id, const char* key, const char* value` | - |
| `storage_remove_key` | `bool` | `const char* bucket_id, const char* key` | - |
| `storage_save` | `bool` | `const char* bucket_id` | - |
| `storage_list_entries` | `size_t` | `const char* bucket_id, ArkKvEntryVisitor visitor, void* user_data` | - |
| `storage_get_bool` | `bool` | `const char* bucket_id, const char* key, bool* out_val` | - |
| `storage_set_bool` | `bool` | `const char* bucket_id, const char* key, bool val` | - |
| `registry_register_descriptor` | `bool` | `const char* owner_mod_id, const char* kind, const char* id, const ArkRegistryDescriptorSpec* spec, bool allow_internal, char* out_err, size_t out_err_cap` | - |
| `registry_unregister_descriptor` | `bool` | `const char* kind, const char* id, const char* owner_mod_id` | - |
| `registry_add_host_capabilities` | `bool` | `const char* const* caps, size_t count` | - |
| `hooks_set_default_fallback` | `bool` | `const char* point_id, ArkVoidCallback fallback_fn, void* user_data` | - |
| `hooks_dispatch_observers` | `size_t` | `const char* point_id, const char* type_tag, const void* payload_data` | - |
| `hooks_run_modifiers` | `size_t` | `const char* point_id, const char* type_tag, void* payload_data` | - |
| `hooks_invoke_replacement` | `bool` | `const char* point_id, const char* type_tag, void* payload_data` | - |
| `settings_register_category` | `bool` | `const char* id, const char* title, int32_t order` | - |
| `settings_register_toggle` | `bool` | `const char* callback_owner_id, const char* item_owner_mod_id, const char* item_id, const char* category, const char* title, const char* description, int32_t default_option, ArkSettingOptionChangedFn on_changed, void* user_data` | - |
| `settings_unregister_item` | `bool` | `const char* item_id` | - |
| `settings_unregister_callback_owner` | `void` | `const char* callback_owner_id` | - |
| `catalog_get_local_custom_song` | `bool` | `const char* song_id, ArkLocalCustomSongInfo* out_info` | - |
| `audio_play_sfx_file` | `bool` | `const char* path, bool loop, float volume` | - |
| `audio_stop_sfx_file` | `bool` | `const char* path` | - |
| `vfs_purge_game_path_cache` | `void` | `void` | - |
| `read_game_std_string` | `bool` | `const void* game_str, char* out_buf, size_t out_cap, size_t* out_len` | - |
| `init_game_std_string` | `bool` | `void* raw_24b_storage, const char* data, size_t len` | - |
| `destroy_game_std_string` | `void` | `void* raw_24b_storage` | - |
| `registry_has_capability` | `bool` | `const char* capability` | - |
| `registry_is_module_active` | `bool` | `const char* module_id` | - |
| `registry_get_binding_coverage` | `double` | `size_t* out_satisfied, size_t* out_total` | - |
| `registry_list_capabilities` | `size_t` | `bool degraded_only, ArkCapabilityVisitor visitor, void* user_data` | - |
| `binding_has_code_patch` | `bool` | `const void* mod_ctx, const char* patch_key` | - |
| `binding_apply_code_patch` | `bool` | `const void* mod_ctx, const char* patch_key` | - |
| `binding_restore_code_patch` | `bool` | `const void* mod_ctx, const char* patch_key` | - |
| `settings_register_slider` | `bool` | `const char* callback_owner_id, const char* item_owner_mod_id, const char* item_id, const char* category, const char* title, const char* description, float min_val, float max_val, float default_val, const char* submenu_id, ArkSettingFloatChangedFn on_changed, void* user_data` | - |
| `settings_register_action` | `bool` | `const char* callback_owner_id, const char* item_owner_mod_id, const char* item_id, const char* category, const char* title, const char* description, const char* button_label, const char* submenu_id, ArkVoidCallback on_action, void* user_data` | - |
| `settings_register_text` | `bool` | `const char* callback_owner_id, const char* item_owner_mod_id, const char* item_id, const char* category, const char* title, const char* description, const char* default_text, const char* hint, bool editable, const char* submenu_id, ArkSettingTextChangedFn on_changed, void* user_data` | - |
| `settings_register_submenu` | `bool` | `const char* callback_owner_id, const char* item_owner_mod_id, const char* item_id, const char* category, const char* title, const char* description, const char* target_submenu_id, const char* button_label, const char* parent_submenu_id, ArkVoidCallback on_open, void* user_data` | - |
| `settings_mod_register_category` | `bool` | `const char* mod_id, const char* id, const char* title, int32_t order` | - |
| `settings_mod_register_toggle` | `bool` | `const char* mod_id, const char* item_id, const char* category, const char* title, const char* description, const char* const* options, size_t option_count, int32_t default_option, const char* submenu_id, ArkSettingOptionChangedFn on_changed, void* user_data` | - |
| `settings_mod_register_slider` | `bool` | `const char* mod_id, const char* item_id, const char* category, const char* title, const char* description, float min_val, float max_val, float default_val, const char* submenu_id, ArkSettingFloatChangedFn on_changed, void* user_data` | - |
| `settings_mod_register_action` | `bool` | `const char* mod_id, const char* item_id, const char* category, const char* title, const char* description, const char* button_label, const char* submenu_id, ArkVoidCallback on_action, void* user_data` | - |
| `settings_mod_register_text` | `bool` | `const char* mod_id, const char* item_id, const char* category, const char* title, const char* description, const char* default_text, const char* hint, bool editable, const char* submenu_id, ArkSettingTextChangedFn on_changed, void* user_data` | - |
| `settings_mod_register_submenu` | `bool` | `const char* mod_id, const char* item_id, const char* category, const char* title, const char* description, const char* target_submenu_id, const char* button_label, const char* parent_submenu_id, ArkVoidCallback on_open, void* user_data` | - |
| `settings_mod_remove_item` | `bool` | `const char* mod_id, const char* item_id` | - |
| `settings_mod_clear_items` | `size_t` | `const char* mod_id, const char* category, const char* submenu_id` | - |
| `lifecycle_return_to_start_scene` | `bool` | `void` | `ark.scenes.return_to_start` |
| `lifecycle_purge_caches` | `bool` | `void` | `ark.scenes.purge_caches` |
| `catalog_reload` | `bool` | `void` | `ark.catalog.reload` |
| `audio_set_bgm_source_override` | `bool` | `const char* owner_mod_id, const char* song_id, int32_t difficulty, float rate, const char* host_audio_path` | `ark.audio.set_bgm_source_override` |
| `manager_get_crash_status` | `bool` | `ArkCrashStatusSnapshot* out_status` | `ark.manager.crash_status` |
| `manager_install_profile_package` | `bool` | `const char* amod_path, char* out_err, size_t out_err_cap` | `ark.manager.install_profile` |
| `manager_import_mod_archive` | `bool` | `const char* archive_path, const char* display_name, uint32_t* out_imported_count, char* out_err, size_t out_err_cap` | `ark.manager.import_archive` |
| `manager_reload_all` | `bool` | `void` | `ark.manager.reload_all` |
| `settings_ui_refresh` | `bool` | `void` | - |
| `settings_ui_go_back` | `bool` | `void` | - |
| `settings_ui_close` | `bool` | `void` | - |
| `pause_add_timeline_button` | `uint64_t` | `const char* mod_id, const char* item_id, const char* title, ArkPauseTimelineQueryFn query, ArkPauseTimelineSeekFn seek, void* user_data` | - |
| `pause_remove_timeline_button` | `bool` | `const char* mod_id, uint64_t handle` | - |
| `settings_mod_get_option` | `bool` | `const char* mod_id, const char* item_id, int32_t* out_option` | - |
| `settings_mod_get_float` | `bool` | `const char* mod_id, const char* item_id, float* out_value` | - |
| `settings_mod_set_option` | `bool` | `const char* mod_id, const char* item_id, int32_t option_index` | - |

### `ark_runtime_services_api.h` 结构体定义（4 项）

#### `struct ArkRegistryAttrPair`

```c
typedef struct ArkRegistryAttrPair {
    const char* key;
    const char* value;
} ArkRegistryAttrPair;
```

#### `struct ArkRegistryDescriptorSpec`

```c
typedef struct ArkRegistryDescriptorSpec {
    const char* base_id;
    const char* description;
    const char* required_capability;
    uint32_t access_tier;
    uint8_t builtin;
    uint8_t reserved[3];
    const ArkRegistryAttrPair* attributes;
    size_t attribute_count;
} ArkRegistryDescriptorSpec;
```

#### `struct ArkLocalCustomSongInfo`

```c
typedef struct ArkLocalCustomSongInfo {
    char pack_id[128];
    uint32_t difficulty_mask;
    uint8_t found;
    uint8_t reserved[3];
} ArkLocalCustomSongInfo;
```

#### `struct ArkCrashStatusSnapshot`

```c
typedef struct ArkCrashStatusSnapshot {
    uint32_t struct_size;
    int32_t consecutive_crashes;
    int32_t last_crash_signal;
    uint32_t quarantined_count;
    uint8_t safe_mode;
    uint8_t safe_mode_exit_scheduled;
    uint8_t targeted_quarantine_applied;
    uint8_t reserved[5];
    char last_culprit_mod[128];
    char last_crash_phase[64];
    char safe_mode_reason[256];
} ArkCrashStatusSnapshot;
```

### `ark_runtime_services_api.h` 回调与类型定义

```c
```

### `ark_runtime_services_api.h` 关键常量宏

| 宏名 | 值 |
| :--- | :--- |
| `ARK_RUNTIME_SERVICES_API_MOD_ID` | `"ark"` |
| `ARK_RUNTIME_SERVICES_API_NAME` | `"runtime_services"` |
| `ARK_RUNTIME_SERVICES_API_VERSION` | `0x00010008u` |

---

## `ArkNetAPI`

- **头文件**：`sdk/c_api/ark_net_api.h`
- **版本**：`v1.0`
- **说明**：Sandboxed HTTP Client, Streaming Downloads, Community Server Routing & Server Classification (ark:net)
- **ModBus 发现**：`host->import_mod_api("ark", "net", min_ver, &exp)`

### 方法列表（12 项）

| 方法名 | 返回类型 | 参数列表 | 对应 Lua API |
| :--- | :--- | :--- | :--- |
| `get_mode` | `ArkNetworkMode` | `void` | `ark.net.get_mode` |
| `set_mode` | `bool` | `const char* owner_mod_id, ArkNetworkMode mode, char* err_buf, size_t err_cap` | `ark.net.set_mode` |
| `get_server_info` | `bool` | `ArkNetServerInfo* out_info` | `ark.net.server_info` |
| `is_official_url` | `bool` | `const char* url` | `ark.net.is_official_url` |
| `configure_community_server` | `bool` | `const char* owner_mod_id, const ArkNetCommunityProfile* profile, bool activate, char* err_buf, size_t err_cap` | `ark.net.set_community_profile` |
| `get_community_server` | `bool` | `ArkNetCommunityProfile* out_profile` | `ark.net.get_community_profile` |
| `clear_community_server` | `bool` | `const char* owner_mod_id` | `ark.net.clear_community_profile` |
| `register_backend_route` | `bool` | `const char* owner_mod_id, const char* from_prefix, const char* to_prefix, char* err_buf, size_t err_cap` | `ark.net.register_backend_route` |
| `clear_backend_routes` | `size_t` | `const char* owner_mod_id` | `ark.net.clear_backend_routes` |
| `request` | `uint64_t` | `const char* owner_mod_id, const ArkNetRequestSpec* spec, ArkNetResponseCallback on_complete, ArkNetProgressCallback on_progress, void* user_data, char* err_buf, size_t err_cap` | `ark.net.request` |
| `cancel_request` | `bool` | `const char* owner_mod_id, uint64_t request_id` | `ark.net.cancel` |
| `unregister_mod` | `void` | `const char* owner_mod_id` | - |

### `ark_net_api.h` 结构体定义（5 项）

#### `struct ArkNetHeader`

```c
typedef struct ArkNetHeader {
    const char* name;
    const char* value;
} ArkNetHeader;
```

#### `struct ArkNetCommunityProfile`

```c
typedef struct ArkNetCommunityProfile {
    char id[64];
    char name[128];
    char api_origin[256];
    char auth_origin[256];
    char from_api_origin[256];
    char from_auth_origin[256];
    uint8_t allow_mod_endpoints;
    uint8_t allow_custom_song_scores;
    uint8_t allow_modified_gameplay_scores;
    uint8_t allow_cloud_sync_custom_songs;
    uint32_t _reserved;
} ArkNetCommunityProfile;
```

#### `struct ArkNetRequestSpec`

```c
typedef struct ArkNetRequestSpec {
    const char* endpoint;
    const char* url;
    const char* method;
    const char* path;
    const char* body;
    size_t body_len;
    const ArkNetHeader* headers;
    uint32_t header_count;
    uint32_t connect_timeout_ms;
    uint32_t read_timeout_ms;
    uint32_t total_timeout_ms;
    uint32_t max_body_bytes;
    uint8_t follow_redirects;
    uint8_t max_redirects;
    uint8_t _pad[2];
    const char* download_path;
    const char* expected_sha256;
} ArkNetRequestSpec;
```

#### `struct ArkNetResponseView`

```c
typedef struct ArkNetResponseView {
    uint64_t request_id;
    int32_t status;
    uint32_t header_count;
    const char* body;
    size_t body_len;
    const char* error;
    const char* final_url;
    const char* downloaded_path;
    const char* sha256;
    uint64_t bytes_received;
    const ArkNetHeader* headers;
} ArkNetResponseView;
```

#### `struct ArkNetServerInfo`

```c
typedef struct ArkNetServerInfo {
    ArkNetworkMode mode;
    uint8_t is_official;
    uint8_t has_community_profile;
    uint8_t _pad[2];
    char connected_url[512];
} ArkNetServerInfo;
```

### `ark_net_api.h` 回调与类型定义

```c
```

### `ark_net_api.h` 关键常量宏

| 宏名 | 值 |
| :--- | :--- |
| `ARK_NET_API_MOD_ID` | `"ark"` |
| `ARK_NET_API_NAME` | `"net"` |
| `ARK_NET_API_VERSION` | `0x00010000u` |

