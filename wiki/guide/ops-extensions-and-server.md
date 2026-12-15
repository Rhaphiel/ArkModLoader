# 网络层第一方扩展：社区自更新与崩溃诊断（含服务器搭建）

ArkModLoader 在 **`ops`（网络运维）扩展组** 中提供两个**完全可选**的第一方 C-ABI 独立扩展，用于开源社区的分发更新与故障排查：

| 扩展 ID | 动态库产物 | 对外接口 | 核心职责 |
| :--- | :--- | :--- | :--- |
| **`ark.diagnostics`** | `libark_diagnostics_ext.{so,dylib}` | `ark.diagnostics.*` / `ArkDiagnosticsAPI` | 双会话启动追踪、CrashGuard + 系统崩溃采集、日志原子导出/分享、**128 KiB 断点续传 HTTPS 崩溃上报** |
| **`ark.updater`** | `libark_updater_ext.{so,dylib}` | `ark.updater.*` / `ArkUpdaterAPI` | **Ed25519 验签**社区发布清单、L1 `.amod`/Profile 零重打包热更新、L2 本机重打包（Android APK v2 重签安装 / iOS 未签名 IPA 导出与侧载交接） |

::: tip 完全可选、零耦合设计
- 两个扩展均仅依赖公开 C-ABI（`sdk/c_api/`，`v2.0+`，当前宿主 `v2.2`），**不安装它们不会对主程序、内核服务或任何其他第一方扩展/用户 Mod 产生任何影响**。
- 编译期可通过 `-DARK_EXT_OPS=OFF` 完全裁剪（所有 `*-kernel` 预设已默认关闭）；即使编译期启用，打包 APK/IPA 时省略对应的 `.so`/`.dylib`，运行时也会静默降级该扩展，其余模块照常启动。
- **CrashGuard 安全模式（Safe Mode）存活**：当其他业务 Mod 触发连续启动崩溃进入安全模式时，内核会自动跳过游戏玩法/展示扩展，但**保留已安装的 `ark.diagnostics` 与 `ark.updater`**（且网络层在安全模式下不安装任何游戏 Hook），以便用户导出崩溃日志或拉取修复版更新。若 `ops` 扩展自身发生崩溃被 CrashGuard 单独隔离，同样会被跳过以防死循环。
:::

---

## 一、功能架构与安全红线

### 1. `ark.diagnostics`（诊断日志与崩溃汇报）

- **双会话保留**：每次启动创建独立 32 位十六进制会话目录（`sessions/<session_id>/`），保留“本次 + 上一次启动”日志，自动清理更早的会话，避免存储膨胀。
- **跨平台系统崩溃采集**：
  - **内核层**：汇总 `CrashGuard` 连续崩溃计数、崩溃信号、归因 Mod 与安全模式原因。
  - **Android**：采集当前进程与上次进程 PID 过滤的 `logcat`，在 Android 11+ (API 30+) 通过 `ActivityManager.getHistoricalProcessExitReasons()` 采集上次进程异常退出记录与墓碑摘要。
  - **iOS**：通过运行时反射（无硬链接符号依赖）采集 `OSLogStore`（iOS 15+）当前进程日志与 `MXMetricManager`（iOS 14+）历史崩溃诊断载荷。
- **自选目录导出与分享（绕开受限 `Android/data`）**：支持 `ark.diagnostics.export_logs_to_picked_dir()` 与持久化自定义目录（`set_export_dir` / `get_export_dir` / `export_logs(dest_dir?)`）。未设定固定目录时，诊断面板「获取日志」与 Android/iOS **安全恢复面板**均默认呼起系统目录选择器——Android 使用 SAF `ACTION_OPEN_DOCUMENT_TREE` + `DocumentsContract.createDocument`（自动回退 `ACTION_CREATE_DOCUMENT`，**无需修改 `AndroidManifest.xml`**），iOS 使用 `UIDocumentPickerViewController` 导出模式——允许用户直接将日志导出到 `Download/` 或 iCloud/本地「文件」目录，避免受限系统禁止访问应用私有 `data` 目录。
- **断点续传 HTTPS 上报器**：将待上报崩溃报告持久化至 `pending/<32-hex>.log`，以 **128 KiB 分片**通过 `PUT /v1/reports/<id>?offset=<n>&size=<total>` 上传；支持指数退避重试、离线保留与收到 `complete: true` 回执后自动清理。
- **官方服隔离与传输安全**：强制要求 `https://`（仅允许 `127.0.0.1` / `localhost` 使用 `http://` 用于本地调试），**硬性拒绝任何指向 `*.lowiro.com` 的地址**。

