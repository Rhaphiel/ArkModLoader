# 沙箱隔离、权限与安全边界

ArkModLoader 设计了 Mod 分类、连接域名检测、权限检查、安全模式与 `.amod` 签名校验等机制，用于在支持离线与社区服扩展的同时，尽量降低影响官方服务器或游戏稳定性的风险。

::: warning 内部测试风险提示
当前版本（`3.2.0-beta`）的隔离规则与 Hook 拦截依赖目标版本的绑定命中情况，可能存在覆盖不全或边界缺陷。请勿在重要官方账号环境下测试改谱、变速或自定义游玩类 Mod。
:::

---

## 一、网络模式与官方服限制

`NetService` 与 `OnlineSyncIsolator` 区分以下三种网络模式（`ArkNetworkMode`）：

| 网络模式 | 说明与预期策略 |
| :--- | :--- |
| **`official`（官方服）** | 检测到游戏连接 `lowiro.com` 或 `*.lowiro.com` 时激活。限制改谱、改判、变速与自制曲成绩上报，尝试锁存 `NOT SAVED`，并阻止将外部路由规则重定向到 `*.lowiro.com`。 |
| **`community`（社区服）** | 用户配置非 `*.lowiro.com` 的社区服务器档案（`CommunityServerProfile`）时生效。 |
| **`offline`（离线模式）** | 本地离线游玩环境，允许启用练习模式、谱面编译修改、自定义 World / 段位与回放等功能。 |

### 设计底线

1. 不提供任何绕过官方 DRM、付费曲包、搭档、剧情或体力校验的功能。
2. 设计上阻止将改谱、变速、自定义音符或自制曲成绩上传至 `*.lowiro.com`。
3. 不向第三方 Mod 暴露原始 `JavaVM*`、`Activity` 或官方认证 Token 指针。

---

## 二、Mod 分类（6 类）与沙箱策略

Mod 可在 `mod.json` 的 `type` 字段声明自身类别（若运行期触发 `ModHighRiskEditEvent`，会升级标记为 `EDIT`）：

| 类别 | 含义 | 示例 | 预期策略 |
| :-: | :--- | :--- | :--- |
| **`VIS`** | 视觉 / 皮肤 / HUD 叠加 | 判定条、判定框、界面主题 | 可在标准模式运行 |
| **`FIX`** | 兼容性 / 缺陷补丁 | 修复特殊天键音频 | 可在标准模式运行（受权限检查） |
| **`HELP`** | 辅助信息显示 | 本地统计、选曲筛选辅助 | 可在标准模式运行，不干预实时判定 |
| **`FUN`** | 离线玩法扩展 | 练习模式、自制曲导入、自定义段位 | 面向离线或社区服；启用后进入离线沙箱并锁存 `NOT SAVED` |
| **`HACK`** | 玩法机制修改 | 判定窗口修改、变速等 | 限制于离线沙箱，连接官方服时拦截 |
| **`EDIT`** | 运行时高危原生编辑升级 | 修改敏感引擎状态 | 自动升级标记并触发离线沙箱与风险提示 |

在 Lua 中可通过 `ark.get_sandbox_mode()` 查询当前沙箱模式（`"standard"` 或 `"offline"`），通过 `ark.net.server_info()` 查看当前服务器分类。

---

## 三、16 项权限能力 (`permissions`)

受限 API 要求 Mod 在 `mod.json` 中声明对应权限并通过授权检查，未授权时返回 `nil` 及错误信息：

| 权限标识（Manifest） | C 枚举位标志 | 作用范围 |
| :--- | :--- | :--- |
| `vfs_overlay` | `ARK_CAP_VFS_OVERLAY` | 挂载 VFS 文件/目录覆写 |
| `hud_overlay` | `ARK_CAP_HUD_OVERLAY` | 创建与绘制游戏内 HUD / 矢量覆盖层 |
| `custom_chart` | `ARK_CAP_CUSTOM_CHART` | 注册自制曲、谱面编译钩子与自定义音符 |
| `timeline_control` | `ARK_CAP_TIMELINE_CONTROL` | 控制播放时间轴（Seek、重开、倍速等） |
| `anomaly_visual` | `ARK_CAP_ANOMALY_VISUAL` | 控制 SpecialScene 异常演出动作 |
| `story_script` | `ARK_CAP_STORY_SCRIPT` | 注册自定义剧情与 VN 脚本钩子 |
| `local_ipc` | `ARK_CAP_LOCAL_IPC` | 启动仅监听 `127.0.0.1` 的 JSON-RPC 2.0 调试服务 |
| `audio_control` | `ARK_CAP_AUDIO_CONTROL` | FMOD 音频播放控制与 SFX 路径解析器 |
| `song_select` | `ARK_CAP_SONG_SELECT` | 控制选曲列表排序与过滤行为 |
| `net_observe` | `ARK_CAP_NET_OBSERVE` | 只读观察非官方网络诊断信息 |
| `net_route` | `ARK_CAP_NET_ROUTE` | 注册面向非官方后端的 URL 前缀路由 |
| `native_hook` | `ARK_CAP_NATIVE_HOOK` | 通过 C-ABI 挂载原生 Hook |
| `platform_ui` | `ARK_CAP_PLATFORM_UI` | 调用 Android 原生弹窗、表单与提示 |
| `file_import` | `ARK_CAP_FILE_IMPORT` | 调用系统文件选择器（SAF）与 ZIP 解压导入 |
| `community_server` | `ARK_CAP_COMMUNITY_SERVER` | 管理社区服务器档案与下载非官方资源 |
| `engine_reflect` | `ARK_CAP_ENGINE_REFLECT` | 白名单受控引擎反射（`ark.reflect`）；写字段、变更调用与虚函数 Hook 强锁离线沙箱、不可逆 `NOT SAVED` 与 `*.lowiro.com` 物理阻断 |

