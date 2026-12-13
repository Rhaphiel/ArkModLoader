#!/usr/bin/env python3
"""
ArkModLoader Runtime Binding Profile Generator & C++ Embedded Bundle Packer (M7.10).

Checks the baseline Schema v3 JSON against the ArkBind-generated binding IDs
and layout metadata in `bindings/generated/`. Packs all
`bindings/profiles/*.profile.json` files into a C++ header at build time so
`BindingProfileLoader` ships with embedded defaults while accepting external
hot-update JSON overrides at runtime.

Usage:
  python tools/gen_binding_profile.py                     # Refresh baseline layout metadata and formatting
  python tools/gen_binding_profile.py --check             # Verify baseline schema and metadata
  python tools/gen_binding_profile.py --pack-header <out> # Pack *.profile.json into C++ header
"""

from __future__ import annotations

import argparse
import json
import pathlib
import re
import struct
import sys
from typing import Dict, List, Tuple

from migrate_binding_profile_v3 import migrate_profile

ROOT = pathlib.Path(__file__).resolve().parent.parent
TARGETS_HPP = ROOT / "bindings/generated/targets.generated.hpp"
NODE_ABI_HPP = ROOT / "bindings/generated/node_abi.generated.hpp"
PROFILES_DIR = ROOT / "bindings" / "profiles"
DEFAULT_PROFILE_JSON = PROFILES_DIR / "android-arm64-74c3213a.profile.json"


def require_reviewed_profile(profile: dict) -> None:
    if "review_required" in profile:
        raise ValueError("Binding profile draft requires review")


def binding_declarations() -> list[tuple[pathlib.Path, str, str]]:
    declaration = re.compile(r'\bVerifiedEntry\s+(\w+)\s*\{\s*"([^"]+)"\s*\}')
    return [
        (path.relative_to(ROOT), member, symbol)
        for path in (TARGETS_HPP, NODE_ABI_HPP)
        for member, symbol in declaration.findall(path.read_text(encoding="utf-8"))
    ]


def _parse_int_literal(raw: str) -> int:
    raw = raw.strip().rstrip("uUlL")
    return int(raw, 0)


def _extract_struct_body(text: str, struct_name: str) -> str:
    m = re.search(rf"\bstruct\s+{re.escape(struct_name)}\s*\{{", text)
    if not m:
        return ""
    depth = 1
    pos = m.end()
    while pos < len(text) and depth > 0:
        if text[pos] == "{":
            depth += 1
        elif text[pos] == "}":
            depth -= 1
        pos += 1
    return text[m.end() : pos - 1]


def validate_code_patches_section(profile_obj: dict, label: str) -> List[str]:
    """Validate profile.code_patches descriptors against profile.symbols (M10.4)."""
    errors: List[str] = []
    patches = profile_obj.get("code_patches")
    if not isinstance(patches, dict) or not patches:
        return [f"{label}: missing non-empty object section 'code_patches'"]
    symbols = profile_obj.get("symbols", {})
    if not isinstance(symbols, dict):
        return [f"{label}: cannot validate 'code_patches' without 'symbols' object"]

    for pname, entry in patches.items():
        if not isinstance(pname, str) or not pname.strip() or not isinstance(entry, dict):
            errors.append(f"{label}: invalid code_patches entry '{pname}'")
            continue
        disabled = bool(entry.get("disabled", False))
        sites = entry.get("sites")
        if not isinstance(sites, list) or (not disabled and not sites):
            errors.append(f"{label}: code_patch '{pname}' must declare a non-empty 'sites' array")
            continue
        for idx, site in enumerate(sites):
            if not isinstance(site, dict):
                errors.append(f"{label}: code_patch '{pname}'.sites[{idx}] must be an object")
                continue
            sname = site.get("symbol")
            if not isinstance(sname, str) or sname not in symbols:
                errors.append(f"{label}: code_patch '{pname}'.sites[{idx}] references unknown symbol {sname!r}")
                continue
            sym_entry = symbols[sname]
            if not disabled and (not isinstance(sym_entry, dict) or sym_entry.get("disabled")):
                errors.append(f"{label}: enabled code_patch '{pname}' references disabled symbol '{sname}'")
                continue
            try:
                off = int(site.get("word_offset", 0))
                if off < 0 or off > 4096 or off % 4 != 0:
                    raise ValueError("word_offset")
                exp_raw = site["expected_word"]
                rep_raw = site["replacement_word"]
                exp_w = int(exp_raw, 0) if isinstance(exp_raw, str) else int(exp_raw)
                rep_w = int(rep_raw, 0) if isinstance(rep_raw, str) else int(rep_raw)
                if not (0 <= exp_w <= 0xFFFFFFFF and 0 <= rep_w <= 0xFFFFFFFF):
                    raise ValueError("word range")
            except Exception as exc:
                errors.append(f"{label}: invalid site[{idx}] in code_patch '{pname}' ({exc})")
                continue
            if not disabled and isinstance(sym_entry, dict) and "bytes" in sym_entry and off + 4 <= 16:
                raw_b = bytes.fromhex(sym_entry["bytes"])
                actual_w = struct.unpack_from("<I", raw_b, off)[0]
                if actual_w != exp_w:
                    errors.append(
                        f"{label}: code_patch '{pname}'.sites[{idx}] expected_word=0x{exp_w:08x} "
                        f"disagrees with symbol '{sname}' bytes @+{off} (0x{actual_w:08x})"
                    )
    return errors


