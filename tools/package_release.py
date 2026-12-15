#!/usr/bin/env python3
"""
ArkModLoader End-to-End Release Packager (Android/iOS Release + Branded APK/IPA + Community Updater).

Automates the complete release artifact pipeline from built Android & iOS binaries:
  1. Strips and verifies Android (`libark*.so`) & iOS (`libark*.dylib`) binaries via `llvm-strip`
     and `tools/patcher/ark_patcher.py verify-*`.
  2. Compiles `ark_platform_bridge.dex` (with `--with-updater` for L2 on-device repackaging).
  3. Produces `release/` ready for GitHub Releases or ArkPatcher local import:
       - `arkmodloader-android-arm64.zip` (`components.json`, `profile-index.json`, stripped `.so`s, DEX, Android profiles)
       - `arkmodloader-ios-arm64.zip` (`components.json`, `profile-index.json`, standalone stripped `.dylib`s, iOS profiles)
       - Loose stripped `.so`/`.dylib`, `ark_platform_bridge.dex`, verified `*.profile.json`, `profile-index.json`
       - Community Updater Ed25519-signed `release-manifest.json`, `release-manifest.json.sig`, and `<key_id>.pub.json`
       - `SHA256SUMS.txt`
  4. Produces `updater/` — a standalone static-hosting directory (`release-manifest.json`,
     `release-manifest.json.sig`, `<key_id>.pub.json`, and `artifacts/` containing ONLY open-source
     `.so`/`.dylib`/`.dex` payloads compliant with `tools/release_packager.py`).
  5. Optionally patches and signs branded APK (`apk/AMLoader-<apk_ver>-<version>-full.apk`) and
     monolithic unsigned IPA (`ios/Arcaea-<ipa_ver>-AMLoader-<version>-unsigned.ipa`) using
     `--app-name AMLoader` and the Patcher default icon (`tools/patcher/portable/ui/icon.png`).
  6. Generates `<out-dir>/README.md` with exact sizes, SHA-256 checksums, and updater configuration.

Usage examples:
  python tools/package_release.py --self-test
  python tools/package_release.py \\
      --android-build-dir build/lua31-android \\
      --ios-standalone-dir build/lua31-ios-standalone \\
      --ios-monolithic-dir build/lua31-ios \\
      --source-apk build/comdev-no-assets/source-7.3.1c.apk \\
      --source-ipa Others/game_binaries/OtherGameLibVersion/iOS/7.3.1/Arcaea-7.3.1-Original.ipa \\
      --out-dir Others/3.2.0-beta
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path
from typing import Any, Dict, List, Optional, Sequence, Tuple

REPO_ROOT = Path(__file__).resolve().parent.parent
TOOLS_DIR = Path(__file__).resolve().parent
PATCHER_SCRIPT = TOOLS_DIR / "patcher" / "ark_patcher.py"
DEFAULT_ICON = TOOLS_DIR / "patcher" / "portable" / "ui" / "icon.png"
DEFAULT_PROFILES_DIR = REPO_ROOT / "bindings" / "profiles"
DEFAULT_KEYSTORE = REPO_ROOT / "build" / "debug.keystore"
DEFAULT_RELEASE_REPO = "YueliForever/ArkModLoader"

if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

from amod_packager import cmd_keygen  # noqa: E402
from release_packager import (  # noqa: E402
    build_release_manifest,
    parse_version_code,
    sha256_file,
    verify_release_manifest,
)

EXPECTED_EXTENSIONS = (
    "diagnostics",
    "live_art",
    "modes",
    "partners",
    "replay",
    "story",
    "updater",
    "world",
)


def detect_loader_version(cmake_path: Path = REPO_ROOT / "CMakeLists.txt") -> str:
    text = cmake_path.read_text(encoding="utf-8", errors="ignore")
    m_proj = re.search(r"project\s*\(\s*ArkModLoader\s+VERSION\s+(\d+\.\d+\.\d+)", text)
    if not m_proj:
        return "3.2.0-beta"
    base = m_proj.group(1)
    m_str = re.search(r'set\s*\(\s*ARK_LOADER_VERSION_STRING\s+"([^"]+)"', text)
    if m_str:
        return m_str.group(1).replace("${PROJECT_VERSION}", base)
    return base


def find_llvm_strip(explicit: Optional[str] = None) -> Optional[Path]:
    if explicit:
        p = Path(explicit)
        if p.is_file():
            return p
    for name in ("llvm-strip", "llvm-strip.exe"):
        found = shutil.which(name)
        if found:
            return Path(found)
    sdk_roots = [
        os.environ.get("ANDROID_HOME", ""),
        os.environ.get("ANDROID_SDK_ROOT", ""),
        r"D:\WorkingTable\AndroidSDK\Sdk",
    ]
    for root_s in sdk_roots:
        if not root_s:
            continue
        ndk_root = Path(root_s) / "ndk"
        if not ndk_root.is_dir():
            continue
        for ndk_dir in sorted(ndk_root.iterdir(), reverse=True):
            for plat in ("windows-x86_64", "linux-x86_64", "darwin-x86_64", "darwin-arm64"):
                for exe in ("llvm-strip.exe", "llvm-strip"):
                    cand = ndk_dir / "toolchains" / "llvm" / "prebuilt" / plat / "bin" / exe
                    if cand.is_file():
                        return cand
    return None


def run_cmd(cmd: Sequence[str], *, env: Optional[Dict[str, str]] = None) -> None:
    print(f"  $ {' '.join(str(c) for c in cmd)}")
    proc = subprocess.run([str(c) for c in cmd], cwd=str(REPO_ROOT), env=env)
    if proc.returncode != 0:
        raise RuntimeError(f"Command failed (exit {proc.returncode}): {' '.join(str(c) for c in cmd)}")


def strip_binary(src: Path, dst: Path, strip_tool: Optional[Path], *, macho: bool = False) -> None:
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src, dst)
    if strip_tool is None:
        return
    flags = ["-x"] if macho else ["--strip-unneeded"]
    proc = subprocess.run([str(strip_tool), *flags, str(dst)], capture_output=True, text=True)
    if proc.returncode != 0:
        # Fallback to plain copy if strip does not support target flags
        shutil.copy2(src, dst)


def collect_platform_binaries(build_dir: Path, suffix: str) -> Tuple[Path, List[Path]]:
    loader = build_dir / f"libarkloader{suffix}"
    if not loader.is_file():
        raise FileNotFoundError(f"Missing core loader binary: {loader}")
    exts: List[Path] = []
    for ext_id in EXPECTED_EXTENSIONS:
        cand = build_dir / f"libark_{ext_id}_ext{suffix}"
        if cand.is_file():
            exts.append(cand)
    return loader, exts


def build_components_doc(platform: str, version: str, files: Sequence[Path]) -> Dict[str, Any]:
    comps: List[Dict[str, Any]] = []
    for f in files:
        digest, size = sha256_file(f)
        comps.append({"name": f.name, "size": size, "sha256": digest})
    return {
        "schema_version": 1,
        "platform": platform,
        "version": version,
        "components": comps,
    }


def build_profile_index_doc(profiles: Sequence[Path]) -> Dict[str, Any]:
    items: List[Dict[str, str]] = []
    for p in sorted(profiles, key=lambda x: x.name):
        digest, _ = sha256_file(p)
        items.append({"url": p.name, "sha256": digest})
    return {"schema_version": 1, "profiles": items}


def write_platform_release_zip(
    zip_path: Path,
    platform: str,
    version: str,
    component_files: Sequence[Path],
    profile_files: Sequence[Path],
) -> None:
    zip_path.parent.mkdir(parents=True, exist_ok=True)
    comp_bytes = (json.dumps(build_components_doc(platform, version, component_files), indent=2, ensure_ascii=False) + "\n").encode("utf-8")
    pidx_bytes = (json.dumps(build_profile_index_doc(profile_files), indent=2, ensure_ascii=False) + "\n").encode("utf-8")
    with zipfile.ZipFile(zip_path, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=6) as zf:
        zf.writestr("components.json", comp_bytes)
        zf.writestr("profile-index.json", pidx_bytes)
        for f in component_files:
            zf.write(f, f.name)
        for p in sorted(profile_files, key=lambda x: x.name):
            zf.write(p, p.name)


def write_sha256sums(directory: Path, output_file: Path) -> None:
    lines: List[str] = []
    for p in sorted(directory.iterdir(), key=lambda x: x.name):
        if not p.is_file() or p.name == output_file.name:
            continue
        digest, _ = sha256_file(p)
        lines.append(f"{digest}  {p.name}")
    output_file.write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")


def ensure_release_signing_key(explicit_key: Optional[Path], default_dir: Path, key_id: str) -> Tuple[Path, Path]:
    if explicit_key is not None:
        if not explicit_key.is_file():
            raise FileNotFoundError(f"Release signing private key not found: {explicit_key}")
        pub = explicit_key.with_name(explicit_key.name.replace(".priv.json", ".pub.json"))
        if not pub.is_file():
            raise FileNotFoundError(f"Matching release public key not found next to private key: {pub}")
        return explicit_key, pub

    default_dir.mkdir(parents=True, exist_ok=True)
    priv = default_dir / f"{key_id}.priv.json"
    pub = default_dir / f"{key_id}.pub.json"
    if priv.is_file() and pub.is_file():
        return priv, pub

    return cmd_keygen(
        key_id=key_id,
        publisher="ArkModLoader Community Release",
        out_dir=default_dir,
        allow_native=True,
        allow_profiles=True,
    )


def render_release_readme(
    *,
    version: str,
    version_code: int,
    app_name: str,
    icon_rel: str,
    apk_path: Optional[Path],
    ipa_path: Optional[Path],
    release_dir: Path,
    updater_dir: Path,
    base_url: str,
    updater_pub_doc: Dict[str, Any],
    android_ext_count: int,
    ios_ext_count: int,
) -> str:
    lines: List[str] = [
        f"# ArkModLoader {version} 发布产物说明",
        "",
        f"本目录由 `tools/package_release.py` 自动生成，汇总 ArkModLoader `{version}`（`version_code={version_code}`）的双端发布组件、社区自更新清单与品牌预打包安装包（位于 `.gitignore` 忽略目录，不纳入 Git 版本控制）。",
        "",
        "## 目录结构",
        "",
        "### 1. `release/` — 双端 GitHub Release 组件（可直接上传 GitHub Release 或导入 ArkPatcher）",
        "- **平台组件压缩包**：",
        f"  - `arkmodloader-android-arm64.zip`（去符号 `libarkloader.so`、{android_ext_count} 个第一方独立扩展、含自更新的 `ark_platform_bridge.dex` 与 Android Schema v3.1 Profiles）",
        f"  - `arkmodloader-ios-arm64.zip`（独立模式去符号 `libarkloader.dylib`、{ios_ext_count} 个第一方独立扩展与 iOS Schema v3.1 Profiles）",
        "- **散文件**：双端 `libarkloader.{so,dylib}`、各第一方独立扩展、`ark_platform_bridge.dex`、5 份 Schema v3.1 `*.profile.json`、`profile-index.json`、`SHA256SUMS.txt`。",
        "- **社区更新扩展清单（内含于 `release/` 扁平目录，可直接指向 GitHub Releases）**：`release-manifest.json`、`release-manifest.json.sig` 与发布公钥文件。",
        "",
        "### 2. `updater/` — 社区自更新扩展 (`ark.updater`) 独立静态托管格式",
        "- 仅包含开源加载器与扩展二进制（严格不含任何专有游戏文件、APK 或 IPA），可直接部署至任意 HTTPS 静态站点或 GitHub Releases：",
        f"  - 默认清单地址：`{base_url.rstrip('/')}/release-manifest.json`",
        f"  - 发布者 Key ID：`{updater_pub_doc.get('key_id', '')}`",
        f"  - Ed25519 公钥（`public_key`）：`{updater_pub_doc.get('public_key', '')}`",
        "  - 目录布局：`release-manifest.json`、`release-manifest.json.sig`、`<key_id>.pub.json` 及 `artifacts/`。",
        "",
    ]

    if apk_path and apk_path.is_file():
        apk_sha, apk_sz = sha256_file(apk_path)
        lines.extend([
            "### 3. `apk/` — Android 预打包签名 APK（完整资源）",
            f"- `{apk_path.name}`（`{apk_sz:,} B`，SHA-256：`{apk_sha}`）",
            f"  - 包名：`gem.arc.aml`；应用名：`{app_name}`；图标：`{icon_rel}`",
            f"  - 16KB 页对齐 `libarkloader.so` + 全部 **{android_ext_count} 个** 第一方独立扩展 + `ArkPlatformBridge` DEX（含 SAF 自选目录导出与 `ArkApkUpdater`）+ Bootstrap DEX + `REQUEST_INSTALL_PACKAGES` 权限",
            "",
        ])

    if ipa_path and ipa_path.is_file():
        ipa_sha, ipa_sz = sha256_file(ipa_path)
        lines.extend([
            "### 4. `ios/` — iOS 多拓展单二进制聚合未签名 IPA（完整资源）",
            f"- `{ipa_path.name}`（`{ipa_sz:,} B`，SHA-256：`{ipa_sha}`）",
            f"  - Bundle ID：`gem.arc.aml`；应用名：`{app_name}`；图标：`{icon_rel}`（自动生成多尺寸不透明图标）",
            "  - **多拓展单二进制聚合** `Frameworks/libarkloader.dylib`（`ARK_MONOLITHIC_BUNDLE=ON`，内嵌全部 8 个第一方扩展）+ AOT 静态桥接 v2 + `UIFileSharingEnabled` / `UISupportsDocumentBrowser`",
            "  - 未签名，可使用 TrollStore、AltStore / SideStore、Sideloadly、Feather 等工具重签安装。",
            "",
        ])

    lines.append("## 校验摘要（`release/SHA256SUMS.txt`）")
    lines.append("")
    lines.append("```text")
    sums_path = release_dir / "SHA256SUMS.txt"
    if sums_path.is_file():
        lines.append(sums_path.read_text(encoding="utf-8").strip())
    lines.append("```")
    lines.append("")
    return "\n".join(lines)


def run_self_test() -> int:
    with tempfile.TemporaryDirectory(prefix="ark_pkg_release_st_") as td:
        root = Path(td)
        and_dir = root / "android_build"
        ios_dir = root / "ios_build"
        prof_dir = root / "profiles"
        out_dir = root / "out"
        key_dir = root / "keys"
        for d in (and_dir, ios_dir, prof_dir):
            d.mkdir(parents=True, exist_ok=True)

        (and_dir / "libarkloader.so").write_bytes(b"\x7fELF" + b"\x00" * 128)
        (and_dir / "libark_diagnostics_ext.so").write_bytes(b"\x7fELF" + b"\x01" * 64)
        (ios_dir / "libarkloader.dylib").write_bytes(b"\xcf\xfa\xed\xfe" + b"\x00" * 128)
        (ios_dir / "libark_diagnostics_ext.dylib").write_bytes(b"\xcf\xfa\xed\xfe" + b"\x01" * 64)
        dex = root / "ark_platform_bridge.dex"
        dex.write_bytes(b"dex\n035\x00" + b"\x00" * 64)
        p_and = prof_dir / "android-arm64-deadbeef.profile.json"
        p_ios = prof_dir / "ios-arm64-feedface.profile.json"
        p_and.write_text('{"schema_version":3,"platform":"android"}\n', encoding="utf-8")
        p_ios.write_text('{"schema_version":3,"platform":"ios"}\n', encoding="utf-8")

        priv, pub = ensure_release_signing_key(None, key_dir, "ark-selftest-key")
        rel_dir = out_dir / "release"
        upd_dir = out_dir / "updater"
        rel_dir.mkdir(parents=True, exist_ok=True)

        write_platform_release_zip(
            rel_dir / "arkmodloader-android-arm64.zip",
            "android",
            "3.1.0-beta",
            [and_dir / "libarkloader.so", and_dir / "libark_diagnostics_ext.so", dex],
            [p_and],
        )
        write_platform_release_zip(
            rel_dir / "arkmodloader-ios-arm64.zip",
            "ios",
            "3.1.0-beta",
            [ios_dir / "libarkloader.dylib", ios_dir / "libark_diagnostics_ext.dylib"],
            [p_ios],
        )
        with zipfile.ZipFile(rel_dir / "arkmodloader-android-arm64.zip", "r") as zf:
            names = set(zf.namelist())
            assert {"components.json", "profile-index.json", "libarkloader.so", "ark_platform_bridge.dex", p_and.name}.issubset(names)
            comps = json.loads(zf.read("components.json").decode("utf-8"))
            assert comps["version"] == "3.1.0-beta" and len(comps["components"]) == 3

        manifest_path, sig_path = build_release_manifest(
            version="3.1.0-beta",
            version_code=parse_version_code("3.1.0-beta"),
            channel="beta",
            notes="Self-test release",
            requires_static_bridge_version=2,
            base_url="https://github.com/YueliForever/ArkModLoader/releases/download/v3.1.0-beta",
            android_build_dir=and_dir,
            ios_build_dir=ios_dir,
            bridge_dex=dex,
            profile_amods=[],
            mod_amods=[],
            out_dir=upd_dir,
            key_path=priv,
            copy_artifacts=True,
        )
        ok, errs = verify_release_manifest(manifest_path, str(pub), sig_path=sig_path, artifacts_dir=upd_dir / "artifacts")
        assert ok, f"Self-test manifest verify failed: {errs}"
        write_sha256sums(rel_dir, rel_dir / "SHA256SUMS.txt")
        assert "arkmodloader-android-arm64.zip" in (rel_dir / "SHA256SUMS.txt").read_text(encoding="utf-8")

    print("Release packager self-test: PASS (ZIP components, profile-index, SHA256SUMS, Ed25519 updater manifest)")
    return 0


def main() -> int:
    default_ver = detect_loader_version()
    ap = argparse.ArgumentParser(description="ArkModLoader End-to-End Release Packager (Release + APK + IPA + Community Updater)")
    ap.add_argument("--self-test", action="store_true", help="Run offline self-test without touching build outputs")
    ap.add_argument("--version", default=default_ver, help=f"Release version string (default: {default_ver})")
    ap.add_argument("--channel", default="beta", help="Community updater channel (default: beta)")
    ap.add_argument("--notes", default="", help="Release notes text embedded into release-manifest.json")
    ap.add_argument("--android-build-dir", type=Path, default=None, help="Android arm64 build dir containing libark*.so")
    ap.add_argument("--ios-standalone-dir", type=Path, default=None, help="iOS arm64 standalone build dir (ARK_MONOLITHIC_BUNDLE=OFF)")
    ap.add_argument("--ios-monolithic-dir", type=Path, default=None, help="iOS arm64 monolithic build dir (ARK_MONOLITHIC_BUNDLE=ON) for IPA")
    ap.add_argument("--profiles-dir", type=Path, default=DEFAULT_PROFILES_DIR, help="Verified *.profile.json directory")
    ap.add_argument("--source-apk", type=Path, default=None, help="Optional stock Android APK to patch")
    ap.add_argument("--apk-game-version", default="7.3.1c", help="Game version label for output APK name (default: 7.3.1c)")
    ap.add_argument("--source-ipa", type=Path, default=None, help="Optional stock decrypted iOS IPA to patch")
    ap.add_argument("--ipa-game-version", default="7.3.1", help="Game version label for output IPA name (default: 7.3.1)")
    ap.add_argument("--app-name", default="AMLoader", help="Display name for patched APK & IPA (default: AMLoader)")
    ap.add_argument("--app-icon", type=Path, default=DEFAULT_ICON, help=f"Icon PNG for patched APK & IPA (default: {DEFAULT_ICON})")
    ap.add_argument("--package-name", default="gem.arc.aml", help="Android package name (default: gem.arc.aml)")
    ap.add_argument("--bundle-id", default="gem.arc.aml", help="iOS CFBundleIdentifier (default: gem.arc.aml)")
    ap.add_argument("--keystore", type=Path, default=DEFAULT_KEYSTORE, help=f"Android APK keystore (default: {DEFAULT_KEYSTORE})")
    ap.add_argument("--alias", default="arkdebug", help="Android keystore alias (default: arkdebug)")
    ap.add_argument("--pass", dest="ks_pass", default="arkmodloader", help="Android keystore password")
    ap.add_argument("--base-url", default="", help="Base HTTPS URL for release-manifest.json artifacts (defaults to GitHub Releases v<version>)")
    ap.add_argument("--release-key", type=Path, default=None, help="Ed25519 .priv.json signing key for release-manifest.json")
    ap.add_argument("--release-key-id", default="ark-community-release", help="Key ID when generating a new Ed25519 release key")
    ap.add_argument("--llvm-strip", default="", help="Explicit path to llvm-strip executable")
    ap.add_argument("--no-strip", action="store_true", help="Skip binary stripping")
    ap.add_argument("--out-dir", type=Path, default=None, help="Output release directory (default: Others/<version>)")
    args = ap.parse_args()

    if args.self_test:
        return run_self_test()

    version = args.version.strip()
    out_dir = (args.out_dir or (REPO_ROOT / "Others" / version)).resolve()
    release_dir = out_dir / "release"
    updater_dir = out_dir / "updater"
    apk_dir = out_dir / "apk"
    ios_dir = out_dir / "ios"
    base_url = args.base_url.strip() or f"https://github.com/{DEFAULT_RELEASE_REPO}/releases/download/v{version}"
    notes = args.notes.strip() or f"ArkModLoader {version} community release"

    strip_tool = None if args.no_strip else find_llvm_strip(args.llvm_strip or None)
    if not args.no_strip:
        print(f"==> Using llvm-strip: {strip_tool if strip_tool else '(not found; copying unstripped)'}")

    env = dict(os.environ)
    env["PYTHONUTF8"] = "1"
    if not env.get("ANDROID_HOME") and Path(r"D:\WorkingTable\AndroidSDK\Sdk").is_dir():
        env["ANDROID_HOME"] = r"D:\WorkingTable\AndroidSDK\Sdk"

    if not args.app_icon.is_file():
        raise FileNotFoundError(f"App icon PNG not found: {args.app_icon}")

    release_dir.mkdir(parents=True, exist_ok=True)
    updater_dir.mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory(prefix="ark_pkg_stage_") as td:
        stage = Path(td)
        stage_android = stage / "android"
        stage_ios_standalone = stage / "ios_standalone"
        stage_ios_mono = stage / "ios_mono"

        android_files: List[Path] = []
        ios_standalone_files: List[Path] = []
        ios_mono_loader: Optional[Path] = None
        bridge_dex: Optional[Path] = None
        android_ext_count = 0
        ios_ext_count = 0

        # 1. Strip & verify Android binaries + build ArkPlatformBridge DEX (with updater)
        if args.android_build_dir:
            print(f"\n==> [1/6] Staging & verifying Android arm64 binaries from {args.android_build_dir}")
            loader_src, ext_srcs = collect_platform_binaries(args.android_build_dir, ".so")
            loader_dst = stage_android / loader_src.name
            strip_binary(loader_src, loader_dst, strip_tool, macho=False)
            run_cmd([sys.executable, str(PATCHER_SCRIPT), "verify-loader", str(loader_dst)], env=env)
            android_files.append(loader_dst)
            for ext_src in ext_srcs:
                ext_dst = stage_android / ext_src.name
                strip_binary(ext_src, ext_dst, strip_tool, macho=False)
                run_cmd([sys.executable, str(PATCHER_SCRIPT), "verify-extension", str(ext_dst)], env=env)
                android_files.append(ext_dst)
            android_ext_count = len(ext_srcs)

            bridge_dex = stage / "ark_platform_bridge.dex"
            run_cmd(
                [sys.executable, str(PATCHER_SCRIPT), "build-bridge-dex", "--with-updater", "--out", str(bridge_dex)],
                env=env,
            )

        # 2. Strip & verify iOS standalone binaries (for release ZIP + community updater)
        if args.ios_standalone_dir:
            print(f"\n==> [2/6] Staging & verifying iOS arm64 standalone binaries from {args.ios_standalone_dir}")
            loader_src, ext_srcs = collect_platform_binaries(args.ios_standalone_dir, ".dylib")
            loader_dst = stage_ios_standalone / loader_src.name
            strip_binary(loader_src, loader_dst, strip_tool, macho=True)
            run_cmd([sys.executable, str(PATCHER_SCRIPT), "verify-loader", str(loader_dst)], env=env)
            ios_standalone_files.append(loader_dst)
            for ext_src in ext_srcs:
                ext_dst = stage_ios_standalone / ext_src.name
                strip_binary(ext_src, ext_dst, strip_tool, macho=True)
                run_cmd([sys.executable, str(PATCHER_SCRIPT), "verify-extension", str(ext_dst)], env=env)
                ios_standalone_files.append(ext_dst)
            ios_ext_count = len(ext_srcs)

        # 3. Strip & verify iOS monolithic binary (for single-dylib unsigned IPA)
        if args.ios_monolithic_dir:
            print(f"\n==> [3/6] Staging & verifying iOS arm64 monolithic loader from {args.ios_monolithic_dir}")
            mono_src = args.ios_monolithic_dir / "libarkloader.dylib"
            if not mono_src.is_file():
                raise FileNotFoundError(f"Missing monolithic iOS loader: {mono_src}")
            ios_mono_loader = stage_ios_mono / "libarkloader.dylib"
            strip_binary(mono_src, ios_mono_loader, strip_tool, macho=True)
            run_cmd([sys.executable, str(PATCHER_SCRIPT), "verify-loader", str(ios_mono_loader)], env=env)

        # 4. Assemble release/ archives, loose files, profiles, and profile-index.json
        print(f"\n==> [4/6] Assembling dual-platform release bundle under {release_dir}")
        all_profiles = sorted(args.profiles_dir.glob("*.profile.json"))
        and_profiles = [p for p in all_profiles if p.name.startswith("android-")]
        ios_profiles = [p for p in all_profiles if p.name.startswith("ios-")]

        for p in all_profiles:
            shutil.copy2(p, release_dir / p.name)
        (release_dir / "profile-index.json").write_text(
            json.dumps(build_profile_index_doc(all_profiles), indent=2, ensure_ascii=False) + "\n",
            encoding="utf-8",
            newline="\n",
        )

        if android_files and bridge_dex:
            and_zip_files = [*android_files, bridge_dex]
            write_platform_release_zip(
                release_dir / "arkmodloader-android-arm64.zip",
                "android",
                version,
                and_zip_files,
                and_profiles,
            )
            for f in and_zip_files:
                shutil.copy2(f, release_dir / f.name)

        if ios_standalone_files:
            write_platform_release_zip(
                release_dir / "arkmodloader-ios-arm64.zip",
                "ios",
                version,
                ios_standalone_files,
                ios_profiles,
            )
            for f in ios_standalone_files:
                shutil.copy2(f, release_dir / f.name)

        # 5. Generate & verify Community Updater (ark.updater) signed release manifest
        print(f"\n==> [5/6] Generating Ed25519-signed community updater release manifest (base_url={base_url})")
        priv_key, pub_key = ensure_release_signing_key(
            args.release_key,
            REPO_ROOT / "Others" / "release_keys" / "community-release",
            args.release_key_id,
        )
        vc = parse_version_code(version)
        upd_manifest, upd_sig = build_release_manifest(
            version=version,
            version_code=vc,
            channel=args.channel,
            notes=notes,
            requires_static_bridge_version=2,
            base_url=base_url,
            android_build_dir=stage_android if android_files else None,
            ios_build_dir=stage_ios_standalone if ios_standalone_files else None,
            bridge_dex=bridge_dex,
            profile_amods=[],
            mod_amods=[],
            out_dir=updater_dir,
            key_path=priv_key,
            copy_artifacts=True,
        )
        ok_u, errs_u = verify_release_manifest(upd_manifest, str(pub_key), sig_path=upd_sig, artifacts_dir=updater_dir / "artifacts")
        if not ok_u:
            raise RuntimeError(f"Updater manifest verification failed: {errs_u}")
        shutil.copy2(pub_key, updater_dir / pub_key.name)

        # Mirror verified manifest, signature, and public key into release/ (flat GitHub Release upload ready)
        shutil.copy2(upd_manifest, release_dir / "release-manifest.json")
        shutil.copy2(upd_sig, release_dir / "release-manifest.json.sig")
        shutil.copy2(pub_key, release_dir / pub_key.name)
        ok_r, errs_r = verify_release_manifest(
            release_dir / "release-manifest.json",
            str(release_dir / pub_key.name),
            sig_path=release_dir / "release-manifest.json.sig",
            artifacts_dir=release_dir,
        )
        if not ok_r:
            raise RuntimeError(f"Release-dir manifest verification failed: {errs_r}")

        write_sha256sums(release_dir, release_dir / "SHA256SUMS.txt")
        print("  [PASS] Community updater release-manifest.json + Ed25519 signature verified in both release/ and updater/")

        # 6. Patch branded APK & monolithic IPA (AMLoader + Patcher default icon)
        apk_out: Optional[Path] = None
        ipa_out: Optional[Path] = None

        if args.source_apk:
            if not android_files or not bridge_dex:
                raise RuntimeError("--source-apk requires --android-build-dir")
            print(f"\n==> [6a/6] Patching branded Android APK ({args.app_name}, icon={args.app_icon.name})")
            apk_dir.mkdir(parents=True, exist_ok=True)
            apk_out = apk_dir / f"{args.app_name}-{args.apk_game_version}-{version}-full.apk"
            patch_cmd = [
                sys.executable,
                str(PATCHER_SCRIPT),
                "patch",
                "--apk", str(args.source_apk),
                "--loader", str(android_files[0]),
                "--bridge-dex", str(bridge_dex),
                "--package-name", args.package_name,
                "--app-name", args.app_name,
                "--app-icon", str(args.app_icon),
                "--keystore", str(args.keystore),
                "--alias", args.alias,
                "--pass", args.ks_pass,
                "--out", str(apk_out),
            ]
            for ext_so in android_files[1:]:
                patch_cmd.extend(["--mod-so", str(ext_so)])
            run_cmd(patch_cmd, env=env)
            run_cmd([sys.executable, str(PATCHER_SCRIPT), "inspect", str(apk_out)], env=env)

        if args.source_ipa:
            loader_for_ipa = ios_mono_loader or (ios_standalone_files[0] if ios_standalone_files else None)
            if loader_for_ipa is None:
                raise RuntimeError("--source-ipa requires --ios-monolithic-dir or --ios-standalone-dir")
            print(f"\n==> [6b/6] Patching branded iOS IPA ({args.app_name}, icon={args.app_icon.name})")
            ios_dir.mkdir(parents=True, exist_ok=True)
            ipa_out = ios_dir / f"Arcaea-{args.ipa_game_version}-{args.app_name}-{version}-unsigned.ipa"
            ipa_cmd = [
                sys.executable,
                str(PATCHER_SCRIPT),
                "patch-ipa",
                "--ipa", str(args.source_ipa),
                "--loader", str(loader_for_ipa),
                "--bundle-id", args.bundle_id,
                "--app-name", args.app_name,
                "--app-icon", str(args.app_icon),
                "--out", str(ipa_out),
            ]
            if ios_mono_loader is None:
                for ext_dylib in ios_standalone_files[1:]:
                    ipa_cmd.extend(["--mod-dylib", str(ext_dylib)])
            run_cmd(ipa_cmd, env=env)
            run_cmd([sys.executable, str(PATCHER_SCRIPT), "inspect-ipa", str(ipa_out)], env=env)

    pub_doc = json.loads(pub_key.read_text(encoding="utf-8"))
    try:
        icon_rel = args.app_icon.resolve().relative_to(REPO_ROOT).as_posix()
    except ValueError:
        icon_rel = str(args.app_icon)

    readme_text = render_release_readme(
        version=version,
        version_code=vc,
        app_name=args.app_name,
        icon_rel=icon_rel,
        apk_path=apk_out,
        ipa_path=ipa_out,
        release_dir=release_dir,
        updater_dir=updater_dir,
        base_url=base_url,
        updater_pub_doc=pub_doc,
        android_ext_count=android_ext_count,
        ios_ext_count=ios_ext_count,
    )
    (out_dir / "README.md").write_text(readme_text, encoding="utf-8", newline="\n")
    print(f"\n[DONE] ArkModLoader {version} release packaged cleanly at: {out_dir}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