---

## 四、Lua 沙箱、安全模式与安装回滚

### 1. Lua 5.4.7 隔离边界
- 每个用户 Mod 运行在独立 Lua VM 中（默认 16 MiB，可通过 `lua_memory_limit_mb` 声明 32 MiB，用户合计上限 80 MiB；内置 `ark.mod_manager` 使用独立 16 MiB VM），`ark.*` 以只读代理方式暴露；内置标准库 `require("ark_stdlib.*")` 以纯文本隔离加载并递归加挂只读代理表（禁止直接写与 `rawset`），绝不穿透至宿主文件系统。
- 默认移除 `os`、`io`、`package`、`debug`、`dofile`、`loadfile` 等危险标准库；持久化读写通过 `ark.storage.*` 完成（拦截路径穿越 `..`、符号链接及 `.so`/ELF/DEX 文件）。
- `ark.reflect` 仅暴露 `ArkBind` 编译期白名单元数据（`UserData`、`ScorePolicy`、`HttpClient` 等 `reflect(forbidden)` 类在代码生成期即彻底剔除，且托管 `ReflectRef` 永不泄露裸内存地址）；任何写入、变更调用或虚函数 Hook 均强锁离线沙箱、不可逆 `NOT SAVED` 与 `*.lowiro.com` 物理阻断。
- 单次脚本调用设置 **500,000 指令上限**，避免死循环长时间阻塞主线程。

### 2. 崩溃隔离与安全模式 (`CrashGuard`)
- 启动或运行期间如触发 `SIGSEGV`/`SIGABRT`，`CrashBreadcrumb` 会尽量记录当前执行归属；下次启动时 `CrashGuard` 将对应 Mod 或扩展加入隔离列表。
- 连续启动失败达到阈值后会进入**当前进程内安全模式**：仅加载内置 `ark.mod_manager` 以便用户排查；点击“退出安全模式”后需重启进程生效。

### 3. 事务化更新、整机备份恢复与原生加载前校验
- Mod 目录更新与压缩包批量导入采用同文件系统两阶段暂存目录（`.ark_tx_<seq>`）和事务日志（`mod_install_tx`），安装中途失败或进程被终止时，在下次启动通过 `recover_interrupted_installs()` 回滚到更新前状态。
- 整机备份导出与恢复（`docs/BACKUP_FORMAT.md`）采用受检目录收集、写入暂停与两阶段事务日志（`.ark_restore/pending/plan.json`），支持默认 `v1` 与可选逐文件 SHA-256 `v2` 清单；提交失败自动回滚保留原文件与存活 VM，遇到未来 `schema_version` 或内部未来 `ARKDOC` 版本时拒绝恢复并保留原件。
- 所有原生扩展在调用 `ark_mod_init()` 前必须通过 `ark_mod_min_api_version` 与宿主 C-ABI 版本校验（缺入口或不兼容即关闭句柄并报告所需与实际宿主 ABI，详见 `docs/adr/ADR-006-runtime-compatibility.md`）。

---

## 五、平台原生安全边界（Android `0400` DCL 与 iOS `CS_DEBUGGED`）

### 1. 非 Root Android `0400` 只读私有 DCL
- 默认严格关闭（`allow_unbundled_native_extensions = false`）。仅当用户在内置 Mod 管理器工具箱通过二次确认显式开启授权后，才允许加载未打包进 APK `lib/arm64-v8a/` 的原生 `.so` 扩展。
- 候选扩展必须来自已通过 Ed25519 签名（且签名公钥满足 `allow_native_code == true` 且未被 `amod_revocations.json` 吊销）、`loader_api`、`native_abi`、ELF64 AArch64 魔数与 SHA-256 完整性校验的 `.amod` 包。
- 运行期由 `PrivateNativeDclStore` 写入应用私有目录 `/data/user/0/<pkg>/files/native_cache/<sha256>.so`，严格按 `open(O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC, 0600)` → `fsync` → `close` → `chmod(0400)` → 原子 `rename` → `lstat` 核验权限位 `0400` 与当前进程 UID，并在 `dlopen` 前再次复验只读位与 SHA-256。
- 无签名整机备份导出自动跳过 `.so/.dylib/.dll/.dex` 等二进制载荷，备份恢复严禁将 `allow_unbundled_native_extensions` 从 `false` 静默提升为 `true` 并同步清理过期签名证明。

### 2. 非越狱 iOS `CS_DEBUGGED` 自适应运行态探测
- 常规免越狱 iOS 始终运行于 Apple W^X 合规的 `wx-static-bridge`（AOT 静态桥接，零运行时改码）或 `wx-vtable-only` 模式，且严格禁止从可写 `Documents/` 目录 `dlopen` 外部 `.dylib`。
- 启动与运行期通过 `dlsym(RTLD_DEFAULT, "csops")` 探测当前进程 `CS_DEBUGGED` 标志（例如 SideStore JIT / StikDebug / LiveContainer 附加调试环境）；探针失败或无调试态时默认 fail-closed。
- 仅在探测到 `CS_DEBUGGED` 时切入 `cs-debugged-hybrid` / `cs-debugged-dynamic`：AOT 静态桥接仍优先覆盖既有位点，未覆盖位点以严格两阶段 W^X（`RW` → `sys_icache_invalidate` → 单向 `RX`，全仓零 RWX）解锁动态回退，WAMR 始终维持纯解释态。
- 诊断包导出（`ark.manager.export_logs()`）自动附带脱敏的 `platform_security.json`，完整记录双端当前安全模式与开关状态。