def build_baseline_profile() -> dict:
    raw_baseline = json.loads(DEFAULT_PROFILE_JSON.read_bytes())
    require_reviewed_profile(raw_baseline)
    symbols = raw_baseline["symbols"]
    code_patches = raw_baseline.get("code_patches", {})
    bind_names = {symbol for _, _, symbol in binding_declarations()}
    if bind_names != symbols.keys():
        raise ValueError(
            f"Baseline binding IDs out of sync: missing {sorted(bind_names - symbols.keys())}, "
            f"undeclared {sorted(symbols.keys() - bind_names)}"
        )
    for name, symbol in symbols.items():
        rva = int(symbol["rva"], 0)
        if rva <= 0 or rva > 0xFFFFFFFFFFFFFFFF or rva % 4 or len(bytes.fromhex(symbol["bytes"])) != 16:
            raise ValueError(f"Invalid baseline RVA or 16-byte prologue for {name}")
    cp_errs = validate_code_patches_section(raw_baseline, DEFAULT_PROFILE_JSON.relative_to(ROOT).as_posix())
    if cp_errs:
        raise ValueError("; ".join(cp_errs))

    targets_txt = TARGETS_HPP.read_text(encoding="utf-8")
    node_abi_txt = NODE_ABI_HPP.read_text(encoding="utf-8")
    baseline_build_id = re.search(r'\bkAndroidArm64BaselineBuildId\s*=\s*"([a-f0-9]+)"', targets_txt)
    if not baseline_build_id:
        raise RuntimeError("Missing kAndroidArm64BaselineBuildId in targets.hpp")
    vtable_slots: Dict[str, int] = {}
    struct_offsets: Dict[str, int] = {}
    data_rvas: Dict[str, str] = {}

    layout_sources = [
        (
            targets_txt,
            (
                "AppDelegateSlots",
                "FileUtilsSlots",
                "GameplaySeams",
                "SongSelectSeams",
                "StorySeams",
                "OnlineIsolationSignatures",
                "ChartCompilationSignatures",
                "AdvancedInputSignatures",
                "GraphicsMediaSignatures",
                "HttpClientOffsets",
                "CustomSceneFactorySignatures",
                "LiveCatalogOffsets",
                "NativeMenuOffsets",
                "GameplayTimelineOffsets",
                "PartnerAbilitySeams",
                "StoryVnCommandSeams",
                "CourseModeSeams",
            ),
        ),
        (
            node_abi_txt,
            (
                "CocosNodeOffsets",
                "CocosNodeSlots",
                "CocosWidgetSlots",
                "CocosLayoutSlots",
                "DirectorOffsets",
                "DirectorSlots",
                "GLViewImplSlots",
                "GLViewOffsets",
                "CocosDrawNodeOffsets",
                "CocosCameraOffsets",
                "AudioManagerOffsets",
                "FmodProviderBgmAbi",
            ),
        ),
    ]

    const_pat = re.compile(
        r"static\s+constexpr\s+(size_t|ptrdiff_t|uintptr_t)\s+k(\w+)\s*=\s*(0x[0-9a-fA-F]+|\d+)[uUlL]*\s*;"
    )
    array_rva_pat = re.compile(
        r"static\s+constexpr\s+std::array<uintptr_t,\s*\d+>\s+k(\w+)\s*=\s*\{([^}]+)\}\s*;",
        re.S,
    )

    for src_txt, struct_names in layout_sources:
        for sname in struct_names:
            body = _extract_struct_body(src_txt, sname)
            if not body:
                raise RuntimeError(f"Missing layout struct '{sname}' in binding headers")
            for ctype, cname, val_s in const_pat.findall(body):
                val = _parse_int_literal(val_s)
                key = f"{sname}.{cname}"
                if ctype == "uintptr_t" or cname.endswith("Rva"):
                    data_rvas[key] = f"0x{val:x}"
                elif (
                    cname.endswith(("Offset", "Off", "SizeBytes", "Size", "Stride", "Field"))
                    or sname.endswith("Offsets")
                    or sname == "FmodProviderBgmAbi"
                ):
                    struct_offsets[key] = val
                elif cname.endswith(("Slot", "Slots", "SlotCount")) or sname.endswith("Slots"):
                    vtable_slots[key] = val
            for aname, items_s in array_rva_pat.findall(body):
                vals = [_parse_int_literal(tok) for tok in re.findall(r"0x[0-9a-fA-F]+|\d+", items_s)]
                for idx, val in enumerate(vals):
                    data_rvas[f"{sname}.{aname}.{idx}"] = f"0x{val:x}"

    rtti_aliases = {
        "app_delegate": "AppDelegate",
        "audio_manager": "AudioManager",
        "file_utils": "N7cocos2d16FileUtilsAndroidE",
        "file_utils_base": "N7cocos2d9FileUtilsE",
        "game_scene": "GameScene",
        "settings_layer": "SettingsLayerV2",
    }

    platform_symbols = {
        "audio_provider_get_bgm_position": "_ZN24AudioProviderFMODAndroid14getBGMPositionEi",
        "audio_provider_lib": "libfmodProvider.so",
        "audio_provider_load_bgm": "_ZN24AudioProviderFMODAndroid7loadBGMEPKci",
        "audio_provider_schedule_sfx": "_ZN24AudioProviderFMODAndroid27loadAndScheduleSfxOnMainBGMENSt6__ndk16vectorINS0_4pairINS0_12basic_stringIcNS0_11char_traitsIcEENS0_9allocatorIcEEEEiEENS6_IS9_EEEE",
        "audio_provider_play_bgm": "_ZN24AudioProviderFMODAndroid7playBGMEbii",
        "audio_provider_play_sfx": "_ZN24AudioProviderFMODAndroid7playSFXEPKcbbfii",
        "audio_provider_preload_sfx": "_ZN24AudioProviderFMODAndroid10preloadSFXEPKc",
        "audio_provider_preload_sfx_internal": "_ZN24AudioProviderFMODAndroid18preloadSFXInternalEPKc",
        "audio_provider_set_bgm_paused": "_ZN24AudioProviderFMODAndroid12setBGMPausedEbi",
        "audio_provider_set_bgm_position": "_ZN24AudioProviderFMODAndroid14setBGMPositionEii",
        "audio_provider_set_bgm_volume": "_ZN24AudioProviderFMODAndroid12setBGMVolumeEfi",
        "audio_provider_set_sfx_volume": "_ZN24AudioProviderFMODAndroid12setSFXVolumeEPKcf",
        "audio_provider_stop_sfx": "_ZN24AudioProviderFMODAndroid7stopSFXEPKc",
        "audio_provider_unload_bgm": "_ZN24AudioProviderFMODAndroid9unloadBGMEi",
        "fmod_lib": "libfmod.so",
    }

    base_profile = {
        "schema_version": 2,
        "profile_id": "android-arm64-74c3213a",
        "platform": "android-arm64",
        "arch": "arm64-v8a",
        "build_id": baseline_build_id.group(1),
        "game_version": "6.x-baseline",
    }
    if isinstance(raw_baseline.get("network_environment"), dict):
        base_profile["network_environment"] = raw_baseline["network_environment"]
    base_profile.update({
        "rtti_aliases": dict(sorted(rtti_aliases.items())),
        "platform_symbols": dict(sorted(platform_symbols.items())),
        "vtable_slots": dict(sorted(vtable_slots.items())),
        "struct_offsets": dict(sorted(struct_offsets.items())),
        "data_rvas": dict(sorted(data_rvas.items())),
        "symbols": dict(sorted(symbols.items())),
        "code_patches": dict(sorted(code_patches.items())),
    })
    return migrate_profile(base_profile)


