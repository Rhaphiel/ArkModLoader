"""Portable paths and reusable APK operations for the desktop app."""

from __future__ import annotations

import json
import os
import re
import shutil
import sys
import tempfile
import zipfile
from contextlib import contextmanager
from dataclasses import asdict, dataclass
from pathlib import Path

from patcher import ark_patcher as patcher
from patcher.macho_ipa import CPU_TYPE_ARM64, cmd_patch_ipa, inspect_ipa
from upgrade_game_version import auto_adapt_binary

from .profiles import BUILTIN_PROFILES, ROOT, Profile, json_bytes, write_atomic

BRIDGE_JAVA = ROOT / "platforms/android/java/org/arkmodloader/bridge/ArkPlatformBridge.java"
PACKAGE_LOADER = ROOT / "payload" / "libarkloader.so"
BRIDGE_CHOICES = {"关闭": "off", "自动（兼容性优先）": None, "强制开启": "on", "尽量开启": "auto"}
PERMISSION_CHOICES = {"跟随更新扩展": None, "添加安装权限": True, "不添加安装权限": False}


def default_app_icon() -> Path | None:
    sidecar = Path(sys.executable).parent / "ui/icon.png" if getattr(sys, "frozen", False) else Path(__file__).parent / "ui/icon.png"
    return next((path for path in (sidecar, ROOT / "payload/icon.png") if path.is_file()), None)


def window_icon() -> Path | None:
    path = ROOT / "payload/icon.ico"
    return path if path.is_file() else None


def data_directory() -> Path:
    if getattr(sys, "frozen", False):
        return Path(sys.executable).resolve().parent / "ArkPatcher-data"
    return ROOT / "build" / "portable-data"


@dataclass
class Settings:
    profile_index_url: str = ""
    network_timeout: str = "20"
    android_sdk: str = ""
    java_home: str = ""
    default_loader: str = ""
    profiles_directory: str = ""
    release_repository: str = ""
    release_tag: str = ""
    updater_manifest: str = ""
    updater_public_key: str = ""
    default_ios_loader: str = ""

    @classmethod
    def load(cls, path: Path) -> Settings:
        try:
            document = json.loads(path.read_bytes())
        except FileNotFoundError:
            return cls()
        if not isinstance(document, dict):
            raise ValueError("配置文件应为 JSON 对象。")
        return cls(**{key: str(document[key]) for key in asdict(cls()) if key in document})

    def save(self, path: Path) -> None:
        try:
            previous = json.loads(path.read_bytes())
        except (FileNotFoundError, ValueError):
            previous = {}
        if not isinstance(previous, dict):
            previous = {}
        write_atomic(path, json_bytes({**previous, **asdict(self)}))

    def timeout(self) -> int:
        try:
            timeout = int(self.network_timeout)
        except ValueError:
            timeout = 0
        if not 1 <= timeout <= 120:
            raise ValueError("网络超时应为 1 到 120 秒之间的整数。")
        return timeout

    def sdk_root(self) -> Path:
        if self.android_sdk.strip():
            return Path(self.android_sdk).expanduser().absolute()
        sidecar = data_directory() / "toolchain" / "sdk"
        if (sidecar / "build-tools").is_dir():
            return sidecar
        if os.environ.get("ANDROID_HOME") or os.environ.get("ANDROID_SDK_ROOT"):
            return patcher._sdk_root()
        local = Path(os.environ.get("LOCALAPPDATA", Path.home())) / "Android" / "Sdk"
        return local if local.is_dir() else patcher._sdk_root()

    def jdk_root(self) -> Path | None:
        if self.java_home.strip():
            return Path(self.java_home).expanduser().absolute()
        sidecar = data_directory() / "toolchain" / "jdk"
        if (sidecar / "bin" / "javac.exe").is_file():
            return sidecar
        current = os.environ.get("JAVA_HOME")
        if current:
            return Path(current)
        if shutil.which("javac"):
            return None
        program_files = Path(os.environ.get("ProgramFiles", r"C:\Program Files"))
        for vendor in ("Java", "Eclipse Adoptium", "Microsoft"):
            for path in sorted((program_files / vendor).glob("jdk-*"), reverse=True):
                if (path / "bin" / "javac.exe").is_file():
                    return path
        return None

    def loader(self, platform: str = "android") -> str:
        if platform == "ios":
            if self.default_ios_loader.strip():
                return self.default_ios_loader
            for path in (ROOT / "payload/libarkloader.dylib", ROOT / "build/ios-arm64-cross/libarkloader.dylib"):
                if path.is_file():
                    return str(path)
            return ""
        if self.default_loader.strip():
            return self.default_loader
        for path in (PACKAGE_LOADER, ROOT / "build/android-arm64/libarkloader.so"):
            if path.is_file():
                return str(path)
        return ""


