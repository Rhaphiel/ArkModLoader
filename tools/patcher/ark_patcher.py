#!/usr/bin/env python3
"""
ArkPatcher - Non-Root Android APK & iOS IPA Packaging, Alignment, Bootstrap & Verification CLI.

Commands:
  doctor           : Verify Android SDK build-tools (zipalign/apksigner/aapt2), NDK llvm-readelf & keytool
  verify-loader    : Verify libarkloader.so (Android ELF) or libarkloader.dylib (iOS Mach-O) ABI & exports
  verify-extension : Verify standalone extension libark_*_ext.{so,dylib} ABI, 3 C-ABI exports & zero libark* link deps
  inspect          : Inspect native libraries inside an APK
  inspect-ipa      : Inspect bundle metadata, Mach-O UUID/cryptid, LC_LOAD_DYLIB & Frameworks inside an iOS IPA
  bootstrap-smali  : Emit AppActivity.<clinit> Smali snippet & standalone ArkLoaderInitProvider.java
  build-bridge-dex : Compile ArkPlatformBridge.java into a standalone classes.dex via javac + d8
  patch            : Inject libarkloader.so (+ optional native mods & platform bridge DEX) into an APK, zipalign & sign
  patch-project    : Inject libarkloader.so (+ optional native mods & platform bridge DEX) into an unpacked APK project dir
  patch-ipa        : Inject libarkloader.dylib (+ standalone extensions) into a decrypted iOS IPA -> unsigned IPA
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

# Python defaults ZIP64_LIMIT to 2 GiB - 1 (0x7FFFFFFF), which emits ZIP64 headers on 2-4 GiB APKs.
# Android zipalign & PackageManager require standard 32-bit ZIP offsets up to 4 GiB - 1 (0xFFFFFFFE).
zipfile.ZIP64_LIMIT = 0xFFFFFFFE

APK_BUNDLED_PROFILES_DIR = "assets/ark_profiles"
APK_SELECTED_PROFILE = f"{APK_BUNDLED_PROFILES_DIR}/00-selected.profile.json"
APK_UPDATER_SETTINGS = "assets/ark_updater/client-config.json"
GAME_SO_ARCNAME = "lib/arm64-v8a/libcocos2dcpp.so"
FMOD_PROVIDER_ARCNAME = "lib/arm64-v8a/libfmodProvider.so"

_PATCHER_DIR = Path(__file__).resolve().parent
_TOOLS_DIR = _PATCHER_DIR.parent
for _p in (str(_PATCHER_DIR), str(_TOOLS_DIR)):
    if _p not in sys.path:
        sys.path.insert(0, _p)

from android_branding import ICON_PATH, icon_resource_paths, read_icon, replace_icon_paths, set_label  # noqa: E402
from android_manifest import (  # noqa: E402
    BOOTSTRAP_PROVIDER,
    MANAGE_EXTERNAL_STORAGE,
    REQUEST_INSTALL_PACKAGES,
    AxmlDocument,
    inspect_manifest_bytes,
    patch_manifest_bytes,
    rewrite_arsc_package_name,
)
from aot_bridge_emitter import load_static_bridge_plan_from_profile_dict  # noqa: E402
from elf_aot_bridge import fmod_provider_bridge_plan, inject_static_bridge_into_elf  # noqa: E402
from macho_ipa import (  # noqa: E402
    cmd_inspect_ipa,
    cmd_patch_ipa,
    is_macho64_file,
    verify_extension_macho,
    verify_loader_macho,
)

SMALI_CLINIT_SNIPPET = """\
# Insert inside low/moe/AppActivity.smali static constructor (<clinit>) right AFTER
# loading "cocos2dcpp" so JNI_OnLoad(JavaVM*) runs with a valid JavaVM and Scoped Storage path:
const-string v0, "arkloader"
invoke-static {v0}, Ljava/lang/System;->loadLibrary(Ljava/lang/String;)V
"""

JAVA_INIT_PROVIDER = """\
package moe.arkmodloader.bootstrap;

import android.app.Activity;
import android.app.AlertDialog;
import android.app.Application;
import android.content.ContentProvider;
import android.content.ContentValues;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.database.Cursor;
import android.graphics.Color;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.os.Process;
import android.provider.Settings;
import android.util.Log;
import android.view.Gravity;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.io.InputStream;
import java.lang.reflect.Method;
import java.util.Locale;

/**
 * Zero-touch non-root bootstrap ContentProvider for ArkModLoader.
 * Handles startup external-storage permission gating for externalized-asset shells
 * before Cocos2d/FMOD initializes so missing permissions prompt cleanly instead of crashing.
 */
public final class ArkLoaderInitProvider extends ContentProvider {
    private static final String TAG = "ArkModLoader";
    private static final String PERM_MANAGE = "android.permission.MANAGE_EXTERNAL_STORAGE";
    private static final String PERM_READ = "android.permission.READ_EXTERNAL_STORAGE";
    private static final String PERM_WRITE = "android.permission.WRITE_EXTERNAL_STORAGE";
    private static final int REQ_STORAGE_PERM = 7109;

    private static volatile boolean sPromptedOnce;
    private static volatile boolean sLegacyRequested;
    private static volatile boolean sRelaunching;

    @Override
    public boolean onCreate() {
        Context ctx = getContext();
        boolean deferLoaderForStrippedAssets = false;
        if (ctx != null && declaresExternalStoragePermission(ctx) && !hasExternalStoragePermission(ctx)) {
            boolean assetsStripped = areAssetsStripped(ctx);
            Context appCtx = ctx.getApplicationContext();
            if (appCtx instanceof Application) {
                System.setProperty("ark.storage_perm_prompted", "1");
                registerPermissionGate((Application) appCtx, assetsStripped);
                deferLoaderForStrippedAssets = assetsStripped;
            }
        }
        if (deferLoaderForStrippedAssets) {
            Log.w(TAG, "Deferring libarkloader.so until external storage permission is granted");
            return true;
        }
        try {
            System.loadLibrary("cocos2dcpp");
            System.loadLibrary("arkloader");
            Log.i(TAG, "Bootstrap provider loaded libarkloader.so");
        } catch (Throwable t) {
            Log.e(TAG, "Bootstrap provider load failed", t);
        }
        return true;
    }

    private static boolean declaresExternalStoragePermission(Context ctx) {
        try {
            PackageInfo pi = ctx.getPackageManager().getPackageInfo(
                ctx.getPackageName(), PackageManager.GET_PERMISSIONS);
            if (pi == null || pi.requestedPermissions == null) return false;
            for (String p : pi.requestedPermissions) {
                if (PERM_MANAGE.equals(p)) return true;
            }
        } catch (Throwable t) {
            Log.w(TAG, "Failed checking manifest storage permissions", t);
        }
        return false;
    }

    private static boolean hasExternalStoragePermission(Context ctx) {
        if (Build.VERSION.SDK_INT >= 30) {
            return Environment.isExternalStorageManager();
        }
        if (Build.VERSION.SDK_INT >= 23) {
            return ctx.checkSelfPermission(PERM_READ) == PackageManager.PERMISSION_GRANTED;
        }
        return true;
    }

    private static boolean areAssetsStripped(Context ctx) {
        try (InputStream in = ctx.getAssets().open("songs/songlist")) {
            return in == null;
        } catch (Throwable ignored) {
            return true;
        }
    }

    private static boolean isZh() {
        String lang = Locale.getDefault().getLanguage();
        return lang != null && lang.toLowerCase(Locale.ROOT).startsWith("zh");
    }

