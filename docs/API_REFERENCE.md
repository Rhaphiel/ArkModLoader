# ArkModLoader Dual SDK API Reference (Lua + C-ABI)

> **Auto-generated** from the single-source contract IDL (`sdk/idl/*.yaml`) via `python tools/sdk_idl.py` (M8.6).
> Runtime reflection is also available directly inside Lua via `ark.registry.api_metadata([namespace], [stability])`.
> For Lua ↔ C-ABI parity coverage, see [`docs/SDK_PARITY_REPORT.md`](SDK_PARITY_REPORT.md); for Lua stability guarantees, see [`ADR-003`](adr/ADR-003-lua-api-stability-policy.md).

- **C-ABI Version**: `v2.2` (frozen) — `31` versioned tables, `528` C functions
- **Lua SDK**: `49` namespaces (including root `ark`), `846` functions (`761` stable / `85` experimental / `0` deprecated), `17` root constants

## C-ABI Tables (`sdk/c_api/`)

| Table | Header | ModBus ID | Version | Methods |
|---|---|---|---|---:|
| `ArkShadowVTableAPI` | [`ark_api.h`](../sdk/c_api/ark_api.h) | `ark:shadow_vtable` | `1.2` | 6 |
| `ArkHostAPI` | [`ark_api.h`](../sdk/c_api/ark_api.h) | `core` | `2.2` | 18 |
| `ArkDispatchAPI` | [`ark_api.h`](../sdk/c_api/ark_api.h) | `ark:dispatch` | `1.0` | 3 |
| `ArkEventV2API` | [`ark_api.h`](../sdk/c_api/ark_api.h) | `ark:event_v2` | `1.0` | 3 |
| `ArkHostVfsAPI` | [`ark_host_vfs_api.h`](../sdk/c_api/ark_host_vfs_api.h) | `ark:vfs` | `1.2` | 11 |
| `ArkHostLifecycleAPI` | [`ark_host_lifecycle_api.h`](../sdk/c_api/ark_host_lifecycle_api.h) | `ark:lifecycle` | `1.1` | 9 |
| `ArkHostHookAPI` | [`ark_host_hook_api.h`](../sdk/c_api/ark_host_hook_api.h) | `ark:hook` | `1.1` | 16 |
| `ArkHostBindingAPI` | [`ark_host_binding_api.h`](../sdk/c_api/ark_host_binding_api.h) | `ark:binding` | `1.1` | 8 |
| `ArkHostBindingMetaAPI` | [`ark_host_binding_meta_api.h`](../sdk/c_api/ark_host_binding_meta_api.h) | `ark:binding_meta` | `1.0` | 2 |
| `ArkHostLuaBridgeAPI` | [`ark_host_lua_bridge_api.h`](../sdk/c_api/ark_host_lua_bridge_api.h) | `ark:lua_bridge` | `1.0` | 19 |
| `ArkHostJsonAPI` | [`ark_host_json_api.h`](../sdk/c_api/ark_host_json_api.h) | `ark:json` | `1.0` | 12 |
| `ArkCapabilitiesAPI` | [`ark_capabilities_api.h`](../sdk/c_api/ark_capabilities_api.h) | `ark:capabilities` | `1.0` | 8 |
| `ArkGameplayAPI` | [`ark_gameplay_api.h`](../sdk/c_api/ark_gameplay_api.h) | `ark:gameplay` | `1.6` | 32 |
| `ArkGeometryAPI` | [`ark_geometry_api.h`](../sdk/c_api/ark_geometry_api.h) | `ark:geometry` | `1.0` | 16 |
| `ArkChartPipelineAPI` | [`ark_chart_pipeline_api.h`](../sdk/c_api/ark_chart_pipeline_api.h) | `ark:chart_pipeline` | `1.1` | 24 |
| `ArkLiveCatalogAPI` | [`ark_live_catalog_api.h`](../sdk/c_api/ark_live_catalog_api.h) | `ark:live_catalog` | `1.2` | 19 |
| `ArkInputPipelineAPI` | [`ark_input_pipeline_api.h`](../sdk/c_api/ark_input_pipeline_api.h) | `ark:input_pipeline` | `1.3` | 20 |
| `ArkUiTreeAPI` | [`ark_ui_tree_api.h`](../sdk/c_api/ark_ui_tree_api.h) | `ark:ui_tree` | `1.5` | 70 |
| `ArkGraphicsMediaAPI` | [`ark_graphics_media_api.h`](../sdk/c_api/ark_graphics_media_api.h) | `ark:graphics_media` | `1.1` | 25 |
| `ArkPlatformBridgeAPI` | [`ark_platform_bridge_api.h`](../sdk/c_api/ark_platform_bridge_api.h) | `ark:platform_bridge` | `1.5` | 26 |
| `ArkWebViewAPI` | [`ark_webview_api.h`](../sdk/c_api/ark_webview_api.h) | `ark:webview` | `1.0` | 11 |
| `ArkI18nThemeAPI` | [`ark_i18n_theme_api.h`](../sdk/c_api/ark_i18n_theme_api.h) | `ark:i18n_theme` | `1.0` | 11 |
| `ArkRuntimeServicesAPI` | [`ark_runtime_services_api.h`](../sdk/c_api/ark_runtime_services_api.h) | `ark:runtime_services` | `1.8` | 60 |
| `ArkLiveArtAPI` | [`ark_live_art_api.h`](../sdk/c_api/ark_live_art_api.h) | `ark:live_art` | `1.1` | 11 |
| `ArkPartnerSkillAPI` | [`ark_partner_api.h`](../sdk/c_api/ark_partner_api.h) | `ark:partners` | `1.1` | 14 |
| `ArkStoryVnAPI` | [`ark_story_vn_api.h`](../sdk/c_api/ark_story_vn_api.h) | `ark:story_vn` | `1.1` | 12 |
| `ArkModesAPI` | [`ark_modes_api.h`](../sdk/c_api/ark_modes_api.h) | `ark:modes` | `1.0` | 16 |
| `ArkReplayAPI` | [`ark_replay_api.h`](../sdk/c_api/ark_replay_api.h) | `ark:replay` | `1.0` | 18 |
| `ArkNetAPI` | [`ark_net_api.h`](../sdk/c_api/ark_net_api.h) | `ark:net` | `1.0` | 12 |
| `ArkDiagnosticsAPI` | [`ark_diagnostics_api.h`](../sdk/c_api/ark_diagnostics_api.h) | `ark:diagnostics` | `1.1` | 9 |
| `ArkUpdaterAPI` | [`ark_updater_api.h`](../sdk/c_api/ark_updater_api.h) | `ark:updater` | `1.0` | 7 |

## Domain Event Catalog (`sdk/idl/*.yaml`)

| Event ID | Domain | Frequency | Thread | C++ Type | C ModBus Struct / Topic | Lua Hook |
|---|---|---|---|---|---|---|
| `pre_frame` | `core` | `frame_hot` | `main_gl` | `PreFrameEvent` | - | - |
| `post_frame` | `core` | `frame_hot` | `main_gl` | `PostFrameEvent` | - | - |
| `gl_ready` | `core` | `lifecycle` | `main_gl` | - | - | `ark.events.on_gl_ready` |
| `scene_pre_init` | `core` | `lifecycle` | `main_gl` | `ScenePreInitEvent` | - | - |
| `scene_init` | `core` | `lifecycle` | `main_gl` | `SceneInitEvent` | - | `ark.events.on_scene_init` |
| `scene_enter` | `core` | `lifecycle` | `main_gl` | `SceneEnterEvent` | - | `ark.events.on_scene_enter` |
| `post_scene_enter` | `core` | `lifecycle` | `main_gl` | `PostSceneEnterEvent` | - | - |
| `scene_exit_pre` | `core` | `lifecycle` | `main_gl` | `SceneExitPreEvent` | - | - |
| `scene_exit` | `core` | `lifecycle` | `main_gl` | `SceneExitEvent` | - | `ark.events.on_scene_exit` |
| `frame_tick` | `core` | `frame_hot` | `main_gl` | `FrameTickEvent` | - | `ark.events.on_frame` |
| `sandbox_changed` | `core` | `lifecycle` | `any` | `SandboxChangedEvent` | `ArkSandboxChangedEvent` (`ARK_EVENT_TOPIC_SANDBOX_CHANGED`) | - |
| `network_mode_changed` | `core` | `lifecycle` | `any` | `NetworkModeChangedEvent` | - | - |
| `mod_unloaded` | `core` | `lifecycle` | `main_gl` | `ModUnloadEvent` | `ArkModUnloadedEvent` (`ARK_EVENT_TOPIC_MOD_UNLOADED`) | - |
| `gameplay_active_enter` | `gameplay` | `lifecycle` | `main_gl` | - | `ArkGameplayActiveSceneEvent` (`ARK_GAMEPLAY_TOPIC_ACTIVE_ENTER`) | - |
| `gameplay_active_exit` | `gameplay` | `lifecycle` | `main_gl` | - | `ArkGameplayActiveSceneEvent` (`ARK_GAMEPLAY_TOPIC_ACTIVE_EXIT`) | - |
| `chart_ready` | `gameplay` | `lifecycle` | `main_gl` | `ChartReadyEvent` | `ArkGameplayChartReadyEvent` (`ARK_GAMEPLAY_TOPIC_CHART_READY`) | - |
| `gameplay_frame` | `gameplay` | `frame_hot` | `main_gl` | `GameplayFrameEvent` | `ArkGameplayFrameEvent` (`ARK_GAMEPLAY_TOPIC_FRAME`) | - |
| `note_judged` | `gameplay` | `high` | `main_gl` | `NoteJudgedBusEvent` | `ArkGameplayNoteJudgedEvent` (`ARK_GAMEPLAY_TOPIC_NOTE_JUDGED`) | `ark.events.on_note_judged` |
| `touch_sample` | `gameplay` | `frame_hot` | `main_gl` | `TouchSampleEvent` | `ArkGameplayTouchSampleEvent` (`ARK_GAMEPLAY_TOPIC_TOUCH_SAMPLE`) | - |
| `gameplay_exit` | `gameplay` | `lifecycle` | `main_gl` | `GameplayExitEvent` | `ArkGameplayExitEvent` (`ARK_GAMEPLAY_TOPIC_EXIT`) | - |
| `gameplay_settle` | `gameplay` | `lifecycle` | `main_gl` | `SettleGameplayEvent` | `ArkGameplaySettleEvent` (`ARK_GAMEPLAY_TOPIC_SETTLE`) | - |
| `anomaly_event` | `gameplay` | `high` | `main_gl` | - | - | `ark.anomaly.on_event` |
| `specialscene_action` | `gameplay` | `high` | `main_gl` | - | - | `ark.anomaly.on_specialscene_action` |

## Lua SDK Namespaces