def render_profile_json(profile: dict) -> str:
    return json.dumps(profile, indent=2, ensure_ascii=False) + "\n"


def pack_embedded_header(out_path: pathlib.Path) -> None:
    profile_files = sorted(PROFILES_DIR.glob("*.profile.json"))
    if not profile_files:
        raise RuntimeError(f"No *.profile.json files found under {PROFILES_DIR}")

    lines: List[str] = [
        "#pragma once",
        "// AUTO-GENERATED by tools/gen_binding_profile.py --pack-header. Do not edit manually.",
        "",
        "#include <cstddef>",
        "#include <cstdint>",
        "#include <string_view>",
        "",
        "namespace ark::bindings::embedded_profiles {",
        "",
        "struct EmbeddedProfileEntry {",
        "    const unsigned char* data;",
        "    size_t size;",
        "};",
        "",
    ]

    entries: List[Tuple[str, int]] = []
    baseline = build_baseline_profile()
    errors = validate_secondary_profiles(baseline)
    if errors:
        raise ValueError("\n".join(errors))
    for idx, pf in enumerate(profile_files):
        raw = pf.read_bytes()
        # Compact JSON before embedding to keep binary size small
        obj = json.loads(raw.decode("utf-8"))
        compact = json.dumps(obj, separators=(",", ":"), ensure_ascii=False).encode("utf-8")
        sym = f"kProfileBlob_{idx}"
        lines.append(f"inline constexpr unsigned char {sym}[] = {{")
        for off in range(0, len(compact), 20):
            chunk = ", ".join(str(b) for b in compact[off : off + 20])
            lines.append(f"    {chunk},")
        lines.append("};")
        lines.append("")
        entries.append((sym, len(compact)))

    lines.append(f"inline constexpr EmbeddedProfileEntry kEmbeddedProfiles[{len(entries)}] = {{")
    for sym, sz in entries:
        lines.append(f"    {{{sym}, {sz}u}},")
    lines.append("};")
    lines.append(f"inline constexpr size_t kEmbeddedProfileCount = {len(entries)}u;")
    lines.append(f"inline constexpr std::string_view kBaselineProfileId = {json.dumps(baseline['profile_id'])};")
    lines.append("")
    lines.append("} // namespace ark::bindings::embedded_profiles")
    lines.append("")

    content = "\n".join(lines).encode("utf-8")
    out_path.parent.mkdir(parents=True, exist_ok=True)
    if out_path.is_file() and out_path.read_bytes() == content:
        return
    out_path.write_bytes(content)


