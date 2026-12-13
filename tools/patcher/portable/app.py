"""WebView2 desktop host for the portable patcher."""

from __future__ import annotations

import base64
import ctypes
import hashlib
import io
import os
import sys
from contextlib import redirect_stderr, redirect_stdout
from dataclasses import asdict
from pathlib import Path
from threading import Lock

import webview

from patcher.android_branding import read_icon

from .profiles import ROOT, ProfileStore, https_url, json_bytes, read_limited, write_atomic
from .releases import (
    download_release,
    load_local_release_archive,
    load_local_release_directory,
    parse_public_key,
    parse_signature,
    read_updater_config,
    release_source,
    updater_config,
)
from .workflow import (
    PatchOptions,
    Settings,
    data_directory,
    default_app_icon,
    generate_profile,
    inspect_package,
    patch_package,
    sign_update,
    toolchain_status,
    window_icon,
)

FILE_TYPES = {
    "package": "安装包 (*.apk;*.ipa)", "apk": "Android APK (*.apk)", "ipa": "iOS IPA (*.ipa)",
    "so": "Android ARM64 库 (*.so)", "dylib": "iOS ARM64 库 (*.dylib)", "dex": "桥接 DEX (*.dex)",
    "png": "PNG 图标 (*.png)", "profile": "偏移档案 (*.json)", "binary": "游戏二进制 (*.so;Arc-mobile)",
    "key": "Ed25519 公钥或更新配置 (*.json;*.txt)", "signature": "发布清单签名 (*.sig)",
    "keystore": "Android 密钥库 (*.jks;*.keystore;*.p12;*.pfx)", "config": "更新配置 (*.json)",
    "release_zip": "发布组件压缩包 (*.zip)",
}


def _path(value: str | None) -> Path | None:
    return Path(value.strip()).expanduser() if value and value.strip() else None