    private static void openStoragePermissionRequest(Activity act) {
        if (act == null || act.isFinishing() || act.isDestroyed()) return;
        String pkg = act.getPackageName();
        if (Build.VERSION.SDK_INT >= 30) {
            Intent[] intents = new Intent[]{
                new Intent("android.settings.MANAGE_APP_ALL_FILES_ACCESS_PERMISSION", Uri.parse("package:" + pkg)),
                new Intent("android.settings.MANAGE_ALL_FILES_ACCESS_PERMISSION"),
                new Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS, Uri.parse("package:" + pkg)),
            };
            for (Intent intent : intents) {
                try {
                    act.startActivity(intent);
                    return;
                } catch (Throwable ignored) {}
            }
            return;
        }
        if (Build.VERSION.SDK_INT >= 23) {
            if (!sLegacyRequested || act.shouldShowRequestPermissionRationale(PERM_READ)) {
                sLegacyRequested = true;
                try {
                    act.requestPermissions(new String[]{PERM_READ, PERM_WRITE}, REQ_STORAGE_PERM);
                    return;
                } catch (Throwable ignored) {}
            }
            try {
                act.startActivity(new Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS, Uri.parse("package:" + pkg)));
            } catch (Throwable ignored) {}
        }
    }

    private static void relaunchAndExit(Activity act) {
        if (sRelaunching) return;
        sRelaunching = true;
        try {
            Intent launch = act.getPackageManager().getLaunchIntentForPackage(act.getPackageName());
            if (launch != null) {
                launch.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TASK);
                act.startActivity(launch);
            }
        } catch (Throwable t) {
            Log.w(TAG, "Relaunch intent warning", t);
        }
        new Handler(Looper.getMainLooper()).postDelayed(new Runnable() {
            @Override
            public void run() {
                Process.killProcess(Process.myPid());
                System.exit(0);
            }
        }, 120L);
    }

    private static void notifyBridgePermissionGranted() {
        try {
            Class<?> cls = Class.forName("org.arkmodloader.bridge.ArkPlatformBridge");
            Method m = cls.getMethod("onStoragePermissionGrantedFromBootstrap");
            m.invoke(null);
        } catch (Throwable ignored) {}
    }

    private static String permissionMessage(boolean assetsStripped) {
        boolean zh = isZh();
        if (Build.VERSION.SDK_INT >= 30) {
            if (zh) {
                return (assetsStripped
                    ? "当前精简安装包需要「所有文件访问权限」才能读取外部存储资源。\\n\\n请点击「前往授权」开启权限后返回游戏。"
                    : "当前安装包声明了外部存储权限，需要「所有文件访问权限」才能读取外部存储目录。")
                    + "\\n\\n如 Android 13+ 提示受限制，请在应用信息右上角允许受限制的设置。";
            }
            return (assetsStripped
                ? "Stripped-asset packages require All files access to read external storage assets. Tap Grant Access and return to launch."
                : "This package requires All files access to read external storage assets.");
        }
        if (zh) {
            return "当前安装包需要「存储」读取权限才能读取外部存储资源。";
        }
        return "This package requires Storage read permission to access external storage assets.";
    }

    private static void installWaitingContentView(final Activity act) {
        boolean zh = isZh();
        float d = act.getResources().getDisplayMetrics().density;
        int pad = Math.round(28f * d);
        LinearLayout root = new LinearLayout(act);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setGravity(Gravity.CENTER);
        root.setBackgroundColor(Color.parseColor("#141522"));
        root.setPadding(pad, pad, pad, pad);

        TextView title = new TextView(act);
        title.setText(zh ? "需要文件读取权限" : "File Access Permission Required");
        title.setTextColor(Color.WHITE);
        title.setTextSize(20f);
        title.setGravity(Gravity.CENTER);
        root.addView(title);

        TextView msg = new TextView(act);
        msg.setText(permissionMessage(true));
        msg.setTextColor(Color.parseColor("#D0D4E8"));
        msg.setTextSize(14f);
        msg.setPadding(0, Math.round(16f * d), 0, Math.round(24f * d));
        msg.setGravity(Gravity.CENTER);
        root.addView(msg);

        Button grant = new Button(act);
        grant.setText(zh ? "前往授权" : "Grant Access");
        grant.setOnClickListener(v -> openStoragePermissionRequest(act));
        root.addView(grant);

        Button exitBtn = new Button(act);
        exitBtn.setText(zh ? "退出" : "Exit");
        exitBtn.setOnClickListener(v -> {
            act.finishAffinity();
            Process.killProcess(Process.myPid());
        });
        root.addView(exitBtn);

        act.setContentView(root);
    }

    private static void registerPermissionGate(final Application app, final boolean assetsStripped) {
        app.registerActivityLifecycleCallbacks(new Application.ActivityLifecycleCallbacks() {
            private boolean dialogVisible;

            @Override
            public void onActivityCreated(Activity act, Bundle savedInstanceState) {
                if (assetsStripped && !hasExternalStoragePermission(act)) {
                    // Replace the GL/SurfaceView before onStart/onResume so Cocos2d does not crash on missing assets.
                    installWaitingContentView(act);
                }
            }

            @Override
            public void onActivityResumed(final Activity act) {
                if (hasExternalStoragePermission(act)) {
                    app.unregisterActivityLifecycleCallbacks(this);
                    if (assetsStripped) {
                        relaunchAndExit(act);
                    } else {
                        notifyBridgePermissionGranted();
                    }
                    return;
                }
                if (dialogVisible || (!assetsStripped && sPromptedOnce)) return;
                sPromptedOnce = true;
                dialogVisible = true;
                boolean zh = isZh();
                AlertDialog.Builder b = new AlertDialog.Builder(act)
                    .setTitle(zh ? "需要文件读取权限" : "File Access Permission Required")
                    .setMessage(permissionMessage(assetsStripped))
                    .setCancelable(!assetsStripped)
                    .setPositiveButton(zh ? "前往授权" : "Grant Access", (d, w) -> {
                        dialogVisible = false;
                        openStoragePermissionRequest(act);
                    });
                if (assetsStripped) {
                    b.setNegativeButton(zh ? "退出" : "Exit", (d, w) -> {
                        dialogVisible = false;
                        act.finishAffinity();
                        Process.killProcess(Process.myPid());
                    });
                } else {
                    b.setNegativeButton(zh ? "暂不" : "Later", (d, w) -> dialogVisible = false)
                     .setOnCancelListener(d -> dialogVisible = false);
                }
                try {
                    b.show();
                } catch (Throwable t) {
                    dialogVisible = false;
                    Log.w(TAG, "Failed showing startup storage permission dialog", t);
                }
            }

            @Override public void onActivityStarted(Activity a) {}
            @Override public void onActivityPaused(Activity a) {}
            @Override public void onActivityStopped(Activity a) {}
            @Override public void onActivitySaveInstanceState(Activity a, Bundle out) {}
            @Override public void onActivityDestroyed(Activity a) {}
        });
    }

    @Override public Cursor query(Uri u, String[] p, String s, String[] a, String o) { return null; }
    @Override public String getType(Uri u) { return null; }
    @Override public Uri insert(Uri u, ContentValues v) { return null; }
    @Override public int delete(Uri u, String s, String[] a) { return 0; }
    @Override public int update(Uri u, ContentValues v, String s, String[] a) { return 0; }
}
"""


def _sdk_root() -> Path:
    return Path(os.environ.get("ANDROID_HOME") or os.environ.get("ANDROID_SDK_ROOT") or r"D:\WorkingTable\AndroidSDK\Sdk")


def find_build_tool(tool_name: str) -> Optional[Path]:
    if tool_name not in ("aapt2", "apksigner", "d8", "zipalign"):
        return None
    sdk_root = _sdk_root().resolve()
    bt_root = (sdk_root / "build-tools").resolve()
    if not bt_root.is_relative_to(sdk_root) or not bt_root.is_dir():
        return None
    exts = [".exe", ".bat", ""] if os.name == "nt" else [""]
    for ver in sorted(bt_root.iterdir(), reverse=True):
        if not ver.is_dir():
            continue
        for ext in exts:
            cand = ver / f"{tool_name}{ext}"
            if cand.is_file():
                resolved = cand.resolve()
                if resolved.is_relative_to(bt_root) and resolved.name == cand.name:
                    return resolved
    return None


def find_ndk_tool(tool_name: str) -> Optional[Path]:
    ndk_root = _sdk_root() / "ndk"
    if not ndk_root.is_dir():
        return None
    host_tag = "windows-x86_64" if os.name == "nt" else ("darwin-x86_64" if sys.platform == "darwin" else "linux-x86_64")
    ext = ".exe" if os.name == "nt" else ""
    for ver in sorted(ndk_root.iterdir(), reverse=True):
        cand = ver / "toolchains" / "llvm" / "prebuilt" / host_tag / "bin" / f"{tool_name}{ext}"
        if cand.is_file():
            return cand
    return None


def verify_loader_so(loader_so: Path, verbose: bool = True) -> bool:
    if not loader_so.is_file():
        print(f"[ERROR] Loader binary not found: {loader_so}", file=sys.stderr)
        return False
    if is_macho64_file(loader_so) or loader_so.suffix == ".dylib":
        return verify_loader_macho(loader_so, verbose=verbose)
    readelf = find_ndk_tool("llvm-readelf")
    if not readelf:
        print("[WARN] llvm-readelf not found; skipping ELF header verification")
        return True

    out = subprocess.check_output([str(readelf), "-h", "-l", "--dyn-syms", str(loader_so)],
                                  text=True, creationflags=android_tool_creationflags())
    is_aarch64 = "AArch64" in out
    load_aligns = re.findall(r"^\s*LOAD\s+.*\s+(0x[0-9a-fA-F]+)\s*$", out, flags=re.MULTILINE)
    all_16k = bool(load_aligns) and all(int(a, 16) >= 0x4000 for a in load_aligns)

    exported = []
    for line in out.splitlines():
        if "GLOBAL DEFAULT" in line and " UND " not in line:
            parts = line.split()
            if parts:
                exported.append(parts[-1])

    has_jni = "JNI_OnLoad" in exported
    has_api = "ark_get_host_api" in exported
    clean_exports = set(exported) == {"JNI_OnLoad", "ark_get_host_api"}

    if verbose:
        print(f"=== Verify Loader: {loader_so} ({loader_so.stat().st_size:,} B) ===")
        print(f"  ELF AArch64        : {'OK' if is_aarch64 else 'FAIL'}")
        print(f"  16KB Page Aligned  : {'OK' if all_16k else 'FAIL'} ({load_aligns})")
        print(f"  Exported Symbols   : {exported} ({'CLEAN' if clean_exports else 'CHECK'})")

    return is_aarch64 and all_16k and has_jni and has_api


def verify_extension_so(ext_so: Path, verbose: bool = True) -> bool:
    if not ext_so.is_file():
        print(f"[ERROR] Extension binary not found: {ext_so}", file=sys.stderr)
        return False
    if is_macho64_file(ext_so) or ext_so.suffix == ".dylib":
        return verify_extension_macho(ext_so, verbose=verbose)
    readelf = find_ndk_tool("llvm-readelf")
    if not readelf:
        print("[WARN] llvm-readelf not found; skipping ELF header verification")
        return True

    out = subprocess.check_output([str(readelf), "-h", "-l", "-d", "--dyn-syms", str(ext_so)], text=True)
    is_aarch64 = "AArch64" in out
    load_aligns = re.findall(r"^\s*LOAD\s+.*\s+(0x[0-9a-fA-F]+)\s*$", out, flags=re.MULTILINE)
    all_16k = bool(load_aligns) and all(int(a, 16) >= 0x4000 for a in load_aligns)

    exported = []
    for line in out.splitlines():
        if "GLOBAL DEFAULT" in line and " UND " not in line:
            parts = line.split()
            if parts:
                exported.append(parts[-1])

    expected_exports = {"ark_mod_min_api_version", "ark_mod_init", "ark_mod_shutdown"}
    clean_exports = set(exported) == expected_exports

    needed = re.findall(r"\(NEEDED\)\s+Shared library:\s+\[([^\]]+)\]", out)
    no_ark_link = not any(lib.startswith("libark") for lib in needed)

    if verbose:
        print(f"=== Verify Extension: {ext_so} ({ext_so.stat().st_size:,} B) ===")
        print(f"  ELF AArch64        : {'OK' if is_aarch64 else 'FAIL'}")
        print(f"  16KB Page Aligned  : {'OK' if all_16k else 'FAIL'} ({load_aligns})")
        print(f"  Exported Symbols   : {sorted(exported)} ({'OK' if clean_exports else 'FAIL'})")
        print(f"  DT_NEEDED Clean    : {'OK' if no_ark_link else 'FAIL'} ({needed})")

    return is_aarch64 and all_16k and clean_exports and no_ark_link


def cmd_doctor() -> int:
    print("=== ArkPatcher Toolchain Check ===")
    ok = True
    for tool in ("zipalign", "apksigner", "aapt2", "d8"):
        p = find_build_tool(tool)
        print(f"  {tool:14s}: {p if p else 'MISSING'}")
        if tool in ("zipalign", "apksigner", "aapt2") and not p:
            ok = False
    readelf = find_ndk_tool("llvm-readelf")
    print(f"  {'llvm-readelf':14s}: {readelf if readelf else 'MISSING'}")
    keytool = shutil.which("keytool")
    print(f"  {'keytool':14s}: {keytool if keytool else 'MISSING'}")
    return 0 if ok else 1


def inspect_dex_bootstrap(zf: zipfile.ZipFile) -> Tuple[Optional[str], Optional[str]]:
    """Returns (bootstrap_dex_name, bridge_dex_name) found in an APK's DEX entries."""
    bootstrap_dex: Optional[str] = None
    bridge_dex: Optional[str] = None
    for item in zf.infolist():
        if not re.fullmatch(r"classes\d*\.dex", item.filename):
            continue
        blob = zf.read(item.filename)
        if bootstrap_dex is None and (b"arkloader\x00" in blob or b"ArkLoaderInitProvider" in blob):
            bootstrap_dex = item.filename
        if bridge_dex is None and b"Lorg/arkmodloader/bridge/ArkPlatformBridge;" in blob:
            bridge_dex = item.filename
    return bootstrap_dex, bridge_dex