### 2. `ark.updater`（开源社区自更新与本机重打包）

> **开源社区合规红线**：服务端**只托管 ArkModLoader 自身的开源构建产物**（`libarkloader.{so,dylib}`、`libark_*_ext.{so,dylib}`、`ark_platform_bridge.dex`、签名 `.amod` 扩展/Profile 包），**严禁托管任何专有游戏二进制（`libcocos2dcpp.so` / `Arc-mobile`）、完整 APK / IPA 或官方曲目资源**。

更新按变更层级分为两层：

- **L1 热更新（无需重打包 / 无需重启安装）**：
  - 适用于 Lua Mod（`mod_amod`）与新版本游戏适配档案（`profile_amod`）。
  - 下载后核验 SHA-256，调用宿主受信任 `.amod` 安装器验签落盘并触发热重载，秒级生效。
- **L2 原生二进制更新（本机流式重打包，零游戏资产分发）**：
  - **Android**：
    1. 仅下载小体积的开源 `.so` 与可选 `ark_platform_bridge.dex`（通常数 MB），逐文件校验 Ed25519 清单中的 SHA-256。
    2. 本机以 `ApplicationInfo.sourceDir`（已安装 APK）为母包，使用纯 Java 流式原样拷贝 + **16KB 页对齐**（Android 15+ 兼容）替换 `lib/arm64-v8a/libark*.so` 及 Bridge DEX 槽位（`__ARK_PLATFORM_BRIDGE_DEX__`）。
    3. 使用纯 Java **APK Signature Scheme v2** 签名器（支持 RSA / ECDSA SHA-256）重签：自动校验签名证书 SHA-256 与当前已安装应用一致（支持导入自定义 keystore，也可切换为“导出未签名 APK”交由外部签名工具处理）。
    4. 通过 `PackageInstaller.Session` 呼起系统标准覆盖安装确认界面，保留原有存档与数据。
  - **iOS**：
    1. 仅下载小体积的开源 `libark*.dylib` 并校验 SHA-256。
    2. 本机直接从 `NSBundle.mainBundle.bundlePath` 流式打包生成全新未签名 `.ipa`：替换 `Frameworks/libark*.dylib`、剥离旧 `_CodeSignature/` 与主程序 Mach-O `LC_CODE_SIGNATURE`、保留主程序 `0100755` 可执行权限、从 `ALTBundleIdentifier` 还原原始 `CFBundleIdentifier`、标记 `NSURLIsExcludedFromBackupKey = YES`（避免占用 iCloud 备份）。
    3. 按用户选择的交接模式唤起安装器：默认 `share`（系统分享面板，零权限、最稳妥，可直接“分享到 SideStore / AltStore / TrollStore / Feather / ESign”），也支持 `sidestore` / `altstore` / `trollstore`（通过本机回环 `127.0.0.1` 临时 HTTP + `beginBackgroundTask` 唤起 URL Scheme，失败自动回退至分享面板）及 `export_only`（仅导出到“文件”App）。
    4. 若目标更新需要更高版本的 AOT 静态桥接段而当前已安装母包尚未注入，客户端会提前提示用户在 PC 端用 `ark_patcher.py patch-ipa` 重新制作母包。
- **下载大小上限**：流式下载单个产物最多 128 MiB。发布清单中的产物大小超过上限时，更新器会在下载前提示。清单和签名使用各自的小文件读取限制。
- **Fail-Closed 安全校验**：
  - 清单文件 `release-manifest.json` 必须附带独立签名文件 `release-manifest.json.sig`（128 位十六进制 RFC 8032 Ed25519 签名，域分离前缀 `ARK-RELEASE-MANIFEST-V1\n`），验签失败即刻拒绝。
  - 内置 `version_code` 防降级保护（默认拒绝回退旧版本，仅允许显式传入 `allow_downgrade = true`）。
  - 每次启动自动清理上次更新残留的临时 `.apk`/`.ipa` 与暂存文件。

---

## 二、编译裁剪与打包器行为（默认包名 `gem.arc.aml`）