class DesktopAPI:
    def __init__(self, data: Path):
        self._data = data
        self._settings_path = data / "settings.json"
        self._profiles = ProfileStore(data / "profiles")
        self._package = None
        self._release = None
        self._release_source = None
        self._signature = None
        self._report = None
        self._result = None
        self._lock = Lock()
        self._log: list[str] = []
        self._window = None
        self._log_stream = _LogStream(self._log)

    def _run(self, title, operation):
        if not self._lock.acquire(blocking=False):
            raise RuntimeError("请等待当前操作完成。")
        self._log.append(f"\n{title}\n")
        try:
            with redirect_stdout(self._log_stream), redirect_stderr(self._log_stream):
                return operation()
        except Exception as exc:
            self._log.append(f"{exc}\n")
            raise
        finally:
            self._lock.release()

    def _closing(self):
        return not self._lock.locked()

    def read_log(self):
        return "".join(self._log)

    def load_settings(self):
        try:
            return {"settings": asdict(Settings.load(self._settings_path))}
        except (OSError, ValueError) as exc:
            return {"settings": asdict(Settings()), "error": f"读取配置失败：{exc}"}

    def _settings(self, values):
        defaults = asdict(Settings())
        settings = Settings(**{key: str(values.get(key, value)).strip() for key, value in defaults.items()})
        settings.timeout()
        return settings

    def save_settings(self, values):
        settings = self._settings(values)
        if settings.profile_index_url:
            https_url(settings.profile_index_url)
        if settings.release_repository:
            release_source(settings.release_repository, settings.release_tag)
        if settings.updater_public_key:
            parse_public_key(settings.updater_public_key)
        if settings.updater_manifest:
            https_url(settings.updater_manifest)
        settings.save(self._settings_path)
        return self.list_profiles(settings.profiles_directory)

    def pick(self, kind, mode="open", current=""):
        if self._lock.locked():
            return []
        dialog = {"open": webview.FileDialog.OPEN, "many": webview.FileDialog.OPEN,
                  "folder": webview.FileDialog.FOLDER, "save": webview.FileDialog.SAVE}[mode]
        path = _path(current)
        folder = path if path and path.is_dir() else path.parent if path else None
        return self._window.create_file_dialog(
            dialog, directory=str(folder) if folder and folder.is_dir() else "", allow_multiple=mode == "many",
            save_filename=path.name if path and mode == "save" else "",
            file_types=(FILE_TYPES[kind], "所有文件 (*.*)") if mode != "folder" else (),
        ) or []

    def inspect(self, filename, extra=""):
        def operation():
            package = inspect_package(Path(filename))
            if self._package is None or self._package.platform != package.platform:
                self._release = None
                self._release_source = None
            self._package = package
            self._report = None
            suffix = "-AML.apk" if package.platform == "android" else "-AML-unsigned.ipa"
            return {
                **asdict(package), "path": str(package.path), "name": package.path.name,
                "output": str(package.path.with_name(package.path.stem + suffix)),
                "profiles": self.list_profiles(extra),
            }

        return self._run("识别安装包", operation)

    def list_profiles(self, extra=""):
        result = []
        for profile in self._profiles.profiles(_path(extra)):
            platform = profile.document["platform"]
            result.append({"path": str(profile.path), "name": profile.document["profile_id"], "source": profile.source,
                           "version": profile.document["game_version"], "platform": platform, "build": profile.build_id,
                           "match": bool(self._package and profile.build_id == self._package.build_id
                                         and platform == f"{self._package.platform}-arm64"), "risk": profile.risk})
        return result

    def sync_profiles(self, values):
        settings = self._settings(values)

        def operation():
            count = self._profiles.sync(settings.profile_index_url, settings.timeout())
            return {"count": count, "profiles": self.list_profiles(settings.profiles_directory)}

        return self._run("同步偏移档案", operation)

    def import_profile(self, filename, extra=""):
        def operation():
            imported = self._profiles.import_profile(Path(filename))
            return {"selected": str(imported.path), "profiles": self.list_profiles(extra)}

        return self._run("导入偏移档案", operation)

    def generate(self, base, binary, extra):
        if not self._package:
            raise ValueError("请先选择安装包。")

        def operation():
            profile, summary, self._report = generate_profile(
                self._package, self._profiles.root / "generated", _path(base), _path(binary), _path(extra))
            return {"selected": str(profile.path), "summary": summary, "profiles": self.list_profiles(extra)}

        return self._run("生成适配档案", operation)

    def read_key(self, filename):
        key, manifest = read_updater_config(Path(filename))
        return {"key": key, "manifest": manifest}

    def preview_icon(self, filename):
        return "data:image/png;base64," + base64.b64encode(read_icon(Path(filename))).decode("ascii")

    def read_signature(self, filename=""):
        data = read_limited(Path(filename), 4096) if filename else None
        if data is not None:
            parse_signature(data)
        self._signature = data
        self._release = None
        self._release_source = None
        return Path(filename).name if filename else ""

    def _release_identity(self, settings):
        return (*release_source(settings.release_repository, settings.release_tag),
                parse_public_key(settings.updater_public_key) if settings.updater_public_key else "")

    def _release_payload(self, release, source_label, manifest=""):
        return {
            "tag": release.tag,
            "source_label": source_label,
            "verified": release.verified,
            "components": [{"name": item.name, "role": item.role} for item in release.components],
            "manifest": manifest,
        }

    def pull_release(self, values):
        if not self._package:
            raise ValueError("请先选择 APK 或 IPA。")
        settings = self._settings(values)
        repository, tag, key = identity = self._release_identity(settings)
        if self._signature and not key:
            raise ValueError("验证签名文件还需要发布者 Ed25519 公钥。")

        def operation():
            self._release = download_release(repository, tag, self._package.platform, self._data / "releases",
                                             settings.timeout(), public_key=key, signature=self._signature)
            self._release_source = ("github", identity)
            release = self._release
            manifest = (f"https://github.com/{repository}/releases/latest/download/release-manifest.json"
                        if release.manifest_url else "")
            return self._release_payload(release, "GitHub 发布资源", manifest)

        return self._run("下载 GitHub Release 组件", operation)

    def import_release_archive(self, filename, values):
        if not self._package:
            raise ValueError("请先选择 APK 或 IPA。")
        settings = self._settings(values)
        key = parse_public_key(settings.updater_public_key) if settings.updater_public_key else ""
        if self._signature and not key:
            raise ValueError("验证签名文件还需要发布者 Ed25519 公钥。")
        archive_path = Path(filename)

        def operation():
            self._release = load_local_release_archive(
                archive_path, self._package.platform, self._data / "releases",
                public_key=key, signature=self._signature,
            )
            self._release_source = ("local", str(archive_path.resolve()), key)
            return self._release_payload(self._release, "本地发布压缩包")

        return self._run("导入本地发布压缩包", operation)

    def import_release_directory(self, directory, values):
        if not self._package:
            raise ValueError("请先选择 APK 或 IPA。")
        settings = self._settings(values)
        key = parse_public_key(settings.updater_public_key) if settings.updater_public_key else ""
        if self._signature and not key:
            raise ValueError("验证签名文件还需要发布者 Ed25519 公钥。")
        dir_path = Path(directory)

        def operation():
            self._release = load_local_release_directory(
                dir_path, self._package.platform, self._data / "releases",
                public_key=key, signature=self._signature,
            )
            self._release_source = ("local", str(dir_path.resolve()), key)
            return self._release_payload(self._release, "本地发布目录")

        return self._run("导入本地发布目录", operation)

    def _updater_config(self, settings, export=True):
        if settings.updater_manifest and settings.updater_public_key:
            return updater_config(settings.updater_manifest, settings.updater_public_key, android_export=export)
        return None

    def export_updater(self, filename, values, export=True):
        config = self._updater_config(self._settings(values), export)
        if not config:
            raise ValueError("请填写更新清单地址并导入发布者公钥。")
        write_atomic(Path(filename), json_bytes(config))

    def check_tools(self, values):
        return self._run("检查工具链", lambda: toolchain_status(self._settings(values)))

    def patch(self, form, values):
        if not self._package:
            raise ValueError("请先选择 APK 或 IPA。")
        settings = self._settings(values)
        apk = self._package
        android = apk.platform == "android"
        output = _path(form.get("output"))
        if not output:
            raise ValueError("请设置输出文件。")
        if output.resolve() == apk.path.resolve():
            raise ValueError("请选择与输入不同的输出路径。")
        profile = next((p for p in self._profiles.profiles(_path(settings.profiles_directory))
                        if str(p.path) == form.get("profile") and p.build_id == apk.build_id
                        and p.document["platform"] == f"{apk.platform}-arm64"), None)
        if not profile and not self._window.create_confirmation_dialog("尚未匹配偏移档案", "继续生成时，部分功能可能受限。"):
            return None
        if output.exists() and not self._window.create_confirmation_dialog("覆盖输出文件", str(output)):
            return None

        release = {}
        selected = [form.get("remote_loader"), form.get("remote_dex"), *form.get("remote_extensions", [])]
        if self._release and any(selected):
            if self._release_source and self._release_source[0] == "github":
                if self._release_source[1] != self._release_identity(settings):
                    raise ValueError("Release 来源或公钥已修改，请重新同步组件。")
            elif self._release_source and self._release_source[0] == "local":
                current_key = parse_public_key(settings.updater_public_key) if settings.updater_public_key else ""
                if self._release_source[2] and self._release_source[2] != current_key:
                    raise ValueError("发布者公钥已修改，请重新导入发布组件。")
            release = {item.name: item for item in self._release.components}
        loader = (_path(form.get("loader")) or (release[form["remote_loader"]].path if form.get("remote_loader") in release else None)
                  or _path(settings.loader(apk.platform)))
        if not loader:
            raise ValueError("请从 Release 选择加载器或指定本地加载器。")
        extensions = {name: release[name].path for name in form.get("remote_extensions", []) if name in release}
        extensions.update((Path(path).name, Path(path)) for path in form.get("local_extensions", []))
        remote_dex = form.get("remote_dex", "")
        bridge = _path(form.get("dex")) or (release[remote_dex].path if remote_dex in release else None)
        candidates = tuple(item.path for item in release.values() if item.role == "dex") if remote_dex == "auto" else ()
        id_mode = form.get("package_mode", "default")
        package_name = "gem.arc.aml" if id_mode == "default" else form.get("package_name", "").strip()
        if id_mode == "custom" and not package_name:
            raise ValueError("请输入自定义包名或 Bundle ID。")
        icon = _path(form.get("app_icon")) or (default_app_icon() if form.get("default_icon", True) else None)
        options = PatchOptions(
            apk, output, loader, profile, list(extensions.values()), bridge_dex=bridge, bridge_candidates=candidates,
            build_bridge=bool(form.get("build_bridge")), package_name=package_name or None, keep_package_name=id_mode == "keep",
            aot_bridge=form.get("aot") or None, install_permission={"on": True, "off": False}.get(form.get("permission")),
            allow_unbootstrapped=bool(form.get("allow_unbootstrapped")), strip_plugins=bool(form.get("strip_plugins")),
            enable_file_sharing=bool(form.get("file_sharing", True)), updater_settings=self._updater_config(settings, android and form.get("update_export", True)),
            keystore=_path(form.get("keystore")), key_alias=form.get("key_alias", "arkdebug"), key_password=form.get("key_password", ""),
            app_label=form.get("app_label", "AMLoader").strip(), app_icon=icon,
            strip_assets=bool(form.get("strip_assets", False)),
            external_resource_permission={"on": True, "off": False}.get(form.get("external_resource_permission")),
        )

        def operation():
            self._result = patch_package(options, settings, self._data)
            return str(self._result)

        return self._run("生成 AML 安装包", operation)

    def sign(self, source, output, form, values):
        settings = self._settings(values)

        def operation():
            self._result = sign_update(Path(source), Path(output), settings, self._data, _path(form.get("keystore")),
                                       form.get("key_alias", "arkdebug"), form.get("key_password", ""))
            return str(self._result)

        return self._run("签名已导出的更新 APK", operation)

    def reveal(self, location):
        path = {"data": self._data, "profiles": self._profiles.root, "report": self._report,
                "output": self._result.parent if self._result else None}[location]
        if path is not None:
            if location in {"data", "profiles"}:
                path.mkdir(parents=True, exist_ok=True)
            os.startfile(path)