def find_android_profile_for_build_id(
    build_id: str,
    profiles_dir: Optional[Path] = None,
) -> Optional[Path]:
    """Return a reviewed android-arm64 *.profile.json matching `build_id`, or None."""
    if not build_id:
        return None
    target = build_id.lower()
    pdir = profiles_dir or (Path(__file__).resolve().parents[2] / "bindings" / "profiles")
    if not pdir.is_dir():
        return None
    for p in sorted(pdir.glob("*.profile.json")):
        try:
            prof = json.loads(p.read_text(encoding="utf-8"))
        except Exception:
            continue
        if "review_required" in prof:
            continue
        if str(prof.get("platform", "")).startswith("android") and str(prof.get("build_id", "")).lower() == target:
            return p
    return None


def _inspect_apk_game_build_id(zf: zipfile.ZipFile) -> str:
    if GAME_SO_ARCNAME not in zf.namelist():
        return ""
    try:
        from rtti_dumper.dump_rtti import Elf64AArch64Analyzer

        with tempfile.TemporaryDirectory(prefix="ark_apk_bid_") as tmp_str:
            so_path = Path(tmp_str) / "libcocos2dcpp.so"
            with zf.open(GAME_SO_ARCNAME, "r") as src, so_path.open("wb") as dst:
                shutil.copyfileobj(src, dst, length=4 * 1024 * 1024)
            return Elf64AArch64Analyzer(so_path).get_build_id().lower()
    except Exception:
        return ""


def prepare_android_so_auto_adapt(
    game_so: Path,
    *,
    auto_adapt: bool = False,
    base_profile_path: Optional[Path] = None,
    base_binary_path: Optional[Path] = None,
    profiles_dir: Optional[Path] = None,
    game_version: str = "",
) -> Tuple[Optional[str], Optional[bytes], Dict[str, Any]]:
    """
    Check an extracted `libcocos2dcpp.so` against built-in Android profiles and optionally
    run patch-time `--auto-adapt` when Build-ID is unknown.

    Returns `(arcname, profile_json_bytes, summary_dict)`.
    """
    from rtti_dumper.dump_rtti import Elf64AArch64Analyzer

    build_id = Elf64AArch64Analyzer(game_so).get_build_id().lower()
    if len(build_id) < 16:
        return None, None, {"status": "no_build_id", "build_id": build_id}

    matched = find_android_profile_for_build_id(build_id, profiles_dir=profiles_dir)
    if matched is not None and base_profile_path is None:
        print(f"[PROFILE] Matched built-in Android profile: {matched.name} (build_id={build_id[:12]}...)")
        return None, None, {"status": "matched", "build_id": build_id, "profile": str(matched)}

    if not auto_adapt:
        print(
            f"[WARN] No built-in Android profile matching Build-ID {build_id}; "
            f"re-run with --auto-adapt to generate & bundle {APK_BUNDLED_PROFILES_DIR}/auto-{build_id[:8]}.profile.json"
        )
        return None, None, {"status": "unmatched", "build_id": build_id}

    import upgrade_game_version

    adapted = upgrade_game_version.auto_adapt_binary(
        game_so,
        base_profile_path=base_profile_path,
        old_binary=base_binary_path,
        profiles_dir=profiles_dir,
        game_version=game_version,
        use_function_evidence=True,
        check_exact_match=False,
    )
    arcname = f"{APK_BUNDLED_PROFILES_DIR}/{adapted.profile_filename}"
    raw_bytes = (json.dumps(adapted.profile, indent=2, ensure_ascii=False) + "\n").encode("utf-8")
    relocation = adapted.report.get("symbol_relocation", {}).get("symbols", {})
    disabled_reasons = {name: entry["disabled_reason"] for name, entry in relocation.items()
                        if "disabled_reason" in entry}
    print(
        f"[AUTO-ADAPT] Generated {adapted.profile_filename} for unknown Android Build-ID {build_id} "
        f"(base={adapted.base_profile_id}, relocated={adapted.relocated_symbols}/{adapted.total_symbols}, "
        f"disabled={adapted.disabled_symbols}, slots={adapted.recovered_vtable_slots}, "
        f"offsets={adapted.recovered_struct_offsets}, code_patches={adapted.verified_code_patches})"
    )
    for name, reason in disabled_reasons.items():
        if "ambiguous" in reason:
            print(f"[AUTO-ADAPT] Disabled {name}: {reason}")
    return (
        arcname,
        raw_bytes,
        {
            "status": "auto_adapted",
            "build_id": build_id,
            "profile_id": adapted.profile_id,
            "arcname": arcname,
            "base_profile_id": adapted.base_profile_id,
            "relocated_symbols": adapted.relocated_symbols,
            "disabled_symbols": adapted.disabled_symbols,
            "disabled_reasons": disabled_reasons,
            "total_symbols": adapted.total_symbols,
            "recovered_vtable_slots": adapted.recovered_vtable_slots,
            "recovered_struct_offsets": adapted.recovered_struct_offsets,
            "verified_code_patches": adapted.verified_code_patches,
        },
    )


