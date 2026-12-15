# 示例 Mod 说明

仓库 `examples/` 目录保留了 **9 个示例 Mod**（含 2 个离线 WebView 示例、6 个 v2.0.0 Lua 示例与 1 个 WebAssembly 示例 `ark.wasm_visualizer`），可用于测试加载器基础能力或作为编写 Lua / WebView / Wasm Mod 的代码参考。

> 提示：这些示例 Mod 与加载器当前对应 `3.2.0-beta`。其中 `examples/ark.chart_studio/`（**星曜曲库 v1.3.0**）已使用原生离线 WebView 重写为现代双层音游前端，`examples/ark.webview_demo/` 演示全部 WebView 模式；原 6 个 Lua 示例已全部升级至 `2.0.0` v2.x 示范范式（声明式 `mod.json` `settings`、统一 `ark.settings`、内嵌只读 `ark_stdlib`、`ark.node-ids`、`Safe Area`、`ark.ui.fields`、`Event v2`、`ark.dispatch` RPC 与 `.plist` 精灵图集）。

| 序号 | 目录名 | Mod ID | 类型 | 所需权限 | 沙箱模式 |
| :-: | :--- | :--- | :-: | :--- | :---: |
| 1 | `judgement_bar_mod` | `demo.judgement_bar` | `VIS` | `hud_overlay` | 标准模式 |
| 2 | `hitbox_visualizer_mod` | `demo.hitbox_visualizer` | `VIS` | `hud_overlay` | 标准模式 |
| 3 | `ark.arctap_sfx_patch` | `ark.arctap_sfx_patch` | `FIX` | `audio_control`, `vfs_overlay` | 标准模式 |
| 4 | `ark.practice` | `ark.practice` | `FUN` | `timeline_control`, `platform_ui`, `hud_overlay`, `audio_control` | 离线模式 |
| 5 | `ark.custom_importer` | `ark.custom_importer` | `FUN` | `custom_chart`, `platform_ui`, `file_import`, `vfs_overlay`, `hud_overlay` | 离线模式 |
| 6 | `ark.theme.gemini_hakimi` | `ark.theme.gemini_hakimi` | `VIS` | `vfs_overlay`, `hud_overlay`, `audio_control`, `song_select` | 标准模式 |
| 7 | `ark.wasm_visualizer` | `ark.wasm_visualizer` | `VIS` | `platform_ui` | 标准模式（Wasm） |
| 8 | `ark.chart_studio` | `ark.chart_studio` | `FUN` | `custom_chart`, `platform_ui`, `file_import`, `vfs_overlay`, `hud_overlay`, `song_select`, `audio_control` | 离线模式（WebView） |
| 9 | `ark.webview_demo` | `ark.webview_demo` | `VIS` | `platform_ui` | 标准模式（WebView） |

---

## 1. 判定条 (`judgement_bar_mod`)

**功能简介**：在打歌界面绘制 osu! 风格判定误差条（MAX PURE `±25ms` / PURE `±50ms` / FAR `±100ms`），底部显示 Unstable Rate（UR）与平均偏移毫秒数，支持在空白校准界面拖拽调整位置并保存。

**主要参考点**：
- **矢量绘制**：使用 `ark.ui.create_draw_node()` 与 `ark.ui.draw_solid_rect()` 绘制底板、判定区间和最近击打刻度。
- **判定事件**：监听 `ark.events.on_note_judged(function(event, stats) ... end)` 获取 `event.delta_ms`、`event.judge_type` 与 `stats.unstable_rate`。
- **拖拽校准**：通过 `ark.game.spawn_sandbox({ blank = true, suppress_finish = true })` 与 `ark.ui.register_drag_rect()` 实现位置拖拽，写入 `ark.storage` 持久化。
- **配置入口与 v2.x 范式**：使用 `mod.json` 声明式 `settings`（`show_ur` / `bg_alpha`）配合 `ark_stdlib.{event_helpers,layout_presets,theme_kit}` 实现 Safe Area 钳制、`ark.ui.fields` 场景状态与 Event v2 订阅。

