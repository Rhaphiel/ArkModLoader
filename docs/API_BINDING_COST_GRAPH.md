# ArkModLoader API → Binding Maintenance Cost Graph

> **AUTO-GENERATED — DO NOT HAND-EDIT.**
> Regenerate with `python tools/gen_api_binding_cost_graph.py`.
> Verified automatically by `python tools/check_generated_artifacts.py`.

## 1. Methodology & Binding Universe

- **Profiles Analyzed (5)**: `android-arm64-74c3213a` (6.x-baseline), `android-arm64-831159a0` (7.3.1), `android-arm64-bddf7389` (7.3.1c), `ios-arm64-c2e0da47` (6.15.0), `ios-arm64-e0598f23` (7.3.1)
- **Cost Score Formula (per unique binding key)**:
  - Base weights: `code_patch=12`, `struct_offset=5`, `data_rva=4`, `vtable_slot=2`, `symbol=1`, `rtti=1`.
  - Empirical cross-version churn bonus (per structural value shift observed across verified profiles): `code_patch=+4`, `struct_offset=+3`, `vtable_slot=+2`.
- **Provenance Sources**: `module.yaml` / `extensions/*/mod.json` (`required_binding_keys` + DAG), `bindings/generated/` and `bindings/game/views/` (typed View method attribution), `sdk/idl/*.yaml` (48 Lua namespaces, 27 C-ABI headers), and `mods_builtin/` + `examples/` Lua call sites.

| Binding Category | Profile Universe | Structural Cross-Version Churn (6.x ↔ 7.3.1 ↔ 7.3.1c) |
| :--- | ---: | ---: |
| Verified Symbols (`symbols`) | 261 | *(RVA relocates every build; handled by `FunctionRelocator`)* |
| VTable Slots (`vtable_slots`) | 169 | **11** |
| Struct Offsets (`struct_offsets`) | 364 | **150** |
| Data RVAs (`data_rvas`) | 23 | *(RVA relocates every build)* |
| Code Patches (`code_patches`) | 6 | **5** |
| RTTI Targets (`rtti`) | 70 | 0 missing |

- **Lua API Coverage Snapshot**: **183/818** functions (22.4%) referenced across `mods_builtin/` + `examples/`; **15/48** Lua namespaces carry zero direct game-binary binding cost (pure host/infra services).

## 2. Runtime Modules & Standalone Extensions Ranked by Direct Binding Cost