def platform_specific_symbols(profile: dict) -> set[str]:
    prefixes = ("CommunityMode::",)
    if profile.get("platform") == "ios-arm64":
        prefixes += ("FMOD::", "AudioProvider::")
    return {name for name in profile.get("symbols", {}) if name.startswith(prefixes)}


def validate_secondary_profiles(baseline: dict) -> List[str]:
    """Validate all non-baseline *.profile.json files against baseline schema & key completeness."""
    errors: List[str] = []
    seen_targets: Dict[Tuple[str, str, str], str] = {
        (baseline["platform"], baseline["arch"], baseline["build_id"].lower()): baseline["profile_id"]
    }
    sections = (
        "rtti_aliases",
        "platform_symbols",
        "vtable_slots",
        "struct_offsets",
        "data_rvas",
        "symbols",
        "code_patches",
    )
    for pf in sorted(PROFILES_DIR.glob("*.profile.json")):
        if pf.resolve() == DEFAULT_PROFILE_JSON.resolve():
            continue
        rel = pf.relative_to(ROOT).as_posix()
        try:
            obj = json.loads(pf.read_bytes().decode("utf-8"))
            require_reviewed_profile(obj)
        except Exception as exc:
            errors.append(f"{rel}: invalid JSON ({exc})")
            continue
        if obj.get("schema_version") != 3 or migrate_profile(obj) != obj:
            errors.append(f"{rel}: stale Schema v3 metadata")
        expected_pid = pf.name[: -len(".profile.json")]
        if obj.get("profile_id") != expected_pid:
            errors.append(f"{rel}: profile_id={obj.get('profile_id')!r} != filename stem {expected_pid!r}")
        bid = str(obj.get("build_id", ""))
        if not re.fullmatch(r"[0-9a-fA-F]{16,128}", bid):
            errors.append(f"{rel}: invalid hex build_id {bid!r}")
        target = (str(obj.get("platform", "")), str(obj.get("arch", "")), bid.lower())
        if target in seen_targets:
            errors.append(f"{rel}: duplicate target {target} (already in {seen_targets[target]})")
        else:
            seen_targets[target] = str(obj.get("profile_id", rel))
        for sec in sections:
            base_keys = set(baseline.get(sec, {}).keys())
            cur_map = obj.get(sec)
            if not isinstance(cur_map, dict):
                errors.append(f"{rel}: missing object section '{sec}'")
                continue
            cur_keys = set(cur_map.keys())
            if sec == "symbols":
                profile_specific_keys = platform_specific_symbols(obj) - base_keys
            elif sec in ("code_patches", "struct_offsets"):
                profile_specific_keys = {key for key in cur_keys - base_keys if key.startswith("CommunityMode.")}
            else:
                profile_specific_keys = set()
            comparable_keys = cur_keys - profile_specific_keys
            if comparable_keys != base_keys:
                missing = sorted(base_keys - comparable_keys)[:6]
                extra = sorted(comparable_keys - base_keys)[:6]
                errors.append(f"{rel}: section '{sec}' key drift (missing={missing}, extra={extra})")
        syms = obj.get("symbols", {})
        if isinstance(syms, dict):
            seen_rvas: dict[int, str] = {}
            baseline_symbols = baseline["symbols"]
            for sname, sentry in syms.items():
                if not isinstance(sentry, dict):
                    errors.append(f"{rel}: symbol '{sname}' must be an object")
                    continue
                if sentry.get("disabled"):
                    continue
                try:
                    rva = int(sentry["rva"], 0)
                    raw_b = bytes.fromhex(sentry["bytes"])
                    if rva <= 0 or rva % 4 != 0 or len(raw_b) != 16:
                        raise ValueError("alignment/length")
                except Exception:
                    errors.append(f"{rel}: invalid rva/bytes for symbol '{sname}'")
                    continue
                prior = seen_rvas.setdefault(rva, sname)
                if prior != sname and baseline_symbols.get(prior, {}).get("rva") != baseline_symbols.get(sname, {}).get("rva"):
                    errors.append(f"{rel}: false RVA collision 0x{rva:x} between '{prior}' and '{sname}'")
        errors.extend(validate_code_patches_section(obj, rel))
    return errors


