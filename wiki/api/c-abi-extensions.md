# C-ABI v2.2：第一方扩展接口表 (7 表)

> 本文档由 `wiki/scripts/sync_api_docs.py` 从 `sdk/idl/*.yaml` 同步生成（当前版本为内部测试版，部分接口仍在完善中）。本页包含 **7 张接口表 / 87 个 C 方法**。

8 个独立第一方扩展中对外通过 ModBus 导出 C-ABI 服务的 7 张接口表（动态立绘、搭档技能、剧情/VN、段位修饰符、回放与 Ghost，以及可选运维网络组的诊断上报与社区自更新），第三方原生 Mod 可直接导入复用。

## 接口表索引

| 接口表 | 头文件 (`sdk/c_api/`) | ModBus ID | 版本 | 方法数 |
| :--- | :--- | :--- | :---: | :---: |
| [`ArkLiveArtAPI`](#arkliveartapi) | `ark_live_art_api.h` | `ark:live_art` | `1.1` | 11 |
| [`ArkPartnerSkillAPI`](#arkpartnerskillapi) | `ark_partner_api.h` | `ark:partners` | `1.1` | 14 |
| [`ArkStoryVnAPI`](#arkstoryvnapi) | `ark_story_vn_api.h` | `ark:story_vn` | `1.1` | 12 |
| [`ArkModesAPI`](#arkmodesapi) | `ark_modes_api.h` | `ark:modes` | `1.0` | 16 |
| [`ArkReplayAPI`](#arkreplayapi) | `ark_replay_api.h` | `ark:replay` | `1.0` | 18 |
| [`ArkDiagnosticsAPI`](#arkdiagnosticsapi) | `ark_diagnostics_api.h` | `ark:diagnostics` | `1.1` | 9 |
| [`ArkUpdaterAPI`](#arkupdaterapi) | `ark_updater_api.h` | `ark:updater` | `1.0` | 7 |

---

## `ArkLiveArtAPI`

- **头文件**：`sdk/c_api/ark_live_art_api.h`
- **版本**：`v1.1`
- **说明**：Multi-Backend Live-Art Engine & Animation Controllers
- **ModBus 发现**：`host->import_mod_api("ark", "live_art", min_ver, &exp)`

### 方法列表（11 项）

| 方法名 | 返回类型 | 参数列表 | 对应 Lua API |
| :--- | :--- | :--- | :--- |
| `is_ready` | `bool` | `void` | `ark.live_art.is_ready` |
| `get_tilt` | `void` | `ArkLiveArtTilt* out_tilt` | `ark.live_art.get_tilt` |
| `set_synthetic_tilt` | `void` | `float x, float y, float z, bool enabled` | `ark.live_art.set_synthetic_tilt` |
| `create_sprite_3d` | `void*` | `const char* model_vfs_path` | - |
| `register_backend` | `bool` | `const char* mod_id, const ArkLiveArtBackendDriver* driver` | - |
| `unregister_backend` | `bool` | `const char* mod_id, const char* backend_name` | - |
| `unregister_mod` | `void` | `const char* mod_id` | - |
| `spawn_layered` | `uint64_t` | `const char* owner_mod_id, uint64_t parent_handle, const ArkLiveArtSimpleSpawnSpec* spec` | `ark.live_art.spawn` |
| `destroy_instance` | `bool` | `const char* owner_mod_id, uint64_t art_handle` | `ark.live_art.destroy` |
| `set_expression` | `bool` | `uint64_t art_handle, const char* expression_name` | `ark.live_art.set_expression` |
| `trigger_motion` | `bool` | `uint64_t art_handle, const char* motion_name, float intensity` | `ark.live_art.trigger_motion` |

### `ark_live_art_api.h` 结构体定义（5 项）

#### `struct ArkLiveArtTilt`

```c
typedef struct ArkLiveArtTilt {
    float x;
    float y;
    float z;
} ArkLiveArtTilt;
```

#### `struct ArkLiveArtBackendDriver`

```c
typedef struct ArkLiveArtBackendDriver {
    const char* backend_name;
    ArkLiveArtPluginCreateFn create;
    ArkLiveArtPluginDestroyFn destroy;
    ArkLiveArtPluginUpdateFn update;
    ArkLiveArtPluginSetExprFn set_expression;
    ArkLiveArtPluginTriggerMotionFn trigger_motion;
    void* user_data;
} ArkLiveArtBackendDriver;
```

#### `struct ArkLiveArtSimplePart`

```c
typedef struct ArkLiveArtSimplePart {
    const char* id;
    const char* texture;
    float breath_amp_y;
    uint32_t reserved;
} ArkLiveArtSimplePart;
```

#### `struct ArkLiveArtSimpleExpr`

```c
typedef struct ArkLiveArtSimpleExpr {
    const char* name;
    const char* part_id;
    const char* texture;
} ArkLiveArtSimpleExpr;
```

#### `struct ArkLiveArtSimpleSpawnSpec`

```c
typedef struct ArkLiveArtSimpleSpawnSpec {
    float x;
    float y;
    float scale_x;
    float scale_y;
    int32_t z_order;
    uint32_t reserved;
    const ArkLiveArtSimplePart* parts;
    size_t part_count;
    const ArkLiveArtSimpleExpr* expressions;
    size_t expression_count;
} ArkLiveArtSimpleSpawnSpec;
```

### `ark_live_art_api.h` 回调与类型定义

```c
```

### `ark_live_art_api.h` 关键常量宏

| 宏名 | 值 |
| :--- | :--- |
| `ARK_LIVE_ART_API_MOD_ID` | `"ark"` |
| `ARK_LIVE_ART_API_NAME` | `"live_art"` |
| `ARK_LIVE_ART_API_VERSION` | `0x00010001u` |

---

## `ArkPartnerSkillAPI`

- **头文件**：`sdk/c_api/ark_partner_api.h`
- **版本**：`v1.1`
- **说明**：Custom Partners & Polymorphic CharacterAbility Skill Engine
- **ModBus 发现**：`host->import_mod_api("ark", "partners", min_ver, &exp)`

### 方法列表（14 项）

| 方法名 | 返回类型 | 参数列表 | 对应 Lua API |
| :--- | :--- | :--- | :--- |
| `get_status` | `void` | `ArkPartnerServiceStatus* out_status` | `ark.partners.status` |
| `register_override` | `int32_t` | `const char* owner_mod_id, const ArkPartnerVisualOverride* spec` | `ark.partners.register_override` |
| `unregister_override` | `int32_t` | `const char* owner_mod_id, int32_t official_partner_id` | `ark.partners.unregister_override` |
| `register_custom_partner` | `int32_t` | `const char* owner_mod_id, const ArkCustomPartnerSpec* spec` | - |
| `unregister_custom_partner` | `int32_t` | `const char* owner_mod_id, const char* partner_id` | - |
| `select_custom_partner` | `int32_t` | `const char* partner_id_or_null` | `ark.partners.select_custom` |
| `register_skill` | `int32_t` | `const char* owner_mod_id, const ArkCustomSkillSpec* spec, ArkSkillJudgeFn on_judge, ArkSkillTickFn on_tick, void* user_data` | `ark.partners.register_skill` |
| `unregister_skill` | `int32_t` | `const char* owner_mod_id, const char* skill_id` | `ark.partners.unregister_skill` |
| `set_active_skill` | `int32_t` | `const char* skill_id_or_null` | `ark.partners.set_active_skill` |
| `trigger_cutin` | `int32_t` | `const char* image_path, const char* caption_utf8, const char* sfx_path, float duration_sec` | `ark.partners.trigger_cutin` |
| `unregister_mod` | `void` | `const char* owner_mod_id` | - |
| `get_active_world_step_multiplier` | `float` | `void` | `ark.partners.get_world_step_multiplier` |
| `get_display_override` | `bool` | `int32_t official_partner_id, ArkPartnerDisplayInfo* out_info` | - |
| `get_selected_custom_display` | `bool` | `ArkPartnerDisplayInfo* out_info` | - |

### `ark_partner_api.h` 枚举定义（1 项）

#### `enum ArkPartnerGaugeKind`

```c
typedef enum ArkPartnerGaugeKind {
    ARK_GAUGE_NORMAL = 0,
    ARK_GAUGE_EASY = 1,
    ARK_GAUGE_HARD = 2,
    ARK_GAUGE_TEMPEST = 3,
    ARK_GAUGE_FATALIS = 4,
    ARK_GAUGE_OVERLOAD = 5,
    ARK_GAUGE_CUSTOM = 6,
} ArkPartnerGaugeKind;
```

### `ark_partner_api.h` 结构体定义（7 项）

#### `struct ArkPartnerVisualOverride`

```c
typedef struct ArkPartnerVisualOverride {
    int32_t official_partner_id;
    const char* standing_art_path;
    const char* awakened_art_path;
    const char* icon_path;
    const char* cutin_image_path;
    const char* cutin_sfx_path;
    const char* display_name;
    const char* flavor_quote;
} ArkPartnerVisualOverride;
```

#### `struct ArkCustomPartnerSpec`

```c
typedef struct ArkCustomPartnerSpec {
    const char* id;
    const char* name;
    const char* title;
    const char* standing_art_path;
    const char* awakened_art_path;
    const char* icon_path;
    const char* cutin_image_path;
    const char* cutin_sfx_path;
    const char* skill_id;
    const char* skill_description;
    int32_t awakened;
    float frag_stat;
    float step_stat;
    float over_stat;
} ArkCustomPartnerSpec;
```

#### `struct ArkCustomSkillSpec`

```c
typedef struct ArkCustomSkillSpec {
    const char* id;
    const char* name;
    const char* description;
    int32_t gauge_kind;
    float initial_hp;
    float max_hp;
    float clear_threshold;
    int32_t fail_on_zero;
    int32_t hide_lifebar;
    float max_pure_hp_delta;
    float pure_hp_delta;
    float far_hp_delta;
    float lost_hp_delta;
    float drain_hp_per_sec;
    float world_step_multiplier;
} ArkCustomSkillSpec;
```

#### `struct ArkSkillTickState`

```c
typedef struct ArkSkillTickState {
    int32_t time_ms;
    float hp;
    float max_hp;
    int32_t score;
    int32_t combo;
    int32_t max_pure;
    int32_t pure;
    int32_t far;
    int32_t lost;
    int32_t last_judge_type;
    int32_t last_early_late;
    float elapsed_sec;
} ArkSkillTickState;
```

#### `struct ArkSkillDecision`

```c
typedef struct ArkSkillDecision {
    float hp_delta;
    int32_t fail_now;
    int32_t trigger_cutin;
    const char* cutin_caption;
} ArkSkillDecision;
```

#### `struct ArkPartnerServiceStatus`

```c
typedef struct ArkPartnerServiceStatus {
    int32_t background_char_hooked;
    int32_t ability_vtable_hooked;
    uint32_t hooked_ability_subclasses;
    uint32_t visual_overrides_count;
    uint32_t custom_partners_count;
    uint32_t custom_skills_count;
    char selected_custom_partner[128];
    char active_skill_id[128];
} ArkPartnerServiceStatus;
```

#### `struct ArkPartnerDisplayInfo`

```c
typedef struct ArkPartnerDisplayInfo {
    uint8_t valid;
    uint8_t is_custom;
    uint8_t stats_enabled;
    uint8_t reserved;
    int32_t official_partner_id;
    float frag_stat;
    float step_stat;
    float over_stat;
    char partner_id[128];
    char display_name[128];
    char flavor_quote[256];
    char skill_description[256];
} ArkPartnerDisplayInfo;
```

### `ark_partner_api.h` 回调与类型定义

```c
```

### `ark_partner_api.h` 关键常量宏

| 宏名 | 值 |
| :--- | :--- |
| `ARK_PARTNER_API_MOD_ID` | `"ark"` |
| `ARK_PARTNER_API_NAME` | `"partners"` |
| `ARK_PARTNER_API_VERSION` | `0x00010001u` |

---

## `ArkStoryVnAPI`

- **头文件**：`sdk/c_api/ark_story_vn_api.h`
- **版本**：`v1.1`
- **说明**：Story Mode, VNScene Extensions & Offline World Mode
- **ModBus 发现**：`host->import_mod_api("ark", "story_vn", min_ver, &exp)`

### 方法列表（12 项）

| 方法名 | 返回类型 | 参数列表 | 对应 Lua API |
| :--- | :--- | :--- | :--- |
| `register_vn_command_interceptor` | `uint64_t` | `const char* mod_id, const char* command_filter, ArkNativeVnCommandFn cb, void* user_data` | - |
| `unregister_vn_command_interceptor` | `bool` | `uint64_t handle` | - |
| `register_dialogue_override` | `bool` | `const char* mod_id, const char* match_key, const char* replacement_utf8` | `ark.story.register_dialogue_override` |
| `clear_mod_story_extensions` | `void` | `const char* mod_id` | - |
| `set_var` | `bool` | `const char* key, const char* value` | `ark.story.set_var` |
| `get_var` | `bool` | `const char* key, char* out_buf, size_t out_cap` | `ark.story.get_var` |
| `set_post_game_return_entry` | `bool` | `const char* entry_id, int32_t segment_index` | - |
| `clear_post_game_return` | `void` | `void` | `ark.story.clear_post_game_return` |
| `get_status` | `bool` | `ArkStoryVnStatus* out_status` | - |
| `mount_native_vn_asset` | `bool` | `const char* mod_id, const char* asset_name, const char* host_file_path, int32_t priority` | - |
| `mount_native_vn_script` | `bool` | `const char* mod_id, const char* script_name, const char* host_file_path, int32_t priority` | - |
| `register_vn_script_override` | `bool` | `const char* mod_id, const char* target_script_name, const char* replacement_vfs_path` | `ark.story.register_vn_script_override` |

### `ark_story_vn_api.h` 结构体定义（2 项）

#### `struct ArkNativeVnCommandEvent`

```c
typedef struct ArkNativeVnCommandEvent {
    const char* command_type;
    const char* entry_id;
    const char* text_or_arg;
    int32_t command_index;
    char* override_text_buf;
    size_t override_text_cap;
    bool text_overridden;
} ArkNativeVnCommandEvent;
```

#### `struct ArkStoryVnStatus`

```c
typedef struct ArkStoryVnStatus {
    bool story_hooks_installed;
    uint32_t hooked_vn_command_classes;
    bool browser_active;
    bool native_vn_active;
    uint32_t custom_routes;
    uint32_t custom_acts;
    uint32_t custom_entries;
    uint32_t dialogue_overrides;
    uint32_t vn_interceptors;
    uint32_t variables_count;
} ArkStoryVnStatus;
```

### `ark_story_vn_api.h` 回调与类型定义

```c
```

### `ark_story_vn_api.h` 关键常量宏

| 宏名 | 值 |
| :--- | :--- |
| `ARK_STORY_VN_API_MOD_ID` | `"ark"` |
| `ARK_STORY_VN_API_NAME` | `"story_vn"` |
| `ARK_STORY_VN_API_VERSION` | `0x00010001u` |

---

## `ArkModesAPI`

- **头文件**：`sdk/c_api/ark_modes_api.h`
- **版本**：`v1.0`
- **说明**：Custom Courses, Composable Gameplay Modifiers & Skill Trials
- **ModBus 发现**：`host->import_mod_api("ark", "modes", min_ver, &exp)`

### 方法列表（16 项）

| 方法名 | 返回类型 | 参数列表 | 对应 Lua API |
| :--- | :--- | :--- | :--- |
| `is_ready` | `bool` | `void` | `ark.modes.is_ready` |
| `is_course_scene_active` | `bool` | `void` | - |
| `set_modifier_enabled` | `bool` | `const char* modifier_id, bool enabled, bool replace_conflicts` | `ark.modes.set_modifier_enabled` |
| `is_modifier_enabled` | `bool` | `const char* modifier_id` | `ark.modes.is_modifier_enabled` |
| `active_modifier_count` | `size_t` | `void` | - |
| `has_gameplay_affecting_modifiers` | `bool` | `void` | - |
| `set_modifier_config` | `bool` | `const char* modifier_id, const char* key, const char* value` | `ark.modes.set_modifier_config` |
| `get_modifier_config` | `bool` | `const char* modifier_id, const char* key, char* out_buf, size_t out_cap` | `ark.modes.get_modifier_config` |
| `course_count` | `size_t` | `void` | - |
| `start_course` | `bool` | `const char* course_id, uint64_t seed` | `ark.modes.start_course` |
| `abort_course` | `bool` | `void` | `ark.modes.abort_course` |
| `get_active_course_run` | `bool` | `ArkCourseRunSnapshot* out_snapshot` | - |
| `unregister_mod` | `void` | `const char* mod_id` | - |
| `visit_active_modifiers` | `void` | `ArkActiveModifierVisitor visitor, void* user_data` | - |
| `begin_replay_modifiers` | `bool` | `const char* const* modifiers, size_t count, const ArkReplayModifierConfig* config, size_t config_count` | - |
| `end_replay_modifiers` | `void` | `void` | - |

### `ark_modes_api.h` 枚举定义（2 项）

#### `enum ArkModifierCategory`

```c
typedef enum ArkModifierCategory {
    ARK_MOD_CAT_VISUAL = 0,
    ARK_MOD_CAT_CHART = 1,
    ARK_MOD_CAT_TIMING = 2,
    ARK_MOD_CAT_GAUGE = 3,
    ARK_MOD_CAT_ASSIST = 4,
    ARK_MOD_CAT_CHALLENGE = 5,
} ArkModifierCategory;
```

#### `enum ArkCourseGaugeMode`

```c
typedef enum ArkCourseGaugeMode {
    ARK_COURSE_GAUGE_NORMAL = 0,
    ARK_COURSE_GAUGE_HARD = 1,
    ARK_COURSE_GAUGE_TEMPEST = 2,
    ARK_COURSE_GAUGE_FATALIS = 3,
    ARK_COURSE_GAUGE_CARRYOVER = 4,
} ArkCourseGaugeMode;
```

### `ark_modes_api.h` 结构体定义（2 项）

#### `struct ArkCourseRunSnapshot`

```c
typedef struct ArkCourseRunSnapshot {
    bool active;
    bool completed;
    bool failed;
    uint64_t run_id;
    int32_t stage_index;
    int32_t stage_count;
    float current_hp;
    int32_t total_score;
    int32_t max_combo;
    int32_t total_max_pure;
    int32_t total_pure;
    int32_t total_far;
    int32_t total_lost;
    char course_id[128];
    char current_song_id[128];
    int32_t current_difficulty;
} ArkCourseRunSnapshot;
```

#### `struct ArkReplayModifierConfig`

```c
typedef struct ArkReplayModifierConfig {
    const char* modifier_id;
    const char* key;
    const char* value;
} ArkReplayModifierConfig;
```

### `ark_modes_api.h` 回调与类型定义

```c
```

### `ark_modes_api.h` 关键常量宏

| 宏名 | 值 |
| :--- | :--- |
| `ARK_MODES_API_MOD_ID` | `"ark"` |
| `ARK_MODES_API_NAME` | `"modes"` |
| `ARK_MODES_API_VERSION` | `0x00010002u` |

---

## `ArkReplayAPI`

- **头文件**：`sdk/c_api/ark_replay_api.h`
- **版本**：`v1.0`
- **说明**：Deterministic Replay Recorder, Offline Playback & Ghost Pace Delta
- **ModBus 发现**：`host->import_mod_api("ark", "replay", min_ver, &exp)`

### 方法列表（18 项）

| 方法名 | 返回类型 | 参数列表 | 对应 Lua API |
| :--- | :--- | :--- | :--- |
| `is_ready` | `bool` | `void` | `ark.replay.is_ready` |
| `set_auto_record` | `void` | `bool enabled` | `ark.replay.set_auto_record` |
| `is_auto_record_enabled` | `bool` | `void` | `ark.replay.is_auto_record` |
| `is_recording` | `bool` | `void` | `ark.replay.is_recording` |
| `start_recording` | `bool` | `const char* song_id, int32_t difficulty` | `ark.replay.start_recording` |
| `stop_and_save_recording` | `bool` | `char* out_replay_id, size_t out_cap` | `ark.replay.stop_recording` |
| `start_playback` | `bool` | `const char* mod_id, const char* replay_id, bool launch_song, bool free_camera` | `ark.replay.start_playback` |
| `stop_playback` | `void` | `void` | `ark.replay.stop_playback` |
| `seek_playback` | `bool` | `int32_t target_ms` | `ark.replay.seek_playback` |
| `set_free_camera` | `bool` | `bool enabled` | `ark.replay.set_free_camera` |
| `get_playback_snapshot` | `bool` | `ArkReplayPlaybackSnapshot* out_snapshot` | `ark.replay.get_playback_state` |
| `set_auto_pb_ghost` | `void` | `bool enabled` | `ark.replay.set_auto_pb_ghost` |
| `set_ghost_hud_enabled` | `void` | `bool enabled` | `ark.replay.set_ghost_hud_enabled` |
| `load_ghost` | `bool` | `const char* mod_id, const char* replay_id, const char* label` | `ark.replay.load_ghost` |
| `clear_ghost` | `void` | `void` | `ark.replay.clear_ghost` |
| `get_ghost_pace` | `bool` | `ArkGhostPaceSnapshot* out_snapshot` | `ark.replay.get_ghost_pace` |
| `get_pb_replay_id` | `bool` | `const char* song_id, int32_t difficulty, char* out_replay_id, size_t out_cap` | `ark.replay.get_pb` |
| `unregister_mod` | `void` | `const char* mod_id` | - |

### `ark_replay_api.h` 结构体定义（2 项）

#### `struct ArkGhostPaceSnapshot`

```c
typedef struct ArkGhostPaceSnapshot {
    bool active;
    int32_t time_ms;
    int32_t live_score;
    int32_t ghost_score;
    int32_t score_delta;
    int32_t live_ex_score;
    int32_t ghost_ex_score;
    int32_t ex_delta;
    int32_t live_combo;
    int32_t ghost_combo;
    int32_t combo_delta;
    float ghost_hp;
    float progress_ratio;
    int32_t pace_sign;
    int32_t ghost_max_pure;
    int32_t ghost_pure;
    int32_t ghost_far;
    int32_t ghost_lost;
    char ghost_id[128];
    char ghost_label[128];
} ArkGhostPaceSnapshot;
```

#### `struct ArkReplayPlaybackSnapshot`

```c
typedef struct ArkReplayPlaybackSnapshot {
    bool active;
    bool free_camera;
    int32_t time_ms;
    int32_t duration_ms;
    int32_t difficulty;
    int32_t expected_score;
    int32_t expected_combo;
    float expected_hp;
    size_t touch_cursor;
    size_t judge_cursor;
    char replay_id[128];
    char song_id[128];
} ArkReplayPlaybackSnapshot;
```

### `ark_replay_api.h` 关键常量宏

| 宏名 | 值 |
| :--- | :--- |
| `ARK_REPLAY_API_MOD_ID` | `"ark"` |
| `ARK_REPLAY_API_NAME` | `"replay"` |
| `ARK_REPLAY_API_VERSION` | `0x00010000u` |
| `ARK_REPLAY_TOPIC_GHOST_PACE` | `"ark.replay.ghost_pace"` |
| `ARK_REPLAY_TAG_GHOST_PACE` | `0x41524750u` |

---

## `ArkDiagnosticsAPI`

- **头文件**：`sdk/c_api/ark_diagnostics_api.h`
- **版本**：`v1.1`
- **说明**：First-Party Launch Diagnostics, OS Crash Collection & Resumable Report Uploader
- **ModBus 发现**：`host->import_mod_api("ark", "diagnostics", min_ver, &exp)`

### 方法列表（9 项）

| 方法名 | 返回类型 | 参数列表 | 对应 Lua API |
| :--- | :--- | :--- | :--- |
| `get_status` | `bool` | `ArkDiagnosticsStatus* out_status` | `ark.diagnostics.status` |
| `record_section` | `bool` | `const char* section, const char* text, char* out_err, size_t out_err_cap` | `ark.diagnostics.record` |
| `export_logs` | `bool` | `char* out_path, size_t out_path_cap, char* out_notice, size_t out_notice_cap` | `ark.diagnostics.export_logs` |
| `configure_uploader` | `bool` | `const char* server_url, const char* upload_token, bool auto_upload, char* out_err, size_t out_err_cap` | `ark.diagnostics.configure` |
| `trigger_upload_now` | `bool` | `char* out_err, size_t out_err_cap` | `ark.diagnostics.upload_now` |
| `queue_crash_report` | `bool` | `const char* reason, char* out_report_id, size_t out_id_cap, char* out_err, size_t out_err_cap` | `ark.diagnostics.queue_report` |
| `export_logs_to_dir` | `bool` | `const char* dest_dir, char* out_path, size_t out_path_cap, char* out_notice, size_t out_notice_cap` | `ark.diagnostics.export_logs` |
| `set_export_dir` | `bool` | `const char* dest_dir, char* out_err, size_t out_err_cap` | `ark.diagnostics.set_export_dir` |
| `get_export_dir` | `bool` | `char* out_dir, size_t out_dir_cap` | `ark.diagnostics.get_export_dir` |

### `ark_diagnostics_api.h` 结构体定义（1 项）

#### `struct ArkDiagnosticsStatus`

```c
typedef struct ArkDiagnosticsStatus {
    uint32_t struct_size;
    uint32_t pending_count;
    uint8_t auto_upload;
    uint8_t previous_crash_detected;
    uint8_t safe_mode;
    uint8_t upload_in_flight;
    char session_id[40];
    char previous_session_id[40];
    char server_url[256];
    char upload_state[256];
    char last_export_path[512];
} ArkDiagnosticsStatus;
```

### `ark_diagnostics_api.h` 关键常量宏

| 宏名 | 值 |
| :--- | :--- |
| `ARK_DIAGNOSTICS_API_MOD_ID` | `"ark"` |
| `ARK_DIAGNOSTICS_API_NAME` | `"diagnostics"` |
| `ARK_DIAGNOSTICS_API_VERSION` | `0x00010001u` |

---

## `ArkUpdaterAPI`

- **头文件**：`sdk/c_api/ark_updater_api.h`
- **版本**：`v1.0`
- **说明**：First-Party Community Signed Updater (L1 Hot-Update + L2 Android APK / iOS IPA Repackager)
- **ModBus 发现**：`host->import_mod_api("ark", "updater", min_ver, &exp)`

### 方法列表（7 项）

| 方法名 | 返回类型 | 参数列表 | 对应 Lua API |
| :--- | :--- | :--- | :--- |
| `get_status` | `bool` | `ArkUpdaterStatus* out_status` | `ark.updater.status` |
| `configure` | `bool` | `const char* manifest_url, const char* public_key_hex, const char* mirror_url, const char* ios_handoff, char* out_err, size_t out_err_cap` | `ark.updater.configure` |
| `configure_android_signing` | `bool` | `const char* keystore_path, const char* alias, const char* password, bool skip_sign, char* out_err, size_t out_err_cap` | `ark.updater.configure_android_signing` |
| `check_for_updates` | `bool` | `char* out_err, size_t out_err_cap` | `ark.updater.check` |
| `verify_manifest_blob` | `bool` | `const char* manifest_json, size_t manifest_len, const char* signature_hex, char* out_err, size_t out_err_cap` | `ark.updater.verify_manifest` |
| `apply_update` | `bool` | `bool allow_downgrade, char* out_err, size_t out_err_cap` | `ark.updater.apply` |
| `cleanup_temp_packages` | `uint32_t` | `void` | `ark.updater.cleanup` |

### `ark_updater_api.h` 结构体定义（1 项）

#### `struct ArkUpdaterStatus`

```c
typedef struct ArkUpdaterStatus {
    uint32_t struct_size;
    uint32_t progress_percent;
    uint32_t current_version_code;
    uint32_t available_version_code;
    uint8_t update_available;
    uint8_t busy;
    uint8_t requires_native_repack;
    uint8_t safe_mode;
    char state[64];
    char platform[32];
    char current_version[64];
    char available_version[64];
    char manifest_url[256];
    char mirror_url[256];
    char ios_handoff[32];
    char last_message[512];
    char last_output_path[512];
} ArkUpdaterStatus;
```

### `ark_updater_api.h` 关键常量宏

| 宏名 | 值 |
| :--- | :--- |
| `ARK_UPDATER_API_MOD_ID` | `"ark"` |
| `ARK_UPDATER_API_NAME` | `"updater"` |
| `ARK_UPDATER_API_VERSION` | `0x00010000u` |