def prepare_apk_auto_adapt(
    apk_path: Path,
    *,
    auto_adapt: bool = False,
    base_profile_path: Optional[Path] = None,
    base_binary_path: Optional[Path] = None,
    profiles_dir: Optional[Path] = None,
    game_version: str = "",
) -> Tuple[Optional[str], Optional[bytes], Dict[str, Any]]:
    """Extract `lib/arm64-v8a/libcocos2dcpp.so` from an APK and run Android auto-adapt check."""
    with zipfile.ZipFile(apk_path, "r") as zf:
        if GAME_SO_ARCNAME not in zf.namelist():
            return None, None, {"status": "missing_game_so"}
        with tempfile.TemporaryDirectory(prefix="ark_apk_adapt_") as tmp_str:
            extracted_so = Path(tmp_str) / "libcocos2dcpp.so"
            with zf.open(GAME_SO_ARCNAME, "r") as src, extracted_so.open("wb") as dst:
                shutil.copyfileobj(src, dst, length=4 * 1024 * 1024)
            return prepare_android_so_auto_adapt(
                extracted_so,
                auto_adapt=auto_adapt,
                base_profile_path=base_profile_path,
                base_binary_path=base_binary_path,
                profiles_dir=profiles_dir,
                game_version=game_version,
            )


def cmd_inspect(apk_path: Path) -> int:
    if not apk_path.is_file():
        print(f"[ERROR] APK not found: {apk_path}", file=sys.stderr)
        return 1
    with zipfile.ZipFile(apk_path, "r") as zf:
        libs = [zi for zi in zf.infolist() if zi.filename.startswith("lib/")]
        bs_dex, br_dex = inspect_dex_bootstrap(zf)
        bundled_profiles = sorted(
            zi.filename
            for zi in zf.infolist()
            if zi.filename.startswith(f"{APK_BUNDLED_PROFILES_DIR}/") and zi.filename.endswith(".profile.json")
        )
        game_bid = _inspect_apk_game_build_id(zf)
        pkg_name = "unknown"
        has_install_perm = False
        if "AndroidManifest.xml" in zf.namelist():
            try:
                minfo = inspect_manifest_bytes(zf.read("AndroidManifest.xml"))
                pkg_name = str(minfo.get("package", "unknown"))
                has_install_perm = REQUEST_INSTALL_PACKAGES in minfo.get("uses_permissions", [])
            except Exception as exc:
                pkg_name = f"parse-error ({exc})"
        print(f"APK: {apk_path} ({apk_path.stat().st_size:,} bytes)")
        print(f"Package Name        : {pkg_name}")
        if game_bid:
            matched = find_android_profile_for_build_id(game_bid)
            prof_status = f"matched {matched.name}" if matched else "UNKNOWN (use --auto-adapt)"
            print(f"Game Build-ID       : {game_bid} ({prof_status})")
        print(f"Self-Update Perm    : {'present' if has_install_perm else 'absent'} ({REQUEST_INSTALL_PACKAGES})")
        print(f"DEX Bootstrap       : {bs_dex or 'missing (patch will install a provider)'}")
        print(f"ArkPlatformBridge   : {br_dex if br_dex else 'absent'}")
        if bundled_profiles:
            print(f"Bundled Profiles    : {bundled_profiles}")
        print(f"Native libraries ({len(libs)}):")
        for zi in sorted(libs, key=lambda x: x.filename):
            comp = "STORED" if zi.compress_type == zipfile.ZIP_STORED else f"DEFLATE({zi.compress_type})"
            print(f"  {zi.filename:48s} {zi.file_size:10,d} B  [{comp}]")
    return 0


def cmd_bootstrap_smali(out_dir: Optional[Path]) -> int:
    if out_dir is None:
        print("=== Option A: AppActivity.<clinit> Smali Injection ===")
        print(SMALI_CLINIT_SNIPPET)
        print("=== Option B: Standalone ContentProvider (Java) ===")
        print(JAVA_INIT_PROVIDER)
        return 0
    out_dir.mkdir(parents=True, exist_ok=True)
    smali_p = out_dir / "AppActivity_clinit_patch.smali"
    java_p = out_dir / "ArkLoaderInitProvider.java"
    smali_p.write_text(SMALI_CLINIT_SNIPPET, encoding="utf-8")
    java_p.write_text(JAVA_INIT_PROVIDER, encoding="utf-8")
    print(f"[WROTE] {smali_p}")
    print(f"[WROTE] {java_p}")
    return 0


def find_android_jar() -> Optional[Path]:
    plats = _sdk_root() / "platforms"
    if not plats.is_dir():
        return None
    candidates = []
    for p in plats.iterdir():
        jar = p / "android.jar"
        if jar.is_file():
            m = re.search(r"android-(\d+)", p.name)
            api = int(m.group(1)) if m else 0
            candidates.append((api, jar))
    if not candidates:
        return None
    candidates.sort(key=lambda x: x[0], reverse=True)
    return candidates[0][1]


def java_tool(tool: str) -> Optional[str]:
    if tool not in ("java", "javac", "keytool"):
        return None
    java_home = os.environ.get("JAVA_HOME")
    if java_home:
        jdk_root = Path(java_home).resolve()
        name = f"{tool}.exe" if os.name == "nt" else tool
        candidate = (jdk_root / "bin" / name).resolve()
        if candidate.is_relative_to(jdk_root) and candidate.name == name and candidate.is_file():
            return str(candidate)
        return None
    return shutil.which(tool)


def build_tool_command(tool: Path) -> list[str]:
    jar = (tool.parent / "lib" / f"{tool.stem}.jar").resolve()
    if not jar.is_relative_to(tool.parent):
        raise ValueError(f"SDK tool JAR is outside its build-tools version: {jar}")
    java = java_tool("java")
    if java and jar.is_file():
        if tool.stem == "d8":
            return [java, "-cp", str(jar), "com.android.tools.r8.D8"]
        return [java, "-jar", str(jar)]
    return [str(tool)]


def android_tool_creationflags() -> int:
    return subprocess.CREATE_NO_WINDOW if os.name == "nt" and getattr(sys, "frozen", False) else 0


def run_android_tool(command: list, *, env: Optional[dict[str, str]] = None,
                     input_text: Optional[str] = None) -> None:
    if getattr(sys, "frozen", False):
        result = subprocess.run(command, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                input=input_text, text=True, errors="replace", creationflags=android_tool_creationflags())
        if result.stdout:
            print(result.stdout, end="")
        result.check_returncode()
    else:
        subprocess.run(command, env=env, input=input_text, text=True, check=True)


def validate_bridge_dex(path: Path, needs_updater: bool) -> None:
    raw = path.read_bytes()
    if not raw.startswith(b"dex\n") or b"Lorg/arkmodloader/bridge/ArkPlatformBridge;" not in raw:
        raise ValueError("DEX 中缺少 ArkPlatformBridge。")
    if needs_updater and b"Lorg/arkmodloader/bridge/ArkApkUpdater;" not in raw:
        raise ValueError("所选 DEX 缺少 ArkApkUpdater。请选择支持社区更新的 DEX 或启用本地编译。")


def build_platform_bridge_dex(java_source: Path, out_dex: Path, *, include_updater: bool = False) -> bool:
    if not java_source.is_file():
        print(f"[ERROR] Platform bridge Java source not found: {java_source}", file=sys.stderr)
        return False
    java_sources = sorted(p for p in java_source.parent.glob("*.java")
                          if include_updater or p.name != "ArkApkUpdater.java")
    if java_source not in java_sources:
        java_sources.append(java_source)
    return build_java_dex(java_sources, out_dex)


def build_java_dex(java_sources: List[Path], out_dex: Path) -> bool:
    javac = java_tool("javac")
    d8 = find_build_tool("d8")
    android_jar = find_android_jar()
    if not javac or not d8 or not android_jar:
        print(
            f"[ERROR] Missing toolchain for DEX build (javac={javac}, d8={d8}, android.jar={android_jar})",
            file=sys.stderr,
        )
        return False
    with tempfile.TemporaryDirectory(prefix="ark_java_dex_") as tmp_str:
        tmp = Path(tmp_str)
        classes_dir = tmp / "classes"
        dex_dir = tmp / "dex"
        classes_dir.mkdir()
        dex_dir.mkdir()
        run_android_tool(
            [
                javac,
                "-encoding",
                "UTF-8",
                "-source",
                "1.8",
                "-target",
                "1.8",
                "-cp",
                str(android_jar),
                "-d",
                str(classes_dir),
                *java_sources,
            ],
        )
        class_files = [str(p) for p in classes_dir.rglob("*.class")]
        if not class_files:
            print("[ERROR] javac produced no .class files", file=sys.stderr)
            return False
        run_android_tool(
            [
                *build_tool_command(d8),
                "--min-api",
                "24",
                "--lib",
                str(android_jar),
                "--output",
                str(dex_dir),
                *class_files,
            ],
        )
        built_dex = dex_dir / "classes.dex"
        if not built_dex.is_file():
            print("[ERROR] d8 did not emit classes.dex", file=sys.stderr)
            return False
        out_dex.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(built_dex, out_dex)
        print(f"[DEX] Built {out_dex.name} ({out_dex.stat().st_size:,} B)")
    return True