class _LogStream(io.TextIOBase):
    def __init__(self, messages):
        self._messages = messages

    def write(self, message):
        self._messages.append(message)
        return len(message)


def _page_html(ui: Path) -> str:
    html = (ui / "index.html").read_text(encoding="utf-8")
    style = (ui / "styles.css").read_text(encoding="utf-8")
    script = (ui / "app.js").read_text(encoding="utf-8")
    mark = (ui / "mark.png").read_bytes()
    icon = ui / "icon.png"
    preview = icon.read_bytes() if icon.is_file() and icon.stat().st_size <= 1024 * 1024 else mark
    style_hash = base64.b64encode(hashlib.sha256(style.encode("utf-8")).digest()).decode("ascii")
    script_hash = base64.b64encode(hashlib.sha256(script.encode("utf-8")).digest()).decode("ascii")
    return (html.replace("{{ARK_STYLE_HASH}}", style_hash)
            .replace("{{ARK_SCRIPT_HASH}}", script_hash)
            .replace("<!-- ARK_STYLE -->", f"<style>{style}</style>")
            .replace("<!-- ARK_SCRIPT -->", f"<script>{script}</script>")
            .replace("{{ARK_MARK}}", "data:image/png;base64," + base64.b64encode(mark).decode("ascii"))
            .replace("{{ARK_ICON}}", "data:image/png;base64," + base64.b64encode(preview).decode("ascii")))