| Component | Layer | Direct Cost | Transitive Cost | Symbols | VTables | Offsets | Data RVAs | Patches | RTTI | Churned Keys |
| :--- | :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `gameplay` | `kernel` | **1270** | 1991 | 32 | 29 | 181 | 0 | 0 | 8 | 78 |
| `ui_bridge` | `kernel` | **374** | 374 | 4 | 55 | 43 | 0 | 0 | 0 | 13 |
| `chart_pipeline` | `kernel` | **354** | 491 | 27 | 11 | 37 | 6 | 3 | 0 | 11 |
| `input_pipeline` | `kernel` | **179** | 2023 | 8 | 3 | 33 | 0 | 0 | 0 | 0 |
| `native_menu` | `kernel` | **153** | 2094 | 14 | 18 | 13 | 2 | 0 | 0 | 10 |
| `note_pipeline` | `kernel` | **141** | 141 | 7 | 15 | 16 | 0 | 0 | 0 | 8 |
| `timing` | `kernel` | **138** | 986 | 4 | 1 | 24 | 0 | 0 | 0 | 4 |
| `live_catalog` | `kernel` | **130** | 752 | 29 | 1 | 18 | 0 | 0 | 0 | 3 |
| `telemetry` | `kernel` | **96** | 470 | 2 | 2 | 16 | 0 | 0 | 1 | 3 |
| `audio` | `kernel` | **94** | 517 | 13 | 0 | 12 | 0 | 0 | 0 | 3 |
| `scene_lifecycle` | `kernel` | **78** | 445 | 10 | 1 | 7 | 0 | 0 | 19 | 2 |
| `song_select` | `kernel` | **76** | 2033 | 1 | 1 | 9 | 0 | 0 | 4 | 4 |
| `gfx` | `kernel` | **69** | 2021 | 21 | 4 | 5 | 0 | 0 | 0 | 5 |
| `ark.story` | `extension` | **56** | 2181 | 0 | 8 | 3 | 0 | 1 | 3 | 2 |
| `touch` | `kernel` | **55** | 399 | 0 | 1 | 10 | 0 | 0 | 1 | 1 |
| `isolation` | `kernel` | **54** | 54 | 8 | 0 | 8 | 0 | 0 | 0 | 2 |
| `catalog` | `kernel` | **45** | 242 | 0 | 0 | 9 | 0 | 0 | 0 | 0 |
| `net` | `kernel` | **27** | 72 | 2 | 0 | 5 | 0 | 0 | 0 | 0 |
| `ark.partners` | `extension` | **12** | 2106 | 0 | 5 | 0 | 0 | 0 | 0 | 1 |
| `anomaly` | `kernel` | **12** | 66 | 0 | 2 | 1 | 0 | 0 | 0 | 1 |
| `ark.live_art` | `extension` | **3** | 2127 | 1 | 1 | 0 | 0 | 0 | 0 | 0 |
| `i18n_theme` | `kernel` | **2** | 2035 | 0 | 0 | 0 | 0 | 0 | 2 | 0 |
| `storage` | `kernel` | **2** | 2 | 2 | 0 | 0 | 0 | 0 | 0 | 0 |
| `director_tick` | `kernel` | **1** | 1 | 0 | 0 | 0 | 0 | 0 | 1 | 0 |
| `lifecycle_hooks` | `kernel` | **1** | 1 | 0 | 0 | 0 | 0 | 0 | 1 | 0 |
| `ark.modes` | `extension` | **0** | 2130 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| `ark.replay` | `extension` | **0** | 2130 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| `ark.world` | `extension` | **0** | 2106 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| `ark.diagnostics` | `extension` | **0** | 713 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| `ark.updater` | `extension` | **0** | 641 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| `vfs` | `kernel` | **0** | 54 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |

> Zero-binding pure-host components (11): `ark_loader`, `c_abi_bridge`, `data`, `host_base`, `ipc`, `mod_discovery`, `platform_bridge`, `registry`, `safety`, `script_host`, `wasm_host`.

## 3. Lua SDK Namespaces Ranked by Binding Cost & Mod Coverage

