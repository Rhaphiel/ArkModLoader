#!/usr/bin/env python3
"""
ArkModLoader 3.1.0 Automated Android Emulator & iOS Simulator Verification Runner.

Deploys `tests/fixtures/sdk_310_emulator_test_mod` onto an Android emulator/device
(via `adb`) or an iOS simulator/container (via `xcrun simctl`), runs automated SDK
verification phases (boot, gl_ready, main_menu, optional song_select + gameplay),
checks custom-directory log export outside restricted `data/` paths, detects fatal
crash signatures, writes JSON + Markdown reports, and restores original device state.

Usage examples:
  # Self-test parser, manifest, and mod packager on host PC (no device required):
  python tools/run_emulator_test_suite.py --self-test

  # Package the test mod as a portable ZIP for manual drag-and-drop / File Import:
  python tools/run_emulator_test_suite.py --package-mod build/ark.sdk_310_emulator_test.zip

  # Run on a connected Android emulator (auto-detects emulator-* if --device omitted):
  python tools/run_emulator_test_suite.py --platform android --test-export-dir /sdcard/Download/ArkEmuLogs --report build/emu_android_report.json

  # Run on a booted iOS Simulator (macOS with Xcode / xcrun simctl):
  python tools/run_emulator_test_suite.py --platform ios --bundle-id moe.low.arc --report build/emu_ios_report.json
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
import time
import zipfile
import zlib
from pathlib import Path
from typing import Dict, List, Optional, Sequence, Tuple

REPO_ROOT = Path(__file__).resolve().parent.parent
TEST_MOD_ID = "ark.sdk_310_emulator_test"
TEST_MOD_SRC = REPO_ROOT / "tests" / "fixtures" / "sdk_310_emulator_test_mod"
# ARK_CAP_FILE_IMPORT (1 << 13 = 8192): high-risk capability declared by the emulator test mod
TEST_MOD_CONSENT_MASK = 1 << 13

DEFAULT_ANDROID_PACKAGE = "moe.zkd.arc"
DEFAULT_ANDROID_ACTIVITY = "low.moe.AppActivity"
DEFAULT_IOS_BUNDLE_ID = "moe.low.arc"

CRASH_PATTERNS = [
    re.compile(r"FATAL EXCEPTION", re.IGNORECASE),
    re.compile(r"Fatal signal \d+", re.IGNORECASE),
    re.compile(r"\bSIGSEGV\b|\bSIGABRT\b|\bSIGBUS\b|\bSIGILL\b"),
    re.compile(r"TOMBSTONE|Build fingerprint:.*backtrace:", re.IGNORECASE),
    re.compile(r"ArkLoader.*(Script execution failed|callback error|watchdog)", re.IGNORECASE),
    re.compile(r"LuaHost.*(Script execution failed|Script load failed|callback error|watchdog)", re.IGNORECASE),
    re.compile(r"EXC_BAD_ACCESS|EXC_CRASH|NSInternalInconsistencyException", re.IGNORECASE),
]


def build_test_mods_state(existing_text: str, keep_user_mods: bool) -> str:
    """Build temporary mods_state.dat enabling TEST_MOD_ID with its high-risk consent granted.

    Preserves either the modern ArkDoc versioned JSON envelope (with recomputed CRC-32)
    or the legacy `key=value` format seamlessly.
    """
    stripped = (existing_text or "").strip()
    if stripped.startswith("{"):
        try:
            doc = json.loads(stripped)
            if isinstance(doc, dict) and isinstance(doc.get("payload"), dict):
                payload = doc["payload"]
                enabled = payload.get("enabled")
                if not isinstance(enabled, dict):
                    enabled = {}
                    payload["enabled"] = enabled
                consents = payload.get("consents")
                if not isinstance(consents, dict):
                    consents = {}
                    payload["consents"] = consents
                if not keep_user_mods:
                    for k in list(enabled.keys()):
                        if k not in (TEST_MOD_ID, "ark.mod_manager"):
                            enabled[k] = False
                    enabled["ark.mod_manager"] = True
                enabled[TEST_MOD_ID] = True
                prev_mask = int(consents.get(TEST_MOD_ID, 0) or 0)
                consents[TEST_MOD_ID] = prev_mask | TEST_MOD_CONSENT_MASK
                payload_json = json.dumps(payload, ensure_ascii=False, separators=(",", ":"))
                crc_hex = f"{zlib.crc32(payload_json.encode('utf-8')) & 0xFFFFFFFF:08x}"
                ark_doc = int(doc.get("ark_doc", 1) or 1)
                ns = str(doc.get("namespace", "mods_state") or "mods_state")
                sv = int(doc.get("schema_version", 1) or 1)
                return (
                    f'{{"ark_doc":{ark_doc},"namespace":{json.dumps(ns, ensure_ascii=False)},'
                    f'"schema_version":{sv},"crc32":"{crc_hex}","payload":{payload_json}}}\n'
                )
        except Exception:
            pass

    state_map: Dict[str, str] = {}
    for raw in (existing_text or "").splitlines():
        if "=" in raw:
            k, v = raw.split("=", 1)
            k = k.strip()
            if k:
                state_map[k] = v.strip()
    if not keep_user_mods:
        for k in list(state_map.keys()):
            if k.startswith("consent:"):
                continue
            if k not in (TEST_MOD_ID, "ark.mod_manager"):
                state_map[k] = "0"
        state_map["ark.mod_manager"] = "1"
    state_map[TEST_MOD_ID] = "1"
    consent_key = f"consent:{TEST_MOD_ID}"
    try:
        prev_mask = int(state_map.get(consent_key, "0"), 0)
    except ValueError:
        prev_mask = 0
    state_map[consent_key] = str(prev_mask | TEST_MOD_CONSENT_MASK)
    return "\n".join(f"{k}={v}" for k, v in sorted(state_map.items())) + "\n"


def find_adb(explicit: Optional[str]) -> str:
    if explicit:
        return explicit
    candidates = [
        shutil.which("adb"),
        r"D:\WorkingTable\AndroidSDK\Sdk\platform-tools\adb.exe",
        os.path.join(os.environ.get("ANDROID_HOME", ""), "platform-tools", "adb.exe"),
        os.path.join(os.environ.get("ANDROID_SDK_ROOT", ""), "platform-tools", "adb.exe"),
        os.path.join(os.environ.get("ANDROID_HOME", ""), "platform-tools", "adb"),
    ]
    for c in candidates:
        if c and Path(c).exists():
            return str(c)
    return "adb"


def run_proc(cmd: Sequence[str], check: bool = True) -> subprocess.CompletedProcess:
    proc = subprocess.run(
        list(cmd),
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        encoding="utf-8",
        errors="replace",
    )
    if check and proc.returncode != 0:
        raise RuntimeError(f"Command failed ({proc.returncode}): {' '.join(cmd)}\n{proc.stdout}")
    return proc


def adb_cmd(adb: str, device: str, *args: str, check: bool = True) -> subprocess.CompletedProcess:
    prefix = [adb] + (["-s", device] if device else [])
    return run_proc(prefix + list(args), check=check)


def discover_android_device(adb: str, explicit: str) -> str:
    if explicit:
        return explicit
    proc = run_proc([adb, "devices"], check=False)
    devices: List[str] = []
    for line in (proc.stdout or "").splitlines()[1:]:
        parts = line.strip().split()
        if len(parts) >= 2 and parts[1] == "device":
            devices.append(parts[0])
    if not devices:
        raise RuntimeError("No connected Android emulator or device found via `adb devices`.")
    for d in devices:
        if d.startswith("emulator-"):
            return d
    return devices[0]


def adb_push_file(adb: str, device: str, package: str, local_path: Path, remote_path: str) -> None:
    proc = adb_cmd(adb, device, "push", str(local_path), remote_path, check=False)
    if proc.returncode == 0:
        return
    tmp_remote = f"/data/local/tmp/_ark_emu_{os.getpid()}_{local_path.name}"
    adb_cmd(adb, device, "push", str(local_path), tmp_remote)
    remote_dir = os.path.dirname(remote_path)
    r_su = adb_cmd(
        adb,
        device,
        "shell",
        f"su -c 'mkdir -p {remote_dir} && cp {tmp_remote} {remote_path} && chmod 666 {remote_path} && rm -f {tmp_remote}'",
        check=False,
    )
    if r_su.returncode == 0:
        return
    r_runas = adb_cmd(
        adb,
        device,
        "shell",
        f"run-as {package} sh -c 'mkdir -p {remote_dir} && cp {tmp_remote} {remote_path}'",
        check=False,
    )
    adb_cmd(adb, device, "shell", "rm", "-f", tmp_remote, check=False)
    if r_runas.returncode != 0:
        raise RuntimeError(f"Failed pushing {local_path} -> {remote_path}:\n{proc.stdout}\n{r_su.stdout}\n{r_runas.stdout}")


def adb_get_screen_size(adb: str, device: str) -> Tuple[int, int]:
    proc = adb_cmd(adb, device, "shell", "wm", "size", check=False)
    m = re.search(r"(\d+)x(\d+)", proc.stdout or "")
    if not m:
        return (2400, 1080)
    w, h = int(m.group(1)), int(m.group(2))
    return (max(w, h), min(w, h))


def prepare_mod_staging(
    out_dir: Path,
    *,
    include_gameplay: bool = False,
    custom_export_dir: str = "",
) -> Path:
    if not (TEST_MOD_SRC / "mod.json").is_file() or not (TEST_MOD_SRC / "main.lua").is_file():
        raise FileNotFoundError(f"Test mod source missing at {TEST_MOD_SRC}")
    dst = out_dir / TEST_MOD_ID
    if dst.exists():
        shutil.rmtree(dst)
    shutil.copytree(TEST_MOD_SRC, dst)
    main_lua = dst / "main.lua"
    text = main_lua.read_text(encoding="utf-8")
    if include_gameplay:
        text = text.replace("local AUTO_LAUNCH_GAMEPLAY = false", "local AUTO_LAUNCH_GAMEPLAY = true", 1)
    if custom_export_dir:
        esc = custom_export_dir.replace("\\", "\\\\").replace('"', '\\"')
        text = text.replace('local CUSTOM_EXPORT_DIR = ""', f'local CUSTOM_EXPORT_DIR = "{esc}"', 1)
    main_lua.write_text(text, encoding="utf-8", newline="\n")
    return dst


def package_mod_zip(out_zip: Path, *, include_gameplay: bool = False, custom_export_dir: str = "") -> Path:
    out_zip.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="ark_emu_pkg_") as td:
        staged = prepare_mod_staging(Path(td), include_gameplay=include_gameplay, custom_export_dir=custom_export_dir)
        with zipfile.ZipFile(out_zip, "w", compression=zipfile.ZIP_DEFLATED) as zf:
            for item in sorted(staged.rglob("*")):
                if item.is_file():
                    arc = f"{TEST_MOD_ID}/{item.relative_to(staged).as_posix()}"
                    zf.write(item, arcname=arc)
    return out_zip


def parse_app_display_id(dumpsys_window_displays: str, package: str) -> Optional[int]:
    """Parse `dumpsys window displays` to locate the virtual displayId hosting `package`."""
    cur_display: Optional[int] = None
    for line in (dumpsys_window_displays or "").splitlines():
        m_disp = re.search(r"Display:\s+mDisplayId=(\d+)\b", line)
        if m_disp:
            cur_display = int(m_disp.group(1))
            continue
        if cur_display is not None and package in line and (
            "mCurrentFocus=" in line or "mFocusedApp=" in line or "AppActivity" in line
        ):
            return cur_display
    return None


def adb_find_app_display_id(adb: str, device: str, package: str) -> Optional[int]:
    """Detect the Android virtual displayId hosting `package` (required on multi-display emulators like MuMu 12)."""
    res = adb_cmd(adb, device, "shell", "dumpsys", "window", "displays", check=False)
    return parse_app_display_id(res.stdout or "", package)


def adb_tap(adb: str, device: str, package: str, x: int, y: int) -> None:
    disp = adb_find_app_display_id(adb, device, package)
    if disp is not None and disp > 0:
        adb_cmd(adb, device, "shell", "input", "-d", str(disp), "tap", str(x), str(y), check=False)
    else:
        adb_cmd(adb, device, "shell", "input", "tap", str(x), str(y), check=False)


def parse_emu_test_logs(log_text: str, package: str = DEFAULT_ANDROID_PACKAGE) -> Dict:
    cases: List[Dict] = []
    phases_done: Dict[str, Tuple[int, int, int]] = {}
    crashes: List[str] = []

    app_tokens = tuple(dict.fromkeys(("ArkModLoader", "ArkLoader", package, "low.moe", "libcocos2dcpp", "libarkloader")))
    for line in log_text.splitlines():
        idx = line.find("ARK_EMU_TEST|")
        if idx != -1:
            parts = line[idx:].strip().split("|")
            if len(parts) >= 4:
                kind = parts[1]
                if kind in ("PASS", "FAIL", "SKIP") and len(parts) >= 5:
                    cases.append({
                        "status": kind,
                        "phase": parts[2],
                        "name": parts[3],
                        "detail": "|".join(parts[4:]),
                    })
                elif kind == "PHASE_DONE" and len(parts) >= 6:
                    phase = parts[2]
                    pm = re.search(r"passed=(\d+)", parts[3])
                    fm = re.search(r"failed=(\d+)", parts[4])
                    sm = re.search(r"skipped=(\d+)", parts[5])
                    phases_done[phase] = (
                        int(pm.group(1)) if pm else 0,
                        int(fm.group(1)) if fm else 0,
                        int(sm.group(1)) if sm else 0,
                    )
            continue

        for pat in CRASH_PATTERNS:
            if pat.search(line) and any(tok in line for tok in app_tokens):
                crashes.append(line.strip())
                break

    return {
        "cases": cases,
        "phases_done": phases_done,
        "crashes": crashes,
    }


def merge_json_report(parsed: Dict, json_report_text: str) -> Dict:
    if not json_report_text.strip():
        return parsed
    try:
        data = json.loads(json_report_text)
    except Exception:
        return parsed
    if not isinstance(data, dict) or not isinstance(data.get("phases"), dict):
        return parsed

    seen = {(c["phase"], c["name"]) for c in parsed["cases"]}
    for pname, pval in data["phases"].items():
        if not isinstance(pval, dict):
            continue
        parsed["phases_done"].setdefault(
            pname,
            (int(pval.get("passed", 0)), int(pval.get("failed", 0)), int(pval.get("skipped", 0))),
        )
        for cname, cval in (pval.get("cases") or {}).items():
            if (pname, cname) in seen or not isinstance(cval, dict):
                continue
            seen.add((pname, cname))
            parsed["cases"].append({
                "status": str(cval.get("status", "FAIL")),
                "phase": pname,
                "name": cname,
                "detail": str(cval.get("detail", "")),
            })
    return parsed


def render_markdown_report(summary: Dict) -> str:
    lines = [
        "# ArkModLoader 3.1.0 Emulator / Device Automated Test Report",
        "",
        f"- **Platform**: `{summary['platform']}`",
        f"- **Target**: `{summary['target']}`",
        f"- **App ID**: `{summary['app_id']}`",
        f"- **Result**: **{'PASS' if summary['ok'] else 'FAIL'}** "
        f"(passed={summary['total_pass']}, failed={summary['total_fail']}, skipped={summary['total_skip']}, crashes={len(summary['crashes'])})",
        f"- **Phases completed**: `{', '.join(summary['phases_completed']) or 'none'}`",
    ]
    if summary["missing_phases"]:
        lines.append(f"- **Missing required phases**: `{', '.join(summary['missing_phases'])}`")
    if summary.get("custom_export_verified") is not None:
        lines.append(f"- **Custom export directory verified**: `{summary['custom_export_verified']}`")
    lines.extend(["", "| Phase | Case | Status | Detail |", "|---|---|---|---|"])
    for c in summary["cases"]:
        det = str(c["detail"]).replace("|", "\\|")
        lines.append(f"| `{c['phase']}` | `{c['name']}` | **{c['status']}** | {det} |")
    if summary["crashes"]:
        lines.extend(["", "## Crash / Fatal Error Signatures", ""])
        for line in summary["crashes"][:20]:
            lines.append(f"- `{line}`")
    lines.append("")
    return "\n".join(lines)


def write_reports(summary: Dict, json_path: Optional[Path], md_path: Optional[Path]) -> None:
    if json_path:
        json_path.parent.mkdir(parents=True, exist_ok=True)
        json_path.write_text(json.dumps(summary, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
        print(f"Saved JSON report: {json_path}")
    if md_path:
        md_path.parent.mkdir(parents=True, exist_ok=True)
        md_path.write_text(render_markdown_report(summary), encoding="utf-8")
        print(f"Saved Markdown report: {md_path}")


def run_android_emulator(args: argparse.Namespace) -> bool:
    adb = find_adb(args.adb or None)
    device = discover_android_device(adb, args.device)
    package = args.package or DEFAULT_ANDROID_PACKAGE
    activity = args.activity or DEFAULT_ANDROID_ACTIVITY
    print(f"\n==> [Android Emulator/Device Test] serial={device} pkg={package}")

    if args.install_apk:
        print(f"  Installing APK: {args.install_apk}")
        adb_cmd(adb, device, "install", "-r", args.install_apk)

    base_dir = f"/sdcard/Android/data/{package}/files/arkmodloader"
    remote_mod_dir = f"{base_dir}/mods/{TEST_MOD_ID}"
    remote_state = f"{base_dir}/mods_state.dat"
    remote_settings = f"{base_dir}/settings.cfg"
    remote_quarantine = f"{base_dir}/cache/quarantine.dat"
    remote_report = f"{base_dir}/mod_data/{TEST_MOD_ID}/files/last_emulator_report.json"

    tmp_dir = Path(tempfile.mkdtemp(prefix="ark_emu_android_"))
    backup_state = tmp_dir / "mods_state.dat"
    backup_settings = tmp_dir / "settings.cfg"
    backup_quarantine = tmp_dir / "quarantine.dat"
    had_state = False
    had_settings = False
    had_quarantine = False
    custom_export_dir = args.test_export_dir or ""

    try:
        adb_cmd(adb, device, "shell", "mkdir", "-p", f"{base_dir}/mods", f"{base_dir}/mod_data", check=False)
        if custom_export_dir:
            adb_cmd(adb, device, "shell", "mkdir", "-p", custom_export_dir, check=False)
        if adb_cmd(adb, device, "pull", remote_state, str(backup_state), check=False).returncode == 0 and backup_state.exists():
            had_state = True
        if adb_cmd(adb, device, "pull", remote_settings, str(backup_settings), check=False).returncode == 0 and backup_settings.exists():
            had_settings = True
        if adb_cmd(adb, device, "pull", remote_quarantine, str(backup_quarantine), check=False).returncode == 0 and backup_quarantine.exists():
            had_quarantine = True
            # Clear stale quarantine only if it references TEST_MOD_ID
            q_text = backup_quarantine.read_text(encoding="utf-8", errors="ignore")
            if TEST_MOD_ID in q_text:
                adb_cmd(adb, device, "shell", "rm", "-f", remote_quarantine, check=False)

        # Remove any stale report from an earlier run
        adb_cmd(adb, device, "shell", "rm", "-f", remote_report, check=False)

        staged_mod = prepare_mod_staging(
            tmp_dir, include_gameplay=args.include_gameplay, custom_export_dir=custom_export_dir
        )

        # Deploy mod tree cleanly
        adb_cmd(adb, device, "shell", "rm", "-rf", remote_mod_dir, check=False)
        adb_cmd(adb, device, "shell", f"su -c 'rm -rf {remote_mod_dir}'", check=False)
        adb_cmd(adb, device, "shell", "mkdir", "-p", f"{remote_mod_dir}/suites", check=False)
        for item in sorted(staged_mod.rglob("*")):
            if item.is_file():
                rel = item.relative_to(staged_mod).as_posix()
                adb_push_file(adb, device, package, item, f"{remote_mod_dir}/{rel}")
        adb_cmd(adb, device, "shell", "chmod", "-R", "777", remote_mod_dir, check=False)

        # Write temporary mods_state.dat enabling TEST_MOD_ID and granting file_import consent
        existing_state_text = backup_state.read_text(encoding="utf-8", errors="ignore") if had_state else ""
        temp_state = tmp_dir / "mods_state_test.dat"
        temp_state.write_text(
            build_test_mods_state(existing_state_text, keep_user_mods=args.keep_user_mods),
            encoding="utf-8",
            newline="\n",
        )
        adb_push_file(adb, device, package, temp_state, remote_state)

        adb_cmd(adb, device, "shell", "am", "force-stop", package)
        time.sleep(0.5)
        adb_cmd(adb, device, "logcat", "-c")
        adb_cmd(adb, device, "shell", "input", "keyevent", "KEYCODE_WAKEUP", check=False)
        adb_cmd(adb, device, "shell", "am", "start", "-n", f"{package}/{activity}")
        print(f"  Launched {package}/{activity}; waiting up to {args.timeout:.0f}s...")

        w, h = adb_get_screen_size(adb, device)
        required_phases = {"boot", "gl_ready", "main_menu"}
        if args.include_gameplay:
            required_phases.update({"song_select", "gameplay"})

        deadline = time.monotonic() + args.timeout
        gl_seen_at: Optional[float] = None
        menu_seen_at: Optional[float] = None
        last_tap = 0.0
        parsed: Dict = {"cases": [], "phases_done": {}, "crashes": []}

        while time.monotonic() < deadline:
            time.sleep(1.5)
            dump = adb_cmd(adb, device, "logcat", "-d", check=False)
            parsed = parse_emu_test_logs(dump.stdout or "", package=package)
            done = set(parsed["phases_done"].keys())
            if parsed["crashes"]:
                print(f"  [!] Fatal crash detected after phases={sorted(done)}; stopping.")
                break
            if required_phases.issubset(done):
                print(f"  All required phases finished: {sorted(done)}")
                break

            now = time.monotonic()
            if "gl_ready" in done and "main_menu" not in done:
                if gl_seen_at is None:
                    gl_seen_at = now
                if (now - gl_seen_at) >= 3.5 and (now - last_tap) >= 3.5:
                    last_tap = now
                    disp = adb_find_app_display_id(adb, device, package)
                    print(f"  [AutoNav] StartScene -> tap ({w // 2}, {h // 2}) display={disp if disp is not None else 0}")
                    adb_tap(adb, device, package, w // 2, h // 2)
            if args.include_gameplay and "main_menu" in done and "song_select" not in done:
                if menu_seen_at is None:
                    menu_seen_at = now
                if (now - menu_seen_at) >= 2.5 and (now - last_tap) >= 3.5:
                    last_tap = now
                    px, py = int(w * 0.28), int(h * 0.32)
                    disp = adb_find_app_display_id(adb, device, package)
                    print(f"  [AutoNav] MainMenu -> Music Play ({px}, {py}) display={disp if disp is not None else 0}")
                    adb_tap(adb, device, package, px, py)

        # Pull persisted JSON report as secondary source
        local_rep = tmp_dir / "last_emulator_report.json"
        if adb_cmd(adb, device, "pull", remote_report, str(local_rep), check=False).returncode == 0 and local_rep.exists():
            parsed = merge_json_report(parsed, local_rep.read_text(encoding="utf-8", errors="ignore"))

        custom_export_verified: Optional[bool] = None
        if custom_export_dir:
            ls_exp = adb_cmd(adb, device, "shell", "ls", "-1", custom_export_dir, check=False)
            custom_export_verified = any(name.strip().endswith(".log") for name in (ls_exp.stdout or "").splitlines())

        total_pass = sum(1 for c in parsed["cases"] if c["status"] == "PASS")
        total_fail = sum(1 for c in parsed["cases"] if c["status"] == "FAIL")
        total_skip = sum(1 for c in parsed["cases"] if c["status"] == "SKIP")
        missing = sorted(required_phases - set(parsed["phases_done"].keys()))
        ok = (
            total_pass > 0
            and total_fail == 0
            and not missing
            and not parsed["crashes"]
            and (custom_export_verified is not False)
        )

        summary = {
            "platform": "android",
            "target": device,
            "app_id": package,
            "ok": ok,
            "required_phases": sorted(required_phases),
            "phases_completed": sorted(parsed["phases_done"].keys()),
            "missing_phases": missing,
            "total_pass": total_pass,
            "total_fail": total_fail,
            "total_skip": total_skip,
            "custom_export_verified": custom_export_verified,
            "cases": parsed["cases"],
            "crashes": parsed["crashes"],
        }
        print("\n=== Android Emulator Test Summary ===")
        for c in parsed["cases"]:
            print(f"  [{c['status']}] {c['phase']}.{c['name']} -- {c['detail']}")
        print(f"Totals: pass={total_pass}, fail={total_fail}, skip={total_skip}, crashes={len(parsed['crashes'])}")
        write_reports(
            summary,
            Path(args.report) if args.report else None,
            Path(args.markdown_report) if args.markdown_report else None,
        )
        return ok
    finally:
        print("\n==> [Cleanup] Restoring Android emulator state...")
        adb_cmd(adb, device, "shell", "am", "force-stop", package, check=False)
        adb_cmd(adb, device, "shell", "rm", "-rf", remote_mod_dir, check=False)
        adb_cmd(adb, device, "shell", f"su -c 'rm -rf {remote_mod_dir}'", check=False)
        if had_state:
            adb_push_file(adb, device, package, backup_state, remote_state)
        if had_settings:
            adb_push_file(adb, device, package, backup_settings, remote_settings)
        if had_quarantine:
            q_text = backup_quarantine.read_text(encoding="utf-8", errors="ignore")
            if TEST_MOD_ID not in q_text:
                adb_push_file(adb, device, package, backup_quarantine, remote_quarantine)
        shutil.rmtree(tmp_dir, ignore_errors=True)


def discover_ios_sim_udid(explicit: str) -> str:
    if explicit:
        return explicit
    proc = run_proc(["xcrun", "simctl", "list", "devices", "booted", "--json"], check=True)
    data = json.loads(proc.stdout or "{}")
    for runtime_devs in (data.get("devices") or {}).values():
        for dev in runtime_devs:
            if dev.get("state") == "Booted" and dev.get("udid"):
                return str(dev["udid"])
    raise RuntimeError("No booted iOS Simulator found via `xcrun simctl list devices booted`.")


def run_ios_simulator(args: argparse.Namespace) -> bool:
    bundle_id = args.bundle_id or DEFAULT_IOS_BUNDLE_ID
    udid = ""
    if args.ios_container:
        data_container = Path(args.ios_container)
        target_label = f"container:{data_container}"
    else:
        if not shutil.which("xcrun"):
            raise RuntimeError("`xcrun` is required for iOS Simulator automation (run on macOS with Xcode, or pass --ios-container).")
        udid = discover_ios_sim_udid(args.udid)
        target_label = udid
        if args.install_app:
            print(f"  Installing iOS .app bundle: {args.install_app}")
            run_proc(["xcrun", "simctl", "install", udid, args.install_app])
        cproc = run_proc(["xcrun", "simctl", "get_app_container", udid, bundle_id, "data"], check=True)
        data_container = Path(cproc.stdout.strip())

    print(f"\n==> [iOS Simulator Test] target={target_label} bundle={bundle_id}")
    ark_base = data_container / "Documents" / "ArkModLoader"
    mod_dir = ark_base / "mods" / TEST_MOD_ID
    state_file = ark_base / "mods_state.dat"
    settings_file = ark_base / "settings.cfg"
    report_file = ark_base / "mod_data" / TEST_MOD_ID / "files" / "last_emulator_report.json"

    tmp_dir = Path(tempfile.mkdtemp(prefix="ark_emu_ios_"))
    backup_state = tmp_dir / "mods_state.dat"
    backup_settings = tmp_dir / "settings.cfg"
    had_state = state_file.is_file()
    had_settings = settings_file.is_file()
    custom_export_dir = args.test_export_dir or str(data_container / "Documents" / "ArkEmuExports")
    log_proc: Optional[subprocess.Popen] = None

    try:
        (ark_base / "mods").mkdir(parents=True, exist_ok=True)
        (ark_base / "mod_data").mkdir(parents=True, exist_ok=True)
        Path(custom_export_dir).mkdir(parents=True, exist_ok=True)
        if had_state:
            shutil.copy2(state_file, backup_state)
        if had_settings:
            shutil.copy2(settings_file, backup_settings)

        if mod_dir.exists():
            shutil.rmtree(mod_dir)
        staged = prepare_mod_staging(tmp_dir, include_gameplay=args.include_gameplay, custom_export_dir=custom_export_dir)
        shutil.copytree(staged, mod_dir)
        if report_file.exists():
            report_file.unlink()

        existing_state_text = backup_state.read_text(encoding="utf-8", errors="ignore") if had_state else ""
        state_file.write_text(
            build_test_mods_state(existing_state_text, keep_user_mods=args.keep_user_mods),
            encoding="utf-8",
            newline="\n",
        )

        log_buf_file = tmp_dir / "ios_sim_log.txt"
        if udid:
            run_proc(["xcrun", "simctl", "terminate", udid, bundle_id], check=False)
            time.sleep(0.4)
            log_fh = log_buf_file.open("w", encoding="utf-8", errors="replace")
            log_proc = subprocess.Popen(
                ["xcrun", "simctl", "spawn", udid, "log", "stream", "--style", "compact", "--level", "info"],
                stdout=log_fh,
                stderr=subprocess.STDOUT,
            )
            run_proc(["xcrun", "simctl", "launch", udid, bundle_id], check=True)
            print(f"  Launched {bundle_id} on iOS Simulator {udid}; waiting up to {args.timeout:.0f}s...")
        else:
            print(f"  Deployed test mod into {mod_dir}. Launch the app manually now; polling {report_file}...")

        required_phases = {"boot"}
        if not args.ios_container:
            required_phases.add("gl_ready")
        if args.include_gameplay:
            required_phases.update({"main_menu", "song_select", "gameplay"})

        deadline = time.monotonic() + args.timeout
        parsed: Dict = {"cases": [], "phases_done": {}, "crashes": []}
        while time.monotonic() < deadline:
            time.sleep(1.5)
            log_text = log_buf_file.read_text(encoding="utf-8", errors="ignore") if log_buf_file.exists() else ""
            parsed = parse_emu_test_logs(log_text, package=bundle_id)
            if report_file.is_file():
                parsed = merge_json_report(parsed, report_file.read_text(encoding="utf-8", errors="ignore"))
            done = set(parsed["phases_done"].keys())
            if parsed["crashes"] or required_phases.issubset(done):
                break

        custom_export_verified = any(Path(custom_export_dir).glob("*.log"))
        total_pass = sum(1 for c in parsed["cases"] if c["status"] == "PASS")
        total_fail = sum(1 for c in parsed["cases"] if c["status"] == "FAIL")
        total_skip = sum(1 for c in parsed["cases"] if c["status"] == "SKIP")
        missing = sorted(required_phases - set(parsed["phases_done"].keys()))
        ok = total_pass > 0 and total_fail == 0 and not missing and not parsed["crashes"] and custom_export_verified

        summary = {
            "platform": "ios",
            "target": target_label,
            "app_id": bundle_id,
            "ok": ok,
            "required_phases": sorted(required_phases),
            "phases_completed": sorted(parsed["phases_done"].keys()),
            "missing_phases": missing,
            "total_pass": total_pass,
            "total_fail": total_fail,
            "total_skip": total_skip,
            "custom_export_verified": custom_export_verified,
            "cases": parsed["cases"],
            "crashes": parsed["crashes"],
        }
        print("\n=== iOS Simulator Test Summary ===")
        for c in parsed["cases"]:
            print(f"  [{c['status']}] {c['phase']}.{c['name']} -- {c['detail']}")
        print(f"Totals: pass={total_pass}, fail={total_fail}, skip={total_skip}, crashes={len(parsed['crashes'])}")
        write_reports(
            summary,
            Path(args.report) if args.report else None,
            Path(args.markdown_report) if args.markdown_report else None,
        )
        return ok
    finally:
        if log_proc is not None:
            log_proc.terminate()
            try:
                log_proc.wait(timeout=3)
            except Exception:
                log_proc.kill()
        if udid:
            run_proc(["xcrun", "simctl", "terminate", udid, bundle_id], check=False)
        if mod_dir.exists():
            shutil.rmtree(mod_dir, ignore_errors=True)
        if had_state:
            shutil.copy2(backup_state, state_file)
        if had_settings:
            shutil.copy2(backup_settings, settings_file)
        shutil.rmtree(tmp_dir, ignore_errors=True)


def run_self_test() -> int:
    # 1. Verify fixture manifest & suite files
    manifest = json.loads((TEST_MOD_SRC / "mod.json").read_text(encoding="utf-8"))
    assert manifest["id"] == TEST_MOD_ID
    assert manifest["manifest_version"] == 2
    assert manifest["entry_script"] == "main.lua"
    for rel in (
        "main.lua",
        "suites/suite_core_and_parser.lua",
        "suites/suite_catalog_and_data.lua",
        "suites/suite_resources_and_export.lua",
        "suites/suite_live_scenes.lua",
    ):
        assert (TEST_MOD_SRC / rel).is_file(), f"Missing fixture file: {rel}"

    # 2. Verify log parser handles PASS / SKIP / FAIL / PHASE_DONE / crash signatures
    sample_log = "\n".join([
        "12-14 17:25:00.100  1234  1234 I ArkModLoader: ARK_EMU_TEST|PASS|boot|e1_tx|insert+undo ok",
        "12-14 17:25:00.110  1234  1234 I ArkModLoader: ARK_EMU_TEST|SKIP|boot|diag_ext|optional",
        "12-14 17:25:00.120  1234  1234 I ArkModLoader: ARK_EMU_TEST|PHASE_DONE|boot|passed=1|failed=0|skipped=1",
    ])
    parsed = parse_emu_test_logs(sample_log)
    assert len(parsed["cases"]) == 2
    assert parsed["cases"][0]["status"] == "PASS"
    assert parsed["cases"][1]["status"] == "SKIP"
    assert parsed["phases_done"]["boot"] == (1, 0, 1)
    assert not parsed["crashes"]

    crash_log = "12-14 17:25:01.000  1234  1234 F libc: Fatal signal 11 (SIGSEGV) in libarkloader.so"
    assert len(parse_emu_test_logs(crash_log)["crashes"]) == 1

    # 3. Verify mod ZIP packaging & patching
    with tempfile.TemporaryDirectory(prefix="ark_emu_st_") as td:
        out_zip = Path(td) / "emu_test.zip"
        package_mod_zip(out_zip, include_gameplay=True, custom_export_dir="/sdcard/Download/ArkLogs")
        with zipfile.ZipFile(out_zip, "r") as zf:
            names = set(zf.namelist())
            assert f"{TEST_MOD_ID}/mod.json" in names
            assert f"{TEST_MOD_ID}/main.lua" in names
            assert f"{TEST_MOD_ID}/suites/suite_resources_and_export.lua" in names
            main_src = zf.read(f"{TEST_MOD_ID}/main.lua").decode("utf-8")
            assert "local AUTO_LAUNCH_GAMEPLAY = true" in main_src
            assert 'local CUSTOM_EXPORT_DIR = "/sdcard/Download/ArkLogs"' in main_src

    # 4. Verify mods_state.dat builder handles both versioned JSON envelope & legacy key=value formats + consent mask
    legacy_out = build_test_mods_state("user.mod=1\n", keep_user_mods=False)
    assert f"{TEST_MOD_ID}=1" in legacy_out
    assert f"consent:{TEST_MOD_ID}={TEST_MOD_CONSENT_MASK}" in legacy_out
    assert "user.mod=0" in legacy_out

    v1_doc = json.dumps({
        "ark_doc": 1,
        "namespace": "mods_state",
        "schema_version": 1,
        "crc32": "00000000",
        "payload": {"enabled": {"user.mod": True}, "consents": {}},
    })
    json_raw = build_test_mods_state(v1_doc, keep_user_mods=False)
    json_out = json.loads(json_raw)
    assert json_out["payload"]["enabled"][TEST_MOD_ID] is True
    assert json_out["payload"]["enabled"]["user.mod"] is False
    assert (json_out["payload"]["consents"][TEST_MOD_ID] & TEST_MOD_CONSENT_MASK) == TEST_MOD_CONSENT_MASK
    re_payload = json.dumps(json_out["payload"], ensure_ascii=False, separators=(",", ":"))
    assert json_out["crc32"] == f"{zlib.crc32(re_payload.encode('utf-8')) & 0xFFFFFFFF:08x}"

    # 5. Verify Markdown report renderer
    md = render_markdown_report({
        "platform": "android",
        "target": "emulator-5554",
        "app_id": DEFAULT_ANDROID_PACKAGE,
        "ok": True,
        "phases_completed": ["boot"],
        "missing_phases": [],
        "total_pass": 1,
        "total_fail": 0,
        "total_skip": 1,
        "custom_export_verified": True,
        "cases": parsed["cases"],
        "crashes": [],
    })
    assert "| `boot` | `e1_tx` | **PASS** |" in md

    # 6. Verify multi-display parser (MuMu Player 12 virtual displayId detection)
    sample_displays = "\n".join([
        "  Display: mDisplayId=0 (organized)",
        "  mCurrentFocus=null",
        "  mFocusedApp=ActivityRecord{1 u0 app.lawnchair/.LawnchairLauncher t2}",
        "  Display: mDisplayId=12 (organized)",
        "  mCurrentFocus=Window{9 u0 gem.arc.aml/low.moe.AppActivity}",
        "  mFocusedApp=ActivityRecord{2 u0 gem.arc.aml/low.moe.AppActivity t480}",
    ])
    assert parse_app_display_id(sample_displays, "gem.arc.aml") == 12
    print("Emulator test runner self-test: PASS (manifest, state/consent, parser, crash detector, multi-display, ZIP packager, report renderer)")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="ArkModLoader 3.1.0 Android Emulator & iOS Simulator Test Runner")
    ap.add_argument("--self-test", action="store_true", help="Run host-side self-tests on the runner & test mod fixture")
    ap.add_argument("--package-mod", default="", help="Package tests/fixtures/sdk_310_emulator_test_mod into a ZIP archive")
    ap.add_argument("--platform", choices=["android", "ios"], default="android", help="Target platform")
    ap.add_argument("--device", default="", help="Android ADB serial (auto-detects emulator-* when omitted)")
    ap.add_argument("--adb", default="", help="Explicit path to adb executable")
    ap.add_argument("--package", default=DEFAULT_ANDROID_PACKAGE, help="Android application package name")
    ap.add_argument("--activity", default=DEFAULT_ANDROID_ACTIVITY, help="Android main activity class")
    ap.add_argument("--install-apk", default="", help="Optional Android APK to install before running")
    ap.add_argument("--udid", default="", help="iOS Simulator UDID (auto-detects booted simulator when omitted)")
    ap.add_argument("--bundle-id", default=DEFAULT_IOS_BUNDLE_ID, help="iOS app bundle identifier")
    ap.add_argument("--install-app", default="", help="Optional iOS .app bundle to install on Simulator")
    ap.add_argument("--ios-container", default="", help="Optional local iOS app data container path (skips simctl)")
    ap.add_argument("--include-gameplay", action="store_true", help="Also auto-navigate into SongSelect and GameScene")
    ap.add_argument("--keep-user-mods", action="store_true", help="Keep existing mods enabled alongside the test mod")
    ap.add_argument("--test-export-dir", default="", help="Custom directory outside data/ to verify log export writes")
    ap.add_argument("--timeout", type=float, default=60.0, help="Wait timeout in seconds")
    ap.add_argument("--report", default="", help="Output path for structured JSON report")
    ap.add_argument("--markdown-report", default="", help="Output path for Markdown summary report")
    args = ap.parse_args()

    if args.self_test:
        return run_self_test()
    if args.package_mod:
        out = package_mod_zip(
            Path(args.package_mod),
            include_gameplay=args.include_gameplay,
            custom_export_dir=args.test_export_dir,
        )
        print(f"Packaged emulator test mod archive: {out}")
        return 0

    ok = run_android_emulator(args) if args.platform == "android" else run_ios_simulator(args)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