### 1. 编译期裁剪开关

```powershell
# 全量构建（默认包含 presentation + play + ops 全部 8 个第一方扩展）
cmake --preset android-arm64
cmake --build --preset android-arm64

# 仅禁用网络运维扩展（不构建 libark_diagnostics_ext / libark_updater_ext）
cmake --preset android-arm64 -DARK_EXT_OPS=OFF
cmake --build --preset android-arm64

# 纯内核精简预设（已默认关闭 PRESENTATION / PLAY / OPS）
cmake --preset android-arm64-kernel
cmake --build --preset android-arm64-kernel
```

### 2. Android & iOS 打包器（`ark_patcher.py`）默认改包名 / Bundle ID 与按需注入规则

为防止修改版安装包覆盖手机上已安装的官方 Arcaea，`ark_patcher.py patch`（Android）与 `ark_patcher.py patch-ipa`（iOS）**均默认将包名 / `CFBundleIdentifier` 修改为 `gem.arc.aml`**（若原包为国服 `.cn` 则自动改为 `gem.arc.aml.cn`，分别可通过 `--keep-package-name` / `--keep-bundle-id` 显式保留原标识或通过 `--package-name` / `--bundle-id` 自定义）：
- **Android**：同步更新 `AndroidManifest.xml`（包名、自定义权限前缀、Provider `authorities`、`cct.<pkg>` 等，同时展开 `.ClassName` 相对类名确保 `low.moe.AppActivity` 等 DEX/JNI 类名完整不变）、`resources.arsc` 与 `res/xml/*.xml`。
- **iOS**：更新主程序 `Info.plist` 的 `CFBundleIdentifier`、清理历史残留的 `ALTBundleIdentifier`，并同步重写未裁剪的嵌套 `PlugIns/*.appex` / `Watch/` 扩展前缀，使侧载工具与 `ark.updater` L2 自更新始终以 `gem.arc.aml` 稳定识别。

同时，打包器严格区分“默认改包名”与“仅 `ark.updater` 所需的改动”：

| 打包场景 | 包名修改 | `REQUEST_INSTALL_PACKAGES` 权限注入 | Bridge DEX 中是否包含 `ArkApkUpdater` |
| :--- | :---: | :---: | :---: |
| **不打包 `libark_updater_ext.so`**（默认） | 默认改为 `gem.arc.aml`（可 `--keep-package-name` 保留原包名） | **不注入** | **不包含**（仅编译 `ArkPlatformBridge.java`） |
| **打包 `libark_updater_ext.so`** | 默认改为 `gem.arc.aml` | **自动注入**（可 `--no-install-permission` 显式关闭） | **自动包含**（`build-bridge-dex --with-updater`） |
| **不打包运维扩展 + `--keep-package-name`** | 不修改 | **不注入**（`AndroidManifest.xml` 原样保留，逐字节不改写） | **不包含** |

示例命令对比：

```powershell
# 场景 A：不安装两个网络层扩展（仅核心 + 展示/玩法扩展）
# -> 自动改包名为 gem.arc.aml，不注入 REQUEST_INSTALL_PACKAGES，DEX 不含 ArkApkUpdater
python tools/patcher/ark_patcher.py patch `
  --apk <base.apk> `
  --loader build/android-arm64/libarkloader.so `
  --mod-so build/android-arm64/libark_live_art_ext.so `
  --mod-so build/android-arm64/libark_replay_ext.so `
  --with-platform-bridge `
  --out build/Arcaea-AML-core.apk

# 场景 B：安装诊断与自更新扩展
# -> 自动改包名为 gem.arc.aml，自动注入 REQUEST_INSTALL_PACKAGES 并编入 ArkApkUpdater
python tools/patcher/ark_patcher.py patch `
  --apk <base.apk> `
  --loader build/android-arm64/libarkloader.so `
  --mod-so build/android-arm64/libark_diagnostics_ext.so `
  --mod-so build/android-arm64/libark_updater_ext.so `
  --with-platform-bridge `
  --out build/Arcaea-AML-full.apk
```

---

## 三、在客户端设置服务器地址

两个扩展都提供了 **游戏内原生设置项**、**Lua API** 与 **C-ABI** 三种配置方式，配置会原子持久化到独立存储桶（`ark.updater` / `ark.diagnostics`），重启后保持生效。

### 1. 通过游戏内设置面板（推荐）