| Lua Namespace | Domain | Functions | Used in Built-in/Examples | Direct Cost | Transitive Cost | Direct Offsets | Direct VTables | Direct Symbols | Direct Patches | Churned | Backing Component(s) |
| :--- | :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | :--- |
| `ark.scenes` | `lua_services` | 10 | 2/10 (20%) | **1630** | 2033 | 219 | 67 | 39 | 0 | 92 | `gameplay`, `registry`, `scene_lifecycle`, `song_select`, `ui_bridge`, `vfs` |
| `ark.game` | `gameplay` | 77 | 23/77 (30%) | **1609** | 1991 | 223 | 67 | 46 | 0 | 89 | `catalog`, `gameplay`, `isolation`, `telemetry`, `timing`, `ui_bridge` |
| `ark.song_select` | `lua_services` | 23 | 2/23 (9%) | **1586** | 2033 | 217 | 66 | 36 | 0 | 90 | `catalog`, `gameplay`, `song_select`, `storage`, `ui_bridge` |
| `ark.play` | `lua_services` | 6 | 1/6 (17%) | **1586** | 2033 | 217 | 66 | 36 | 0 | 90 | `catalog`, `gameplay`, `song_select`, `storage`, `ui_bridge` |
| `ark.results` | `lua_services` | 5 | 1/5 (20%) | **1586** | 2033 | 217 | 66 | 36 | 0 | 90 | `catalog`, `gameplay`, `song_select`, `storage`, `ui_bridge` |
| `ark.audio` | `lua_services` | 24 | 10/24 (42%) | **647** | 841 | 80 | 56 | 54 | 0 | 21 | `audio`, `isolation`, `live_catalog`, `ui_bridge`, `vfs` |
| `ark.catalog` | `live_catalog` | 41 | 0/41 (0%) | **603** | 752 | 78 | 56 | 41 | 0 | 18 | `catalog`, `isolation`, `live_catalog`, `ui_bridge` |
| `ark.ui` | `ui_tree` | 88 | 55/88 (62%) | **504** | 2094 | 57 | 58 | 17 | 0 | 24 | `native_menu`, `touch`, `ui_bridge` |
| `ark.reflect` | `reflect` | 5 | 0/5 (0%) | **428** | 428 | 51 | 55 | 12 | 0 | 15 | `isolation`, `ui_bridge` |
| `ark.gfx` | `graphics_media` | 21 | 0/21 (0%) | **425** | 2021 | 47 | 56 | 21 | 0 | 17 | `gfx`, `ui_bridge` |
| `ark.fx` | `ui_tree` | 11 | 5/11 (45%) | **399** | 399 | 47 | 56 | 4 | 0 | 14 | `touch`, `ui_bridge` |
| `ark.ui.tree` | `ui_tree` | 26 | 3/26 (12%) | **374** | 374 | 43 | 55 | 4 | 0 | 13 | `ui_bridge` |
| `ark.ui.csb` | `ui_tree` | 4 | 1/4 (25%) | **374** | 374 | 43 | 55 | 4 | 0 | 13 | `ui_bridge` |
| `ark.input_pipeline` | `input_pipeline` | 14 | 0/14 (0%) | **372** | 2023 | 59 | 19 | 12 | 0 | 9 | `input_pipeline`, `note_pipeline`, `touch` |
| `ark.chart_pipeline` | `chart_pipeline` | 13 | 0/13 (0%) | **354** | 491 | 37 | 11 | 27 | 3 | 11 | `chart_pipeline`, `registry` |
| `ark.object` | `chart_pipeline` | 8 | 0/8 (0%) | **175** | 752 | 27 | 1 | 29 | 0 | 3 | `catalog`, `live_catalog` |
| `ark.settings` | `ui_tree` | 30 | 13/30 (43%) | **153** | 2094 | 13 | 18 | 14 | 0 | 10 | `native_menu`, `platform_bridge`, `storage` |
| `ark.notes` | `gameplay` | 5 | 0/5 (0%) | **141** | 141 | 16 | 15 | 7 | 0 | 8 | `note_pipeline`, `registry` |
| `ark.vfs` | `core` | 15 | 4/15 (27%) | **134** | 501 | 15 | 1 | 20 | 0 | 4 | `data`, `isolation`, `platform_bridge`, `scene_lifecycle`, `storage`, `vfs` |
| `ark.unlocks` | `chart_pipeline` | 6 | 0/6 (0%) | **99** | 242 | 17 | 0 | 8 | 0 | 2 | `catalog`, `isolation` |
| `ark.aff` | `chart_pipeline` | 2 | 1/2 (50%) | **99** | 242 | 17 | 0 | 8 | 0 | 2 | `catalog`, `isolation` |
| `ark.charts` | `chart_pipeline` | 1 | 0/1 (0%) | **99** | 242 | 17 | 0 | 8 | 0 | 2 | `catalog`, `isolation` |
| `ark.story` | `story_vn` | 44 | 0/44 (0%) | **56** | 2181 | 3 | 8 | 0 | 1 | 2 | `ark.story` |
| `ark.platform` | `platform_bridge` | 28 | 8/28 (29%) | **56** | 56 | 8 | 0 | 10 | 0 | 2 | `isolation`, `platform_bridge`, `storage` |
| `ark.net` | `net` | 19 | 0/19 (0%) | **27** | 72 | 5 | 0 | 2 | 0 | 0 | `net` |
| `ark.partners` | `partners` | 19 | 2/19 (11%) | **12** | 2106 | 0 | 5 | 0 | 0 | 1 | `ark.partners` |
| `ark.anomaly` | `gameplay` | 5 | 0/5 (0%) | **12** | 66 | 1 | 2 | 0 | 0 | 1 | `anomaly` |
| `ark.live_art` | `live_art` | 15 | 3/15 (20%) | **3** | 2127 | 0 | 1 | 1 | 0 | 0 | `ark.live_art` |
| `ark.storage` | `platform_bridge` | 15 | 4/15 (27%) | **2** | 2 | 0 | 0 | 2 | 0 | 0 | `storage` |
| `ark.i18n` | `i18n_theme` | 11 | 4/11 (36%) | **2** | 2035 | 0 | 0 | 0 | 0 | 0 | `i18n_theme` |
| `ark.theme` | `i18n_theme` | 10 | 2/10 (20%) | **2** | 2035 | 0 | 0 | 0 | 0 | 0 | `i18n_theme` |
| `ark.history` | `lua_services` | 8 | 0/8 (0%) | **2** | 2 | 0 | 0 | 2 | 0 | 0 | `storage` |
| `ark.profile` | `lua_services` | 4 | 0/4 (0%) | **2** | 2 | 0 | 0 | 2 | 0 | 0 | `storage` |
| `ark.modes` | `modes` | 33 | 0/33 (0%) | **0** | 2130 | 0 | 0 | 0 | 0 | 0 | `ark.modes` |
| `ark.manager` | `core` | 32 | 22/32 (69%) | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `mod_discovery`, `safety` |
| `ark.replay` | `replay` | 30 | 0/30 (0%) | **0** | 2130 | 0 | 0 | 0 | 0 | 0 | `ark.replay` |
| `ark.parser` | `chart_pipeline` | 24 | 0/24 (0%) | **0** | 0 | 0 | 0 | 0 | 0 | 0 | — |
| `ark.ipc` | `lua_services` | 18 | 6/18 (33%) | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `ipc` |
| `ark.world` | `story_vn` | 18 | 0/18 (0%) | **0** | 2106 | 0 | 0 | 0 | 0 | 0 | `ark.world` |
| `ark.hooks` | `core` | 10 | 0/10 (0%) | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `registry` |
| `ark.diagnostics` | `diagnostics` | 9 | 0/9 (0%) | **0** | 713 | 0 | 0 | 0 | 0 | 0 | `ark.diagnostics` |
| `ark.registry` | `core` | 9 | 1/9 (11%) | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `registry` |
| `ark.updater` | `updater` | 7 | 0/7 (0%) | **0** | 641 | 0 | 0 | 0 | 0 | 0 | `ark.updater` |
| `ark.events` | `core` | 6 | 6/6 (100%) | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `script_host` |
| `ark` | `core` | 4 | 3/4 (75%) | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `script_host` |
| `ark.dispatch` | `core` | 2 | 1/2 (50%) | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `script_host` |
| `ark.json` | `core` | 2 | 0/2 (0%) | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `script_host` |
| `ark.wasm` | `core` | 1 | 0/1 (0%) | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `wasm_host` |