---

## 2. 判定框 (`hitbox_visualizer_mod`)

**功能简介**：打歌期间以 3D 透视投影实时绘制活跃 Tap、Hold、Arc 与 ArcTap 的逻辑判定盒，并可选绘制 4K / 6K 地面触控区。

**主要参考点**：
- **C++ 批量绘制接口**：挂载 `DrawNode` 到 `ark.game.get_ui_layer()`，每帧调用 `ark.game.draw_hitboxes(draw_node, 100, lookahead, 1.5, show_lanes)` 减少 Lua 端逐帧分配。
- **配置同步与 v2.x 范式**：使用 `mod.json` 声明式 `settings`（`enabled` / `lanes` / `lookahead`）配合 `ark_stdlib.{event_helpers,theme_kit}` 实现 Event v2 预过滤、`ark.ui.fields` 场景状态管理，支持开关判定盒、轨道区以及调整 0–200ms 预览窗口。
- **生命周期清理**：使用 `ark.ui.is_valid()` 检查句柄并在 `on_scene_exit` 清空引用。

---

## 3. 修复特殊天键音频 (`ark.arctap_sfx_patch`)

**功能简介**：原版 Arcaea 通过 FMOD 加载曲目内自定义天键音效时，部分路径固定指向 APK 内的 `file:///android_asset/songs/<song_id>/<sfx>.ogg`，导致热更新目录（`cb/active/`）、VFS 覆写或导入自制曲中的天键音效无法播放。本 Mod 通过音频路径解析回调修正该行为。

**主要参考点**：
- 调用 `ark.audio.add_sfx_resolver(fn, 50)` 注册音效路径解析器。
- 查找顺序：剥离 `file:///android_asset/` 或 `assets/` 前缀后，通过 `ark.vfs.resolve_host_path(vpath)` 依次检查 VFS 挂载与宿主 `FileUtils` 搜索路径；找到则返回宿主路径，否则返回 `nil` 回退原包资源。

---

## 4. 练习模式 (`ark.practice`)

**功能简介**：为离线打歌提供练习工具，支持设置严格 A–B 循环区间、资格快照校验（`get_eligibility`）、可确认暂停预览事务（`preview_seek` / `cancel_preview`）、3 秒进场预滚、`0.25×–2.50×` 双级保调倍速与流速保持（按倍速反比补偿谱面流速），以及暂停界面的交互调节面板。

**主要参考点**：
- **离线沙箱与 `NOT SAVED`**：时间轴、预览事务和变速功能仅在离线沙箱下工作，启用后不可逆锁存 `NOT SAVED`。
- **严格分段练习与预览事务**：调用 `ark.game.get_eligibility()` 识别当前游玩模式与可用性；优先用 `ark.game.prepare_segment_strict()` 设置 A 前预备段与严格 B 截断，暂停界面调整位置时通过 `ark.game.preview_seek()` / `cancel_preview()` 执行原子预览与回滚；流速保持需要重建谱面时，示例通过 `ark.game.restart_at()` 重新载入。`ark.game.set_timing_policy()` 可启用倍速下的设备延迟校准和平滑音频同步。
- **暂停界面面板与 `2.50×` 保调**：`ark.ui.push_modal(id, opts)` 会请求取消底层活跃触点，`on_back_key` 用于关闭面板。时间轴通过 `ark.audio.extract_waveform()` 异步绘制波形，练习期间用 `ark.audio.set_pitch_preserve()` 启用最高 `2.50×` 级联双级 PitchShift 保调并通过 `ark.audio.get_rate_status()` 读取诊断状态。
- **v2.x 范式集成**：通过 `mod.json` 声明式 `settings`、`ark_stdlib.{practice_kit,layout_presets,theme_kit}` 复用时间格式化/A–B 钳制/Safe Area 计算，优先挂载 `ark:pause/root` 语义节点与 `ark.ui.fields` 状态，并经 `ark.dispatch` 注册 `ark.practice:get_range` 只读 RPC 通道供其他 Mod 查询当前练习区间。