def cmd_build_bridge_dex(java_source: Path, out_dex: Path, *, include_updater: bool = False) -> int:
    return 0 if build_platform_bridge_dex(java_source, out_dex, include_updater=include_updater) else 1


def cmd_patch_project(
    project_dir: Path,
    loader_so: Path,
    extra_mods: List[Path],
    bridge_dex: Optional[Path] = None,
    *,
    auto_adapt: bool = False,
    base_profile_path: Optional[Path] = None,
    base_binary_path: Optional[Path] = None,
    profiles_dir: Optional[Path] = None,
) -> int:
    if not project_dir.is_dir():
        print(f"[ERROR] Project directory not found: {project_dir}", file=sys.stderr)
        return 1
    if not verify_loader_so(loader_so, verbose=True):
        print("[ERROR] Loader ELF verification failed; aborting injection", file=sys.stderr)
        return 1

    abi_dir = project_dir / "lib" / "arm64-v8a"
    abi_dir.mkdir(parents=True, exist_ok=True)
    dst_loader = abi_dir / loader_so.name
    shutil.copy2(loader_so, dst_loader)
    print(f"[COPY] {loader_so} -> {dst_loader}")

    for mod_so in extra_mods:
        if not mod_so.is_file():
            print(f"[ERROR] Mod .so not found: {mod_so}", file=sys.stderr)
            return 1
        dst_mod = abi_dir / mod_so.name
        shutil.copy2(mod_so, dst_mod)
        print(f"[COPY] {mod_so} -> {dst_mod}")

    if bridge_dex is not None:
        if not bridge_dex.is_file():
            print(f"[ERROR] Bridge DEX not found: {bridge_dex}", file=sys.stderr)
            return 1
        next_idx = 2
        while (project_dir / f"classes{next_idx}.dex").exists():
            next_idx += 1
        dst_dex = project_dir / f"classes{next_idx}.dex"
        shutil.copy2(bridge_dex, dst_dex)
        print(f"[COPY] {bridge_dex} -> {dst_dex}")

    game_so = abi_dir / "libcocos2dcpp.so"
    if game_so.is_file():
        prof_arc, prof_bytes, _ = prepare_android_so_auto_adapt(
            game_so,
            auto_adapt=auto_adapt,
            base_profile_path=base_profile_path,
            base_binary_path=base_binary_path,
            profiles_dir=profiles_dir,
        )
        if prof_arc is not None and prof_bytes is not None:
            dst_prof = project_dir / prof_arc
            dst_prof.parent.mkdir(parents=True, exist_ok=True)
            dst_prof.write_bytes(prof_bytes)
            print(f"[WROTE] {dst_prof} ({len(prof_bytes):,} B)")

    print("\n[NEXT] Ensure AppActivity.<clinit> (or ArkLoaderInitProvider) invokes System.loadLibrary(\"arkloader\").")
    print(SMALI_CLINIT_SNIPPET)
    return 0


def ensure_debug_keystore(keystore_path: Path) -> Tuple[Path, str, str]:
    alias = "arkdebug"
    storepass = "arkmodloader"
    if keystore_path.is_file():
        return keystore_path, alias, storepass
    keytool = java_tool("keytool")
    if not keytool:
        raise RuntimeError("keytool not found in PATH; install JDK or provide --keystore")
    keystore_path.parent.mkdir(parents=True, exist_ok=True)
    run_android_tool(
        [
            keytool,
            "-genkeypair",
            "-v",
            "-keystore",
            str(keystore_path),
            "-storepass",
            storepass,
            "-keypass",
            storepass,
            "-alias",
            alias,
            "-keyalg",
            "RSA",
            "-keysize",
            "2048",
            "-validity",
            "3650",
            "-dname",
            "CN=ArkModLoader Dev,O=ArkModLoader,C=US",
        ],
    )
    return keystore_path, alias, storepass


def sign_android_apk(apksigner: Path, aligned: Path, out: Path, keystore: Optional[Path],
                     alias: str, password: str, debug_keystore: Path, *, v4: Optional[bool] = None) -> None:
    if keystore is None:
        keystore, alias, password = ensure_debug_keystore(debug_keystore)
    signer = build_tool_command(apksigner)
    sign_options = [] if v4 is None else ["--v4-signing-enabled", str(v4).lower()]
    password_ref = "env:ARK_PATCHER_KEYSTORE_PASSWORD"
    run_android_tool(
        [*signer, "sign", *sign_options, "--ks", str(keystore), "--ks-key-alias", alias,
         "--ks-pass", password_ref, "--key-pass", password_ref, "--out", str(out), str(aligned)],
        env={**os.environ, "ARK_PATCHER_KEYSTORE_PASSWORD": password},
    )
    run_android_tool([*signer, "verify", "--print-certs", str(out)])


def is_apk_asset(path: str) -> bool:
    return path == "assets" or path.startswith("assets/")


def is_ark_internal_asset(path: str) -> bool:
    return path.startswith((f"{APK_BUNDLED_PROFILES_DIR}/", "assets/ark_updater/"))