打开游戏内 **Mod 管理器**，在列表中找到 **「社区自更新（`ark.updater`）」** 与 **「崩溃诊断与日志（`ark.diagnostics`）」** 并点击对应的 **「配置」**（无需额外安装 Lua Mod；可在「Mod 管理器 → 配置 → 第一方扩展显示」中控制各第一方扩展是否在列表显示）：
- **「软件更新」分类（`ark.updater`）**：
  - 点击 **「配置更新源」**，在原生表单中填入：
    - `manifest_url`：发布清单 HTTPS 地址（例如 `https://github.com/<org>/<repo>/releases/latest/download/release-manifest.json` 或自建静态地址）
    - `public_key_hex`：发布者 64 位十六进制 Ed25519 公钥（来自 `*.pub.json` 中的 `public_key` 字段）
    - `mirror_url`（可选）：下载加速镜像前缀（例如 `https://mirror.example.org/`，非空时会自动拼接在远程 URL 前）
    - `ios_handoff`（仅 iOS 有效）：`share`（默认，推荐） / `sidestore` / `altstore` / `trollstore` / `export_only`
  - Android 如使用自签名密钥，可在 **「配置 Android 签名」** 中选择自定义 `.keystore` / `.jks`（或勾选“仅导出未签名 APK”）。
  - 点击 **「检查更新」** → 验证通过后点击 **「应用更新」**。
- **「诊断与日志」分类（`ark.diagnostics`）**：
  - 点击 **「配置日志接收服务器」**，在表单中填入：
    - `server_url`：接收服务根地址（例如 `https://diag.example.org`，不要带尾部斜杠）
    - `upload_token`：服务端分发的 `UPLOAD_TOKEN`（至少 32 位可见 ASCII 字符）
    - `auto_upload`：是否检测到上次异常崩溃后自动后台分片上报
  - 随时可点击 **「获取日志」**（未设固定目录时弹出系统目录选择器）、**「自选目录导出」** 或在 **「自定义导出目录」** 填写持久化目标目录（无需配置任何服务器），也可点击 **「立即上传待发报告」** 手动触发上报。

### 2. 通过 Lua 脚本快速配置

```lua
-- 配置社区更新源（请替换为你的开源社区发布地址与 Ed25519 公钥）
if ark.updater then
    local ok, err = ark.updater.configure(
        "https://releases.example.org/arkmodloader/release-manifest.json",
        "<64位十六进制Ed25519公钥>",
        "",          -- 可选 mirror_url
        "share"      -- iOS 交接方式: share | sidestore | altstore | trollstore | export_only
    )
    if ok then
        ark.updater.check()
    else
        ark.log("warn", "updater configure failed: " .. tostring(err))
    end
end

-- 配置崩溃诊断接收服务
if ark.diagnostics then
    local ok, err = ark.diagnostics.configure(
        "https://diag.example.org",
        "<至少32位的UPLOAD_TOKEN>",
        true         -- auto_upload
    )
    if not ok then
        ark.log("warn", "diagnostics configure failed: " .. tostring(err))
    end
end
```

---

## 四、如何搭建社区更新发布源服务器

更新客户端只发起标准 HTTPS `GET` 请求读取 `release-manifest.json`、`release-manifest.json.sig` 与各开源产物文件，**无需任何动态后端程序**，纯静态托管即可运行。

### 第一步：生成 Ed25519 发布签名密钥

使用仓库内置零依赖脚本 `tools/release_packager.py`（请务必妥善离线保管 `*.priv.json`，仅公开分发 `*.pub.json` 中的 64 位 `public_key`）：

```powershell
python tools/release_packager.py keygen `
  --key-id community-release-v1 `
  --publisher "My ArkModLoader Community" `
  --out-dir ./release_keys
```

生成的 `./release_keys/community-release-v1.pub.json` 中的 `public_key` 字段即填入客户端的 `public_key_hex`。

### 第二步：构建并生成带签名的发布清单

先编译 Android / iOS 目标，再准备发布目录。Android 的 `RelWithDebInfo` 构建可能超过 128 MiB。用 Android NDK 的 `llvm-strip --strip-debug` 生成发布用副本，并保留带符号的构建产物以便调试。将本次发布需要的 Android 动态库放入 `build/release-android`，再生成签名清单。

```powershell
# 准备 Android 发布用加载器。llvm-strip 可使用 NDK 中的完整路径。
New-Item -ItemType Directory -Force build/release-android | Out-Null
llvm-strip --strip-debug -o build/release-android/libarkloader.so build/android-arm64/libarkloader.so