@contextmanager
def toolchain(settings: Settings):
    overrides = {"ANDROID_HOME": str(settings.sdk_root().resolve())}
    jdk = settings.jdk_root()
    if jdk is not None:
        jdk = jdk.resolve()
        java = (jdk / "bin" / ("java.exe" if os.name == "nt" else "java")).resolve()
        if not java.is_relative_to(jdk) or not java.is_file():
            raise ValueError(f"JDK 目录缺少 java：{jdk}")
        overrides["JAVA_HOME"] = str(jdk)
    previous = {key: os.environ.get(key) for key in overrides}
    os.environ.update(overrides)
    try:
        yield
    finally:
        for key, value in previous.items():
            if value is None:
                os.environ.pop(key, None)
            else:
                os.environ[key] = value


def toolchain_status(settings: Settings) -> str:
    with toolchain(settings):
        tools = {
            "APK 对齐": patcher.find_build_tool("zipalign"),
            "APK 签名": patcher.find_build_tool("apksigner"),
            "DEX 编译器": patcher.find_build_tool("d8"),
            "Android 平台库": patcher.find_android_jar(),
            "Java": patcher.java_tool("java"),
            "Java 编译器": patcher.java_tool("javac"),
            "签名密钥工具": patcher.java_tool("keytool"),
            "NDK（兼容部分改版 APK）": patcher.find_ndk_tool("clang"),
        }
    return "\n".join(f"{label}  {path or '未找到'}" for label, path in tools.items())


@dataclass(frozen=True)
class Apk:
    path: Path
    package: str
    version_name: str
    version_code: int | str | None
    build_id: str
    platform: str = "android"
    binary_entry: str = patcher.GAME_SO_ARCNAME


def inspect_apk(path: Path) -> Apk:
    with zipfile.ZipFile(path) as source:
        try:
            manifest = patcher.inspect_manifest_bytes(source.read("AndroidManifest.xml"))
        except KeyError as exc:
            raise ValueError("APK 缺少 AndroidManifest.xml。") from exc
        build_id = patcher._inspect_apk_game_build_id(source)
        if not re.fullmatch(r"[a-f0-9]{32,64}", build_id):
            raise ValueError("未找到有效的 ARM64 游戏库 Build ID。请选择包含 arm64-v8a 游戏库的完整 APK。")
        return Apk(path, manifest["package"], manifest["version_name"], manifest["version_code"], build_id)


def inspect_package(path: Path) -> Apk:
    if path.suffix.lower() == ".apk":
        return inspect_apk(path)
    if path.suffix.lower() != ".ipa":
        raise ValueError("请选择 APK 或 IPA 文件。")
    info = inspect_ipa(path)
    if info["cputype"] != CPU_TYPE_ARM64:
        raise ValueError("请选择含 iOS ARM64 主程序的 IPA。")
    if info["cryptid"]:
        raise ValueError("请选择可供重新打包的未加密 IPA。")
    if not re.fullmatch(r"[a-f0-9]{32}", info["uuid"]):
        raise ValueError("IPA 主程序缺少有效的 Mach-O UUID。")
    return Apk(path, info["bundle_id"], info["version"], info["build"], info["uuid"], "ios",
               f"{info['app_dir']}/{info['executable']}")