def repackage_apk_zip(
    apk_path: Path,
    out_unsigned_apk: Path,
    inject_map: Dict[str, Path],
    *,
    extra_bytes_map: Optional[Dict[str, bytes]] = None,
    bridge_dex: Optional[Path] = None,
    bootstrap_dex: Optional[Path] = None,
    replace_bootstrap_dex_name: Optional[str] = None,
    ensure_bootstrap_provider: bool = False,
    package_name: Optional[str] = None,
    keep_package_name: bool = False,
    effective_install_perm: bool = False,
    app_label: str = "",
    icon_paths: Optional[set[str]] = None,
    strip_assets: bool = False,
    ensure_external_resource_permission: bool = False,
) -> None:
    """Repackage an APK archive in pure Python, injecting native libs, DEX, and adapted profiles."""
    extra_bytes = extra_bytes_map or {}
    if strip_assets:
        inject_map = {path: file for path, file in inject_map.items()
                      if not is_apk_asset(path) or is_ark_internal_asset(path)}
        extra_bytes = {path: data for path, data in extra_bytes.items()
                       if not is_apk_asset(path) or is_ark_internal_asset(path)}
        print("[ASSETS] Omitting source APK assets and retaining injected Ark configuration")
    out_unsigned_apk.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(apk_path, "r") as zin, zipfile.ZipFile(out_unsigned_apk, "w", allowZip64=True) as zout:
        replace_dex_name = None
        if bridge_dex is not None:
            for item in zin.infolist():
                if re.fullmatch(r"classes\d*\.dex", item.filename):
                    if b"Lorg/arkmodloader/bridge/ArkPlatformBridge;" in zin.read(item.filename):
                        replace_dex_name = item.filename
                        break

        old_pkg = ""
        final_pkg = ""
        patched_manifest: Optional[bytes] = None
        if "AndroidManifest.xml" in zin.namelist():
            raw_manifest = zin.read("AndroidManifest.xml")
            new_manifest, old_pkg, final_pkg, rename_changes, perm_injected = patch_manifest_bytes(
                raw_manifest,
                target_package=package_name,
                keep_package=keep_package_name,
                ensure_install_permission=effective_install_perm,
                ensure_mod_intent_filters=(bridge_dex is not None),
                ensure_bootstrap_provider=ensure_bootstrap_provider,
                ensure_external_resource_permission=ensure_external_resource_permission,
            )
            if app_label:
                new_manifest = set_label(new_manifest, app_label)
            if rename_changes > 0 or perm_injected or new_manifest != raw_manifest:
                patched_manifest = new_manifest
            if old_pkg != final_pkg:
                print(f"[PKG] Renamed Android package: {old_pkg} -> {final_pkg} ({rename_changes} manifest updates)")
            else:
                print(f"[PKG] Android package unchanged: {final_pkg}")
            if perm_injected:
                print(f"[PERM] Injected {REQUEST_INSTALL_PACKAGES} into AndroidManifest.xml (ark.updater enabled)")
            elif not effective_install_perm:
                print(f"[PERM] Skipped {REQUEST_INSTALL_PACKAGES} injection (libark_updater_ext.so not bundled)")
            if ensure_external_resource_permission:
                print(
                    f"[PERM] Declared {MANAGE_EXTERNAL_STORAGE} + READ/WRITE_EXTERNAL_STORAGE "
                    f"+ requestLegacyExternalStorage=true (startup permission prompt enabled)"
                )

        if (ensure_bootstrap_provider or ensure_external_resource_permission) and "AndroidManifest.xml" not in zin.namelist():
            raise ValueError("APK is missing AndroidManifest.xml")

        for item in zin.infolist():
            if strip_assets and is_apk_asset(item.filename):
                continue
            if item.filename.startswith("META-INF/") and (
                item.filename.endswith((".SF", ".RSA", ".DSA", ".EC")) or item.filename == "META-INF/MANIFEST.MF"
            ):
                continue
            if item.filename in inject_map or item.filename in extra_bytes:
                continue
            if replace_dex_name and item.filename == replace_dex_name:
                continue
            if replace_bootstrap_dex_name and item.filename == replace_bootstrap_dex_name:
                continue
            if item.filename == "AndroidManifest.xml" and patched_manifest is not None:
                zi = zipfile.ZipInfo(item.filename, date_time=item.date_time)
                zi.compress_type = item.compress_type
                zi.external_attr = item.external_attr
                zout.writestr(zi, patched_manifest)
                continue
            if item.filename == "resources.arsc" and (icon_paths or (old_pkg and final_pkg and old_pkg != final_pkg)):
                arsc_bytes = zin.read(item.filename)
                arsc_changes = 0
                if old_pkg and final_pkg and old_pkg != final_pkg:
                    arsc_bytes, arsc_changes = rewrite_arsc_package_name(arsc_bytes, old_pkg, final_pkg)
                if icon_paths:
                    arsc_bytes = replace_icon_paths(arsc_bytes, icon_paths)
                if arsc_changes:
                    print(f"[ARSC] Updated resources.arsc package table: {old_pkg} -> {final_pkg}")
                zi = zipfile.ZipInfo(item.filename, date_time=item.date_time)
                zi.compress_type = zipfile.ZIP_STORED
                zi.external_attr = item.external_attr
                zout.writestr(zi, arsc_bytes)
                continue
            if (
                old_pkg
                and final_pkg
                and old_pkg != final_pkg
                and item.filename.startswith("res/xml/")
                and item.filename.endswith(".xml")
            ):
                raw_xml = zin.read(item.filename)
                if len(raw_xml) >= 8 and raw_xml[:2] == b"\x03\x00":
                    try:
                        xdoc = AxmlDocument.parse(raw_xml)
                        xchg = xdoc.rewrite_target_package_in_xml(old_pkg, final_pkg)
                        if xchg > 0:
                            raw_xml = xdoc.serialize()
                            print(f"[XML] Updated targetPackage in {item.filename} ({xchg} ref)")
                    except Exception:
                        pass
                zi = zipfile.ZipInfo(item.filename, date_time=item.date_time)
                zi.compress_type = item.compress_type
                zi.external_attr = item.external_attr
                zout.writestr(zi, raw_xml)
                continue

            zi = zipfile.ZipInfo(item.filename, date_time=item.date_time)
            zi.compress_type = item.compress_type
            zi.external_attr = item.external_attr
            zi.flag_bits = item.flag_bits & ~0x8
            if item.is_dir():
                zout.writestr(zi, b"")
            else:
                with zin.open(item, "r") as src, zout.open(zi, "w", force_zip64=item.file_size >= 0xFFFFFFFF) as dst:
                    shutil.copyfileobj(src, dst, length=4 * 1024 * 1024)

        for arc_name, host_file in inject_map.items():
            zout.write(host_file, arcname=arc_name, compress_type=zipfile.ZIP_STORED)
            print(f"[INJECT] {arc_name} <- {host_file}")

        for arc_name, raw_bytes in sorted(extra_bytes.items()):
            zi = zipfile.ZipInfo(arc_name)
            zi.compress_type = zipfile.ZIP_DEFLATED
            zi.external_attr = (0o100644 << 16)
            zout.writestr(zi, raw_bytes)
            print(f"[INJECT] {arc_name} ({len(raw_bytes):,} B)")

        existing_names = set(zin.namelist())
        for dex, replacement in ((bridge_dex, replace_dex_name), (bootstrap_dex, replace_bootstrap_dex_name)):
            if dex is None:
                continue
            dex_arc = replacement or "classes.dex"
            dex_idx = 2
            while replacement is None and dex_arc in existing_names:
                dex_arc = f"classes{dex_idx}.dex"
                dex_idx += 1
            existing_names.add(dex_arc)
            zout.write(dex, arcname=dex_arc, compress_type=zipfile.ZIP_STORED)
            print(f"[INJECT] {dex_arc} <- {dex}")