# 1. 编译含自更新能力的 Bridge DEX（如果发布需要更新 DEX 的 Android 母包）
python tools/patcher/ark_patcher.py build-bridge-dex --with-updater --out build/ark_platform_bridge.dex

# 2. 打包发布清单与 Ed25519 签名（--copy-artifacts 会把全部可发布文件复制到 dist/artifacts/）
python tools/release_packager.py build `
  --version 3.2.0-beta `
  --channel beta `
  --notes "ArkModLoader 3.2.0-beta：原生离线 WebView UI 子系统（Android/iOS）、声明式 WebView 设置页、内置管理器 WebView 前端、桌面预览工具与星曜曲库 v1.3.0 现代音游重构" `
  --base-url https://releases.example.org/v3.2.0-beta `
  --android-build-dir build/release-android `
  --ios-build-dir build/ios-arm64-cross `
  --bridge-dex build/ark_platform_bridge.dex `
  --out-dir ./dist/v3.2.0-beta `
  --key ./release_keys/community-release-v1.priv.json `
  --copy-artifacts

# 3. 本地自检清单签名与所有产物 SHA-256
python tools/release_packager.py verify `
  ./dist/v3.2.0-beta/release-manifest.json `
  --pubkey ./release_keys/community-release-v1.pub.json `
  --artifacts-dir ./dist/v3.2.0-beta/artifacts
```

::: tip 一键全流程脚本（`tools/package_release.py`）
如需一次性完成 `llvm-strip` 裁剪、ELF/Mach-O 导出检查、Bridge DEX 构建、双端 Release ZIP 打包、GitHub Releases + 独立静态托管两套 Ed25519 签名 `release-manifest.json` 生成，以及（可选）本地品牌 `AMLoader` APK/IPA 重打包，可直接运行 `tools/package_release.py`：

```powershell
python tools/package_release.py `
  --version 3.2.0-beta `
  --channel beta `
  --android-build-dir build/android-arm64 `
  --ios-standalone-dir build/ios-arm64-standalone `
  --ios-monolithic-dir build/ios-arm64-cross `
  --out-dir Others/3.2.0-beta
```

脚本会在 `Others/3.2.0-beta/release/` 输出平铺 GitHub Releases 产物与签名清单，在 `Others/3.2.0-beta/updater/` 输出可直接同步至静态 Web 服务器的 `release-manifest.json` + `.sig` + `artifacts/` 目录（若额外传入 `--source-apk` / `--source-ipa`，还会输出品牌 `AMLoader` 安装包）。
:::

仅更新加载器内核时，将本次发布的加载器文件单独放进传给 `--android-build-dir` 或 `--ios-build-dir` 的目录。已有社区自更新能力的 Android 母包继续使用现有 Bridge DEX，生成清单时省略 `--bridge-dex`。

::: warning 内置合规护栏
`tools/release_packager.py` 会自动拒绝以下内容：
- 任何专有游戏文件（`libcocos2dcpp.so`、`Arc-mobile`、`*.apk`、`*.ipa`、`*.obb`）
- 任何指向 `*.lowiro.com` 或非 HTTPS 的远程 URL
- 大于 128 MiB 的单个产物
:::

### 第三步：部署静态更新源（二选一）

#### 方案 A：GitHub Releases（零成本推荐）

1. 将 `--base-url` 设为 `https://github.com/<owner>/<repo>/releases/download/v3.2.0-beta` 重新执行 `build`。
2. 创建 Tag `v3.2.0-beta` 的 GitHub Release，上传 `release-manifest.json`、`release-manifest.json.sig` 以及 `dist/v3.2.0-beta/artifacts/` 下的全部 `.so` / `.dylib` / `.dex` / `.amod`。
3. 将测试版标为预发布。客户端 `manifest_url` 使用该 Tag 下的清单地址。
   `https://github.com/<owner>/<repo>/releases/download/v3.2.0-beta/release-manifest.json`
   GitHub 的 `latest` 路径只选择正式发布。

#### 方案 B：自托管 Nginx / Caddy / 对象存储（R2 / S3 / OSS）