## 4. C-ABI Tables (v2.0) Ranked by Binding Cost

| C-ABI Table | Header | Methods | Direct Cost | Transitive Cost | Offsets | VTables | Symbols | Patches | Churned | Backing Component(s) |
| :--- | :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | :--- |
| `ark:geometry` | `ark_geometry_api.h` | 16 | **1486** | 1991 | 196 | 31 | 58 | 3 | 86 | `gameplay`, `chart_pipeline` |
| `ark:gameplay` | `ark_gameplay_api.h` | 32 | **1387** | 1995 | 195 | 40 | 42 | 0 | 83 | `gameplay`, `telemetry`, `timing`, `note_pipeline`, `anomaly` |
| `ark:ui_tree` | `ark_ui_tree_api.h` | 70 | **550** | 2094 | 59 | 58 | 25 | 0 | 25 | `ui_bridge`, `native_menu`, `scene_lifecycle` |
| `ark:chart_pipeline` | `ark_chart_pipeline_api.h` | 24 | **369** | 491 | 40 | 11 | 27 | 3 | 11 | `chart_pipeline`, `catalog` |
| `ark:input_pipeline` | `ark_input_pipeline_api.h` | 20 | **234** | 2023 | 43 | 4 | 8 | 0 | 1 | `input_pipeline`, `touch` |
| `ark:live_catalog` | `ark_live_catalog_api.h` | 19 | **175** | 752 | 27 | 1 | 29 | 0 | 3 | `live_catalog`, `catalog` |
| `ark:runtime_services` | `ark_runtime_services_api.h` | 60 | **141** | 641 | 21 | 0 | 15 | 0 | 3 | `c_abi_bridge`, `storage`, `registry`, `audio`, `catalog`, `vfs` |
| `ark:lifecycle` | `ark_host_lifecycle_api.h` | 9 | **79** | 446 | 7 | 1 | 10 | 0 | 2 | `ark_loader`, `scene_lifecycle`, `director_tick` |
| `ark:graphics_media` | `ark_graphics_media_api.h` | 25 | **69** | 2021 | 5 | 4 | 21 | 0 | 5 | `gfx` |
| `ark:story_vn` | `ark_story_vn_api.h` | 12 | **56** | 2181 | 3 | 8 | 0 | 1 | 2 | `ark.story` |
| `ark:partners` | `ark_partner_api.h` | 14 | **12** | 2106 | 0 | 5 | 0 | 0 | 1 | `ark.partners` |
| `ark:live_art` | `ark_live_art_api.h` | 11 | **3** | 2127 | 0 | 1 | 1 | 0 | 0 | `ark.live_art` |
| `ark:platform_bridge` | `ark_platform_bridge_api.h` | 26 | **2** | 2 | 0 | 0 | 2 | 0 | 0 | `platform_bridge`, `storage` |
| `ark:i18n_theme` | `ark_i18n_theme_api.h` | 11 | **2** | 2035 | 0 | 0 | 0 | 0 | 0 | `i18n_theme` |
| `ark_api.h` | `ark_api.h` | 30 | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `ark_loader` |
| `ark:lua_bridge` | `ark_host_lua_bridge_api.h` | 19 | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `ark_loader`, `script_host` |
| `ark:replay` | `ark_replay_api.h` | 18 | **0** | 2130 | 0 | 0 | 0 | 0 | 0 | `ark.replay` |
| `ark:hook` | `ark_host_hook_api.h` | 16 | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `ark_loader`, `registry` |
| `ark:modes` | `ark_modes_api.h` | 16 | **0** | 2130 | 0 | 0 | 0 | 0 | 0 | `ark.modes` |
| `ark:json` | `ark_host_json_api.h` | 12 | **0** | 0 | 0 | 0 | 0 | 0 | 0 | — |
| `ark:net` | `ark_net_api.h` | 12 | **0** | 0 | 0 | 0 | 0 | 0 | 0 | — |
| `ark:vfs` | `ark_host_vfs_api.h` | 11 | **0** | 54 | 0 | 0 | 0 | 0 | 0 | `ark_loader`, `vfs` |
| `ark:diagnostics` | `ark_diagnostics_api.h` | 9 | **0** | 0 | 0 | 0 | 0 | 0 | 0 | — |
| `ark:binding` | `ark_host_binding_api.h` | 8 | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `ark_loader` |
| `ark:capabilities` | `ark_capabilities_api.h` | 8 | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `ark_loader` |
| `ark:updater` | `ark_updater_api.h` | 7 | **0** | 0 | 0 | 0 | 0 | 0 | 0 | — |
| `ark:binding_meta` | `ark_host_binding_meta_api.h` | 2 | **0** | 0 | 0 | 0 | 0 | 0 | 0 | — |