def generate_profile(apk: Apk, directory: Path, base_profile: Path | None, base_binary: Path | None,
                     profiles_dir: Path | None) -> tuple[Profile, str, Path]:
    profiles_dir = profiles_dir or BUILTIN_PROFILES
    with tempfile.TemporaryDirectory(prefix="ark-profile-") as temp:
        binary = Path(temp) / Path(apk.binary_entry).name
        with zipfile.ZipFile(apk.path) as source, source.open(apk.binary_entry) as native, binary.open("wb") as dest:
            shutil.copyfileobj(native, dest)
        result = auto_adapt_binary(binary, base_profile_path=base_profile, old_binary=base_binary,
                                   profiles_dir=profiles_dir, game_version=apk.version_name, check_exact_match=False)
    if result.build_id != apk.build_id:
        raise ValueError("输入文件的版本标识已变化，请重新选择。")
    path = directory / f"{apk.build_id}.profile.json"
    report = directory / f"{apk.build_id}.report.json"
    write_atomic(report, json_bytes(result.report))
    write_atomic(path, json_bytes(result.profile))
    summary = (f"基线 {result.base_profile_id}\n"
               f"启用符号 {result.relocated_symbols}/{result.total_symbols}，停用 {result.disabled_symbols}\n"
               f"恢复虚表槽 {result.recovered_vtable_slots}，结构偏移 {result.recovered_struct_offsets}，"
               f"复核代码点位 {result.verified_code_patches}\n"
               "未确认的绑定可能导致功能降级。请核对报告和当前 APK 的实际运行结果。")
    return Profile(path, "自动生成", result.profile), summary, report


@dataclass
class PatchOptions:
    apk: Apk
    output: Path
    loader: Path
    profile: Profile | None
    mod_libraries: list[Path]
    bridge_dex: Path | None = None
    build_bridge: bool = False
    package_name: str | None = None
    keep_package_name: bool = False
    install_permission: bool | None = None
    aot_bridge: str | None = None
    keystore: Path | None = None
    key_alias: str = "arkdebug"
    key_password: str = ""
    allow_unbootstrapped: bool = False
    strip_plugins: bool = False
    enable_file_sharing: bool = True
    updater_settings: dict | None = None
    app_label: str = ""
    app_icon: Path | None = None
    bridge_candidates: tuple[Path, ...] = ()
    strip_assets: bool = False
    external_resource_permission: bool | None = None


def patch_package(options: PatchOptions, settings: Settings, data: Path) -> Path:
    if options.apk.platform == "android":
        return patch_apk(options, settings, data)
    if options.output.suffix.lower() != ".ipa" or options.output.resolve() == options.apk.path.resolve():
        raise ValueError("请选择与输入不同的 .ipa 输出路径。")
    if options.loader.name != "libarkloader.dylib" or not options.loader.is_file():
        raise ValueError("请选择有效的 libarkloader.dylib。")
    libraries = [path.name for path in options.mod_libraries]
    if len(set(libraries)) != len(libraries) or options.loader.name in libraries:
        raise ValueError("扩展库文件名重复或与加载器同名。")
    if inspect_package(options.apk.path).build_id != options.apk.build_id:
        raise ValueError("IPA UUID 已变化，请重新选择。")
    if cmd_patch_ipa(
        options.apk.path, options.loader, options.mod_libraries, options.output,
        strip_plugins=options.strip_plugins, enable_file_sharing=options.enable_file_sharing,
        profile_path=options.profile.path if options.profile else None, enable_static_bridge=options.aot_bridge != "off",
        require_static_bridge=options.aot_bridge in (None, "on"),
        bundle_id=options.package_name, keep_bundle_id=options.keep_package_name,
        profiles_dir=Path(settings.profiles_directory) if settings.profiles_directory else None,
        updater_config=json_bytes(options.updater_settings) if options.updater_settings else None,
        app_label=options.app_label, app_icon=options.app_icon,
    ) != 0:
        raise ValueError("注入失败，请查看操作日志。")
    return options.output