---

## 5. 自制曲导入 (`ark.custom_importer`)

**功能简介**：支持通过 Android 系统文件选择器（SAF）或外部暂存目录导入自制曲目录/ZIP，校验媒体文件与 `songlist` / `slst` 描述后热注册到默认自定义曲包（ID 与显示名称均为 `custom`），并保留本地独立成绩；缺少 `ArkPlatformBridge` DEX 时自动回退为游戏内 Cocos2d-x 模态弹窗。

导入目录可同时包含多个 `0.aff` 至 `4.aff`。每个谱面编号须有对应的难度声明。对应编号的曲绘和 `.ogg` 可分别覆盖共享曲绘和 `base.ogg`，`preview.ogg` 可用于选曲试听。[曲库、谱面与自定义音符](/api/lua-charts-notes)

**默认曲包行为与配置项**：
- **曲包位置与免登录游玩**：默认曲包 ID 与显示名称均为 `custom`，配置 `after_pack_id = "base"` 且 `is_extend_pack = false`，默认固定排在 **Arcaea（`base`）曲包之后**；配合运行时对非官方自定义曲包/曲目的 `UserData::isPackOwned`、`UserData::isPackOwnedByPtr` 与 `UserData::isSongOwned` 判定，曲包与曲目均无锁图标、**无需登录即可直接游玩**（与官方付费内容严格隔离）。
- **自定义曲包图片导入**。在设置页或 Mod 管理器中选择 PNG/JPG 后，示例优先调用 `ark.catalog.set_pack_cover()` 更新封面，旧版宿主可通过 VFS 挂载。选择「恢复默认曲包图片」会清除当前封面并复用 `base` 封面。
- **收藏功能删除曲目开关与 v2.x 范式**：配置项「使用收藏功能删除曲目」（`favorite_delete`，**默认关闭**）迁移至 `mod.json` 声明式 `settings`，配合 `ark_stdlib.{layout_presets,event_helpers}` 实现 Safe Area 弹窗适配并经 `ark.dispatch` 暴露 `ark.custom_importer:status` RPC 状态查询。

---

## 6. Gemini 娘 · 极其星穹主题 (`ark.theme.gemini_hakimi`)

**功能简介**：面向标准模式（`type: VIS`, `sandbox: false`）的全景视觉主题与动态搭档综合示例，将搭档 #0（光 / Hikari）替换为可交互动态立绘角色「Gemini 娘（极其猫）」，并覆盖开场画面、主菜单、选歌界面、设置界面、转场门、打歌与结算视觉及点击语音互动。

**主要参考点**：
- **主题与本地化覆写**：结合 `asset_root` 优先级 VFS 贴图覆写、`ark.theme.register()` / `ark.theme.activate()` 与 `ark.i18n.set()`，支持在「满血极其猫」与「优雅星穹」两套文案风格间实时切换，无需重启游戏。[UI、图形特效与立绘](/api/lua-ui-graphics)
- **动态搭档 Live-Art 驱动**：通过 `ark.live_art.bind_background_character(0, spec)` 为主菜单搭档容器绑定分层动态立绘（呼吸起伏、微摆、陀螺仪视差、眨眼帧切换与星芒光环），在通常/觉醒/静态立绘间实时切换，并演示 `ark.ui.tree` 纯 Lua 兜底动画。
- **原声互动语音与音频解析**：利用 `ark.audio.add_sfx_resolver()` + `ark.audio.play_sfx_file()` 挂载自定义 WAV 语音库，配合 `mod.json` 声明式设置与统一 `ark.settings` 提供 `0.0–3.0` 超额增益音量调节与连击点击彩蛋。[音频、VFS 与存储设置](/api/lua-audio-storage)
- **选曲实时锐评、声明式图集与场景协同**：通过 `mod.json` 声明式 `settings`（全部 7 项配置）与 `spritesheets.gemini_ui_atlas`（将 Q 版表情与星芒按钮打包为 Cocos2d-x `.plist` 图集），结合 `ark_stdlib.{event_helpers,layout_presets,theme_kit}`、`ark:main-menu/bottom-actions` 语义锚点、Safe Area 与 `ark.ui.fields` 场景状态；同时通过 `ark.song_select.on_selection_changed()` 与 `ark.song_select.get_selection()` 实时响应曲目与难度切换，并演示 `ark.ui.csb.on_load("Character", ...)`、`ark.ui.on_pause_overlay()` 与弹窗自动遮蔽。