## 5. Struct-Offset Concentration & Reduction Targets (Inputs for M12.6 & M12.10)

### 5.1 Struct-Offset Groups by Empirical Churn & Size

| Profile Offset Group | Total Keys | Cross-Version Churned | Attributed to Runtime/Ext |
| :--- | ---: | ---: | ---: |
| `GameplaySeams` | 196 | **100** | 167/196 |
| `CocosWidgetSlots` | 12 | **12** | 10/12 |
| `CocosCameraOffsets` | 6 | **6** | 6/6 |
| `NativeMenuOffsets` | 5 | **5** | 5/5 |
| `LiveCatalogOffsets` | 28 | **4** | 19/28 |
| `OnlineIsolationSignatures` | 9 | **4** | 6/9 |
| `CocosDrawNodeOffsets` | 4 | **4** | 4/4 |
| `AudioManagerOffsets` | 5 | **3** | 5/5 |
| `ChartCompilationSignatures` | 6 | **2** | 6/6 |
| `SongSelectSeams` | 4 | **2** | 4/4 |
| `StorySeams` | 3 | **2** | 1/3 |
| `CustomSceneFactorySignatures` | 2 | **2** | 2/2 |
| `GraphicsMediaSignatures` | 2 | **2** | 2/2 |
| `GameplayTimelineOffsets` | 8 | **1** | 6/8 |
| `GLViewImplSlots` | 1 | **1** | 0/1 |
| `CocosNodeOffsets` | 26 | **0** | 20/26 |
| `GLViewOffsets` | 11 | **0** | 11/11 |
| `CommunityMode` | 9 | **0** | 0/9 |
| `FmodProviderBgmAbi` | 8 | **0** | 7/8 |
| `DirectorOffsets` | 6 | **0** | 6/6 |
| `AdvancedInputSignatures` | 5 | **0** | 5/5 |
| `HttpClientOffsets` | 5 | **0** | 5/5 |
| `StoryVnCommandSeams` | 2 | **0** | 2/2 |
| `CocosNodeSlots` | 1 | **0** | 0/1 |