def sign_update(source: Path, output: Path, settings: Settings, data: Path,
                keystore: Path | None, alias: str, password: str) -> Path:
    if source.resolve() == output.resolve() or output.suffix.lower() != ".apk":
        raise ValueError("请选择与输入不同的 .apk 输出路径。")
    if keystore is not None and (not keystore.is_file() or not alias or not password):
        raise ValueError("请填写有效的签名密钥库、别名和密码。")
    inspect_apk(source)
    output.parent.mkdir(parents=True, exist_ok=True)
    with toolchain(settings), tempfile.TemporaryDirectory(prefix=".ark-sign-", dir=output.parent) as temp:
        align = patcher.find_build_tool("zipalign")
        signer = patcher.find_build_tool("apksigner")
        if not align or not signer or not patcher.java_tool("java"):
            raise ValueError("需要 Android SDK Build Tools 和 JDK。请在「配置」检查工具路径。")
        aligned, signed = Path(temp) / "aligned.apk", Path(temp) / "signed.apk"
        patcher.run_android_tool([str(align), "-f", "-P", "16", "4", str(source), str(aligned)])
        patcher.sign_android_apk(signer, aligned, signed, keystore, alias, password, data / "signing/debug.keystore", v4=False)
        os.replace(signed, output)
    return output


def patch_apk(options: PatchOptions, settings: Settings, data: Path) -> Path:
    if options.apk.path.resolve() == options.output.resolve():
        raise ValueError("输出 APK 必须使用不同路径。")
    if options.output.suffix.lower() != ".apk":
        raise ValueError("输出文件应使用 .apk 后缀。")
    if options.loader.name != "libarkloader.so" or not options.loader.is_file():
        raise ValueError("请选择有效的 libarkloader.so。")
    if options.keystore is not None and (not options.keystore.is_file() or not options.key_alias or not options.key_password):
        raise ValueError("请填写有效的签名密钥库、别名和密码。")
    if options.bridge_dex is not None and not options.bridge_dex.is_file():
        raise ValueError("找不到选定的 DEX 文件。")
    mod_names = [library.name for library in options.mod_libraries]
    if len(mod_names) != len(set(mod_names)) or options.loader.name in mod_names:
        raise ValueError("扩展库文件名重复或与加载器同名。")
    if options.profile is not None and options.profile.build_id != options.apk.build_id:
        raise ValueError("所选 Profile 与当前 APK Build ID 不一致。")
    if inspect_apk(options.apk.path).build_id != options.apk.build_id:
        raise ValueError("APK Build ID 已变化，请重新选择 APK。")
    options.output.parent.mkdir(parents=True, exist_ok=True)
    with toolchain(settings), tempfile.TemporaryDirectory(prefix=".ark-patch-", dir=options.output.parent) as temp:
        if not all(patcher.find_build_tool(tool) for tool in ("zipalign", "apksigner")) or not patcher.java_tool("java"):
            raise ValueError("需要 Android SDK Build Tools 和 JDK。请在「配置」检查工具路径。")
        work = Path(temp)
        bridge = options.bridge_dex
        include_updater = "libark_updater_ext.so" in mod_names
        for candidate in options.bridge_candidates if bridge is None else ():
            try:
                patcher.validate_bridge_dex(candidate, include_updater)
            except (OSError, ValueError):
                continue
            bridge = candidate
            break
        if bridge is not None:
            patcher.validate_bridge_dex(bridge, include_updater)
        if (options.build_bridge or include_updater) and bridge is None:
            bridge = work / "ark_platform_bridge.dex"
            if not patcher.build_platform_bridge_dex(BRIDGE_JAVA, bridge, include_updater=include_updater):
                raise ValueError("平台桥接编译失败，请检查工具链和日志。")
        result = work / options.output.name
        exit_code = patcher.cmd_patch(
            options.apk.path, options.loader, options.mod_libraries, result,
            options.keystore, options.key_alias, options.key_password, bridge,
            allow_unbootstrapped=options.allow_unbootstrapped, package_name=options.package_name,
            keep_package_name=options.keep_package_name, ensure_install_permission=options.install_permission,
            aot_bridge=options.aot_bridge, profile_path=options.profile.path if options.profile else None,
            profiles_dir=Path(settings.profiles_directory) if settings.profiles_directory else None,
            debug_keystore_path=data / "signing" / "debug.keystore", v4_signing=False,
            updater_config=json_bytes(options.updater_settings) if options.updater_settings else None,
            app_label=options.app_label, app_icon=options.app_icon,
            strip_assets=options.strip_assets,
            ensure_external_resource_permission=options.external_resource_permission,
        )
        if exit_code != 0:
            raise ValueError("注入失败，请查看操作日志。")
        os.replace(result, options.output)
    return options.output