def main() -> int:
    ap = argparse.ArgumentParser(description="Generate & pack ArkModLoader Binding Profiles (M7.10)")
    ap.add_argument("--check", action="store_true", help="Verify all profile JSONs match C++ schema")
    ap.add_argument("--pack-header", help="Pack bindings/profiles/*.profile.json into a C++ header")
    args = ap.parse_args()

    if args.pack_header:
        pack_embedded_header(pathlib.Path(args.pack_header))
        return 0

    try:
        profile = build_baseline_profile()
    except (OSError, ValueError, KeyError, TypeError) as exc:
        print(f"[FAIL] {exc}", file=sys.stderr)
        return 1
    expected = render_profile_json(profile)

    if args.check:
        actual = DEFAULT_PROFILE_JSON.read_bytes().decode("utf-8").replace("\r\n", "\n")
        if actual != expected:
            print(
                f"[FAIL] Out-of-sync binding profile: {DEFAULT_PROFILE_JSON.relative_to(ROOT).as_posix()} "
                "(run `python tools/gen_binding_profile.py`)",
                file=sys.stderr,
            )
            return 1
        sec_errs = validate_secondary_profiles(profile)
        if sec_errs:
            for e in sec_errs:
                print(f"[FAIL] {e}", file=sys.stderr)
            return 1
        all_profiles = sorted(PROFILES_DIR.glob("*.profile.json"))
        print(
            f"[PASS] Binding profiles in sync ({len(all_profiles)} profiles, "
            f"{len(profile['symbols'])} symbols, {len(profile['vtable_slots'])} slots, "
            f"{len(profile['struct_offsets'])} offsets, {len(profile['data_rvas'])} data RVAs)"
        )
        return 0

    DEFAULT_PROFILE_JSON.parent.mkdir(parents=True, exist_ok=True)
    DEFAULT_PROFILE_JSON.write_bytes(expected.encode("utf-8"))
    print(
        f"[GEN] Wrote {DEFAULT_PROFILE_JSON.relative_to(ROOT).as_posix()} "
        f"({len(profile['symbols'])} symbols, {len(profile['vtable_slots'])} slots, "
        f"{len(profile['struct_offsets'])} offsets, {len(profile['data_rvas'])} data RVAs)"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