### 5.2 Raw Struct Offsets With Paired Virtual Getters (Candidate VCall Conversions)

| Raw `struct_offset` Key | Paired `vtable_slot` Getter | Direct Consumers | Churn |
| :--- | :--- | :--- | ---: |
| `CocosNodeOffsets.Rotation3D` | `CocosNodeSlots.GetRotation3D` | `note_pipeline`, `ui_bridge` | 0 |
| `CocosNodeOffsets.ScaleX` | `CocosNodeSlots.GetScaleX` | `native_menu`, `note_pipeline`, `ui_bridge` | 0 |
| `CocosNodeOffsets.ScaleY` | `CocosNodeSlots.GetScaleY` | `note_pipeline`, `ui_bridge` | 0 |
| `CocosNodeOffsets.ScaleZ` | `CocosNodeSlots.GetScaleZ` | `note_pipeline`, `ui_bridge` | 0 |
| `CocosNodeOffsets.Position` | `CocosNodeSlots.GetPositionX` | `chart_pipeline`, `gameplay`, `note_pipeline`, `ui_bridge` | 0 |
| `CocosNodeOffsets.SkewX` | `CocosNodeSlots.GetSkewX` | `ui_bridge` | 0 |
| `CocosNodeOffsets.SkewY` | `CocosNodeSlots.GetSkewY` | `ui_bridge` | 0 |
| `CocosNodeOffsets.ChildrenPtr` | `CocosNodeSlots.GetChildren` | `gameplay`, `ui_bridge` | 0 |
| `CocosNodeOffsets.Parent` | `CocosNodeSlots.GetParent` | `native_menu`, `ui_bridge` | 0 |
| `CocosNodeOffsets.Tag` | `CocosNodeSlots.GetTag` | `ui_bridge` | 0 |
| `CocosNodeOffsets.Name` | `CocosNodeSlots.GetName` | `ui_bridge` | 0 |
| `CocosNodeOffsets.Visible` | `CocosNodeSlots.IsVisible` | `chart_pipeline`, `gameplay`, `note_pipeline`, `ui_bridge` | 0 |
| `CocosNodeOffsets.IgnoreAnchorPoint` | `CocosNodeSlots.IsIgnoreAnchor` | *(0 direct runtime consumers)* | 0 |
| `CocosNodeOffsets.DisplayedOpacity` | `CocosNodeSlots.GetDisplayedOpacity` | *(0 direct runtime consumers)* | 0 |
| `CocosNodeOffsets.RealOpacity` | `CocosNodeSlots.GetOpacity` | `gameplay`, `note_pipeline`, `ui_bridge` | 0 |
| `CocosNodeOffsets.DisplayedColor` | `CocosNodeSlots.GetDisplayedColor` | *(0 direct runtime consumers)* | 0 |
| `CocosNodeOffsets.RealColor` | `CocosNodeSlots.GetColor` | `chart_pipeline`, `gameplay`, `ui_bridge` | 0 |
| `CocosNodeOffsets.CascadeColor` | `CocosNodeSlots.IsCascadeColor` | *(0 direct runtime consumers)* | 0 |
| `CocosNodeOffsets.CascadeOpacity` | `CocosNodeSlots.IsCascadeOpacity` | `ui_bridge` | 0 |
| `GameplaySeams.GameSceneIsFinishedOffset` | `GameplaySeams.GameSceneIsFinishedSlot` | `gameplay` | 1 |
| `GameplaySeams.RenderNoteLogicNoteOffset` | `GameplaySeams.RenderNoteGetLogicNoteSlot` | `chart_pipeline`, `gameplay`, `note_pipeline` | 1 |