def main():
    data = data_directory()
    if sys.platform == "win32":
        ctypes.windll.user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
    sidecar = Path(sys.executable).resolve().parent / "ui"
    bundled = ROOT / "tools/patcher/portable/ui"
    ui = sidecar if getattr(sys, "frozen", False) and (sidecar / "index.html").is_file() else bundled
    runtime = data / "toolchain/webview2"
    if (runtime / "msedgewebview2.exe").is_file():
        webview.settings["WEBVIEW2_RUNTIME_PATH"] = str(runtime)
    webview.settings["OPEN_EXTERNAL_LINKS_IN_BROWSER"] = False
    api = DesktopAPI(data)
    api._window = webview.create_window("ArkModLoader · Patcher", html=_page_html(ui), js_api=api,
                                        width=1130, height=790, min_size=(820, 580), background_color="#faf9f7", text_select=True)
    api._window.events.closing += api._closing
    api._window.events.before_show += _lock_navigation
    api._window.events.initialized += _check_renderer
    icon = window_icon()
    webview.start(gui="edgechromium", icon=str(icon) if icon else None,
                  storage_path=str(data / "webview"), private_mode=False)


def _lock_navigation(window):
    def cancel_other_documents(_sender, args):
        if str(args.Uri) != "about:blank":
            args.Cancel = True

    window.native.browser.webview.NavigationStarting += cancel_other_documents


def _check_renderer(renderer):
    if renderer != "edgechromium":
        ctypes.windll.user32.MessageBoxW(None, "需要 Microsoft Edge WebView2 Runtime 才能打开 ArkModLoader。",
                                        "ArkModLoader", 0x10)
        return False
