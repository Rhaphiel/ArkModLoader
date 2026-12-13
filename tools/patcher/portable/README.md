# ArkPatcher 绿色便携版

在 Windows x64 上解压整个目录，双击 `ArkModLoader.exe`。界面使用 Microsoft Edge WebView2 和 Windows Per‑Monitor V2 DPI 缩放。可使用本机 WebView2 Runtime，或把 x64 固定版本解压到 `ArkPatcher-data/toolchain/webview2/`，让该目录直接包含 `msedgewebview2.exe`。程序将设置、档案和 Release 缓存、生成报告和调试签名密钥保存在 `ArkPatcher-data/`。使用本机调试签名覆盖安装旧包时，继续使用原来的 `ArkPatcher-data/signing/debug.keystore`。

- **AML 注入**读取 Android APK 的包名、版本与 Build ID，或可重新打包的 iOS IPA 的 Bundle ID、版本与 Mach-O UUID。「高级参数」可调整静态桥接、扩展库、DEX 或 iOS 附加组件。Android 输出会签名，iOS 输出交给侧载工具签名。
- **发布组件与可视化扩展自选**支持三种来源：点击「**导入 ZIP**」直接导入本机 `arkmodloader-android-arm64.zip` / `arkmodloader-ios-arm64.zip`；点击「**导入目录**」选择包含 `libarkloader` 与 `libark_*_ext` 的本地 Release 目录（目录内仅含平台 ZIP 时也会自动识别）；或点击「**同步**」从配置的 GitHub Release 拉取。导入后展示全部已发现扩展（最多 8 个第一方扩展）的中文名称、文件名与实时选中计数，可直接点击卡片可视化勾选其中任意部分，或使用「**全选**」「**推荐核心**」「**清空**」快速组合；「使用本地文件」中手动添加的额外 `.so` / `.dylib` 同样支持逐项勾选启停。
- Android 的「移除源 APK 内置游戏资源（保留本次注入的加载器配置）」会省略源 APK 内置游戏 `assets/`，同时保留本次注入的 Profile 与更新配置，并在默认情况下补齐「所有文件访问」权限声明（也可在「高级参数」显式调整）。命令行对应 `ark_patcher.py patch --no-assets`。
- Android 与 iOS 均默认将包名 / Bundle ID 设为 `gem.arc.aml`、应用名设为 `AMLoader`，默认启动图标由 `Others/icon.jpg` 转成 512×512 PNG（iOS 打包期自动生成 120×120 / 180×180 / 152×152 / 167×167 透明通道压实 RGB PNG 并移除 `CFBundlePrimaryIcon.CFBundleIconName` 避免继续从 `Assets.car` 读取原版图标）。EXE 的 ICO 包含多个原生尺寸，小尺寸版本取原画中心的玫瑰。可以指定自己的 PNG 或在表单中留空应用名、取消勾选默认图标以保留原包名称与图标。Android 改图标需要 SDK 中的 `aapt2`。
- **偏移信息**可同步、导入或生成 Profile。自动适配报告列出启用和停用的符号、恢复的布局以及已核对的代码点位。生成的档案立即出现在同一 APK 的候选列表中。
- **配置**可设置档案服务器、超时、参考档案目录和默认加载器，并检查本机 Android SDK 与 JDK。常规打包需要具备 16 KB 对齐支持的 Android Build Tools、包含 `android.jar` 的 SDK 平台和 JDK。若工具链已经放在 `ArkPatcher-data/toolchain/sdk` 和 `ArkPatcher-data/toolchain/jdk`，应用会自动使用这些目录。

## 使用本地 Release 或 GitHub Release

- **本地导入（无需联网）**：选择 APK 或 IPA 后，直接点击「发布组件」右侧的「**导入 ZIP**」（导入 `arkmodloader-android-arm64.zip` 或 `arkmodloader-ios-arm64.zip`）或「**导入目录**」（导入完整的本地发布目录或构建目录），即可列出该平台的加载器、桥接 DEX 与全部独立扩展，自由勾选要打入安装包的部分扩展。若同时在「更新与签名」配置了发布者 Ed25519 公钥，本地导入也会严格验证 `release-manifest.json` 与 `.sig` 签名及 SHA-256。
- **GitHub Release 同步**：在「配置」填写公开仓库的 `owner/repo` 或具体 Release 页面地址。固定标签留空时，应用从最近的发布中挑选具备所需平台加载器的一版。打开 APK 后下载 Android ARM64 的 `.so` 和可用的桥接 DEX，打开 IPA 后下载 iOS ARM64 的 `.dylib`。完成后可可视化勾选任意扩展组合，也可与本地扩展叠加使用。

发布者可直接上传 `libarkloader.so`、`libarkloader.dylib`、`libark*_ext.so`、`libark*_ext.dylib` 和 `ark_platform_bridge.dex`。可用 `tools/release_packager.py` 生成同一 Release 的 `release-manifest.json` 和 `release-manifest.json.sig`。设置发布者公钥后，便携版要求清单签名通过并核对每个下载文件的 SHA-256。

便携版也能从 Release 直接读取下面的 Android / iOS 平台 ZIP。使用社区自更新时，将签名清单和清单中引用的散文件一并上传。