### 5.3 High-Cost / Low-Coverage Lua Namespaces (<25% Built-in/Example Coverage; Inputs for M12.10)

- `ark.scenes` (`lua_services`, 2/10 = 20% used, direct cost=**1630**, transitive=**2033**, offsets=219, churned=92)
- `ark.song_select` (`lua_services`, 2/23 = 9% used, direct cost=**1586**, transitive=**2033**, offsets=217, churned=90)
- `ark.play` (`lua_services`, 1/6 = 17% used, direct cost=**1586**, transitive=**2033**, offsets=217, churned=90)
- `ark.results` (`lua_services`, 1/5 = 20% used, direct cost=**1586**, transitive=**2033**, offsets=217, churned=90)
- `ark.catalog` (`live_catalog`, 0/41 = 0% used, direct cost=**603**, transitive=**752**, offsets=78, churned=18)
- `ark.reflect` (`reflect`, 0/5 = 0% used, direct cost=**428**, transitive=**428**, offsets=51, churned=15)
- `ark.gfx` (`graphics_media`, 0/21 = 0% used, direct cost=**425**, transitive=**2021**, offsets=47, churned=17)
- `ark.ui.tree` (`ui_tree`, 3/26 = 12% used, direct cost=**374**, transitive=**374**, offsets=43, churned=13)
- `ark.input_pipeline` (`input_pipeline`, 0/14 = 0% used, direct cost=**372**, transitive=**2023**, offsets=59, churned=9)
- `ark.chart_pipeline` (`chart_pipeline`, 0/13 = 0% used, direct cost=**354**, transitive=**491**, offsets=37, churned=11)
- `ark.object` (`chart_pipeline`, 0/8 = 0% used, direct cost=**175**, transitive=**752**, offsets=27, churned=3)
- `ark.notes` (`gameplay`, 0/5 = 0% used, direct cost=**141**, transitive=**141**, offsets=16, churned=8)
- `ark.unlocks` (`chart_pipeline`, 0/6 = 0% used, direct cost=**99**, transitive=**242**, offsets=17, churned=2)
- `ark.charts` (`chart_pipeline`, 0/1 = 0% used, direct cost=**99**, transitive=**242**, offsets=17, churned=2)
- `ark.story` (`story_vn`, 0/44 = 0% used, direct cost=**56**, transitive=**2181**, offsets=3, churned=2)
- `ark.net` (`net`, 0/19 = 0% used, direct cost=**27**, transitive=**72**, offsets=5, churned=0)
- `ark.partners` (`partners`, 2/19 = 11% used, direct cost=**12**, transitive=**2106**, offsets=0, churned=1)
- `ark.live_art` (`live_art`, 3/15 = 20% used, direct cost=**3**, transitive=**2127**, offsets=0, churned=0)
- `ark.theme` (`i18n_theme`, 2/10 = 20% used, direct cost=**2**, transitive=**2035**, offsets=0, churned=0)
- `ark.modes` (`modes`, 0/33 = 0% used, direct cost=**0**, transitive=**2130**, offsets=0, churned=0)
- `ark.replay` (`replay`, 0/30 = 0% used, direct cost=**0**, transitive=**2130**, offsets=0, churned=0)
- `ark.world` (`story_vn`, 0/18 = 0% used, direct cost=**0**, transitive=**2106**, offsets=0, churned=0)