将 `release-manifest.json`、`release-manifest.json.sig` 与 `artifacts/*` 上传至静态站点目录 `/var/www/ark-releases/v3.2.0-beta/`，同时保留软链 `/var/www/ark-releases/latest/` 指向最新版本。

Nginx 参考配置：

```nginx
server {
    listen 443 ssl http2;
    server_name releases.example.org;

    ssl_certificate     /etc/letsencrypt/live/releases.example.org/fullchain.pem;
    ssl_certificate_key /etc/letsencrypt/live/releases.example.org/privkey.pem;

    root /var/www/ark-releases;
    autoindex off;

    # 清单与签名短缓存，确保客户端及时发现新版本
    location ~* \.(json|sig)$ {
        add_header Cache-Control "public, max-age=60" always;
        default_type application/json;
    }

    # 带版本号路径的二进制与 .amod 包按内容不可变长缓存
    location ~* \.(so|dylib|dex|amod)$ {
        add_header Cache-Control "public, max-age=31536000, immutable" always;
        default_type application/octet-stream;
    }
}
```

---

## 五、如何搭建崩溃日志接收服务器（`ark.diagnostics`）

### 1. 服务端 HTTP 协议规范

`ark.diagnostics` 使用**简洁、幂等、支持断点续传**的 HTTPS 分片协议：

- **上报接口（客户端调用）**：
  - `PUT /v1/reports/<report_id>?offset=<byte_offset>&size=<total_bytes>`
  - 请求头：
    - `Authorization: Bearer <UPLOAD_TOKEN>`
    - `Content-Type: application/octet-stream`
  - 约束：`<report_id>` 为 32 位小写十六进制；单片最大 `256 KiB`（客户端默认 `128 KiB`）；请求体为原始字节切片。
  - 成功响应（JSON）：
    - 未完成：`200 OK` -> `{"id":"<report_id>","next":<已接收字节数>,"complete":false}`
    - 全部完成：`201 Created`（或 `200 OK`）-> `{"id":"<report_id>","next":<total_bytes>,"complete":true}`
- **运维拉取接口（开发者使用，必须与上传 Token 隔离）**：
  - `GET /v1/reports[?after=<last_id>]`（Header `Authorization: Bearer <READ_TOKEN>`）-> 分页返回已收报告列表 `{reports: [{id, bytes, received}], after}`
  - `GET /v1/reports/<report_id>`（Header `Authorization: Bearer <READ_TOKEN>`）-> 下载完整日志并附带 `X-SHA256` 校验头。

### 2. 部署零依赖 Node.js 20+ 接收服务

下面是一份完整的零第三方依赖单文件服务端（`diag-receiver.mjs`，仅需 **Node.js >= 20**），包含恒定时间 Token 比对、分片冲突校验、单报告与总磁盘配额限制及原子落盘：