## 社区更新与签名

1. 在「更新与签名」导入 `*.pub.json` 或 `client-config.json`。签名默认读取 Release 的 `.sig`，也可导入本机 `release-manifest.json.sig` 验证同一份清单。填写可持续更新的清单地址，便携版将地址和公钥写入安装包供新版加载器首次启动时使用。
2. Android 选用 `libark_updater_ext.so` 时，便携版校验 DEX 内含 `ArkApkUpdater`，或自动编译支持自更新的 DEX。要覆盖安装旧包，首次打包与后续重签需使用同一份 APK 密钥库和别名。可导入 `.jks`、`.keystore` 或 `.p12`，也可持续使用同一便携目录的调试密钥。
3. Android 社区更新默认导出未签名 APK。将它复制回电脑，点击「签名已导出的更新 APK」，使用原密钥重签后安装。设备端已有签名配置时，可选择直接安装模式。APK 密钥库与密码只用于本机签名。iOS 更新 IPA 由所选的侧载工具签名。

通过 Release 选到较旧的加载器时，可从便携版导出公开更新配置，然后在游戏的社区自更新设置中填写清单地址与公钥。已有的游戏内更新设置在重新安装同包名应用时保留。

## 修改界面

- `ui/index.html` 定义布局和文案，`ui/styles.css` 顶部的 CSS 变量定义配色、字体和圆角，`ui/app.js` 连接表单与打包器。保留字段名称、`data-*` 属性与 `ARK_*` 资源占位，编辑后重启即可生效。
- 替换 `ui/icon.png` 可调整默认 APK 图标，`ui/mark.png` 控制侧栏图标。EXE 图标可用 `--icon` 重新构建。
- 重建到同一输出目录会保留已有的 `ui` 文件和运行数据。需要恢复时，可复制源码中的界面文件，或改名 `ui/index.html` 以使用内置界面。

## 发布档案索引

把已审核的 ARM64 `*.profile.json` 和 `profile-index.json` 放到同一 GitHub Release 或 HTTPS 静态目录。索引中的 `url` 可以是相对文件名或完整 HTTPS 地址。`sha256` 必须是发布文件原始字节的 SHA-256，例如用 PowerShell `Get-FileHash -Algorithm SHA256 <文件>` 计算。每个平台的一个 Build ID 或 UUID 在索引里只有一条记录。

```json
{
  "schema_version": 1,
  "profiles": [
    {
      "url": "android-arm64-bddf7389.profile.json",
      "sha256": "替换为对应文件的 64 位十六进制 SHA-256"
    }
  ]
}
```

在「配置」填写类似 `https://github.com/<组织>/<仓库>/releases/download/<标签>/profile-index.json` 的地址。同步成功后会切换到新缓存。云端文件来自你配置的发布方，SHA-256 用于校验下载内容，配置地址时请使用你信任的来源。

## 从源码打包

使用 Windows x64 Python 3.11 或以上版本。脚本自动创建临时虚拟环境，安装锁定的构建和 WebView2 桥接依赖，再把结果写到 `build/portable/ArkPatcher/`。运行 EXE 时无需安装 Python，无需管理员权限。Android SDK 与 JDK 由应用在运行时定位。

```powershell
python tools/patcher/portable/build_windows.py
```

默认打包 `build/android-arm64/libarkloader.so`。发布时可通过 `--loader <路径>` 指定同一源码构建并剥离调试符号的 `libarkloader.so`，或者用 `--no-loader` 在启动后手动选择加载器。`--ios-loader <路径>` 可内置 iOS 的 `libarkloader.dylib`，`--icon <路径>` 可指定构建用图像，`--output <目录>` 可指定便携目录。发给用户时请把便携目录整体打包。

## 生成 GitHub Release 文件

先按现有方式构建 Android 和 iOS。iOS 发布目标请使用 `ARK_MONOLITHIC_BUNDLE=OFF`，以便生成可单独选择的扩展。Windows 交叉编译可使用 `cmake --preset ios-arm64-cross -B build/ios-arm64-cross-release -DARK_MONOLITHIC_BUNDLE=OFF` 后执行 `cmake --build build/ios-arm64-cross-release`。

```powershell
python tools/patcher/portable/build_windows.py --release-only `
  --release-output build/github-release `
  --android-build-dir build/android-arm64 `
  --ios-build-dir build/ios-arm64-cross-release
```

- `--release-platform android` 或 `--release-platform ios` 可只构建一个平台的发布包。需要同时生成 Windows EXE 时移除 `--release-only`。
- 输出目录包括 `arkmodloader-android-arm64.zip`、`arkmodloader-ios-arm64.zip`、对应加载器和扩展的散文件，以及双端 Profile 和 `profile-index.json`。Android 桥接 DEX 默认自动生成，也可用 `--bridge-dex` 提供含 `ArkApkUpdater` 的现成 DEX。
- 如需社区自更新签名，追加 `--release-base-url https://github.com/OWNER/REPO/releases/download/TAG --release-key <本地私钥.json>`。该命令生成清单和 `.sig`，发布目录只含可公开内容。