def cmd_patch(
    apk_path: Path,
    loader_so: Path,
    extra_mods: List[Path],
    out_apk: Path,
    keystore: Optional[Path],
    ks_alias: str,
    ks_pass: str,
    bridge_dex: Optional[Path] = None,
    allow_unbootstrapped: bool = False,
    package_name: Optional[str] = None,
    keep_package_name: bool = False,
    ensure_install_permission: Optional[bool] = None,
    auto_adapt: bool = False,
    base_profile_path: Optional[Path] = None,
    base_binary_path: Optional[Path] = None,
    profiles_dir: Optional[Path] = None,
    aot_bridge: Optional[str] = None,
    profile_path: Optional[Path] = None,
    debug_keystore_path: Path = Path("build/debug.keystore"),
    v4_signing: Optional[bool] = None,
    updater_config: Optional[bytes] = None,
    app_label: str = "",
    app_icon: Optional[Path] = None,
    strip_assets: bool = False,
    ensure_external_resource_permission: Optional[bool] = None,
) -> int:
    zipalign = find_build_tool("zipalign")
    apksigner = find_build_tool("apksigner")
    if not zipalign or not apksigner:
        print("[ERROR] Android build-tools (zipalign/apksigner) not found under ANDROID_HOME", file=sys.stderr)
        return 1
    if not apk_path.is_file():
        print(f"[ERROR] Input APK not found: {apk_path}", file=sys.stderr)
        return 1
    if base_profile_path is not None and not base_profile_path.is_file():
        print(f"[ERROR] Base profile not found: {base_profile_path}", file=sys.stderr)
        return 1
    if base_binary_path is not None and not base_binary_path.is_file():
        print(f"[ERROR] Base binary not found: {base_binary_path}", file=sys.stderr)
        return 1
    if not verify_loader_so(loader_so, verbose=True):
        print("[ERROR] Loader ELF verification failed; aborting APK patch", file=sys.stderr)
        return 1

    with zipfile.ZipFile(apk_path, "r") as zcheck:
        game_bid = _inspect_apk_game_build_id(zcheck) if profile_path else ""
        bs_dex, _ = inspect_dex_bootstrap(zcheck)
        provider_dex = next((name for name in zcheck.namelist()
                             if re.fullmatch(r"classes\d*\.dex", name)
                             and f"L{BOOTSTRAP_PROVIDER.replace('.', '/')};".encode() in zcheck.read(name)), None
                            ) if bs_dex else None
        icon_paths = None
        if app_icon is not None:
            aapt2 = find_build_tool("aapt2")
            if not aapt2 or "resources.arsc" not in zcheck.namelist():
                raise ValueError("替换图标需要 aapt2 和 APK 资源表。")
            dump = subprocess.check_output([str(aapt2), "dump", "resources", str(apk_path)],
                                           encoding="utf-8", errors="replace", creationflags=android_tool_creationflags())
            icon_paths = icon_resource_paths(zcheck.read("AndroidManifest.xml"), dump, zcheck.read)
    ensure_provider = provider_dex is not None or (bs_dex is None and not allow_unbootstrapped)
    aot_bridge = aot_bridge or "on"
    if bs_dex is not None:
        print(f"[CHECK] Verified DEX bootstrap in {bs_dex}")
    elif not ensure_provider:
        print("[WARN] APK has no arkloader DEX bootstrap (--allow-unbootstrapped set)", file=sys.stderr)

    inject_map = {f"lib/arm64-v8a/{loader_so.name}": loader_so}
    for mod_so in extra_mods:
        if not mod_so.is_file():
            print(f"[ERROR] Mod .so not found: {mod_so}", file=sys.stderr)
            return 1
        inject_map[f"lib/arm64-v8a/{mod_so.name}"] = mod_so

    extra_bytes_map: Dict[str, bytes] = {}
    if app_icon is not None:
        extra_bytes_map[ICON_PATH] = read_icon(app_icon)
    if updater_config is not None:
        extra_bytes_map[APK_UPDATER_SETTINGS] = updater_config
    if profile_path is not None:
        prof_bytes = profile_path.read_bytes()
        profile = json.loads(prof_bytes)
        if (not isinstance(profile, dict) or profile.get("schema_version") not in (2, 3)
                or profile.get("platform") != "android-arm64" or profile.get("arch") != "arm64-v8a"
                or "review_required" in profile or not game_bid
                or str(profile.get("build_id", "")).lower() != game_bid
                or len(prof_bytes) > 4 * 1024 * 1024):
            print("[ERROR] Selected profile does not match this APK's Android ARM64 Build ID", file=sys.stderr)
            return 1
        prof_arc, profile_info = APK_SELECTED_PROFILE, {}
    else:
        try:
            prof_arc, prof_bytes, profile_info = prepare_apk_auto_adapt(
                apk_path,
                auto_adapt=auto_adapt or aot_bridge == "on",
                base_profile_path=base_profile_path,
                base_binary_path=base_binary_path,
                profiles_dir=profiles_dir,
            )
        except (OSError, ValueError, KeyError) as exc:
            print(f"[ERROR] Android binding profile: {exc}", file=sys.stderr)
            return 1
    if prof_arc is not None and prof_bytes is not None:
        extra_bytes_map[prof_arc] = prof_bytes

    has_updater_ext = any(m.name == "libark_updater_ext.so" for m in extra_mods)
    effective_install_perm = has_updater_ext if ensure_install_permission is None else bool(ensure_install_permission)
    if ensure_external_resource_permission is None:
        ensure_external_resource_permission = bool(strip_assets)

    replace_bootstrap_dex_name: Optional[str] = None
    if provider_dex is not None:
        with zipfile.ZipFile(apk_path, "r") as zcheck:
            pblob = zcheck.read(provider_dex)
        if b"Llow/moe/AppActivity;" not in pblob and b"Lorg/arkmodloader/bridge/ArkPlatformBridge;" not in pblob:
            replace_bootstrap_dex_name = provider_dex

    with tempfile.TemporaryDirectory(prefix="arkpatcher_") as tmp_str:
        tmp = Path(tmp_str)
        unsigned_apk = tmp / "unsigned.apk"
        aligned_apk = tmp / "aligned.apk"
        bootstrap_dex = None
        try:
            if ensure_provider and (provider_dex is None or replace_bootstrap_dex_name is not None):
                java_source = tmp / "ArkLoaderInitProvider.java"
                java_source.write_text(JAVA_INIT_PROVIDER, encoding="utf-8")
                bootstrap_dex = tmp / "ark_bootstrap.dex"
                if not build_java_dex([java_source], bootstrap_dex):
                    return 1
        except (OSError, ValueError, subprocess.CalledProcessError) as exc:
            print(f"[ERROR] APK bootstrap packaging failed: {exc}", file=sys.stderr)
            return 1
        if aot_bridge != "off":
            try:
                if prof_bytes is not None:
                    profile = json.loads(prof_bytes)
                elif profile_info.get("profile"):
                    profile = json.loads(Path(profile_info["profile"]).read_text(encoding="utf-8"))
                else:
                    raise ValueError("No matched or auto-adapted Android profile")
                plan = load_static_bridge_plan_from_profile_dict(profile, platform="android")
                if not (plan.inline_targets or plan.gate_targets or plan.imm_targets):
                    raise ValueError("Matched Android profile has no static bridge sites")
                with zipfile.ZipFile(apk_path) as source:
                    payload = inject_static_bridge_into_elf(source.read(GAME_SO_ARCNAME), plan)
                game_so = tmp / "libcocos2dcpp.so"
                game_so.write_bytes(payload)
                inject_map[GAME_SO_ARCNAME] = game_so
                print(f"[AOT] Android static bridge: {len(plan.inline_targets)} inline, "
                      f"{len(plan.gate_targets)} gates, {len(plan.imm_targets)} immediates")
            except (ValueError, OSError, KeyError) as exc:
                if aot_bridge == "on":
                    print(f"[ERROR] Android static bridge: {exc}", file=sys.stderr)
                    return 1
                print(f"[AOT] Keeping original Android game library: {exc}")

            if GAME_SO_ARCNAME in inject_map:
                try:
                    with zipfile.ZipFile(apk_path) as source:
                        provider = source.read(FMOD_PROVIDER_ARCNAME)
                    provider_plan = fmod_provider_bridge_plan(provider)
                    provider_so = tmp / "libfmodProvider.so"
                    provider_so.write_bytes(inject_static_bridge_into_elf(provider, provider_plan))
                    inject_map[FMOD_PROVIDER_ARCNAME] = provider_so
                    print(f"[AOT] FMOD provider static bridge: {len(provider_plan.inline_targets)} inline")
                except (ValueError, OSError, KeyError) as exc:
                    print(f"[AOT] Keeping original FMOD provider: {exc}")

        repackage_apk_zip(
            apk_path,
            unsigned_apk,
            inject_map,
            extra_bytes_map=extra_bytes_map,
            bridge_dex=bridge_dex,
            bootstrap_dex=bootstrap_dex,
            replace_bootstrap_dex_name=replace_bootstrap_dex_name,
            ensure_bootstrap_provider=ensure_provider,
            package_name=package_name,
            keep_package_name=keep_package_name,
            effective_install_perm=effective_install_perm,
            app_label=app_label,
            icon_paths=icon_paths,
            strip_assets=strip_assets,
            ensure_external_resource_permission=ensure_external_resource_permission,
        )

        run_android_tool([str(zipalign), "-f", "-P", "16", "4", str(unsigned_apk), str(aligned_apk)])

        out_apk.parent.mkdir(parents=True, exist_ok=True)
        sign_android_apk(apksigner, aligned_apk, out_apk, keystore, ks_alias, ks_pass,
                         debug_keystore_path, v4=v4_signing)
        print(f"[DONE] Signed patched APK written to: {out_apk}")
    return 0


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="ArkPatcher non-root Android APK repackager & signer")
    sub = parser.add_subparsers(dest="cmd", required=True)

    sub.add_parser("doctor", help="Check Android SDK build-tools, NDK llvm-readelf and keytool")

    p_ver = sub.add_parser("verify-loader", help="Verify libarkloader.so AArch64 ABI, 16KB align & exports")
    p_ver.add_argument("loader", type=Path)

    p_ext = sub.add_parser("verify-extension", help="Verify standalone extension .so AArch64 ABI, 16KB align, 3 exports & zero libark* DT_NEEDED")
    p_ext.add_argument("extension", type=Path)

    p_ins = sub.add_parser("inspect", help="Inspect native libraries inside an APK")
    p_ins.add_argument("apk", type=Path)

    p_ins_ipa = sub.add_parser("inspect-ipa", help="Inspect bundle info, Mach-O UUID/cryptid, and Frameworks in an iOS IPA")
    p_ins_ipa.add_argument("ipa", type=Path)

    p_bs = sub.add_parser("bootstrap-smali", help="Emit AppActivity.<clinit> smali & Java ContentProvider bootstrap")
    p_bs.add_argument("--out-dir", type=Path, default=None)

    default_bridge_java = Path(__file__).resolve().parents[2] / "platforms" / "android" / "java" / "org" / "arkmodloader" / "bridge" / "ArkPlatformBridge.java"

    p_bd = sub.add_parser("build-bridge-dex", help="Compile ArkPlatformBridge.java into classes.dex")
    p_bd.add_argument("--java", type=Path, default=default_bridge_java)
    p_bd.add_argument("--out", required=True, type=Path)
    p_bd.add_argument("--with-updater", action="store_true",
                      help="Include ArkApkUpdater.java for on-device APK repackaging/signing (only needed with libark_updater_ext.so)")

    p_proj = sub.add_parser("patch-project", help="Inject libarkloader.so into an unpacked APK project dir")
    p_proj.add_argument("--project-dir", required=True, type=Path)
    p_proj.add_argument("--loader", required=True, type=Path)
    p_proj.add_argument("--mod-so", action="append", default=[], type=Path)
    p_proj.add_argument("--bridge-dex", type=Path, default=None, help="Optional prebuilt ArkPlatformBridge DEX")
    p_proj.add_argument("--with-platform-bridge", action="store_true", help="Compile & inject ArkPlatformBridge DEX")
    p_proj.add_argument("--auto-adapt", action="store_true",
                        help="Generate & bundle assets/ark_profiles/auto-<short_id>.profile.json when game Build-ID is unknown")
    p_proj.add_argument("--base-profile", type=Path, default=None, help="Optional baseline profile JSON for --auto-adapt")
    p_proj.add_argument("--base-binary", type=Path, default=None, help="Optional baseline libcocos2dcpp.so for --auto-adapt")
    p_proj.add_argument("--profiles-dir", type=Path, default=None, help="Optional custom directory of reviewed *.profile.json")

    p_pat = sub.add_parser("patch", help="Inject libarkloader.so (+ optional native mods), zipalign and sign")
    p_pat.add_argument("--apk", required=True, type=Path, help="Input APK path")
    p_pat.add_argument("--loader", required=True, type=Path, help="Path to built libarkloader.so")
    p_pat.add_argument("--mod-so", action="append", default=[], type=Path, help="Optional native mod .so to bundle")
    p_pat.add_argument("--bridge-dex", type=Path, default=None, help="Optional prebuilt ArkPlatformBridge DEX")
    p_pat.add_argument("--with-platform-bridge", action="store_true", help="Compile & inject ArkPlatformBridge DEX")
    p_pat.add_argument("--out", required=True, type=Path, help="Output signed APK path")
    p_pat.add_argument("--keystore", type=Path, default=None, help="Optional custom keystore (.jks/.keystore)")
    p_pat.add_argument("--alias", default="arkdebug", help="Keystore alias")
    p_pat.add_argument("--pass", dest="ks_pass", default="arkmodloader", help="Keystore password")
    p_pat.add_argument("--allow-unbootstrapped", action="store_true",
                       help="Skip automatic provider injection when the APK lacks an existing bootstrap")
    p_pat.add_argument("--package-name", default=None,
                       help="Override output Android package name (default: gem.arc.aml / gem.arc.aml.cn)")
    p_pat.add_argument("--keep-package-name", action="store_true",
                       help="Keep the original Android package name instead of renaming to gem.arc.aml")
    p_pat.add_argument("--with-install-permission", action="store_true",
                       help="Force injecting android.permission.REQUEST_INSTALL_PACKAGES (auto-enabled only when libark_updater_ext.so is bundled)")
    p_pat.add_argument("--no-install-permission", action="store_true",
                       help="Never inject android.permission.REQUEST_INSTALL_PACKAGES even when libark_updater_ext.so is bundled")
    p_pat.add_argument("--auto-adapt", action="store_true",
                       help="Automatically relocate bindings & bundle assets/ark_profiles/auto-<short_id>.profile.json when game Build-ID is unknown")
    p_pat.add_argument("--aot-bridge", choices=("auto", "on", "off"), default=None,
                       help="Set the Android static bridge mode (default: on, with unknown Build-ID adaptation)")
    p_pat.add_argument("--base-profile", type=Path, default=None, help="Optional baseline profile JSON for --auto-adapt")
    p_pat.add_argument("--base-binary", type=Path, default=None, help="Optional baseline libcocos2dcpp.so for --auto-adapt")
    p_pat.add_argument("--profiles-dir", type=Path, default=None, help="Optional custom directory of reviewed *.profile.json")
    p_pat.add_argument("--profile", type=Path, help="Bundle an explicit Android profile matching the APK Build ID")
    p_pat.add_argument("--app-name", default="", help="Set the Android application and launcher label")
    p_pat.add_argument("--app-icon", type=Path, help="Replace the Android launcher icon with a PNG")
    p_pat.add_argument("--no-assets", dest="strip_assets", action="store_true",
                       help="Omit source APK assets while keeping injected Ark configuration")
    p_pat.add_argument("--external-resource-permission", choices=("auto", "on", "off"), default="auto",
                       help="Declare Android All files access for external assets (auto: when --no-assets is enabled)")

    p_ipa = sub.add_parser("patch-ipa", help="Inject libarkloader.dylib (+ extensions & AOT static bridge) into a decrypted iOS IPA -> unsigned IPA")
    p_ipa.add_argument("--ipa", required=True, type=Path, help="Input decrypted IPA path")
    p_ipa.add_argument("--loader", required=True, type=Path, help="Path to built libarkloader.dylib")
    p_ipa.add_argument("--mod-dylib", action="append", default=[], type=Path, help="Optional standalone extension/mod .dylib to bundle in Frameworks/")
    p_ipa.add_argument("--out", required=True, type=Path, help="Output unsigned injected IPA path")
    p_ipa.add_argument("--profile", type=Path, default=None, help="Explicit iOS binding profile JSON for AOT static bridge (auto-detected by Mach-O UUID when omitted)")
    ipa_aot = p_ipa.add_mutually_exclusive_group()
    ipa_aot.add_argument("--aot-bridge", choices=("auto", "on", "off"), default="on",
                         help="Set the iOS static bridge mode (default: on, with unknown UUID adaptation)")
    ipa_aot.add_argument("--no-static-bridge", dest="aot_bridge", action="store_const", const="off",
                         help="Alias for --aot-bridge off")
    p_ipa.add_argument("--strip-plugins", action="store_true", help="Remove PlugIns/ and Watch/ app extensions (helpful for free Apple ID sideloading)")
    p_ipa.add_argument("--no-file-sharing", action="store_true", help="Do not set UIFileSharingEnabled / UISupportsDocumentBrowser in Info.plist")
    p_ipa.add_argument("--bundle-id", default=None,
                       help="Override output iOS CFBundleIdentifier (default: gem.arc.aml / gem.arc.aml.cn)")
    p_ipa.add_argument("--keep-bundle-id", action="store_true",
                       help="Keep the original iOS CFBundleIdentifier instead of renaming to gem.arc.aml")
    p_ipa.add_argument("--auto-adapt", action="store_true",
                       help="Automatically relocate bindings, bundle Frameworks/ark_profiles/auto-<short_id>.profile.json & emit AOT static bridge when Mach-O UUID is unknown")
    p_ipa.add_argument("--base-profile", type=Path, default=None, help="Optional baseline iOS profile JSON for --auto-adapt")
    p_ipa.add_argument("--base-binary", type=Path, default=None, help="Optional baseline decrypted Arc-mobile Mach-O for --auto-adapt")
    p_ipa.add_argument("--profiles-dir", type=Path, default=None, help="Optional custom directory of reviewed *.profile.json")
    p_ipa.add_argument("--app-name", default="", help="Set the iOS CFBundleDisplayName / CFBundleName")
    p_ipa.add_argument("--app-icon", type=Path, default=None, help="Replace the iOS primary AppIcon with a PNG (generates @2x/@3x iPhone & iPad sizes)")

    args = parser.parse_args(argv)
    if args.cmd == "doctor":
        return cmd_doctor()
    if args.cmd == "verify-loader":
        return 0 if verify_loader_so(args.loader, verbose=True) else 1
    if args.cmd == "verify-extension":
        return 0 if verify_extension_so(args.extension, verbose=True) else 1
    if args.cmd == "inspect":
        return cmd_inspect(args.apk)
    if args.cmd == "inspect-ipa":
        return cmd_inspect_ipa(args.ipa)
    if args.cmd == "patch-ipa":
        return cmd_patch_ipa(
            args.ipa,
            args.loader,
            args.mod_dylib,
            args.out,
            strip_plugins=args.strip_plugins,
            enable_file_sharing=not args.no_file_sharing,
            profile_path=args.profile,
            enable_static_bridge=args.aot_bridge != "off",
            require_static_bridge=args.aot_bridge == "on",
            bundle_id=args.bundle_id,
            keep_bundle_id=args.keep_bundle_id,
            auto_adapt=args.auto_adapt,
            base_profile_path=args.base_profile,
            base_binary_path=args.base_binary,
            profiles_dir=args.profiles_dir,
            app_label=args.app_name,
            app_icon=args.app_icon,
        )
    if args.cmd == "bootstrap-smali":
        return cmd_bootstrap_smali(args.out_dir)
    if args.cmd == "build-bridge-dex":
        return cmd_build_bridge_dex(args.java, args.out, include_updater=args.with_updater)
    if args.cmd == "patch-project":
        bdex = args.bridge_dex
        if args.with_platform_bridge and bdex is None:
            bdex = Path("build/ark_platform_bridge.dex")
            has_upd = any(m.name == "libark_updater_ext.so" for m in args.mod_so)
            if not build_platform_bridge_dex(default_bridge_java, bdex, include_updater=has_upd):
                return 1
        return cmd_patch_project(
            args.project_dir,
            args.loader,
            args.mod_so,
            bdex,
            auto_adapt=args.auto_adapt,
            base_profile_path=args.base_profile,
            base_binary_path=args.base_binary,
            profiles_dir=args.profiles_dir,
            app_label=args.app_name,
            app_icon=args.app_icon,
        )
    if args.cmd == "patch":
        has_upd = any(m.name == "libark_updater_ext.so" for m in args.mod_so)
        bdex = args.bridge_dex
        if args.with_platform_bridge and bdex is None:
            bdex = Path("build/ark_platform_bridge.dex")
            if not build_platform_bridge_dex(default_bridge_java, bdex, include_updater=has_upd):
                return 1
        install_perm_opt: Optional[bool] = None
        if args.no_install_permission:
            install_perm_opt = False
        elif args.with_install_permission:
            install_perm_opt = True
        return cmd_patch(
            args.apk,
            args.loader,
            args.mod_so,
            args.out,
            args.keystore,
            args.alias,
            args.ks_pass,
            bdex,
            allow_unbootstrapped=args.allow_unbootstrapped,
            package_name=args.package_name,
            keep_package_name=args.keep_package_name,
            ensure_install_permission=install_perm_opt,
            auto_adapt=args.auto_adapt,
            base_profile_path=args.base_profile,
            base_binary_path=args.base_binary,
            profiles_dir=args.profiles_dir,
            aot_bridge=args.aot_bridge,
            profile_path=args.profile,
            app_label=args.app_name,
            app_icon=args.app_icon,
            strip_assets=args.strip_assets,
            ensure_external_resource_permission={"on": True, "off": False}.get(args.external_resource_permission),
        )
    return 1


if __name__ == "__main__":
    sys.exit(main())