```js
// diag-receiver.mjs — ArkModLoader Diagnostics Chunked HTTPS Receiver (Node.js 20+, zero deps)
import http from 'node:http';
import { createHash, timingSafeEqual } from 'node:crypto';
import { createReadStream } from 'node:fs';
import { mkdir, open, readdir, rename, stat } from 'node:fs/promises';
import path from 'node:path';
import { pipeline } from 'node:stream/promises';

const port = Number(process.env.PORT || 8080);
const host = process.env.BIND_HOST || '127.0.0.1';
const root = path.resolve(process.env.DATA_DIR || './diag-data');
const uploadToken = process.env.UPLOAD_TOKEN || '';
const readToken = process.env.READ_TOKEN || '';
if ([uploadToken, readToken].some(t => t.length < 32 || /[^!-~]/.test(t)) || uploadToken === readToken) {
  throw new Error('Set distinct UPLOAD_TOKEN and READ_TOKEN (>= 32 printable ASCII chars)');
}
const maxReport = Number(process.env.MAX_REPORT_BYTES || 32 * 1024 * 1024);     // 单份报告上限 32 MiB
const quota = Number(process.env.MAX_STORE_BYTES || 5 * 1024 * 1024 * 1024);    // 总存储配额 5 GiB
const maxChunk = 256 * 1024;
const idRe = /^[a-f0-9]{32}$/;

await mkdir(root, { recursive: true });
const sha = s => createHash('sha256').update(s).digest();
const checkAuth = (req, tok) => timingSafeEqual(sha(req.headers.authorization || ''), sha('Bearer ' + tok));
const send = (res, status, obj) => {
  res.writeHead(status, { 'Content-Type': 'application/json', 'Cache-Control': 'no-store' });
  res.end(JSON.stringify(obj));
};
const fail = (status, msg) => Object.assign(new Error(msg), { status });
const statOpt = async p => { try { return await stat(p); } catch (e) { if (e.code !== 'ENOENT') throw e; } };

let used = 0;
for (const name of await readdir(root)) {
  if (/^[0-9a-f]{32}\.(log|part)$/.test(name)) used += (await stat(path.join(root, name))).size;
}
let queue = Promise.resolve();
const serialize = fn => { const r = queue.then(fn); queue = r.catch(() => {}); return r; };

async function appendChunk(id, offset, total, bytes) {
  const done = path.join(root, id + '.log');
  const part = path.join(root, id + '.part');
  const finalSt = await statOpt(done);
  if (finalSt && total !== finalSt.size) throw fail(409, 'report size conflict');
  const curSize = finalSt?.size ?? (await statOpt(part))?.size ?? 0;
  if (offset > curSize) return { id, next: curSize, complete: false };
  const overlap = Math.min(bytes.length, curSize - offset);
  if (overlap > 0) {
    const fh = await open(finalSt ? done : part, 'r');
    try {
      const old = Buffer.alloc(overlap);
      const { bytesRead } = await fh.read(old, 0, overlap, offset);
      if (bytesRead !== overlap || !old.equals(bytes.subarray(0, overlap))) throw fail(409, 'chunk conflict');
    } finally { await fh.close(); }
  }
  const extra = bytes.subarray(overlap);
  if (extra.length > 0) {
    if (used + extra.length > quota) throw fail(507, 'storage quota exceeded');
    const fh = await open(part, 'a', 0o600);
    try {
      await fh.writeFile(extra);
      await fh.sync();
    } finally {
      used += (await fh.stat()).size - curSize;
      await fh.close();
    }
  }
  const next = curSize + extra.length;
  if (!finalSt && next === total) await rename(part, done);
  return { id, next, complete: next === total };
}

async function route(req, res) {
  const url = new URL(req.url, 'http://localhost');
  const m = /^\/v1\/reports\/([a-f0-9]{32})$/.exec(url.pathname);
  if (req.method === 'PUT' && m) {
    if (!checkAuth(req, uploadToken)) throw fail(401, 'unauthorized');
    const intParam = k => {
      const v = url.searchParams.get(k);
      if (!/^(0|[1-9][0-9]*)$/.test(v || '')) throw fail(400, 'invalid ' + k);
      return Number(v);
    };
    const offset = intParam('offset'), total = intParam('size');
    if (total > maxReport) throw fail(413, 'report too large');
    const len = Number(req.headers['content-length']);
    if (!Number.isSafeInteger(len) || len < 1 || len > maxChunk) throw fail(413, 'invalid chunk length');
    if (offset + len > total) throw fail(400, 'invalid range');
    const bufs = [];
    for await (const c of req) bufs.push(c);
    const body = Buffer.concat(bufs);
    if (body.length !== len) throw fail(400, 'incomplete body');
    const receipt = await serialize(() => appendChunk(m[1], offset, total, body));
    return send(res, receipt.complete ? 201 : 200, receipt);
  }
  if (req.method !== 'GET' || (!m && url.pathname !== '/v1/reports')) throw fail(404, 'not found');
  if (!checkAuth(req, readToken)) throw fail(401, 'unauthorized');
  if (m) {
    const file = path.join(root, m[1] + '.log');
    const st = await statOpt(file);
    if (!st) throw fail(404, 'unknown report');
    const h = createHash('sha256');
    for await (const c of createReadStream(file)) h.update(c);
    res.writeHead(200, {
      'Content-Type': 'application/octet-stream',
      'Content-Length': st.size,
      'Content-Disposition': `attachment; filename="${m[1]}.log"`,
      'X-SHA256': h.digest('hex'),
      'Cache-Control': 'no-store'
    });
    return pipeline(createReadStream(file), res);
  }
  const after = url.searchParams.get('after') || '';
  if (after && !idRe.test(after)) throw fail(400, 'invalid cursor');
  const ids = (await readdir(root)).filter(n => n.endsWith('.log')).map(n => n.slice(0, -4))
    .filter(id => idRe.test(id) && id > after).sort();
  const reports = await Promise.all(ids.slice(0, 100).map(async id => {
    const s = await stat(path.join(root, id + '.log'));
    return { id, bytes: s.size, received: s.mtime.toISOString() };
  }));
  send(res, 200, { reports, after: ids.length > 100 ? reports.at(-1).id : null });
}

const server = http.createServer((req, res) => {
  route(req, res).catch(e => {
    if (!res.headersSent && !res.destroyed) send(res, e.status || 500, { error: e.status ? e.message : 'internal error' });
    else res.destroy();
  });
});
server.requestTimeout = 30000;
server.headersTimeout = 15000;
server.maxConnections = 64;
server.listen(port, host, () => console.log(`Diagnostics receiver listening on ${host}:${port}`));
```