---

## 7. Wasm 批量顶点可视化 (`ark.wasm_visualizer`)

**功能简介**：面向标准模式（`type: VIS`）的独立 C++20 WebAssembly 示例，使用 `ark build` 编译为 `mod.wasm`，在主菜单 `ark:main-menu/bottom-actions` 下每帧一次性提交 340 个三角形（1,020 个 `ArkWasmDrawVertex` 顶点）。

**主要参考点**：
- **零逐元素表解包批量绘制**：通过 `ark_wasm_draw_replace_triangles()` 直接从 Wasm 线性内存提交顶点缓冲，较 Lua 逐多边形表提交提速 30× 以上。
- **跨端免重签工作流**：通过 `ark build --mod-dir examples/ark.wasm_visualizer`、`ark pack` 与 `ark dev --watch` 完成编译、签名打包与无线热替换。

---

## 8. 星曜曲库 (`ark.chart_studio` v1.3.0)

**功能简介**：基于 ArkModLoader 离线 **WebView 子系统** 构建的纯 WebView 现代音游风格自制谱与曲包管理器，完整覆盖双层选包/选曲、自定义分区标签管理、长按悬浮操作与 FLIP 拖放排序同步原版、高兼容单曲/多包智能导入预览、残缺 `songlist` 抢救、全属性实时编辑、单文件热替换与官方曲包原生隐藏。

**主要参考点**：
- **现代双层音游 WebView 架构**：`ui/web_shell.lua` + `web/{index.html,styles.css,app.js,art/*.jpg}` 实现 Level 1 曲包画廊（3:4 切角艺术铭牌、长按悬浮栏与拖放排序）→ Level 2 曲目舞台（悬浮钻石曲绘展台、旋转棱镜光环、5 枚斜切难度棱镜支持 Arcaea 7.3 `INS` 与缺失难度跨曲跳转、全 Side 边条与锁定置底、AFF 遥测与 `START` 启动台、可自定义别名的快捷拓展坞与顶栏显隐开关），支持浅色珠光/暮光暗色双主题、中英切换及小屏横屏/灵动岛安全区响应式布局。
- **游戏级转场、音效与音频预览**：内建主菜单 ↔ 曲库对角晶体幕帘（封窗渲染 + 150ms 栅格化保持）、曲包 ↔ 曲目对角棱镜扫光与交错滑入动效、点击晶体涟漪与 8 类可调音量晶莹合成/原生音效；`bridge/audio_preview.lua` 结合 `ark.audio.acquire_bgm_control` 实现平滑淡入循环试听与界面进度条点击跳转（`audio_seek`）。
- **桌面端一键预览**：附带 `preview.mocks.json`，运行 `python tools/ark_cli.py preview-web examples/ark.chart_studio --entry web/index.html --open` 即可在浏览器预览完整双层交互与转场动效。

---

## 9. WebView UI 演示 (`ark.webview_demo`)

**功能简介**：面向标准模式（`type: VIS`, `permissions: ["platform_ui"]`）的最小完整离线 WebView 参考 Mod，逐一演示 `ark.webview` 的全部核心能力。

**主要参考点**：
- **模态弹窗与异步 JSON-RPC**：通过 `ark.webview.open({ entry = "ui/index.html", mode = "modal" })` 打开离线弹窗并演示 `window.arkWeb.invoke` / `emit` / `on` 双向通信。
- **内置设置渲染器与透明混合场景**：演示 `ark.webview.open_settings()` 与 `ark.webview.open_scene({ mode = "hybrid_scene", transparent = true })`，详见 [离线 WebView UI 前端开发](/guide/webview-ui)。