| Namespace | Functions | Since | Description |
|---|---:|---|---|
| [`ark`](#ark) | 4 | `0.1` | Core ArkModLoader runtime info, logging, and constants |
| [`ark.aff`](#arkaff) | 2 | `0.1` | AFF chart parsing, mutation, and serialization |
| [`ark.anomaly`](#arkanomaly) | 5 | `0.1` | SpecialSceneModifier policies and timeline events |
| [`ark.audio`](#arkaudio) | 27 | `0.1` | FMOD BGM/SFX playback, rate control, and SFX resolvers |
| [`ark.catalog`](#arkcatalog) | 47 | `0.1` | Song/pack catalog lookup and hot registration |
| [`ark.chart_pipeline`](#arkchart_pipeline) | 13 | `0.5` | 4-stage native chart compilation pipeline hooks |
| [`ark.charts`](#arkcharts) | 1 | `0.1` | Custom chart registration and offline isolation |
| [`ark.diagnostics`](#arkdiagnostics) | 9 | `1.2` | First-party launch diagnostics, crash log export & resumable HTTPS report uploader |
| [`ark.dispatch`](#arkdispatch) | 2 | `2.1` | Synchronous JSON request and response between Mods |
| [`ark.events`](#arkevents) | 6 | `0.1` | Lifecycle, scene, note judgement, and per-frame event hooks |
| [`ark.fx`](#arkfx) | 11 | `0.1` | Frame-driven tween and visual effect presets |
| [`ark.game`](#arkgame) | 77 | `0.1` | Live GameScene state, telemetry, timeline seek/rewind, and 3D tracks |
| [`ark.gfx`](#arkgfx) | 21 | `0.5` | Dynamic GLSL shaders, screen FX, 3D quads, video, and presentation masks |
| [`ark.history`](#arkhistory) | 9 | `0.2` | Offline play history, best scores, and clear lamps |
| [`ark.hooks`](#arkhooks) | 10 | `0.2` | Observer, modifier, and exclusive replacement hook arbitration |
| [`ark.i18n`](#arki18n) | 11 | `0.6` | Gettext .mo localization and string lookup overrides |
| [`ark.input_pipeline`](#arkinput_pipeline) | 14 | `0.5` | Multi-touch gesture recognizers and dynamic hitboxes |
| [`ark.ipc`](#arkipc) | 18 | `0.2` | Capability-gated 127.0.0.1 loopback TCP/WebSocket IPC bridge |
| [`ark.json`](#arkjson) | 2 | `0.6` | Safe bounded JSON encoder and decoder |
| [`ark.live_art`](#arklive_art) | 15 | `0.6` | Dynamic Live-Art sprites, flipbooks, and Sprite3D backends |
| [`ark.manager`](#arkmanager) | 32 | `0.1` | Built-in Mod Manager control, single-mod reload, and diagnostics |
| [`ark.modes`](#arkmodes) | 33 | `0.6` | Custom courses and composable gameplay modifiers |
| [`ark.net`](#arknet) | 19 | `0.3` | Sandboxed HTTP client, streaming downloads, community server routing, and official/community server detection |
| [`ark.notes`](#arknotes) | 5 | `0.4` | Composable custom AFF keywords, note types, and render transforms |
| [`ark.object`](#arkobject) | 8 | `1.3` | Controlled managed/native object handle lifecycle (create, get/set field, construct, validate, atomic publish, release, inspect) |
| [`ark.parser`](#arkparser) | 24 | `1.3` | Universal parser takeover (observe/transform/extend/replace), Unified IR, extension fields, validators & diagnostics |
| [`ark.partners`](#arkpartners) | 19 | `0.6` | Custom partners, stat overrides, and polymorphic CharacterAbility hooks |
| [`ark.platform`](#arkplatform) | 30 | `0.5` | Capability-gated native dialogs, SAF file pickers, ZIP, and asset store |
| [`ark.play`](#arkplay) | 6 | `0.1` | Programmatic play launch, intro cutscene hooks, and result listeners |
| [`ark.profile`](#arkprofile) | 4 | `0.2` | Offline player profile display state |
| [`ark.reflect`](#arkreflect) | 5 | `2.2` | Whitelist-driven controlled engine reflection (ark.reflect). Read-only inspection requires engine_reflect; field writes, mutating calls, and virtual method hooks strictly require ARK_SANDBOX_OFFLINE + NOT SAVED + OnlineSyncIsolator isolation. |
| [`ark.registry`](#arkregistry) | 9 | `0.2` | Typed descriptor registry, HostProfile, and API metadata introspection |
| [`ark.replay`](#arkreplay) | 30 | `0.6` | Replay recording, playback, rewind, and ghost pace comparison |
| [`ark.results`](#arkresults) | 5 | `0.2` | Independent Results scene snapshot and return routing |
| [`ark.scenes`](#arkscenes) | 10 | `0.2` | Active scene stack inspection, custom scene types, and scene/cache lifecycle controls |
| [`ark.settings`](#arksettings) | 30 | `0.1` | Unified per-mod declarative & imperative configuration API (replaces legacy dual settings/mod_settings) |
| [`ark.song_select`](#arksong_select) | 23 | `0.1` | SongSelect view model, sorting, filtering, and presentation takeover |
| [`ark.storage`](#arkstorage) | 15 | `0.1` | Per-mod sandboxed persistent key-value storage |
| [`ark.story`](#arkstory) | 44 | `0.3` | Custom story routes, VN playback, and native VN asset hooks |
| [`ark.theme`](#arktheme) | 10 | `0.6` | Multi-mod UI theme tokens and asset overrides |
| [`ark.ui`](#arkui) | 92 | `0.1` | Managed Cocos2d-x nodes, overlays, buttons, modals, and vector drawing |
| [`ark.ui.csb`](#arkuicsb) | 4 | `0.6` | CSB load interception and declarative node patching |
| [`ark.ui.tree`](#arkuitree) | 26 | `0.6` | Universal Cocos2d-x scene graph inspection and widget surgery |
| [`ark.unlocks`](#arkunlocks) | 6 | `0.1` | Custom song unlock rules (never bypasses official DRM) |
| [`ark.updater`](#arkupdater) | 7 | `1.2` | First-party Ed25519-verified community updater (L1 hot-updates + L2 Android APK / iOS IPA repacking) |
| [`ark.vfs`](#arkvfs) | 15 | `0.1` | Virtual file system asset mounting and resolution |
| [`ark.wasm`](#arkwasm) | 1 | `2.5` | Call a metered export in this Mod's WebAssembly instance with an optional binary payload |
| [`ark.webview`](#arkwebview) | 12 | `1.2` | Sandboxed offline OS WebView surfaces for Mod popups, config UIs, and custom scenes |
| [`ark.world`](#arkworld) | 18 | `0.3` | Offline custom World Mode chapters, maps, step formulas, and rewards |

## Root Constants

| Constant | Type |
|---|---|
| `ark.JUDGE_MAX_PURE` | `integer` |
| `ark.JUDGE_PURE` | `integer` |
| `ark.JUDGE_FAR` | `integer` |
| `ark.JUDGE_LOST` | `integer` |
| `ark.EARLY_LATE_NONE` | `integer` |
| `ark.EARLY_LATE_EARLY` | `integer` |
| `ark.EARLY_LATE_LATE` | `integer` |
| `ark.CAP_LOCAL_IPC` | `integer` |
| `ark.CAP_AUDIO_CONTROL` | `integer` |
| `ark.CAP_SONG_SELECT` | `integer` |
| `ark.CAP_NET_ROUTE` | `integer` |
| `ark.CAP_NATIVE_HOOK` | `integer` |
| `ark.CAP_PLATFORM_UI` | `integer` |
| `ark.CAP_FILE_IMPORT` | `integer` |
| `ark.CAP_TIMELINE_CONTROL` | `integer` |
| `ark.CAP_COMMUNITY_SERVER` | `integer` |
| `ark.CAP_ENGINE_REFLECT` | `integer` |

## `ark`

Core ArkModLoader runtime info, logging, and constants *(since `0.1`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.log` | `stable` | `standard` | - | `any` | `0.1` | `ArkHostAPI.log` | `(level_or_msg: string, msg?: string)` — Write a message to the ArkModLoader log |
| `ark.get_sandbox_mode` | `stable` | `standard` | - | `any` | `0.1` | `ArkHostAPI.get_sandbox_mode` | `() -> 'standard' \| 'offline'` — Query active sandbox mode |
| `ark.get_build_id` | `stable` | `standard` | - | `any` | `0.1` | - | `() -> string` — Query detected target game ELF Build-ID |
| `ark.get_version` | `stable` | `standard` | - | `any` | `0.1` | - | `() -> string` — Query ArkModLoader runtime version |

## `ark.aff`

AFF chart parsing, mutation, and serialization *(since `0.1`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.aff.parse` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(text: string) -> table` — Parse AFF with warnings, source_line and inclusive one-based byte ranges source_start..source_end for headers, group declarations and events, raw arc arctype and editable headers. Keep source_headers and source_arctype intact for round trips. |
| `ark.aff.serialize` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(doc: table) -> string` — Serialize normalized AFF. Edited arctype takes precedence over is_skyline. Editing headers updates the last occurrence, removing a key removes all its occurrences. |

## `ark.anomaly`

SpecialSceneModifier policies and timeline events *(since `0.1`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.anomaly.set_policy` | `stable` | `offline` | `ARK_CAP_ANOMALY_VISUAL` | `main_gl` | `0.1` | - |  |
| `ark.anomaly.on_event` | `stable` | `offline` | `ARK_CAP_ANOMALY_VISUAL` | `main_gl` | `0.1` | - |  |
| `ark.anomaly.load_specialscene_json` | `stable` | `offline` | `ARK_CAP_ANOMALY_VISUAL` | `main_gl` | `0.1` | - |  |
| `ark.anomaly.unregister_specialscene` | `stable` | `offline` | `ARK_CAP_ANOMALY_VISUAL` | `main_gl` | `0.1` | - |  |
| `ark.anomaly.on_specialscene_action` | `stable` | `offline` | `ARK_CAP_ANOMALY_VISUAL` | `main_gl` | `0.1` | - |  |

## `ark.audio`

FMOD BGM/SFX playback, rate control, and SFX resolvers *(since `0.1`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.audio.is_ready` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.audio.play_sfx` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | `ArkGameplayAPI.play_sfx` |  |
| `ark.audio.play_sfx_file` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.audio.stop_sfx_file` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.audio.preload_sfx_file` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.audio.set_sfx_volume` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.audio.load_bgm` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.audio.play_bgm` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.audio.unload_bgm` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.audio.set_bgm_volume` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.audio.set_bgm_paused` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.audio.get_bgm_position` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.audio.set_bgm_position` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.audio.set_rate` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.audio.get_length_ms` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.audio.get_song_length_ms` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.audio.add_sfx_resolver` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.audio.remove_sfx_resolver` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.audio.has_sfx_hook` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.audio.set_pitch_preserve` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `1.1` | - | `(enabled: boolean) -> boolean` — Enable or disable FMOD PitchShift DSP pitch preservation (auto-cascades dual DSP below 0.5x and above 2.0x up to 2.50x) |
| `ark.audio.is_pitch_preserve` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `1.1` | - | `() -> boolean` — Return whether pitch preservation is currently enabled |
| `ark.audio.get_rate_status` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `2.3` | - | `() -> table` — Return requested and applied timeline rates, source_override, source_rate (source ms per media ms), PitchShift stages and fallback diagnostics |
| `ark.audio.extract_waveform` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `1.1` | - | `(source: table, opts?: table, callback: fun(res: table)) -> integer?, string?` — Asynchronously extract normalized peak/RMS audio waveform envelope on a background worker with LRU caching |
| `ark.audio.set_bgm_source_override` | `experimental` | `offline` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `1.1` | `ArkRuntimeServicesAPI.audio_set_bgm_source_override` | `(song_id: string, difficulty: integer, rate: number, host_audio_path?: string) -> boolean` — Register or clear a pre-rendered local BGM asset on the original source timeline for a song, difficulty, and playback rate |
| `ark.audio.acquire_bgm_control` | `stable` | `standard` | - | `main_gl` | `3.2` | - | `() -> boolean` — Acquire exclusive BGM control, suppressing native menu/song-select BGM overlaps until released |
| `ark.audio.release_bgm_control` | `stable` | `standard` | - | `main_gl` | `3.2` | - | `() -> boolean` — Release exclusive BGM control held by the calling mod |
| `ark.audio.stop_all_bgm` | `stable` | `standard` | - | `main_gl` | `3.2` | - | `() -> boolean` — Pause and mute all native FMOD BGM slots cleanly without invalidating AudioManager handles |

## `ark.catalog`

Song/pack catalog lookup and hot registration *(since `0.1`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.catalog.reload` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.catalog.list_packs` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.catalog.get_pack` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.catalog.list_songs` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.catalog.get_song` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.catalog.get_chart_path` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.catalog.get_jacket_path` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.catalog.get_audio_path` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.catalog.read_record_json` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(kind: string, id: string) -> string?` — Read a complete normalized song or pack JSON object, including extension fields. Live registrations take precedence over the indexed catalog. |
| `ark.catalog.read_aff` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.catalog.resolve_bg_path` | `stable` | `standard` | - | `main_gl` | `2.2` | - | `(song_id: string, difficulty?: integer, opts?: table) -> string?` — Resolve final canonical background VFS path honoring difficulty bg, bg_daynight, bg_inverse, and song bg |
| `ark.catalog.define_custom_category` | `stable` | `standard` | - | `main_gl` | `2.2` | - | `(category_id: string, spec: table) -> boolean, string?` — Define or update a custom category metadata record for custom packs |
| `ark.catalog.remove_custom_category` | `stable` | `standard` | - | `main_gl` | `2.2` | - | `(category_id: string) -> boolean` — Remove a custom category owned by this mod |
| `ark.catalog.list_custom_categories` | `stable` | `standard` | - | `main_gl` | `2.2` | - | `() -> table[]` — List all defined custom categories sorted by order and id |
| `ark.catalog.set_custom_score_policy` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.catalog.get_custom_score_policy` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.catalog.purge_custom_scores` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.catalog.hot_register_pack` | `stable` | `standard` | - | `main_gl` | `0.1` | `ArkLiveCatalogAPI.hot_register_pack` |  |
| `ark.catalog.hot_unregister_pack` | `stable` | `standard` | - | `main_gl` | `2.2` | `ArkLiveCatalogAPI.hot_unregister_pack` | `(pack_id: string, opts?: table) -> boolean, string?` — Hot-unregister a mod-owned custom pack (optionally cascading its custom songs) |
| `ark.catalog.hot_update_pack` | `stable` | `standard` | - | `main_gl` | `2.2` | `ArkLiveCatalogAPI.hot_update_pack` | `(pack_id: string, patch: table) -> boolean, string?` — Hot-update a mod-owned custom pack's JSON metadata, cover, custom category, or ordering |
| `ark.catalog.move_custom_song` | `stable` | `standard` | - | `main_gl` | `2.2` | `ArkLiveCatalogAPI.move_custom_song` | `(song_id: string, target_pack_id: string) -> boolean, string?` — Move a mod-owned custom song between custom packs (refuses official songs and packs) |
| `ark.catalog.set_pack_cover` | `stable` | `standard` | - | `main_gl` | `2.2` | `ArkLiveCatalogAPI.set_pack_cover` | `(pack_id: string, host_image_path: string) -> boolean, string?` — Attach or replace a custom pack's cover image via scoped VFS routing |
| `ark.catalog.set_pack_hidden` | `stable` | `standard` | - | `main_gl` | `3.1` | - | `(pack_id: string, hidden: boolean) -> boolean, string?` — Hide or restore a pack in the live native pack list without mutating packs_by_id or official unlocks; automatically restored when the calling mod unloads |
| `ark.catalog.is_pack_hidden` | `stable` | `standard` | - | `main_gl` | `3.1` | - | `(pack_id: string) -> boolean` — Return true if the given pack_id is currently hidden from the live native pack list by any active mod |
| `ark.catalog.list_hidden_packs` | `stable` | `standard` | - | `main_gl` | `3.1` | - | `() -> string[]` — Return sorted pack IDs currently hidden from the live native pack list |
| `ark.catalog.hot_register_song` | `stable` | `standard` | - | `main_gl` | `0.1` | `ArkLiveCatalogAPI.hot_register_song` |  |
| `ark.catalog.hot_update_song` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(song_id: string, patch: table) -> boolean, string?` — Atomically update a hot-registered custom song's JSON metadata, pack assignment, or mounted assets in place, preserving prior state on failure. |
| `ark.catalog.get_revision` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `() -> integer` — Return the current monotonic catalog revision for optimistic concurrency checks. |
| `ark.catalog.invalidate` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(opts?: table) -> table` — Invalidate catalog metadata, cover texture caches, mounted assets, and song-select pointer/list caches by dependency scope. |
| `ark.catalog.validate_changes` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(request: table) -> table` — Dry-run validate a batch of catalog insert/update/patch/remove operations, reporting duplicate IDs, difficulty errors, pack_parent cycles, dangling refs, media checks, and JSON pointer paths without mutating state. |
| `ark.catalog.apply_changes` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(request: table) -> table` — Atomically validate and commit multi-record custom song/pack changes with optimistic revision conflict detection, automatic rollback on failure, and undo journal recording. |
| `ark.catalog.undo_changes` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(opts?: integer\|table) -> table` — Undo the caller's most recent committed catalog transaction (or a specific committed revision), restoring prior records and VFS mounts atomically. |
| `ark.catalog.hot_register_songs` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.catalog.hot_unregister_song` | `stable` | `standard` | - | `main_gl` | `0.1` | `ArkLiveCatalogAPI.hot_unregister_song` |  |
| `ark.catalog.hot_unregister_songs` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.catalog.refresh_song_list` | `stable` | `standard` | - | `main_gl` | `0.1` | `ArkLiveCatalogAPI.refresh_song_list` |  |
| `ark.catalog.check_official_collisions` | `experimental` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.catalog.on_custom_favorite` | `experimental` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.catalog.unregister_custom_favorite` | `experimental` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.catalog.on_custom_cell_update` | `experimental` | `standard` | - | `main_gl` | `0.1` | `ArkLiveCatalogAPI.on_custom_cell_update` |  |
| `ark.catalog.unregister_custom_cell_update` | `experimental` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.catalog.on_collision_notice` | `experimental` | `standard` | - | `main_gl` | `0.1` | `ArkLiveCatalogAPI.on_collision_notice` |  |
| `ark.catalog.unregister_collision_notice` | `experimental` | `standard` | - | `main_gl` | `0.1` | `ArkLiveCatalogAPI.unregister_collision_notice` |  |
| `ark.catalog.live_status` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.catalog.set_pack_order` | `stable` | `standard` | - | `main_gl` | `3.2` | - | `(pack_ids: string[]) -> boolean, string?` — Reorder the live native Arcaea pack list to match a custom pack ID sequence |
| `ark.catalog.get_pack_order` | `stable` | `standard` | - | `main_gl` | `3.2` | - | `() -> string[]` — Return the currently active custom pack ID order override |
| `ark.catalog.get_difficulty_unlocks` | `stable` | `standard` | - | `main_gl` | `3.2` | - | `(song_id: string) -> table` — Query live native per-difficulty unlock state (0..4) for a song via SongDifficulty::isUnlocked |

## `ark.chart_pipeline`

4-stage native chart compilation pipeline hooks *(since `0.5`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.chart_pipeline.is_ready` | `stable` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | `ArkChartPipelineAPI.is_ready` |  |
| `ark.chart_pipeline.status` | `stable` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | - | `() -> table` — Inspect installed stages, aff_parse_hooked, ast_parse_hooked, arc_mesh_hooked, arc_material_hooked and scene_control/camera_control/authored_arctap gate availability independently of requested rules. |
| `ark.chart_pipeline.set_extended_ast_mode` | `experimental` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | `ArkChartPipelineAPI.set_extended_ast_mode` |  |
| `ark.chart_pipeline.set_authored_arctap_spans` | `experimental` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | - |  |
| `ark.chart_pipeline.set_extended_chart_rules` | `stable` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | - |  |
| `ark.chart_pipeline.get_extended_chart_rules` | `stable` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | - |  |
| `ark.chart_pipeline.register_directive` | `experimental` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | `ArkChartPipelineAPI.register_directive` |  |
| `ark.chart_pipeline.on_timinggroup_attrs` | `experimental` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | - |  |
| `ark.chart_pipeline.on_chart_build` | `experimental` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | - |  |
| `ark.chart_pipeline.on_aff_preprocess` | `experimental` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | - | `(fn: function, priority?: integer) -> integer` — Register fn(text, context) returning replacement text or nil. Context has origin and pass_id. song_id, difficulty, scene_generation, revision and parse_mode are present only when known. |
| `ark.chart_pipeline.sky_ranges` | `experimental` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | - |  |
| `ark.chart_pipeline.parse_timinggroup_attrs` | `experimental` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | - |  |
| `ark.chart_pipeline.unregister` | `experimental` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | - |  |

## `ark.charts`

Custom chart registration and offline isolation *(since `0.1`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.charts.register` | `stable` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.1` | - |  |

## `ark.diagnostics`

First-party launch diagnostics, crash log export & resumable HTTPS report uploader *(since `1.2`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.diagnostics.status` | `stable` | `standard` | - | `any` | `1.2` | `ArkDiagnosticsAPI.get_status` | `ark.diagnostics.status() -> table` — Returns current diagnostics session, crash detection, pending queue count, and upload state. |
| `ark.diagnostics.record` | `stable` | `standard` | - | `any` | `1.2` | `ArkDiagnosticsAPI.record_section` | `ark.diagnostics.record(section: string, text: string) -> boolean, string?` — Appends or writes a diagnostic section log into the active launch session. |
| `ark.diagnostics.export_logs` | `stable` | `standard` | `ARK_CAP_PLATFORM_UI` | `any` | `1.2` | `ArkDiagnosticsAPI.export_logs_to_dir` | `ark.diagnostics.export_logs(dest_dir?: string) -> boolean, string, string` — Exports previous and current launch logs atomically to dest_dir (or configured/default directory) and copies/notifies the exported file. |
| `ark.diagnostics.configure` | `stable` | `standard` | `ARK_CAP_NET_ROUTE` | `any` | `1.2` | `ArkDiagnosticsAPI.configure_uploader` | `ark.diagnostics.configure(server_url: string, upload_token?: string, auto_upload?: boolean) -> boolean, string?` — Configures HTTPS crash report receiver URL, Bearer upload token, and auto-upload flag. |
| `ark.diagnostics.upload_now` | `stable` | `standard` | `ARK_CAP_NET_ROUTE` | `any` | `1.2` | `ArkDiagnosticsAPI.trigger_upload_now` | `ark.diagnostics.upload_now() -> boolean, string?` — Triggers an immediate upload attempt for pending crash reports. |
| `ark.diagnostics.queue_report` | `stable` | `standard` | - | `any` | `1.2` | `ArkDiagnosticsAPI.queue_crash_report` | `ark.diagnostics.queue_report(reason?: string) -> string\|nil, string?` — Snapshots current and previous launch sessions into the pending crash report queue. |
| `ark.diagnostics.set_export_dir` | `stable` | `standard` | `ARK_CAP_PLATFORM_UI` | `any` | `1.3` | `ArkDiagnosticsAPI.set_export_dir` | `ark.diagnostics.set_export_dir(dest_dir: string) -> boolean, string?` — Configures a persistent custom directory for diagnostic log exports (empty string resets to OS directory picker/default). |
| `ark.diagnostics.get_export_dir` | `stable` | `standard` | - | `any` | `1.3` | `ArkDiagnosticsAPI.get_export_dir` | `ark.diagnostics.get_export_dir() -> string` — Returns the configured custom diagnostic log export directory (empty string if using OS directory picker/default). |
| `ark.diagnostics.export_logs_to_picked_dir` | `stable` | `standard` | `ARK_CAP_PLATFORM_UI` | `any` | `1.3` | - | `ark.diagnostics.export_logs_to_picked_dir() -> boolean, string` — Snapshots logs and opens the OS directory picker (Android SAF / iOS Files) so the user can choose an accessible export folder. |

## `ark.dispatch`

Synchronous JSON request and response between Mods *(since `2.1`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.dispatch.register` | `stable` | `standard` | - | `main_gl` | `2.1` | `ArkDispatchAPI.register_handler` | `(channel: string, handler: function, opts?: table) -> boolean` |
| `ark.dispatch.call` | `stable` | `standard` | - | `main_gl` | `2.1` | `ArkDispatchAPI.call` | `(channel: string, payload: any, opts?: table) -> any, string?` |

## `ark.events`

Lifecycle, scene, note judgement, and per-frame event hooks *(since `0.1`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.events.on_note_judged` | `stable` | `standard` | - | `main_gl` | `0.1` | `ArkGameplayAPI.subscribe_note_judged` |  |
| `ark.events.on_gl_ready` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.events.on_scene_init` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.events.on_scene_enter` | `stable` | `standard` | - | `main_gl` | `0.1` | `ArkHostLifecycleAPI.subscribe_scene_enter` |  |
| `ark.events.on_scene_exit` | `stable` | `standard` | - | `main_gl` | `0.1` | `ArkHostLifecycleAPI.subscribe_scene_exit` |  |
| `ark.events.on_frame` | `stable` | `standard` | - | `main_gl` | `0.1` | `ArkHostLifecycleAPI.subscribe_frame_tick` |  |

## `ark.fx`

Frame-driven tween and visual effect presets *(since `0.1`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.fx.fade` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.fx.move` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.fx.scale` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.fx.rotate` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.fx.shake` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.fx.flash` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.fx.pulse` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.fx.bar_to` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.fx.shader_float` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.fx.cancel` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.fx.cancel_node` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |

## `ark.game`

Live GameScene state, telemetry, timeline seek/rewind, and 3D tracks *(since `0.1`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.game.is_active` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.get_time_ms` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.get_hp` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.get_state` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | `ArkGameplayAPI.get_gameplay_snapshot` |  |
| `ark.game.set_hp` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.add_hp` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.end_game` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.set_not_saved` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.get_not_saved_state` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.get_ui_layer` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.get_hp_bar` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.get_track_layer` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.get_track_camera_mask` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.register_track_lane` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | `ArkGeometryAPI.register_track_lane` |  |
| `ark.game.unregister_track_lane` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | `ArkGeometryAPI.unregister_track_lane` |  |
| `ark.game.set_track_lane_mesh` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | `ArkGeometryAPI.set_track_lane_mesh` |  |
| `ark.game.register_mesh_3d` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.set_mesh_3d` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.unregister_mesh_3d` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.pick_track_lane` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | `ArkGeometryAPI.pick_track_lane` |  |
| `ark.game.get_track_lane_quad` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | `ArkGeometryAPI.get_track_lane_quad` |  |
| `ark.game.read_track_touches` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | `ArkGeometryAPI.read_track_touches` |  |
| `ark.game.project_world_to_screen` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | `ArkGeometryAPI.project_world_to_screen` |  |
| `ark.game.get_active_notes` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.get_scene` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.draw_hitboxes` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.seek` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | `ArkGameplayAPI.seek_to_ms` |  |
| `ark.game.set_time_frozen` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.is_time_frozen` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.set_finish_suppressed` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.is_finish_suppressed` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.set_blank_sandbox` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.is_blank_sandbox` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.exit_sandbox` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.spawn_sandbox` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.has_pending_sandbox` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.set_side` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.set_background` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.set_metadata` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.get_chart_revision` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.get_chart_aff` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.get_chart_doc` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.apply_chart_aff` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | `ArkGameplayAPI.apply_chart_aff` |  |
| `ark.game.edit_chart` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.add_note` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.update_note` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.remove_note` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.get_scroll_speed` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.get_track_depth_at` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.set_scroll_speed` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.set_bpm_base` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.has_hot_rebuild` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.timeline_ready` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.get_telemetry` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.set_clock_rate` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.get_clock_rate` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.set_preserve_scroll_speed` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.get_preserve_scroll_speed` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.get_chart_time_ms` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.set_note_hide_before_ms` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.seek_to` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.restart_at` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.is_relaunching` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - |  |
| `ark.game.prepare_segment` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `1.1` | `ArkGameplayAPI.prepare_segment` | `(start_ms: integer, opts?: table) -> boolean` — Prepare a practice segment with real-time wall-clock lead-in, 6K enwiden freeze, in-place pre-A suppression, and optional strict_end_ms B cutoff |
| `ark.game.set_timing_policy` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `1.1` | `ArkGameplayAPI.set_timing_policy` | `(opts: table) -> boolean` — Patch clock policy: sample_interval_ms (-1 auto, 0 every tick), deadband_ms, max_step_ms, hard_sync_ms, reject_drift_ms (0 disabled), sample_at_unity (read-only at 1x), scale_device_offset and smooth_audio_sync. |
| `ark.game.set_no_fail` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `2.2` | `ArkGameplayAPI.set_no_fail` | `(enabled: boolean) -> boolean` — Override the active offline game's native No-Fail flag or restore its original value |
| `ark.game.is_no_fail` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `2.2` | `ArkGameplayAPI.is_no_fail` | `() -> boolean` — Read the active offline game's native No-Fail flag |
| `ark.game.quit_to_song_select` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `2.2` | `ArkGameplayAPI.quit_to_song_select` | `() -> boolean` — Exit an active offline game through the native quit route and latch NOT SAVED |
| `ark.game.set_judgement_suppressed` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `2.2` | `ArkGameplayAPI.set_judgement_suppressed` | `(enabled: boolean, opts?: table) -> boolean` — Independently suppress judgement settlement, visual feedback, and hit sounds in an offline session |
| `ark.game.get_clock_sample` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `1.3` | - | `() -> table?` — Read the last cached audio clock observation without polling. Reports sequence, monotonic_ms, chart_ms, audio_ms, audio_origin_ms, drift_ms, correction_ms and rejected. Nil until sampled or after reset. |
| `ark.game.get_timing_policy` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `1.1` | - | `() -> table` — Query the active GameplayTimingService offset scaling and smooth audio sync policy |
| `ark.game.set_note_hide_after_ms` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `2.3` | - | `(cutoff_ms?: integer) -> boolean` — Set or clear optional strict B upper-bound cutoff so notes and judgements strictly after B are suppressed |
| `ark.game.get_note_hide_after_ms` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `2.3` | - | `() -> integer` — Return the active strict B upper-bound cutoff timestamp in milliseconds (INT32_MAX when disabled) |
| `ark.game.get_scene_generation` | `stable` | `standard` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `2.3` | - | `() -> integer` — Return the monotonic GameScene generation counter incremented on each scene attach |
| `ark.game.get_eligibility` | `stable` | `standard` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `2.3` | `ArkGameplayAPI.get_eligibility` | `() -> table` — Return a read-only GameplayEligibilitySnapshot classifying current session mode and practice or preview eligibility |
| `ark.game.preview_seek` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `2.3` | `ArkGameplayAPI.execute_preview_transaction` | `(req: table\|integer) -> table` — Execute a confirmable paused preview seek transaction with stale-ID rejection, atomic rollback, and irreversible NOT SAVED latch |
| `ark.game.cancel_preview` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `2.3` | `ArkGameplayAPI.cancel_preview` | `(restore_ms?: integer) -> table` — Cancel an active preview session, restoring timeline to the original anchor while keeping BGM paused and NOT SAVED latched |

## `ark.gfx`

Dynamic GLSL shaders, screen FX, 3D quads, video, and presentation masks *(since `0.5`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.gfx.is_ready` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | `ArkGraphicsMediaAPI.is_ready` |  |
| `ark.gfx.status` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | - |  |
| `ark.gfx.compile_shader` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | - |  |
| `ark.gfx.compile_shader_file` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | - |  |
| `ark.gfx.apply_node_shader` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | - |  |
| `ark.gfx.apply_screen_shader` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | `ArkGraphicsMediaAPI.apply_screen_shader` |  |
| `ark.gfx.clear_screen_shader` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | `ArkGraphicsMediaAPI.clear_screen_shader` |  |
| `ark.gfx.set_shader_float` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | - |  |
| `ark.gfx.set_shader_vec2` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | - |  |
| `ark.gfx.set_shader_vec4` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | - |  |
| `ark.gfx.set_shader_texture` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | - |  |
| `ark.gfx.set_sprite_quad_3d` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | - |  |
| `ark.gfx.get_sprite_quad_3d` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | - |  |
| `ark.gfx.play_video` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | `ArkGraphicsMediaAPI.play_video` |  |
| `ark.gfx.set_hud_visible` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | - |  |
| `ark.gfx.set_health_visible` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | - |  |
| `ark.gfx.set_track_visible` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | - |  |
| `ark.gfx.set_track_display` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | `ArkGraphicsMediaAPI.set_track_display` |  |
| `ark.gfx.set_jacket_visible` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | - |  |
| `ark.gfx.mask_song_info` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | `ArkGraphicsMediaAPI.mask_song_info` |  |
| `ark.gfx.set_ui_group_opacity` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | `ArkGraphicsMediaAPI.set_ui_group_opacity` |  |

## `ark.history`

Offline play history, best scores, and clear lamps *(since `0.2`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.history.get_best` | `stable` | `standard` | - | `main_gl` | `0.2` | - |  |
| `ark.history.list_bests` | `stable` | `standard` | - | `main_gl` | `0.2` | - |  |
| `ark.history.recent_runs` | `stable` | `standard` | - | `main_gl` | `0.2` | - |  |
| `ark.history.last_run` | `stable` | `standard` | - | `main_gl` | `0.2` | - |  |
| `ark.history.record_run` | `stable` | `standard` | - | `main_gl` | `0.2` | - |  |
| `ark.history.clear_chart` | `stable` | `standard` | - | `main_gl` | `0.2` | - |  |
| `ark.history.compute_grade` | `stable` | `standard` | - | `main_gl` | `0.2` | - |  |
| `ark.history.compute_clear_lamp` | `stable` | `standard` | - | `main_gl` | `0.2` | - |  |
| `ark.history.list_native_bests` | `stable` | `standard` | - | `main_gl` | `3.2` | - | `() -> table[]` — Read native Arcaea local best scores and clear types from ScoreManager SQLite storage |

## `ark.hooks`

Observer, modifier, and exclusive replacement hook arbitration *(since `0.2`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.hooks.list_points` | `stable` | `standard` | - | `main_gl` | `0.2` | - |  |
| `ark.hooks.describe` | `stable` | `standard` | - | `main_gl` | `0.2` | - |  |
| `ark.hooks.active_claim` | `stable` | `standard` | - | `main_gl` | `0.2` | - |  |
| `ark.hooks.observe` | `stable` | `standard` | - | `main_gl` | `0.2` | - |  |
| `ark.hooks.modify` | `stable` | `standard` | - | `main_gl` | `0.2` | - |  |
| `ark.hooks.claim_replace` | `stable` | `standard` | - | `main_gl` | `0.2` | - |  |
| `ark.hooks.release` | `stable` | `standard` | - | `main_gl` | `0.2` | - |  |
| `ark.hooks.dispatch_observers` | `stable` | `standard` | - | `main_gl` | `0.2` | - |  |
| `ark.hooks.run_modifiers` | `stable` | `standard` | - | `main_gl` | `0.2` | - |  |
| `ark.hooks.invoke_replacement` | `stable` | `standard` | - | `main_gl` | `0.2` | - |  |

## `ark.i18n`

Gettext .mo localization and string lookup overrides *(since `0.6`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.i18n.is_ready` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkI18nThemeAPI.is_ready` |  |
| `ark.i18n.status` | `stable` | `standard` | - | `main_gl` | `0.6` | - |  |
| `ark.i18n.set_locale` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkI18nThemeAPI.set_locale` |  |
| `ark.i18n.get_locale` | `stable` | `standard` | - | `main_gl` | `0.6` | - |  |
| `ark.i18n.set` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkI18nThemeAPI.set_translation` |  |
| `ark.i18n.load_table` | `stable` | `standard` | - | `main_gl` | `0.6` | - |  |
| `ark.i18n.load_mo` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkI18nThemeAPI.load_mo_bytes` |  |
| `ark.i18n.remove` | `stable` | `standard` | - | `main_gl` | `0.6` | - |  |
| `ark.i18n.clear` | `stable` | `standard` | - | `main_gl` | `0.6` | - |  |
| `ark.i18n.lookup` | `stable` | `standard` | - | `main_gl` | `0.6` | - |  |
| `ark.i18n.recent_keys` | `stable` | `standard` | - | `main_gl` | `0.6` | - |  |

## `ark.input_pipeline`

Multi-touch gesture recognizers and dynamic hitboxes *(since `0.5`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.input_pipeline.is_ready` | `stable` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | `ArkInputPipelineAPI.is_ready` |  |
| `ark.input_pipeline.status` | `stable` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | - |  |
| `ark.input_pipeline.register_gesture_rule` | `experimental` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | `ArkInputPipelineAPI.register_gesture_rule` |  |
| `ark.input_pipeline.register_dynamic_area` | `experimental` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | `ArkInputPipelineAPI.register_dynamic_area` |  |
| `ark.input_pipeline.set_arctap_horizontal_span` | `experimental` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | `ArkInputPipelineAPI.set_arctap_horizontal_span` |  |
| `ark.input_pipeline.on_touch_move` | `experimental` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | - |  |
| `ark.input_pipeline.get_active_fingers` | `experimental` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | - |  |
| `ark.input_pipeline.on_continuous_tick` | `experimental` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | - |  |
| `ark.input_pipeline.set_autoplay` | `stable` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | `ArkInputPipelineAPI.set_autoplay` |  |
| `ark.input_pipeline.set_timing_windows` | `stable` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | - |  |
| `ark.input_pipeline.clear_timing_windows` | `stable` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | - |  |
| `ark.input_pipeline.unregister` | `stable` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | - |  |
| `ark.input_pipeline.set_game_input_blocked` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.1` | `ArkInputPipelineAPI.set_game_input_blocked` | `(blocked: boolean, opts?: table) -> boolean` — Block or unblock underlying game touch, back key, and keyboard input (scoped per mod_id) |
| `ark.input_pipeline.is_game_input_blocked` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.1` | - | `() -> boolean` — Return whether any mod is currently blocking underlying game input |

## `ark.ipc`

Capability-gated 127.0.0.1 loopback TCP/WebSocket IPC bridge *(since `0.2`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.ipc.start_server` | `experimental` | `privileged` | `ARK_CAP_LOCAL_IPC` | `main_gl` | `0.2` | - |  |
| `ark.ipc.stop_server` | `experimental` | `privileged` | `ARK_CAP_LOCAL_IPC` | `main_gl` | `0.2` | - |  |
| `ark.ipc.is_running` | `experimental` | `privileged` | `ARK_CAP_LOCAL_IPC` | `main_gl` | `0.2` | - |  |
| `ark.ipc.port` | `experimental` | `privileged` | `ARK_CAP_LOCAL_IPC` | `main_gl` | `0.2` | - |  |
| `ark.ipc.client_count` | `experimental` | `privileged` | `ARK_CAP_LOCAL_IPC` | `main_gl` | `0.2` | - |  |
| `ark.ipc.send` | `experimental` | `privileged` | `ARK_CAP_LOCAL_IPC` | `main_gl` | `0.2` | - |  |
| `ark.ipc.broadcast` | `experimental` | `privileged` | `ARK_CAP_LOCAL_IPC` | `main_gl` | `0.2` | - |  |
| `ark.ipc.on_message` | `experimental` | `privileged` | `ARK_CAP_LOCAL_IPC` | `main_gl` | `0.2` | - |  |
| `ark.ipc.on_client` | `experimental` | `privileged` | `ARK_CAP_LOCAL_IPC` | `main_gl` | `0.2` | - |  |
| `ark.ipc.off` | `experimental` | `privileged` | `ARK_CAP_LOCAL_IPC` | `main_gl` | `0.2` | - |  |
| `ark.ipc.protocol_version` | `experimental` | `privileged` | `ARK_CAP_LOCAL_IPC` | `any` | `1.0` | - | `() -> string` — Return active IPC JSON-RPC 2.0 protocol version ('1.0') |
| `ark.ipc.register_rpc` | `experimental` | `privileged` | `ARK_CAP_LOCAL_IPC` | `main_gl` | `1.0` | - | `(method: string, handler: function) -> boolean, string?` — Register a mod-scoped custom JSON-RPC 2.0 method handler on the loopback IPC router |
| `ark.ipc.unregister_rpc` | `experimental` | `privileged` | `ARK_CAP_LOCAL_IPC` | `main_gl` | `1.0` | - | `(method: string) -> boolean` — Unregister a previously registered custom JSON-RPC 2.0 method owned by the calling mod |
| `ark.ipc.notify` | `experimental` | `privileged` | `ARK_CAP_LOCAL_IPC` | `main_gl` | `1.0` | - | `(method: string, params?: any, client_id?: integer) -> integer` — Send a JSON-RPC 2.0 notification to a specific client or broadcast to all connected clients |
| `ark.ipc.pairing_info` | `experimental` | `privileged` | - | `main_gl` | `1.1` | - | `() -> table?, string?` — Return active IPC session pairing token, file path, developer mode, and authorized mod scopes (restricted to ark.mod_manager or server owner) |
| `ark.ipc.rotate_token` | `experimental` | `privileged` | - | `main_gl` | `1.1` | - | `() -> string?, string?` — Rotate the random IPC session pairing token and revoke all existing paired sessions (restricted to ark.mod_manager or server owner) |
| `ark.ipc.set_developer_mode` | `experimental` | `privileged` | - | `main_gl` | `1.1` | - | `(enabled: boolean) -> boolean, string?` — Explicitly enable or disable IPC developer mode gating ark.eval and dap.* (restricted to ark.mod_manager or server owner) |
| `ark.ipc.set_dev_mod_scope` | `experimental` | `privileged` | - | `main_gl` | `1.1` | - | `(mod_ids: string[] \| string) -> boolean, string?` — Configure mod IDs authorized for IPC REPL/DAP debugging (server owner limited to self+ark.repl; ark.mod_manager may authorize user mods) |

## `ark.json`

Safe bounded JSON encoder and decoder *(since `0.6`)*

**Fields**:

- `ark.json.null` (`lightuserdata`): Sentinel userdata representing JSON `null`
- `ark.json.array` (`table`): Metatable tag forcing empty tables to encode as JSON `[]`

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.json.decode` | `stable` | `standard` | - | `any` | `0.6` | - | `(json_text: string) -> any, string?` — Parse a JSON string (up to 2 MiB) into Lua values |
| `ark.json.encode` | `stable` | `standard` | - | `any` | `0.6` | - | `(value: any) -> string?, string?` — Serialize a JSON-compatible Lua value to a JSON string |

## `ark.live_art`

Dynamic Live-Art sprites, flipbooks, and Sprite3D backends *(since `0.6`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.live_art.is_ready` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | `ArkLiveArtAPI.is_ready` |  |
| `ark.live_art.status` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.live_art.spawn` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.live_art.destroy` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.live_art.get_root` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.live_art.set_expression` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.live_art.trigger_motion` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.live_art.set_paused` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.live_art.set_speed` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.live_art.set_transform` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.live_art.bind_background_character` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.live_art.unbind_background_character` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.live_art.get_tilt` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | `ArkLiveArtAPI.get_tilt` |  |
| `ark.live_art.set_synthetic_tilt` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | `ArkLiveArtAPI.set_synthetic_tilt` |  |
| `ark.live_art.list_backends` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |

## `ark.manager`

Built-in Mod Manager control, single-mod reload, and diagnostics *(since `0.1`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.manager.list_mods` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.manager.set_enabled` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.manager.reload_all` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.manager.reload_mod` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.manager.vm_memory_bytes` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.manager.import_mod` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.manager.import_archive` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.manager.import_pending` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.manager.delete_mod` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.manager.in_safe_mode` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.manager.exit_safe_mode` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.manager.clear_quarantine` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.manager.get_mods_dir` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.manager.get_import_dir` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.manager.mark_boot_stable` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.manager.grant_permissions` | `stable` | `privileged` | - | `main_gl` | `0.7` | - | `(mod_id: string, mask?: integer, auto_reload?: boolean) -> boolean, string?` — Persist user consent for a Manifest v2 mod's high-risk permissions (ark.mod_manager only) |
| `ark.manager.revoke_permissions` | `stable` | `privileged` | - | `main_gl` | `0.7` | - | `(mod_id: string, auto_reload?: boolean) -> boolean, string?` — Revoke persisted permission consent for a mod (ark.mod_manager only) |
| `ark.manager.get_granted_permissions` | `stable` | `standard` | - | `any` | `0.7` | - | `(mod_id: string) -> integer` — Query persisted granted high-risk permission bitmask for a mod |
| `ark.manager.mod_metrics` | `stable` | `standard` | - | `any` | `1.0` | - | `(mod_id?: string) -> table\|table[]\|nil` — Query per-mod callback timing, call count, error count, and approximate Lua allocation deltas |
| `ark.manager.reset_mod_metrics` | `stable` | `standard` | - | `any` | `1.0` | - | `(mod_id?: string) -> boolean` — Reset accumulated per-mod resource accounting metrics for one mod or all mods |
| `ark.manager.crash_status` | `stable` | `standard` | - | `any` | `1.0` | - | `() -> table` — Query CrashGuard boot status, last attributed culprit mod/phase/signal, and targeted quarantine state |
| `ark.manager.server_info` | `stable` | `standard` | - | `any` | `1.2` | - | `() -> table` — Query detected official vs. community server environment used for fine-grained sandbox & risk policy |
| `ark.manager.verify_amod` | `stable` | `standard` | - | `main_gl` | `1.0` | - | `(path: string, require_trusted?: boolean) -> table` — Verify a signed .amod package archive (mod or profile: Ed25519 signature, SHA-256 inventory, Manifest v2 / BindingProfile & loader_api compatibility) |
| `ark.manager.install_profile` | `stable` | `standard` | - | `main_gl` | `1.0` | - | `(path: string, expected_platform?: string, expected_arch?: string, expected_build_id?: string) -> table` — Verify and atomically install a signed package_type='profile' .amod binding profile into profiles_dir for next-boot activation without rebuilding the loader |
| `ark.manager.export_backup` | `stable` | `privileged` | - | `main_gl` | `1.5` | - | `(dest_zip_path?: string) -> table` — Package all user mods, enable state, settings.cfg, mod_data, and binding profiles into a portable backup ZIP (ark.mod_manager only) |
| `ark.manager.restore_backup` | `stable` | `privileged` | - | `main_gl` | `1.5` | - | `(src_zip_path: string) -> table` — Validate and restore a portable ArkModLoader backup ZIP (mods, enable state, settings, mod_data, profiles) and hot-reload (ark.mod_manager only) |
| `ark.manager.export_logs` | `stable` | `privileged` | - | `main_gl` | `1.5` | - | `(dest_zip_path?: string) -> table` — Export loader logs, CrashGuard sentinels, and active mod status into a diagnostic ZIP archive (ark.mod_manager only) |
| `ark.manager.disable_recent_mod` | `stable` | `privileged` | - | `main_gl` | `1.5` | - | `() -> boolean, string, string?` — Disable the most recently installed or modified enabled user mod (ark.mod_manager only) |
| `ark.manager.schedule_safe_mode` | `stable` | `privileged` | - | `main_gl` | `1.5` | - | `(reason?: string) -> boolean` — Schedule a one-shot Safe Mode launch on the next app boot (ark.mod_manager only) |
| `ark.manager.allow_unbundled_native_extensions` | `stable` | `privileged` | - | `main_gl` | `2.6` | - | `() -> boolean` — Query whether high-risk unbundled signed native extensions (Android 0400 read-only private DCL) are explicitly authorized (ark.mod_manager only) |
| `ark.manager.set_allow_unbundled_native_extensions` | `stable` | `privileged` | - | `main_gl` | `2.6` | - | `(allowed: boolean) -> boolean, string?` — Persist explicit user opt-in for high-risk unbundled Ed25519-signed native extensions via Android 0400 private DCL (restart required, ark.mod_manager only) |
| `ark.manager.platform_security_status` | `stable` | `privileged` | - | `main_gl` | `2.6` | - | `() -> table` — Inspect platform runtime security boundaries: Android 0400 private DCL opt-in/cache count and iOS CS_DEBUGGED adaptive execution mode (ark.mod_manager only) |

## `ark.modes`

Custom courses and composable gameplay modifiers *(since `0.6`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.modes.is_ready` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | `ArkModesAPI.is_ready` |  |
| `ark.modes.register_course` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - |  |
| `ark.modes.unregister_course` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - |  |
| `ark.modes.list_courses` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - |  |
| `ark.modes.get_course` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - |  |
| `ark.modes.select_course` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - |  |
| `ark.modes.get_selected_course` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - |  |
| `ark.modes.get_course_progress` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - |  |
| `ark.modes.reset_course_progress` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - |  |
| `ark.modes.start_course` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | `ArkModesAPI.start_course` |  |
| `ark.modes.advance_stage` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - |  |
| `ark.modes.abort_course` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | `ArkModesAPI.abort_course` |  |
| `ark.modes.get_active_course` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - |  |
| `ark.modes.get_last_course` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - |  |
| `ark.modes.render_course_overlay` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - |  |
| `ark.modes.clear_course_overlay` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - |  |
| `ark.modes.set_native_course_ui_hidden` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - |  |
| `ark.modes.get_course_presentation` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - |  |
| `ark.modes.register_modifier` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - |  |
| `ark.modes.unregister_modifier` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - |  |
| `ark.modes.list_modifiers` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - |  |
| `ark.modes.get_modifier` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - |  |
| `ark.modes.get_active_modifiers` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - |  |
| `ark.modes.set_modifier_enabled` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | `ArkModesAPI.set_modifier_enabled` |  |
| `ark.modes.is_modifier_enabled` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | `ArkModesAPI.is_modifier_enabled` |  |
| `ark.modes.has_gameplay_modifiers` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - |  |
| `ark.modes.list_conflicts` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - |  |
| `ark.modes.set_modifier_config` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | `ArkModesAPI.set_modifier_config` |  |
| `ark.modes.get_modifier_config` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | `ArkModesAPI.get_modifier_config` |  |
| `ark.modes.on_modifiers_changed` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - |  |
| `ark.modes.off_modifiers_changed` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - |  |
| `ark.modes.on_course_event` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - |  |
| `ark.modes.off_course_event` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - |  |

## `ark.net`

Sandboxed HTTP client, streaming downloads, community server routing, and official/community server detection *(since `0.3`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.net.register_mock` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `0.3` | - |  |
| `ark.net.request` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `0.3` | `ArkNetAPI.request` | `(spec: table, on_complete?: fun(resp: table, req_id: integer), on_progress?: fun(received: integer, total: integer, req_id: integer)) -> integer?, string?` — Submit an async HTTP request (named endpoint, 'community', or dynamic non-official CDN url) with optional headers, redirects, timeouts, or disk streaming |
| `ark.net.download` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `1.2` | `ArkNetAPI.request` | `(spec: table, on_complete?: fun(resp: table, req_id: integer), on_progress?: fun(received: integer, total: integer, req_id: integer)) -> integer?, string?` — Stream an async HTTP download directly to disk with atomic rename, optional SHA-256 verification, and progress callback |
| `ark.net.cancel` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `1.2` | `ArkNetAPI.cancel_request` | `(request_id: integer) -> boolean` — Cancel an in-flight or queued HTTP request or download |
| `ark.net.poll` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `0.3` | - | `(request_id: integer) -> table?, string?` — Poll for completion of an async HTTP request or download submitted without a completion callback |
| `ark.net.diagnostics` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `0.3` | - |  |
| `ark.net.native_diagnostics` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `0.3` | - |  |
| `ark.net.has_native_observer` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `0.3` | - |  |
| `ark.net.has_native_router` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `0.3` | - |  |
| `ark.net.register_backend_route` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `0.3` | `ArkNetAPI.register_backend_route` |  |
| `ark.net.clear_backend_routes` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `0.3` | `ArkNetAPI.clear_backend_routes` |  |
| `ark.net.list_backend_routes` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `0.3` | - |  |
| `ark.net.get_mode` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `0.3` | `ArkNetAPI.get_mode` |  |
| `ark.net.set_mode` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `0.3` | `ArkNetAPI.set_mode` |  |
| `ark.net.server_info` | `stable` | `standard` | - | `any` | `1.2` | `ArkNetAPI.get_server_info` | `() -> table` — Query detected official vs. community server status based on actual connected URL and active profile |
| `ark.net.set_community_profile` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `0.3` | `ArkNetAPI.configure_community_server` |  |
| `ark.net.get_community_profile` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `0.3` | `ArkNetAPI.get_community_server` |  |
| `ark.net.clear_community_profile` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `0.3` | `ArkNetAPI.clear_community_server` |  |
| `ark.net.is_official_url` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `0.3` | `ArkNetAPI.is_official_url` |  |

## `ark.notes`

Composable custom AFF keywords, note types, and render transforms *(since `0.4`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.notes.register_aff_keyword` | `stable` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.4` | - |  |
| `ark.notes.register_type` | `stable` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.4` | - |  |
| `ark.notes.add_render_transform` | `stable` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.4` | - |  |
| `ark.notes.remove_render_transform` | `stable` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.4` | - |  |
| `ark.notes.is_live` | `stable` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.4` | - |  |

## `ark.object`

Controlled managed/native object handle lifecycle (create, get/set field, construct, validate, atomic publish, release, inspect) *(since `1.3`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.object.create` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(kind: string, opts?: table) -> integer?, string?` — Create a managed draft object handle (song, pack, aff, or unlock_rule) from fields or Unified IR without raw pointers. |
| `ark.object.get_field` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(handle: integer, path: string\|string[]) -> any?, string?` — Read a field or nested path from a valid managed object handle, honoring registered field defaults. |
| `ark.object.set_field` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(handle: integer, path: string\|string[], value: any) -> boolean, string?` — Write a validated field value on a caller-owned draft/constructed object handle (published handles are read-only). |
| `ark.object.construct` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(handle: integer) -> boolean, string?` — Build and normalize Unified IR and explicit refs directly from the object's fields without re-parsing native text. |
| `ark.object.validate` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(handle: integer) -> table` — Validate a managed object handle against schema rules, registered validators, and target backend checks. |
| `ark.object.publish` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(handle: integer, opts?: table) -> table` — Atomically publish a constructed object into runtime services with rollback on failure and invalidation of prior handles. |
| `ark.object.release` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(handle: integer) -> boolean` — Release an unpublished draft/constructed object handle owned by the caller. |
| `ark.object.inspect` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(handle: integer) -> table` — Inspect handle validity, lifecycle state (draft/constructed/published/invalidated/released), generation, revision, fields, and IR. |

## `ark.parser`

Universal parser takeover (observe/transform/extend/replace), Unified IR, extension fields, validators & diagnostics *(since `1.3`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.parser.list` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(target?: string) -> table` — List supported parser targets, active handlers, decoders, grammars, fields, and registered types. |
| `ark.parser.describe` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(target: string) -> table?, string?` — Return the 7-layer capability matrix, supported input formats, replaceability, and honest limitations for a target. |
| `ark.parser.register` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(target_or_spec: string\|table, mode_or_cb?: string\|function, cb?: function, opts?: table\|integer) -> integer?, string?` — Register a parser handler in observe, transform, extend, or replace mode. |
| `ark.parser.replace` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(target_or_spec: string\|table, cb?: function, opts?: table\|integer) -> integer?, string?` — Explicitly register a replace-mode parser for a target; refuses unsupported targets instead of silently downgrading. |
| `ark.parser.call_original` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(pass_id_or_ctx: integer\|table, override_input?: string) -> table` — Explicitly invoke the built-in/native parser inside an active pass (recursion-guarded). |
| `ark.parser.call_next` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(pass_id_or_ctx: integer\|table, override_input?: string) -> table` — Delegate to the next lower-priority handler in the active chain (duplicate-call guarded; never falls back to native silently in replace mode). |
| `ark.parser.restore` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(handle_or_target: integer\|string) -> boolean, integer?` — Restore one parser handler by handle or all caller-owned handlers for a target. |
| `ark.parser.unregister` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(handle: integer) -> boolean` — Unregister any caller-owned parser hook, decoder, grammar, validator, or consumer by handle. |
| `ark.parser.parse` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(target: string, input: string, opts?: table) -> table` — Run the full parser pipeline (decoders, before_parse, mode dispatch, field migration, after_parse, validators, observe) returning Unified IR and diagnostics. |
| `ark.parser.validate` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(target: string, ir: table\|string, opts?: table) -> table` — Run registered validators against a Unified IR table or JSON string. |
| `ark.parser.register_decoder` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(format_or_spec: string\|table, cb?: function, opts?: table\|string) -> integer?, string?` — Register a pre-lex format decoder that converts alternative source formats into normalized text or Unified IR. |
| `ark.parser.on_tokenize` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(target: string, cb: function, priority?: integer) -> integer` — Register a tokenization hook executed during extend-mode parsing. |
| `ark.parser.on_statement` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(target: string, cb: function, priority?: integer) -> integer` — Register a statement-level hook for custom AFF statements in extend mode. |
| `ark.parser.on_unknown` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(target: string, cb: function, priority?: integer) -> integer` — Register an explicit disposition hook (keep/transform/reject/delegate) for unknown fields or statements. |
| `ark.parser.on_error` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(target: string, cb: function, priority?: integer) -> integer` — Subscribe to structured parser diagnostics (stage, line, path, message) without silent swallowing. |
| `ark.parser.register_grammar` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(spec: table) -> integer?, string?` — Register custom syntax keywords with explicit conflict policy (reject, override, or priority). |
| `ark.parser.on_before_parse` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(target: string, cb: function, priority?: integer) -> integer` — Register a pre-parse source transform hook with safe fallback on callback error. |
| `ark.parser.on_after_parse` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(target: string, cb: function, priority?: integer) -> integer` — Register a post-parse Unified IR transform hook with automatic re-validation and rollback on invalid mutations. |
| `ark.parser.register_field` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(target_or_spec: string\|table, key?: string, spec?: table) -> boolean, string?` — Register an extension field schema with default value, constraints, rename_from migration, and optional migrate callback. |
| `ark.parser.register_type` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(target_or_spec: string\|table, name?: string, spec?: table) -> boolean, string?` — Register a semantic extension type declaring required host capabilities and consumer stage. |
| `ark.parser.register_validator` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(target: string, cb: function, priority?: integer) -> integer` — Register a composable IR validator returning structured diagnostics. |
| `ark.parser.on_object_created` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(target: string, cb: function, priority?: integer) -> integer` — Subscribe to managed object publish/creation events with generation-tracked handles. |
| `ark.parser.on_field_apply` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(target_or_spec: string\|table, key?: string, stage?: string, cb?: function, priority?: integer) -> integer` — Attach a real runtime consumer callback (song_select_display, before_launch, song_cell_update, chart_build) for an extension field. |
| `ark.parser.get_diagnostics` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `() -> table` — Return parser diagnostics: native_parse_calls, replace_bypass_calls, 7-layer targets, conflicts, unconsumed_fields, unmet_types, and recent failures. |

## `ark.partners`

Custom partners, stat overrides, and polymorphic CharacterAbility hooks *(since `0.6`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.partners.register_override` | `experimental` | `standard` | - | `main_gl` | `0.6` | `ArkPartnerSkillAPI.register_override` |  |
| `ark.partners.unregister_override` | `experimental` | `standard` | - | `main_gl` | `0.6` | `ArkPartnerSkillAPI.unregister_override` |  |
| `ark.partners.register_custom` | `experimental` | `standard` | - | `main_gl` | `0.6` | - |  |
| `ark.partners.unregister_custom` | `experimental` | `standard` | - | `main_gl` | `0.6` | - |  |
| `ark.partners.list_custom` | `experimental` | `standard` | - | `main_gl` | `0.6` | - |  |
| `ark.partners.get_custom` | `experimental` | `standard` | - | `main_gl` | `0.6` | - |  |
| `ark.partners.select_custom` | `experimental` | `standard` | - | `main_gl` | `0.6` | `ArkPartnerSkillAPI.select_custom_partner` |  |
| `ark.partners.get_selected_custom` | `experimental` | `standard` | - | `main_gl` | `0.6` | - |  |
| `ark.partners.register_skill` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkPartnerSkillAPI.register_skill` |  |
| `ark.partners.unregister_skill` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkPartnerSkillAPI.unregister_skill` |  |
| `ark.partners.list_skills` | `stable` | `standard` | - | `main_gl` | `0.6` | - |  |
| `ark.partners.set_active_skill` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkPartnerSkillAPI.set_active_skill` |  |
| `ark.partners.get_active_skill` | `stable` | `standard` | - | `main_gl` | `0.6` | - |  |
| `ark.partners.trigger_cutin` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkPartnerSkillAPI.trigger_cutin` |  |
| `ark.partners.status` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkPartnerSkillAPI.get_status` |  |
| `ark.partners.get_world_step_multiplier` | `stable` | `standard` | - | `main_gl` | `2.3` | `ArkPartnerSkillAPI.get_active_world_step_multiplier` | Return the active custom partner skill world step multiplier (strictly 1.0 in Standard mode or with no active skill). |
| `ark.partners.get_active_display` | `stable` | `standard` | - | `main_gl` | `2.3` | - | Query compliant active partner display metadata (display_name, flavor_quote, skill_description, and offline-only custom 3D stats). |
| `ark.partners.apply_native_display` | `stable` | `standard` | - | `main_gl` | `2.3` | - | Apply compliant partner display metadata to a native PartnerSelect or SongSelect UI root handle, snapshotting original labels for 100% restoration. |
| `ark.partners.restore_native_display` | `stable` | `standard` | - | `main_gl` | `2.3` | - | Restore all native UI labels patched by the partner display bridge back to their original text. |

## `ark.platform`

Capability-gated native dialogs, SAF file pickers, ZIP, and asset store *(since `0.5`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.platform.import_entries` | `stable` | `privileged` | `ARK_CAP_FILE_IMPORT` | `main_gl` | `0.6` | - |  |
| `ark.platform.read_import_text` | `stable` | `privileged` | `ARK_CAP_FILE_IMPORT` | `main_gl` | `0.6` | - | `(directory: string, relative: string) -> string?, string?` — Read authorized text. UTF-16 LE/BE with BOM is converted to UTF-8. NUL is rejected. Input and output limit: 2 MiB, or 16 MiB for .aff. |
| `ark.platform.validate_import_media` | `stable` | `privileged` | `ARK_CAP_FILE_IMPORT` | `main_gl` | `0.6` | - |  |
| `ark.platform.ensure_import_dropzone` | `stable` | `privileged` | `ARK_CAP_FILE_IMPORT` | `main_gl` | `0.6` | - |  |
| `ark.platform.release_import_stage` | `stable` | `privileged` | `ARK_CAP_FILE_IMPORT` | `main_gl` | `0.6` | - |  |
| `ark.platform.verify_assets` | `stable` | `privileged` | `ARK_CAP_FILE_IMPORT` | `main_gl` | `0.6` | - |  |
| `ark.platform.status` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `0.5` | - |  |
| `ark.platform.show_alert` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `0.5` | `ArkPlatformBridgeAPI.show_alert` |  |
| `ark.platform.show_confirm` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `0.5` | `ArkPlatformBridgeAPI.show_confirm` |  |
| `ark.platform.show_input` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `0.5` | - |  |
| `ark.platform.show_form` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `2.1` | `ArkPlatformBridgeAPI.show_form` |  |
| `ark.platform.pick_directory` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `0.5` | `ArkPlatformBridgeAPI.pick_directory` |  |
| `ark.platform.pick_file` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `0.5` | `ArkPlatformBridgeAPI.pick_file` |  |
| `ark.platform.extract_zip_secure` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `0.5` | `ArkPlatformBridgeAPI.extract_zip_secure` |  |
| `ark.platform.sha256_file` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `0.5` | `ArkPlatformBridgeAPI.sha256_file` |  |
| `ark.platform.store_commit` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `0.5` | `ArkPlatformBridgeAPI.store_commit` |  |
| `ark.platform.copy_import_file` | `stable` | `privileged` | `ARK_CAP_FILE_IMPORT` | `main_gl` | `3.1` | - | `(src_path: string, dst_path: string) -> boolean, string?` — Safely copy a non-executable binary file from staging, asset store, or mod private data into staging or mod private data (max 256 MiB, atomic write) |
| `ark.platform.store_patch_file` | `stable` | `privileged` | `ARK_CAP_FILE_IMPORT` | `main_gl` | `3.1` | - | `(namespace: string, item_id: string, rel_path: string, src_path?: string) -> table?, string?` — Atomically add, replace, or remove (when src_path is nil/empty) a single file in an existing asset store item, creating a new SHA-256 verified revision |
| `ark.platform.store_get` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `0.5` | `ArkPlatformBridgeAPI.store_get` |  |
| `ark.platform.store_list` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `0.5` | - |  |
| `ark.platform.store_delete` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `0.5` | `ArkPlatformBridgeAPI.store_delete` |  |
| `ark.platform.store_gc` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `0.5` | `ArkPlatformBridgeAPI.store_gc` |  |
| `ark.platform.show_toast` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `2.2` | `ArkPlatformBridgeAPI.show_toast` | `(message: string, duration?: 'short' \| 'long') -> boolean` — Display a non-blocking OS Toast message (Android native Toast) |
| `ark.platform.process_image` | `stable` | `privileged` | `ARK_CAP_FILE_IMPORT` | `main_gl` | `2.2` | `ArkPlatformBridgeAPI.process_image` | `(src_path: string, dst_path: string, opts: table, callback?: function) -> integer?, string?` — Asynchronously decode, resize/crop, and encode a cover or background image inside mod-confined directories |
| `ark.platform.render_placeholder_cover` | `stable` | `privileged` | `ARK_CAP_FILE_IMPORT` | `main_gl` | `2.2` | `ArkPlatformBridgeAPI.render_placeholder_cover` | `(dst_path: string, spec: table, callback?: function) -> integer?, string?` — Asynchronously render a placeholder pack/song cover PNG with gradient, accent frame, and localized title |
| `ark.platform.get_safe_area_insets` | `stable` | `standard` | - | `main_gl` | `1.5` | `ArkPlatformBridgeAPI.get_safe_area_insets` | `() -> table` — Query display cutout / notch / Dynamic Island safe area insets (top, bottom, left, right) mapped to Cocos2d-x design coordinates |
| `ark.platform.export_file_to_directory` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `1.3` | `ArkPlatformBridgeAPI.export_file_to_directory` | `(src_path: string, suggested_name?: string, mime_type?: string, callback: function) -> integer?, string?` — Open the OS directory picker (Android SAF / iOS Files) and export a local file into the user-selected directory |
| `ark.platform.watch_store` | `stable` | `standard` | `ARK_CAP_FILE_IMPORT` | `main_gl` | `1.3` | - | `(opts_or_cb: table\|function, callback?: function) -> integer?, string?` — Observe coalesced external file additions, modifications, and removals within the caller mod's authorized store, staging, or data scope; automatically unregisters on mod unload and deduplicates on hot reload |
| `ark.platform.unwatch_store` | `stable` | `standard` | `ARK_CAP_FILE_IMPORT` | `main_gl` | `1.3` | - | `(watch_id: integer) -> boolean` — Cancel an active store watch registered by the caller mod |
| `ark.platform.poll_store_watches` | `stable` | `standard` | `ARK_CAP_FILE_IMPORT` | `main_gl` | `1.3` | - | `(watch_id?: integer) -> integer` — Force an immediate coalesced scan of active store watches owned by the caller mod and return how many watches detected changes |

## `ark.play`

Programmatic play launch, intro cutscene hooks, and result listeners *(since `0.1`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.play.launch` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | `ArkGameplayAPI.launch_song` |  |
| `ark.play.retry` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - |  |
| `ark.play.on_before_launch` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - |  |
| `ark.play.on_intro_cutscene` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - |  |
| `ark.play.on_result` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - |  |
| `ark.play.get_last_session` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - |  |

## `ark.profile`

Offline player profile display state *(since `0.2`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.profile.get` | `stable` | `standard` | - | `main_gl` | `0.2` | - |  |
| `ark.profile.set_display_name` | `stable` | `standard` | - | `main_gl` | `0.2` | - |  |
| `ark.profile.get_partner` | `stable` | `standard` | - | `main_gl` | `0.2` | - |  |
| `ark.profile.set_partner` | `stable` | `standard` | - | `main_gl` | `0.2` | - |  |

## `ark.reflect`

Whitelist-driven controlled engine reflection (ark.reflect). Read-only inspection requires engine_reflect; field writes, mutating calls, and virtual method hooks strictly require ARK_SANDBOX_OFFLINE + NOT SAVED + OnlineSyncIsolator isolation. *(since `2.2`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.reflect.classes` | `stable` | `standard` | `ARK_CAP_ENGINE_REFLECT` | `any` | `2.2` | - | `() -> string[]` — List all compile-time whitelisted engine classes available for reflection (security-sensitive classes are omitted at compile time) |
| `ark.reflect.describe` | `stable` | `standard` | `ARK_CAP_ENGINE_REFLECT` | `any` | `2.2` | - | `(class_name: string) -> table?, string?` — Inspect whitelisted reflection metadata (fields, methods, access tiers, base chain) for a class by C++ or RTTI name |
| `ark.reflect.wrap` | `stable` | `standard` | `ARK_CAP_ENGINE_REFLECT` | `main_gl` | `2.2` | - | `(handle: integer, expected_class?: string) -> userdata?, string?` — Wrap a live generation-checked node handle into a managed ReflectRef userdata (zero raw pointer exposure; exposes :is_valid, :class_name, :rtti, :get, :set, :call) |
| `ark.reflect.hook_vmethod` | `stable` | `offline` | `ARK_CAP_ENGINE_REFLECT` | `main_gl` | `2.2` | - | `(target: userdata\|integer, method_name: string, opts_or_cb: table\|function, cb?: function) -> integer?, string?` — Install a Shadow VTable hook on a whitelisted virtual method in Offline Sandbox (latches NOT SAVED, hard-blocks *.lowiro.com, auto-restores vptr on mod unload) |
| `ark.reflect.unhook` | `stable` | `offline` | `ARK_CAP_ENGINE_REFLECT` | `main_gl` | `2.2` | - | `(handle: integer) -> boolean` — Remove a previously installed ark.reflect.hook_vmethod hook owned by the calling mod and restore the original vtable when no hooks remain |

## `ark.registry`

Typed descriptor registry, HostProfile, and API metadata introspection *(since `0.2`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.registry.register` | `stable` | `standard` | - | `main_gl` | `0.2` | - |  |
| `ark.registry.unregister` | `stable` | `standard` | - | `main_gl` | `0.2` | - |  |
| `ark.registry.get` | `stable` | `standard` | - | `main_gl` | `0.2` | - |  |
| `ark.registry.describe` | `stable` | `standard` | - | `main_gl` | `0.2` | - |  |
| `ark.registry.has` | `stable` | `standard` | - | `main_gl` | `0.2` | - |  |
| `ark.registry.list` | `stable` | `standard` | - | `main_gl` | `0.2` | - |  |
| `ark.registry.kinds` | `stable` | `standard` | - | `main_gl` | `0.2` | - |  |
| `ark.registry.host_profile` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `() -> table` — Return host diagnostics, binding_profile_id/source, binding_coverage_ratio, active capabilities, degraded_capabilities, degraded_modules, and per-module module_capabilities |
| `ark.registry.api_metadata` | `stable` | `standard` | - | `any` | `0.7` | - | `(namespace?: string, stability?: string) -> table[]` — List declarative Lua API binding metadata entries (filterable by namespace and stability tier) |

## `ark.replay`

Replay recording, playback, rewind, and ghost pace comparison *(since `0.6`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.replay.is_ready` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkReplayAPI.is_ready` |  |
| `ark.replay.set_auto_record` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkReplayAPI.set_auto_record` |  |
| `ark.replay.is_auto_record` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkReplayAPI.is_auto_record_enabled` |  |
| `ark.replay.is_recording` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkReplayAPI.is_recording` |  |
| `ark.replay.start_recording` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkReplayAPI.start_recording` |  |
| `ark.replay.stop_recording` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkReplayAPI.stop_and_save_recording` |  |
| `ark.replay.list` | `stable` | `standard` | - | `main_gl` | `0.6` | - |  |
| `ark.replay.get` | `stable` | `standard` | - | `main_gl` | `0.6` | - |  |
| `ark.replay.delete` | `stable` | `standard` | - | `main_gl` | `0.6` | - |  |
| `ark.replay.get_pb` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkReplayAPI.get_pb_replay_id` |  |
| `ark.replay.start_playback` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkReplayAPI.start_playback` |  |
| `ark.replay.stop_playback` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkReplayAPI.stop_playback` |  |
| `ark.replay.seek_playback` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkReplayAPI.seek_playback` |  |
| `ark.replay.set_free_camera` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkReplayAPI.set_free_camera` |  |
| `ark.replay.set_free_camera_pose` | `stable` | `standard` | - | `main_gl` | `0.6` | - |  |
| `ark.replay.get_playback_state` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkReplayAPI.get_playback_snapshot` |  |
| `ark.replay.get_judgement_counts` | `stable` | `standard` | - | `main_gl` | `1.2` | - |  |
| `ark.replay.set_judgement_hud_enabled` | `stable` | `standard` | - | `main_gl` | `1.2` | - |  |
| `ark.replay.is_judgement_hud_enabled` | `stable` | `standard` | - | `main_gl` | `1.2` | - |  |
| `ark.replay.set_auto_pb_ghost` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkReplayAPI.set_auto_pb_ghost` |  |
| `ark.replay.is_auto_pb_ghost` | `stable` | `standard` | - | `main_gl` | `0.6` | - |  |
| `ark.replay.set_ghost_hud_enabled` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkReplayAPI.set_ghost_hud_enabled` |  |
| `ark.replay.is_ghost_hud_enabled` | `stable` | `standard` | - | `main_gl` | `0.6` | - |  |
| `ark.replay.load_ghost` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkReplayAPI.load_ghost` |  |
| `ark.replay.clear_ghost` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkReplayAPI.clear_ghost` |  |
| `ark.replay.get_ghost_pace` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkReplayAPI.get_ghost_pace` |  |
| `ark.replay.on_ghost_update` | `stable` | `standard` | - | `main_gl` | `0.6` | - |  |
| `ark.replay.off_ghost_update` | `stable` | `standard` | - | `main_gl` | `0.6` | - |  |
| `ark.replay.on_replay_recorded` | `stable` | `standard` | - | `main_gl` | `0.6` | - |  |
| `ark.replay.off_replay_recorded` | `stable` | `standard` | - | `main_gl` | `0.6` | - |  |

## `ark.results`

Independent Results scene snapshot and return routing *(since `0.2`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.results.is_active` | `experimental` | `standard` | - | `main_gl` | `0.2` | - |  |
| `ark.results.get_last_run` | `experimental` | `standard` | - | `main_gl` | `0.2` | - |  |
| `ark.results.retry` | `experimental` | `standard` | - | `main_gl` | `0.2` | - |  |
| `ark.results.set_return_route` | `experimental` | `standard` | - | `main_gl` | `0.2` | - |  |
| `ark.results.get_return_route` | `experimental` | `standard` | - | `main_gl` | `0.2` | - |  |

## `ark.scenes`

Active scene stack inspection, custom scene types, and scene/cache lifecycle controls *(since `0.2`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.scenes.of` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `(root_handle: integer) -> table?` — Inspect an active scene handle (returns lightweight scene metadata or custom scene proxy) |
| `ark.scenes.current` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `() -> table?` — Inspect the currently active top scene (returns scene info table or custom scene proxy) |
| `ark.scenes.list` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `() -> table[]` — List active primary and custom scenes |
| `ark.scenes.register_type` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `(local_name: string, spec: table) -> string?, string?` — Register a mod-owned custom scene type |
| `ark.scenes.unregister_type` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `(type_id: string) -> boolean` — Unregister a mod-owned custom scene type |
| `ark.scenes.list_types` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `() -> table[]` — List all registered custom scene types |
| `ark.scenes.open` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `(type_id: string, params?: any, mode?: 'push' \| 'replace') -> table?, string?` — Instantiate and present a custom scene |
| `ark.scenes.close` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `(scene_or_root?: table \| integer) -> boolean` — Dismiss an active custom scene |
| `ark.scenes.return_to_start` | `stable` | `standard` | - | `main_gl` | `2.1` | `ArkRuntimeServicesAPI.lifecycle_return_to_start_scene` | `(purge_caches?: boolean) -> boolean` — Safely transition to StartScene via verified Director::replaceScene |
| `ark.scenes.purge_caches` | `stable` | `standard` | - | `main_gl` | `2.1` | `ArkRuntimeServicesAPI.lifecycle_purge_caches` | `() -> boolean` — Purge FileUtils VFS path cache and unused Cocos2d-x GPU textures |

## `ark.settings`

Unified per-mod declarative & imperative configuration API (replaces legacy dual settings/mod_settings) *(since `0.1`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.settings.add_category` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.settings.add_toggle` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.settings.add_slider` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.settings.add_action` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.settings.add_text` | `stable` | `standard` | - | `main_gl` | `2.1` | - |  |
| `ark.settings.add_text_input` | `stable` | `standard` | - | `main_gl` | `2.1` | - |  |
| `ark.settings.add_submenu` | `stable` | `standard` | - | `main_gl` | `2.1` | - |  |
| `ark.settings.remove_item` | `stable` | `standard` | - | `main_gl` | `2.1` | - |  |
| `ark.settings.update_item` | `stable` | `standard` | - | `main_gl` | `2.1` | - |  |
| `ark.settings.clear_items` | `stable` | `standard` | - | `main_gl` | `2.1` | - |  |
| `ark.settings.refresh` | `stable` | `standard` | - | `main_gl` | `2.1` | - |  |
| `ark.settings.open_submenu` | `stable` | `standard` | - | `main_gl` | `2.1` | - |  |
| `ark.settings.go_back` | `stable` | `standard` | - | `main_gl` | `2.1` | - |  |
| `ark.settings.get_text` | `stable` | `standard` | - | `main_gl` | `2.1` | - |  |
| `ark.settings.set_text` | `stable` | `standard` | - | `main_gl` | `2.1` | - |  |
| `ark.settings.get_option` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.settings.set_option` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.settings.get_float` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.settings.set_float` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.settings.on_change` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.settings.off_change` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.settings.trigger_action` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.settings.has_config` | `stable` | `standard` | - | `main_gl` | `0.6` | - |  |
| `ark.settings.list_categories` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.settings.list_items` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.settings.open_config` | `stable` | `standard` | - | `main_gl` | `0.6` | - |  |
| `ark.settings.close_config` | `stable` | `standard` | - | `main_gl` | `0.6` | - |  |
| `ark.settings.is_config_open` | `stable` | `standard` | - | `main_gl` | `0.6` | - |  |
| `ark.settings.enable_native_page_injection` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.settings.native_page_status` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |

## `ark.song_select`

SongSelect view model, sorting, filtering, and presentation takeover *(since `0.1`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.song_select.is_active` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - |  |
| `ark.song_select.get_selection` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - |  |
| `ark.song_select.select_pack` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - |  |
| `ark.song_select.get_selected_pack` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - |  |
| `ark.song_select.select_song` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - |  |
| `ark.song_select.set_difficulty` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - |  |
| `ark.song_select.set_partner` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - |  |
| `ark.song_select.get_partner` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - |  |
| `ark.song_select.get_layer` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - |  |
| `ark.song_select.set_native_ui_visible` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - |  |
| `ark.song_select.is_native_ui_visible` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - |  |
| `ark.song_select.set_pack_list_visible` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - |  |
| `ark.song_select.is_pack_list_visible` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - |  |
| `ark.song_select.set_filter` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - |  |
| `ark.song_select.get_filter` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - |  |
| `ark.song_select.clear_filter` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - |  |
| `ark.song_select.set_sort` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - |  |
| `ark.song_select.get_sort` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - |  |
| `ark.song_select.get_visible_packs` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - |  |
| `ark.song_select.get_visible_songs` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - |  |
| `ark.song_select.set_display_override` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - |  |
| `ark.song_select.clear_display_override` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - |  |
| `ark.song_select.on_selection_changed` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - |  |

## `ark.storage`

Per-mod sandboxed persistent key-value storage *(since `0.1`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.storage.get` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.storage.set` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.storage.get_num` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.storage.set_num` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.storage.get_bool` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.storage.set_bool` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.storage.remove` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.storage.save` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |
| `ark.storage.data_dir` | `stable` | `standard` | - | `main_gl` | `2.1` | - |  |
| `ark.storage.dir_stats` | `stable` | `standard` | - | `main_gl` | `2.1` | - |  |
| `ark.storage.list_files` | `stable` | `standard` | - | `main_gl` | `2.1` | - |  |
| `ark.storage.read_file` | `stable` | `standard` | - | `main_gl` | `2.1` | - |  |
| `ark.storage.write_file` | `stable` | `standard` | - | `main_gl` | `2.1` | - |  |
| `ark.storage.delete_file` | `stable` | `standard` | - | `main_gl` | `2.1` | - |  |
| `ark.storage.clear_dir` | `stable` | `standard` | - | `main_gl` | `2.1` | - |  |

## `ark.story`

Custom story routes, VN playback, and native VN asset hooks *(since `0.3`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.story.register_route` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.register_act` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.register_entry` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.register_command` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.parse_script` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.list_routes` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.list_acts` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.list_entries` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.get_entry` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.is_unlocked` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.is_completed` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.mark_completed` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.select_route` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.select_act` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.select_entry` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.start_entry` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.advance` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.choose` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.stop` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.get_playback_state` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.on_segment` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.on_native_vn_command` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.unregister_native_vn_command` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.register_dialogue_override` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | `ArkStoryVnAPI.register_dialogue_override` |  |
| `ark.story.set_var` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | `ArkStoryVnAPI.set_var` |  |
| `ark.story.get_var` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | `ArkStoryVnAPI.get_var` |  |
| `ark.story.eval_condition` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.set_post_game_return` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.clear_post_game_return` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | `ArkStoryVnAPI.clear_post_game_return` |  |
| `ark.story.native_vn_status` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.mount_vn_asset` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.mount_vn_audio` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.mount_vn_script` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.mount_vn_script_text` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.register_vn_script_override` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | `ArkStoryVnAPI.register_vn_script_override` |  |
| `ark.story.list_vn_assets` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.register_character_tab` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.list_character_tabs` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.select_character_tab` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.set_graph_layout` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.render_graph_overlay` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.clear_graph_overlay` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.set_hide_locked_progress_entries` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.get_hide_locked_progress_entries` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |

## `ark.theme`

Multi-mod UI theme tokens and asset overrides *(since `0.6`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.theme.register_font` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.theme.register` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.theme.unregister` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.theme.activate` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | `ArkI18nThemeAPI.activate_theme` |  |
| `ark.theme.deactivate` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | `ArkI18nThemeAPI.deactivate_theme` |  |
| `ark.theme.get_active` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.theme.list` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.theme.bind_song` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.theme.unbind_song` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.theme.restore` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.3` | - | `(opts?: table\|string) -> table?, string?` — Restore base/scoped theme mounts and rewrite rules, purge VFS and TextureCache, clear optional caller VFS scopes, and report synchronized 4K/6K extra lane and judgement line asset states |

## `ark.ui`

Managed Cocos2d-x nodes, overlays, buttons, modals, and vector drawing *(since `0.1`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.ui.on_pause_overlay` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | - |  |
| `ark.ui.unregister_pause_overlay` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | - |  |
| `ark.ui.add_pause_button` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | - |  |
| `ark.ui.remove_pause_button` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | - |  |
| `ark.ui.find_child` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.find_child_recursive` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.get_parent` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.get_customize_button` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.get_dialog_content_container` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.get_visible_size` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.get_visible_rect` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | `ArkUiTreeAPI.get_visible_rect` |  |
| `ark.ui.play_sfx` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.get_content_size` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.get_scale` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.get_anchor` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.get_design_bounds` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.size_sprite` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.register_button` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.unregister_button` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.register_scroll_area` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.register_scroll_rect` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.register_drag_rect` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.unregister_scroll_area` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.unregister_drag_area` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.create_sprite` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.load_csb` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.create_label` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | `ArkUiTreeAPI.create_label` |  |
| `ark.ui.set_text` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | `ArkUiTreeAPI.set_handle_text` |  |
| `ark.ui.set_font` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `3.1` | - | `(node: integer, font_path: string) -> boolean` — Set TTF/OTF font asset path (game Fonts/* or VFS mod font) on a label node |
| `ark.ui.set_sprite_texture` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.create_dialog_panel` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.create_button` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.create_native_button` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.push_modal` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.pop_modal` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.create_bar` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.set_bar_progress` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.get_bar_progress` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.remove` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | `ArkUiTreeAPI.remove_handle_node` |  |
| `ark.ui.is_valid` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | `ArkUiTreeAPI.is_handle_valid` |  |
| `ark.ui.fields` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `2.1` | - | `(node: integer) -> table\|nil` — Get the calling Mod's state table for a live node handle. The host releases its reference when the node is invalidated or the Mod unloads. |
| `ark.ui.set_pos` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.get_pos` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.set_scale` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.set_rotation` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.set_position_3d` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.set_rotation_3d` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.set_scale_3d` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.set_anchor` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.set_size` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.set_visible` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.set_opacity` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.set_cascade_opacity` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.set_color` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.set_z` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.get_z` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.set_camera_mask` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.get_camera_mask` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.set_shader_float` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.create_draw_node` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | `ArkUiTreeAPI.create_draw_node` |  |
| `ark.ui.draw_clear` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.draw_solid_rect` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | `ArkUiTreeAPI.draw_solid_rect` |  |
| `ark.ui.draw_rect` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | `ArkUiTreeAPI.draw_rect` |  |
| `ark.ui.draw_line` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.draw_circle` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.draw_poly` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.draw_poly_outline` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.ui.on_key_event` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.1` | - | `(handler: fun(ev: table): boolean?, opts?: table\|integer) -> integer` — Register a global back-key/keyboard listener (hardware volume and power keys always pass through) |
| `ark.ui.unregister_key_event` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.1` | - | `(handle: integer) -> boolean` — Unregister a previously registered key event listener |
| `ark.ui.show_toast` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.1` | - | `(message: string, duration_sec?: number\|table) -> boolean` — Show a non-blocking in-game overlay toast banner on the active scene |
| `ark.ui.create_persistent_overlay` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.1` | - | `(overlay_id: string, opts?: table) -> integer?, string?` — Create or update a cross-scene persistent overlay root retained across scene transitions |
| `ark.ui.set_persistent_overlay_scenes` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.1` | - | `(overlay_id: string, scenes: string[]\|'all') -> boolean` — Update the scene visibility filter for a persistent overlay |
| `ark.ui.destroy_persistent_overlay` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.1` | - | `(overlay_id: string) -> boolean` — Destroy a mod-owned persistent overlay container and all of its children |
| `ark.ui.get_texture_stats` | `stable` | `standard` | - | `main_gl` | `2.3` | `ArkUiTreeAPI.get_texture_memory_stats` | `(mod_id?: string) -> table` — Query estimated GPU VRAM bytes, atlas counts, active texture references, and per-mod texture breakdown |
| `ark.ui.set_texture_memory_budget` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `2.3` | `ArkUiTreeAPI.set_texture_memory_budget` | `(budget_bytes: integer) -> boolean` — Set the mobile soft texture VRAM budget in bytes (256 KiB to 1 GiB) and trigger LRU eviction if over budget |
| `ark.ui.purge_unused_textures` | `stable` | `standard` | - | `main_gl` | `2.3` | `ArkUiTreeAPI.purge_unused_textures` | `() -> integer` — Actively reclaim unreferenced mod textures and trigger Cocos TextureCache::removeUnusedTextures |
| `ark.ui.create_slider` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.1` | - | `(parent: integer, spec: table, on_change?: fun(value: number, phase: string)) -> integer?` — Create an interactive DrawNode + TouchRouter slider widget |
| `ark.ui.set_slider_value` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.1` | - | `(slider_handle: integer, value: number) -> boolean` — Set the current value of a slider widget and redraw its thumb/fill |
| `ark.ui.get_slider_value` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.1` | - | `(slider_handle: integer) -> number?` — Query the current value of a slider widget |
| `ark.ui.get_by_id` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.5` | `ArkUiTreeAPI.get_by_id` | `(node_id: string, root?: integer) -> integer` — Find a Cocos2d-x node by its semantic ark.node-ids identifier (e.g. 'ark:main-menu/bottom-actions') |
| `ark.ui.set_node_id` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.5` | `ArkUiTreeAPI.set_node_id` | `(node: integer, node_id: string) -> boolean` — Assign a semantic node ID to a managed or borrowed Cocos2d-x node |
| `ark.ui.get_node_id` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.5` | `ArkUiTreeAPI.get_node_id` | `(node: integer) -> string` — Query the semantic node ID assigned to a Cocos2d-x node |
| `ark.ui.list_node_ids` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.5` | - | `(root?: integer) -> table[]` — List all semantic node IDs registered in the active scene or under an optional root handle |
| `ark.ui.hit_test_node` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.5` | - | `(design_x: number, design_y: number, root?: integer) -> table?` — Hit-test the live scene graph at Cocos design coordinates for the interactive Node Tree Inspector |
| `ark.ui.set_axis_layout` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.5` | `ArkUiTreeAPI.set_axis_layout` | `(container: integer, opts?: table) -> boolean` — Attach a horizontal/vertical AxisLayout with alignment, gap, padding, wrap, auto_grow, and idempotent auto_scale |
| `ark.ui.set_anchor_layout` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.5` | `ArkUiTreeAPI.set_anchor_layout` | `(container: integer, opts?: table) -> boolean` — Attach a 9-point Safe-Area-aware AnchorLayout to a container node |
| `ark.ui.set_anchor_layout_child` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.5` | `ArkUiTreeAPI.set_anchor_layout_child` | `(container: integer, child: integer, anchor: string, offset_x?: number, offset_y?: number) -> boolean` — Set a per-child 9-point anchor and offset constraint within an AnchorLayout container |
| `ark.ui.clear_layout` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.5` | `ArkUiTreeAPI.clear_layout` | `(container: integer) -> boolean` — Detach any AxisLayout or AnchorLayout managed on a container node |
| `ark.ui.update_layout` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.5` | `ArkUiTreeAPI.update_layout` | `(container: integer) -> boolean` — Recompute child layout positions and scales for a layout-managed container |
| `ark.ui.tap_node` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `3.2` | - | `(node: integer) -> boolean` — Synthesize a native touch tap at the center of a Cocos2d-x node |
| `ark.ui.intercept_node_tap` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `3.2` | - | `(node: integer, on_tap: fun()) -> integer` — Intercept touches on a live Cocos2d-x node at GLView level before native widget dispatch |
| `ark.ui.remove_node_interceptor` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `3.2` | - | `(id: integer) -> boolean` — Unregister a node tap interceptor created by ark.ui.intercept_node_tap |

## `ark.ui.csb`

CSB load interception and declarative node patching *(since `0.6`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.ui.csb.on_load` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | `ArkUiTreeAPI.register_csb_callback` |  |
| `ark.ui.csb.add_patch` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.ui.csb.remove_patch` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.ui.csb.recent_loads` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |

## `ark.ui.tree`

Universal Cocos2d-x scene graph inspection and widget surgery *(since `0.6`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.ui.tree.is_ready` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | `ArkUiTreeAPI.is_ready` |  |
| `ark.ui.tree.status` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.ui.tree.running_scene` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.ui.tree.inspect` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.ui.tree.children` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.ui.tree.dump` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.ui.tree.find_path` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.ui.tree.find_all` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.ui.tree.reparent` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.ui.tree.clone_widget` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | `ArkUiTreeAPI.clone_widget` |  |
| `ark.ui.tree.on_widget_click` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.ui.tree.create_container` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.ui.tree.create_layout` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | `ArkUiTreeAPI.create_layout` |  |
| `ark.ui.tree.create_clipping_node` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | `ArkUiTreeAPI.create_clipping_node` |  |
| `ark.ui.tree.create_scale9_sprite` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | `ArkUiTreeAPI.create_scale9_sprite` |  |
| `ark.ui.tree.set_name` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | `ArkUiTreeAPI.set_name` |  |
| `ark.ui.tree.set_tag` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | `ArkUiTreeAPI.set_tag` |  |
| `ark.ui.tree.set_skew` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | `ArkUiTreeAPI.set_skew` |  |
| `ark.ui.tree.set_cascade_color` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.ui.tree.remove_all_children` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.ui.tree.set_widget_enabled` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | `ArkUiTreeAPI.set_widget_enabled` |  |
| `ark.ui.tree.set_widget_touch_enabled` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | `ArkUiTreeAPI.set_widget_touch_enabled` |  |
| `ark.ui.tree.set_widget_swallow_touches` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.ui.tree.set_layout_clipping` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | `ArkUiTreeAPI.set_layout_clipping` |  |
| `ark.ui.tree.set_layout_type` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.ui.tree.force_do_layout` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |

## `ark.unlocks`

Custom song unlock rules (never bypasses official DRM) *(since `0.1`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.unlocks.register_rule` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(rule: table) -> boolean, string?` — Register a custom content rule. Optional rating_class gates one difficulty, target_rating_class filters progress. Both default to -1 (any). |
| `ark.unlocks.evaluate` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(song_id: string, difficulty?: integer) -> boolean, string?` — Evaluate song-wide rules and rules for the specified difficulty. Omitting difficulty checks only song-wide rules. |
| `ark.unlocks.remove_rule` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(id: string) -> boolean` — Unregister one rule owned by this mod. Retain its saved unlock flag for later registration. |
| `ark.unlocks.set_unlocked` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(id: string, unlocked: boolean) -> boolean` — Update a registered custom rule owned by the caller. |
| `ark.unlocks.record_progress` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(song_id: string, score: integer, cleared: boolean, difficulty?: integer) -> boolean` — Apply progress to the caller's rules. A difficulty-specific condition requires a matching difficulty. |
| `ark.unlocks.list_rules` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |

## `ark.updater`

First-party Ed25519-verified community updater (L1 hot-updates + L2 Android APK / iOS IPA repacking) *(since `1.2`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.updater.status` | `stable` | `standard` | - | `any` | `1.2` | `ArkUpdaterAPI.get_status` | `ark.updater.status() -> table` — Returns current updater state, available release metadata, progress, and last status message. |
| `ark.updater.configure` | `stable` | `standard` | `ARK_CAP_NET_ROUTE` | `any` | `1.2` | `ArkUpdaterAPI.configure` | `ark.updater.configure(manifest_url: string, pubkey_hex?: string, mirror_url?: string, ios_handoff?: string) -> boolean, string?` — Configures release manifest URL, Ed25519 publisher public key, optional mirror prefix, and iOS handoff mode. |
| `ark.updater.configure_android_signing` | `stable` | `standard` | `ARK_CAP_FILE_IMPORT` | `any` | `1.2` | `ArkUpdaterAPI.configure_android_signing` | `ark.updater.configure_android_signing(keystore_path: string, alias?: string, password?: string, skip_sign?: boolean) -> boolean, string?` — Configures Android APK signing keystore or unsigned export mode for L2 self-updates. |
| `ark.updater.check` | `stable` | `standard` | `ARK_CAP_NET_ROUTE` | `any` | `1.2` | `ArkUpdaterAPI.check_for_updates` | `ark.updater.check() -> boolean, string?` — Fetches the release manifest and its Ed25519 signature, verifies authenticity, and evaluates available updates. |
| `ark.updater.verify_manifest` | `stable` | `standard` | - | `any` | `1.2` | `ArkUpdaterAPI.verify_manifest_blob` | `ark.updater.verify_manifest(manifest_json: string, signature_hex: string) -> boolean, string?` — Verifies a raw release-manifest.json blob against its Ed25519 signature and stages it as the active update candidate. |
| `ark.updater.apply` | `stable` | `standard` | `ARK_CAP_NET_ROUTE` | `any` | `1.2` | `ArkUpdaterAPI.apply_update` | `ark.updater.apply(allow_downgrade?: boolean) -> boolean, string?` — Downloads verified artifacts and applies L1 hot-updates and/or L2 on-device APK/IPA repackaging. |
| `ark.updater.cleanup` | `stable` | `standard` | - | `any` | `1.2` | `ArkUpdaterAPI.cleanup_temp_packages` | `ark.updater.cleanup() -> integer` — Deletes temporary staged downloads and exported update packages, returning the number of removed files. |

## `ark.vfs`

Virtual file system asset mounting and resolution *(since `0.1`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.vfs.mount_file` | `stable` | `standard` | `ARK_CAP_VFS_OVERLAY` | `main_gl` | `0.1` | `ArkHostVfsAPI.mount_file` |  |
| `ark.vfs.mount_dir` | `stable` | `standard` | `ARK_CAP_VFS_OVERLAY` | `main_gl` | `0.1` | `ArkHostVfsAPI.mount_directory` |  |
| `ark.vfs.mount_file_scoped` | `stable` | `standard` | `ARK_CAP_VFS_OVERLAY` | `main_gl` | `1.2` | `ArkHostVfsAPI.mount_file_scoped` | `(scope: string, virtual_path: string, host_file_path: string) -> boolean` — Mount a single file under a named sub-scope so it can be unmounted independently via unmount_scoped |
| `ark.vfs.mount_dir_scoped` | `stable` | `standard` | `ARK_CAP_VFS_OVERLAY` | `main_gl` | `1.2` | `ArkHostVfsAPI.mount_directory_scoped` | `(scope: string, virtual_prefix: string, host_dir_path: string) -> boolean` — Mount a directory under a named sub-scope so it can be unmounted independently via unmount_scoped |
| `ark.vfs.unmount_scoped` | `stable` | `standard` | `ARK_CAP_VFS_OVERLAY` | `main_gl` | `1.2` | `ArkHostVfsAPI.unmount_scoped` | `(scope: string) -> boolean` — Unmount all file and directory mounts owned by the given sub-scope |
| `ark.vfs.unmount_dir` | `stable` | `standard` | `ARK_CAP_VFS_OVERLAY` | `main_gl` | `1.2` | `ArkHostVfsAPI.unmount_directory` | `(virtual_prefix: string) -> boolean` — Unmount a single directory mount registered by this mod at virtual_prefix |
| `ark.vfs.resolve_host_path` | `stable` | `standard` | `ARK_CAP_VFS_OVERLAY` | `main_gl` | `0.1` | - |  |
| `ark.vfs.read_song_text` | `stable` | `standard` | `ARK_CAP_VFS_OVERLAY` | `main_gl` | `0.6` | - | `(song_id: string, filename: string) -> string?, string?` — Read authorized text. UTF-16 LE/BE with BOM is converted to UTF-8. NUL is rejected. Input and output limit: 2 MiB. |
| `ark.vfs.find_song_asset` | `stable` | `standard` | `ARK_CAP_VFS_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.vfs.add_rewrite_rule` | `stable` | `standard` | `ARK_CAP_VFS_OVERLAY` | `main_gl` | `2.2` | `ArkHostVfsAPI.add_rewrite_rule` | `(scope: string, pattern: string, target: string, opts?: table) -> integer?, string?` — Register a scoped glob/prefix/exact VFS rewrite rule (rejects protected catalog/database paths) |
| `ark.vfs.remove_rewrite_rule` | `stable` | `standard` | `ARK_CAP_VFS_OVERLAY` | `main_gl` | `2.2` | `ArkHostVfsAPI.remove_rewrite_rule` | `(rule_id: integer) -> boolean` — Remove a previously registered VFS rewrite rule owned by this mod and purge path caches |
| `ark.vfs.clear_rewrite_scope` | `stable` | `standard` | `ARK_CAP_VFS_OVERLAY` | `main_gl` | `2.2` | `ArkHostVfsAPI.clear_rewrite_scope` | `(scope?: string) -> integer` — Remove all VFS rewrite rules under a named scope (or all scopes owned by this mod when omitted) |
| `ark.vfs.list_assets` | `stable` | `standard` | `ARK_CAP_VFS_OVERLAY` | `main_gl` | `2.2` | `ArkHostVfsAPI.list_assets` | `(virtual_prefix: string, opts?: table) -> string[]` — List available canonical virtual asset paths under virtual_prefix from APK and mounted VFS layers |
| `ark.vfs.describe_asset` | `stable` | `standard` | `ARK_CAP_VFS_OVERLAY` | `main_gl` | `1.3` | - | `(virtual_path: string) -> table?, string?` — Query canonical provenance, source layer, file metadata, and authorized host path for a virtual asset path |
| `ark.vfs.invalidate_scope` | `stable` | `standard` | `ARK_CAP_VFS_OVERLAY` | `main_gl` | `1.3` | - | `(scope?: string, opts?: table) -> table?, string?` — Invalidate VFS resolution caches, optional scoped mounts/rewrites, FileUtils path cache, and Cocos2d-x TextureCache for the caller mod |

## `ark.wasm`

Call a metered export in this Mod's WebAssembly instance with an optional binary payload *(since `2.5`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.wasm.call` | `stable` | `standard` | - | `main_gl` | `2.5` | - | `(export: string, payload?: string, ...: integer) -> integer?, string` |

## `ark.webview`

Sandboxed offline OS WebView surfaces for Mod popups, config UIs, and custom scenes *(since `1.2`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.webview.is_available` | `stable` | `standard` | - | `any` | `1.2` | - | `() -> boolean` — Returns true when the OS WebView platform backend is available on this device. |
| `ark.webview.status` | `stable` | `standard` | - | `any` | `1.2` | `ArkWebViewAPI.get_status` | `() -> table` — Returns current WebView subsystem status (backend_available, active_count, max_concurrent, in_gameplay, safe_mode). |
| `ark.webview.open` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `1.2` | `ArkWebViewAPI.open` | `(opts: table) -> integer?, string?` — Opens a sandboxed offline WebView modal, panel, or fullscreen overlay owned by the calling Mod. |
| `ark.webview.open_scene` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `1.2` | - | `(opts: table) -> integer?, integer\|string?` — Opens a WebView bound to a pushed/replaced custom Cocos host scene (pure or transparent hybrid_scene). Returns handle and Cocos scene root on success. |
| `ark.webview.open_settings` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `1.2` | - | `(mod_id?: string, title?: string, opts?: table) -> integer?, string?` — Opens the built-in offline WebView settings renderer for a Mod's registered ark.settings / mod.json settings (or global native settings when mod_id is omitted). |
| `ark.webview.close` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `1.2` | `ArkWebViewAPI.close` | `(handle: integer, reason?: string) -> boolean` — Closes an open WebView owned by the calling Mod. |
| `ark.webview.post_message` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `1.2` | `ArkWebViewAPI.post_message` | `(handle: integer, event_name: string, payload?: any) -> boolean, string?` — Sends a JSON-encoded event message to a WebView owned by the calling Mod. |
| `ark.webview.reply` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `1.2` | `ArkWebViewAPI.reply` | `(handle: integer, req_id: integer, ok: boolean, payload?: any) -> boolean, string?` — Resolves or rejects an in-flight window.arkWeb.invoke() Promise on a WebView owned by the calling Mod. |
| `ark.webview.set_visible` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `1.2` | `ArkWebViewAPI.set_visible` | `(handle: integer, visible: boolean) -> boolean` — Shows or hides an open WebView owned by the calling Mod. |
| `ark.webview.reload` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `1.2` | `ArkWebViewAPI.reload` | `(handle: integer) -> boolean` — Reloads an open WebView's local entry document (useful during ark dev --watch hot reload). |
| `ark.webview.is_open` | `stable` | `standard` | - | `any` | `1.2` | `ArkWebViewAPI.is_open` | `(handle: integer) -> boolean` — Returns true if the given WebView handle is currently open. |
| `ark.webview.close_all` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `1.2` | `ArkWebViewAPI.close_all_for_mod` | `(reason?: string) -> integer` — Closes all open WebViews owned by the calling Mod and returns the count closed. |

## `ark.world`

Offline custom World Mode chapters, maps, step formulas, and rewards *(since `0.3`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.world.register_chapter` | `stable` | `standard` | - | `main_gl` | `0.3` | - |  |
| `ark.world.register_map` | `stable` | `standard` | - | `main_gl` | `0.3` | - |  |
| `ark.world.list_chapters` | `stable` | `standard` | - | `main_gl` | `0.3` | - |  |
| `ark.world.list_maps` | `stable` | `standard` | - | `main_gl` | `0.3` | - |  |
| `ark.world.get_map` | `stable` | `standard` | - | `main_gl` | `0.3` | - |  |
| `ark.world.select_chapter` | `stable` | `standard` | - | `main_gl` | `0.3` | - |  |
| `ark.world.select_map` | `stable` | `standard` | - | `main_gl` | `0.3` | - |  |
| `ark.world.select_step` | `stable` | `standard` | - | `main_gl` | `0.3` | - |  |
| `ark.world.get_progress` | `stable` | `standard` | - | `main_gl` | `0.3` | - |  |
| `ark.world.reset_progress` | `stable` | `standard` | - | `main_gl` | `0.3` | - |  |
| `ark.world.compute_step` | `stable` | `standard` | - | `main_gl` | `0.3` | - |  |
| `ark.world.start_attempt` | `stable` | `standard` | - | `main_gl` | `0.3` | - |  |
| `ark.world.cancel_pending_attempt` | `stable` | `standard` | - | `main_gl` | `0.3` | - |  |
| `ark.world.render_map_overlay` | `stable` | `standard` | - | `main_gl` | `0.3` | - |  |
| `ark.world.clear_map_overlay` | `stable` | `standard` | - | `main_gl` | `0.3` | - |  |
| `ark.world.play_step_animation` | `stable` | `standard` | - | `main_gl` | `0.3` | - |  |
| `ark.world.set_native_map_hidden` | `stable` | `standard` | - | `main_gl` | `0.3` | - |  |
| `ark.world.get_presentation_state` | `stable` | `standard` | - | `main_gl` | `0.3` | - |  |