### 3. 生成随机 Token 并配置 `systemd` + HTTPS 反向代理

```bash
# 1. 生成两个互不相同的 32 字节（64 位十六进制）强随机令牌
UPLOAD_TOKEN=$(openssl rand -hex 32)
READ_TOKEN=$(openssl rand -hex 32)
echo "UPLOAD_TOKEN=${UPLOAD_TOKEN}"
echo "READ_TOKEN=${READ_TOKEN}"
```

创建 `/etc/systemd/system/ark-diag-receiver.service`：

```ini
[Unit]
Description=ArkModLoader Diagnostics Receiver
After=network.target

[Service]
Type=simple
User=www-data
WorkingDirectory=/opt/ark-diag
Environment=PORT=8080
Environment=BIND_HOST=127.0.0.1
Environment=DATA_DIR=/var/lib/ark-diag
Environment=UPLOAD_TOKEN=<替换为你的UPLOAD_TOKEN>
Environment=READ_TOKEN=<替换为你的READ_TOKEN>
Environment=MAX_REPORT_BYTES=33554432
Environment=MAX_STORE_BYTES=5368709120
ExecStart=/usr/bin/node /opt/ark-diag/diag-receiver.mjs
Restart=on-failure
RestartSec=3

[Install]
WantedBy=multi-user.target
```

前置 **Caddy**（自动申请 Let's Encrypt HTTPS 证书，最简）：

```caddyfile
diag.example.org {
    request_body {
        max_size 512KB
    }
    reverse_proxy 127.0.0.1:8080
}
```

或前置 **Nginx**（含速率限制防止恶意刷写）：

```nginx
limit_req_zone $binary_remote_addr zone=diag_put:10m rate=10r/s;

server {
    listen 443 ssl http2;
    server_name diag.example.org;

    ssl_certificate     /etc/letsencrypt/live/diag.example.org/fullchain.pem;
    ssl_certificate_key /etc/letsencrypt/live/diag.example.org/privkey.pem;

    client_max_body_size 512k;

    location /v1/reports {
        limit_req zone=diag_put burst=30 nodelay;
        proxy_pass http://127.0.0.1:8080;
        proxy_http_version 1.1;
        proxy_set_header Host $host;
        proxy_read_timeout 30s;
    }
}
```

### 4. 运维拉取与排查报告

```bash
# 查看已收到的崩溃报告列表（使用 READ_TOKEN，切勿泄露给客户端）
curl -H "Authorization: Bearer ${READ_TOKEN}" https://diag.example.org/v1/reports

# 下载指定报告并校验 X-SHA256
curl -D - -H "Authorization: Bearer ${READ_TOKEN}" \
  https://diag.example.org/v1/reports/<32-hex-report-id> \
  -o crash-report.log
```

::: warning 运维安全建议
1. **`UPLOAD_TOKEN` 与 `READ_TOKEN` 必须严格分离**：`UPLOAD_TOKEN` 仅具备只写权限（用于客户端上报），`READ_TOKEN` 仅掌握在维护者手中。
2. **定期清理过期报告**：可配置 `cron` 清理超过 14/30 天的 `.log` 与 `.part` 文件（例如 `find /var/lib/ark-diag -type f -mtime +30 -delete`）。
3. **切勿直接暴露明文 HTTP**：客户端强制校验 HTTPS（除 `127.0.0.1` / `localhost` 调试外），确保 Bearer Token 与设备诊断信息全程 TLS 加密传输。
:::