### 5.4 Profile Offsets With Zero Direct Runtime/Extension Consumers (65)

> Offsets below are materialized in `ResolvedBindings` / typed Views or reserved for layout tests/diagnostics, without direct runtime service call sites (prime pruning candidates when trimming cross-version burden).

- **`CocosNodeOffsets`** (6): `AnchorInPoints`, `CascadeColor`, `DisplayedColor`, `DisplayedOpacity`, `IgnoreAnchorPoint`, `RefCount`
- **`CocosNodeSlots`** (1): `SetContentSize`
- **`CocosWidgetSlots`** (2): `EnabledOffset`, `SwallowTouchesOffset`
- **`CommunityMode`** (9): `CharacterAbilityOffset`, `CharacterCanUncapOffset`, `CharacterIdOffset`, `CharacterLevelOffset`, `CharacterManagerAllCharsOffset`, `CharacterManagerOwnedIdsOffset`, `CharacterUncappedOffset`, `DifficultySongIdOffset` *(+1 more)*
- **`FmodProviderBgmAbi`** (1): `GetPositionCodeOff`
- **`GLViewImplSlots`** (1): `GetDesignResolutionSize`
- **`GameplaySeams`** (29): `GameModelDelegateOffset`, `GameSceneFlag344Offset`, `GameSceneFlag4B8Offset`, `GameSceneOverrideSpeedIntOffset`, `GameStateFinalScorePtrOffset`, `LogicArcArcTapsEndOffset`, `LogicArcColorOffset`, `LogicArcColorStateOffset` *(+21 more)*
- **`GameplayTimelineOffsets`** (2): `ClockReferenceOffset`, `GameSceneMidStartMsOffset`
- **`LiveCatalogOffsets`** (9): `CellRatingClassOffset`, `DiffRatingClassOffset`, `FavoritesByIdTreeOffset`, `PacksByIdTreeOffset`, `PacksOrderVectorOffset`, `SongsByIdTreeOffset`, `SongsByIdxTreeOffset`, `TempCatalogueSize` *(+1 more)*
- **`OnlineIsolationSignatures`** (3): `ScoreManagerClearsVecOffset`, `ScoreManagerScoresVecOffset`, `ScoreManagerShadowSize`
- **`StorySeams`** (2): `VNSceneEntryPtrOffset`, `VNSceneScriptPtrOffset`
