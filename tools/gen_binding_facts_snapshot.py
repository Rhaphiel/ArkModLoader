#!/usr/bin/env python3
"""
ArkModLoader Non-Proprietary Binding Fact Snapshot Generator & CI Verifier (M8.12).

Produces and validates `bindings/profiles/android-arm64-74c3213a.facts.json` containing
STRICTLY non-proprietary structural metadata and one-way SHA-256 digests (ZERO raw
machine-code bytes or disassembly) so GitHub Actions CI without `libcocos2dcpp.so` can
still verify:
  1. Every VerifiedEntry RVA and 16-byte prologue SHA-256 matches the clean baseline.
  2. Every inline-hooked entry is safe (>= 16B, no early RET/B/BR in insns 0..2).
  3. Every CoreTargetNames & VNScript* RTTI class exists in the clean baseline.
  4. All profile layout keys (vtable_slots, struct_offsets, data_rvas, rtti_aliases,
     platform_symbols) and relocation seeds remain consistent with the baseline snapshot.

Usage:
  python tools/gen_binding_facts_snapshot.py --generate [--so libcocos2dcpp.so]
  python tools/gen_binding_facts_snapshot.py --check [--verify-so libcocos2dcpp.so]
  python tools/gen_binding_facts_snapshot.py --self-test
"""

from __future__ import annotations

import argparse
import copy
import hashlib
import json
import pathlib
import re
import struct
import sys
from typing import Any, Dict, List, Optional, Tuple

ROOT = pathlib.Path(__file__).resolve().parent.parent
if str(ROOT / "tools") not in sys.path:
    sys.path.insert(0, str(ROOT / "tools"))

from gen_binding_profile import DEFAULT_PROFILE_JSON, PROFILES_DIR, binding_declarations, platform_specific_symbols, require_reviewed_profile  # noqa: E402
from rtti_dumper.binding_relocation import RelocationImage, verify_game_model_delegate_thunks  # noqa: E402
from rtti_dumper.dump_rtti import open_binary_analyzer  # noqa: E402

DEFAULT_FACTS_JSON = PROFILES_DIR / "android-arm64-74c3213a.facts.json"
FORBIDDEN_PROPRIETARY_KEYS = frozenset({
    "bytes",
    "expected_bytes",
    "expected_word",
    "replacement_word",
    "raw_bytes",
    "machine_code",
    "mask",
    "pattern",
    "instructions",
    "disasm",
})


def _sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _is_inline_prologue_safe(bs: bytes) -> bool:
    if len(bs) < 16:
        return False
    insns = struct.unpack("<4I", bs[:16])
    for idx in range(3):
        insn = insns[idx]
        if (
            insn == 0xD65F03C0
            or (insn & 0xFC000000) == 0x14000000
            or (insn & 0xFFFFFC1F) == 0xD61F0000
        ):
            return False
    return True


def collect_inline_hooked_members() -> set[str]:
    inline_hooked: set[str] = set()
    inline_pat = re.compile(r"hook_inline(?:_verified)?\s*\([^;]{0,300}\b(k[A-Z]\w+)", re.S)
    for base_dir in (ROOT / "runtime", ROOT / "platforms"):
        if not base_dir.exists():
            continue
        for p in base_dir.rglob("*.cpp"):
            txt = p.read_text(encoding="utf-8", errors="ignore")
            for m in inline_pat.finditer(txt):
                inline_hooked.add(m.group(1))
    return inline_hooked


def collect_declared_rtti_targets() -> Tuple[List[Tuple[str, str]], List[str]]:
    targets_txt = (ROOT / "bindings/generated/targets.generated.hpp").read_text(encoding="utf-8")
    m_core = re.search(r"struct CoreTargetNames\s*\{(.*?)\};", targets_txt, re.S)
    core_names: List[Tuple[str, str]] = []
    if m_core:
        for k, v in re.findall(r'k(\w+)\s*=\s*"([^"]+)"', m_core.group(1)):
            if k.endswith("Prefix"):
                continue
            core_names.append((k, v))
    m_vn = re.search(r"kVnCommandClasses\s*=\s*\{(.*?)\};", targets_txt, re.S)
    vn_names = re.findall(r'"([^"]+)"', m_vn.group(1)) if m_vn else []
    return core_names, vn_names


def compute_layout_digest(profile: Dict[str, Any]) -> str:
    payload = {
        "rtti_aliases": profile.get("rtti_aliases", {}),
        "platform_symbols": profile.get("platform_symbols", {}),
        "vtable_slots": profile.get("vtable_slots", {}),
        "struct_offsets": profile.get("struct_offsets", {}),
        "data_rvas": profile.get("data_rvas", {}),
        "code_patches": profile.get("code_patches", {}),
    }
    canonical = json.dumps(payload, sort_keys=True, separators=(",", ":"), ensure_ascii=False).encode("utf-8")
    return _sha256_hex(canonical)


def summarize_code_patches_non_proprietary(profile: Dict[str, Any]) -> Dict[str, Dict[str, Any]]:
    """Build non-proprietary structural + SHA-256 summary of profile.code_patches (M10.4)."""
    out: Dict[str, Dict[str, Any]] = {}
    for pname, entry in sorted(profile.get("code_patches", {}).items()):
        sites = entry.get("sites", []) if isinstance(entry, dict) else []
        canonical = json.dumps(entry, sort_keys=True, separators=(",", ":"), ensure_ascii=False).encode("utf-8")
        out[pname] = {
            "disabled": bool(entry.get("disabled", False)) if isinstance(entry, dict) else False,
            "site_count": len(sites),
            "symbols": [str(s.get("symbol", "")) for s in sites if isinstance(s, dict)],
            "descriptor_sha256": _sha256_hex(canonical),
        }
    return out


def check_no_proprietary_keys(node: Any, path: str = "$") -> List[str]:
    errs: List[str] = []
    if isinstance(node, dict):
        for k, v in node.items():
            if k in FORBIDDEN_PROPRIETARY_KEYS:
                errs.append(f"Forbidden proprietary key '{k}' at {path}.{k}")
            errs.extend(check_no_proprietary_keys(v, f"{path}.{k}"))
    elif isinstance(node, list):
        for idx, item in enumerate(node):
            errs.extend(check_no_proprietary_keys(item, f"{path}[{idx}]"))
    return errs


def facts_path_for_profile(profile_path: pathlib.Path) -> pathlib.Path:
    name = profile_path.name
    if name.endswith(".profile.json"):
        return profile_path.with_name(name[: -len(".profile.json")] + ".facts.json")
    return profile_path.with_suffix(".facts.json")


def discover_profile_paths() -> List[pathlib.Path]:
    return sorted(PROFILES_DIR.glob("*.profile.json"))


def _resolve_core_rtti_name(key: str, default_name: str, profile: Dict[str, Any]) -> str:
    """Resolve platform-specific RTTI target alias (e.g. FileUtilsAndroid -> FileUtilsApple on iOS)."""
    if key == "FileUtilsAndroid":
        alias = profile.get("rtti_aliases", {}).get("file_utils")
        if isinstance(alias, str) and alias:
            return alias
    return default_name


def generate_facts(
    so_path: pathlib.Path,
    profile_path: pathlib.Path = DEFAULT_PROFILE_JSON,
    *,
    profile: Optional[Dict[str, Any]] = None,
) -> Dict[str, Any]:
    if profile is None:
        profile = json.loads(profile_path.read_bytes())
    require_reviewed_profile(profile)
    elf = open_binary_analyzer(so_path)
    raw_so = elf.data
    build_id = elf.get_build_id()
    if build_id != profile["build_id"]:
        raise ValueError(
            f"Binary Build-ID/UUID '{build_id}' does not match profile build_id '{profile['build_id']}'"
        )

    verify_game_model_delegate_thunks(elf, profile)
    vtables = elf.extract_rtti_vtables()
    special_scenes = sorted(name for name in vtables if name.startswith("SpecialScene"))
    core_names, vn_names = collect_declared_rtti_targets()

    rtti_classes: Dict[str, Dict[str, Any]] = {}
    for k, default_name in core_names:
        rtti_name = _resolve_core_rtti_name(k, default_name, profile)
        needle = (rtti_name.encode("ascii") + b"\x00") if (rtti_name.startswith("N") and rtti_name.endswith("E")) else f"{len(rtti_name)}{rtti_name}\x00".encode("ascii")
        if needle not in raw_so:
            raise ValueError(f"Required CoreTargetNames RTTI symbol '{rtti_name}' missing from {so_path.name}")
        vt = vtables.get(rtti_name)
        rtti_classes[rtti_name] = {
            "category": "core",
            "present": True,
            "vfunc_count": int(vt.vfunc_count) if vt is not None else None,
        }

    for rtti_name in vn_names:
        needle = f"{len(rtti_name)}{rtti_name}\x00".encode("ascii")
        if needle not in raw_so:
            raise ValueError(f"Required VNScript RTTI symbol '{rtti_name}' missing from {so_path.name}")
        vt = vtables.get(rtti_name)
        rtti_classes[rtti_name] = {
            "category": "vn_command",
            "present": True,
            "vfunc_count": int(vt.vfunc_count) if vt is not None else None,
        }

    inline_members = collect_inline_hooked_members()
    inline_symbols: set[str] = set()
    for _, member, symbol in binding_declarations():
        if member in inline_members:
            inline_symbols.add(symbol)
    inline_symbols.update(
        symbol for symbol, mode in profile.get("aot_bridge_requirements", {}).items()
        if mode == "inline" and symbol.startswith("CommunityMode::")
    )

    enabled_symbols = {name: entry for name, entry in profile["symbols"].items() if not entry.get("disabled")}
    verified_entries: Dict[str, Dict[str, Any]] = {}
    for symbol, entry in sorted(enabled_symbols.items()):
        rva = int(entry["rva"], 0)
        expected_bs = bytes.fromhex(entry["bytes"])
        if len(expected_bs) != 16:
            raise ValueError(f"Expected 16-byte signature for {symbol}")
        actual_bs = elf.read_code_at(rva, 16)
        if actual_bs != expected_bs:
            raise ValueError(f"Baseline ELF mismatch for {symbol} @ 0x{rva:x}")
        safe = _is_inline_prologue_safe(actual_bs)
        if symbol in inline_symbols and not safe:
            raise ValueError(f"Inline-hooked symbol {symbol} @ 0x{rva:x} fails >=16B prologue safety")
        verified_entries[symbol] = {
            "rva": f"0x{rva:x}",
            "prologue_sha256": _sha256_hex(actual_bs),
            "inline_safe": safe,
        }

    image = RelocationImage(elf)
    relocation_seeds: Dict[str, Dict[str, Any]] = {}
    for symbol, entry in sorted(enabled_symbols.items()):
        if "relocation" not in entry:
            continue
        evidence, found = image.resolve(entry)
        expected_rva = int(entry["rva"], 0)
        if found != expected_rva:
            raise ValueError(f"Relocation seed {symbol} resolved to {found!r}, expected 0x{expected_rva:x}")
        relocation_seeds[symbol] = {
            "rva": f"0x{expected_rva:x}",
            "evidence": str(evidence),
            "unique_baseline_match": True,
        }

    code_patch_summaries = summarize_code_patches_non_proprietary(profile)
    for pname, entry in sorted(profile.get("code_patches", {}).items()):
        if not isinstance(entry, dict) or entry.get("disabled", False):
            continue
        for site in entry.get("sites", []):
            sname = site["symbol"]
            sym_entry = enabled_symbols[sname]
            off = int(site.get("word_offset", 0))
            rva = int(sym_entry["rva"], 0) + off
            exp_raw = site["expected_word"]
            exp_w = int(exp_raw, 0) if isinstance(exp_raw, str) else int(exp_raw)
            actual_w, = struct.unpack("<I", elf.read_code_at(rva, 4, sections=(".text",)))
            if actual_w != exp_w:
                raise ValueError(
                    f"Baseline ELF code_patch mismatch for {pname} ({sname}+0x{off:x} @ 0x{rva:x}): "
                    f"expected 0x{exp_w:08x}, got 0x{actual_w:08x}"
                )

    facts: Dict[str, Any] = {
        "facts_schema": 1,
        "non_proprietary_notice": (
            "Contains structural binding counts, RTTI symbol names, vtable slot counts, "
            "and one-way SHA-256 prologue digests only. Contains ZERO proprietary machine-code bytes."
        ),
        "profile_id": profile["profile_id"],
        "platform": profile["platform"],
        "arch": profile["arch"],
        "build_id": build_id,
        "baseline_elf_sha256": _sha256_hex(raw_so),
        "layout_digest_sha256": compute_layout_digest(profile),
        "counts": {
            "total_rtti_classes": len(vtables),
            "special_scene_count": len(special_scenes),
            "core_target_names": len(core_names),
            "vn_script_classes": len(vn_names),
            "profile_symbols": len(verified_entries),
            "code_patches": len(code_patch_summaries),
            "vtable_slots": len(profile.get("vtable_slots", {})),
            "struct_offsets": len(profile.get("struct_offsets", {})),
            "data_rvas": len(profile.get("data_rvas", {})),
            "inline_hooked_entries": len(inline_members),
            "relocation_seeds": len(relocation_seeds),
        },
        "rtti_classes": dict(sorted(rtti_classes.items())),
        "verified_entries": verified_entries,
        "code_patches": code_patch_summaries,
        "relocation_seeds": relocation_seeds,
    }
    return facts


def verify_facts_dict(
    facts: Dict[str, Any],
    profile: Optional[Dict[str, Any]] = None,
    so_path: Optional[pathlib.Path] = None,
) -> List[str]:
    errors: List[str] = []
    if profile is None:
        profile = json.loads(DEFAULT_PROFILE_JSON.read_bytes())

    errors.extend(check_no_proprietary_keys(facts))

    if facts.get("facts_schema") != 1:
        errors.append(f"Unsupported facts_schema: {facts.get('facts_schema')!r}")
    if facts.get("profile_id") != profile.get("profile_id"):
        errors.append(f"profile_id mismatch: facts={facts.get('profile_id')!r} profile={profile.get('profile_id')!r}")
    if facts.get("build_id") != profile.get("build_id"):
        errors.append(f"build_id mismatch: facts={facts.get('build_id')!r} profile={profile.get('build_id')!r}")

    expected_layout_digest = compute_layout_digest(profile)
    if facts.get("layout_digest_sha256") != expected_layout_digest:
        errors.append(
            f"layout_digest_sha256 mismatch: facts={facts.get('layout_digest_sha256')} "
            f"expected={expected_layout_digest}"
        )

    # Check declared bindings & profile symbols against facts verified_entries
    fact_entries = facts.get("verified_entries", {})
    if not isinstance(fact_entries, dict):
        errors.append("facts.verified_entries must be an object")
        return errors

    decls = binding_declarations()
    declared_symbols = {sym for _, _, sym in decls}
    profile_symbols = profile.get("symbols", {})
    profile_specific_symbols = platform_specific_symbols(profile)
    enabled_symbols = {name: entry for name, entry in profile_symbols.items() if not entry.get("disabled")}
    fact_symbols = set(fact_entries)
    if declared_symbols != set(profile_symbols) - profile_specific_symbols or set(enabled_symbols) != fact_symbols:
        errors.append(
            f"verified_entries symbol set drift: declared={len(declared_symbols)} "
            f"profile={len(profile_symbols)} enabled={len(enabled_symbols)} facts={len(fact_symbols)}"
        )

    inline_members = collect_inline_hooked_members()
    inline_symbols = {sym for _, member, sym in decls if member in inline_members}
    inline_symbols.update(
        symbol for symbol, mode in profile.get("aot_bridge_requirements", {}).items()
        if mode == "inline" and symbol in profile_specific_symbols
    )

    for symbol, p_entry in enabled_symbols.items():
        f_entry = fact_entries.get(symbol)
        if not isinstance(f_entry, dict):
            errors.append(f"Missing verified_entries record for '{symbol}'")
            continue
        p_rva = int(p_entry["rva"], 0)
        f_rva = int(f_entry.get("rva", "0x0"), 0)
        if p_rva != f_rva:
            errors.append(f"RVA drift for '{symbol}': profile=0x{p_rva:x} facts=0x{f_rva:x}")
        p_sha = _sha256_hex(bytes.fromhex(p_entry["bytes"]))
        if f_entry.get("prologue_sha256") != p_sha:
            errors.append(f"prologue_sha256 mismatch for '{symbol}'")
        if symbol in inline_symbols and not f_entry.get("inline_safe", False):
            errors.append(f"Inline-hooked symbol '{symbol}' is not marked inline_safe in facts snapshot")

    # Check RTTI classes declared in targets.hpp
    core_names, vn_names = collect_declared_rtti_targets()
    rtti_map = facts.get("rtti_classes", {})
    if not isinstance(rtti_map, dict):
        errors.append("facts.rtti_classes must be an object")
    else:
        for k, default_name in core_names:
            name = _resolve_core_rtti_name(k, default_name, profile)
            rec = rtti_map.get(name)
            if not isinstance(rec, dict) or not rec.get("present"):
                errors.append(f"CoreTargetNames::k{k} ('{name}') missing in facts.rtti_classes")
        for name in vn_names:
            rec = rtti_map.get(name)
            if not isinstance(rec, dict) or not rec.get("present"):
                errors.append(f"VNScript class '{name}' missing in facts.rtti_classes")

    # Check relocation seeds
    seed_map = facts.get("relocation_seeds", {})
    profile_seeds = {k: v for k, v in enabled_symbols.items() if "relocation" in v}
    if set(seed_map.keys()) != set(profile_seeds.keys()):
        errors.append(
            f"relocation_seeds mismatch: facts={sorted(seed_map.keys())} profile={sorted(profile_seeds.keys())}"
        )
    else:
        for sym, p_entry in profile_seeds.items():
            rec = seed_map[sym]
            if int(rec.get("rva", "0x0"), 0) != int(p_entry["rva"], 0) or not rec.get("unique_baseline_match"):
                errors.append(f"relocation_seeds record invalid for '{sym}'")

    # Check non-proprietary code_patches summaries (M10.4)
    expected_code_patches = summarize_code_patches_non_proprietary(profile)
    if facts.get("code_patches") != expected_code_patches:
        errors.append("code_patches structural digest mismatch between profile and facts snapshot")

    # Check counts consistency
    counts = facts.get("counts", {})
    expected_counts = {
        "core_target_names": len(core_names),
        "vn_script_classes": len(vn_names),
        "profile_symbols": len(enabled_symbols),
        "code_patches": len(expected_code_patches),
        "vtable_slots": len(profile.get("vtable_slots", {})),
        "struct_offsets": len(profile.get("struct_offsets", {})),
        "data_rvas": len(profile.get("data_rvas", {})),
        "inline_hooked_entries": len(inline_members),
        "relocation_seeds": len(profile_seeds),
    }
    for ck, expected_val in expected_counts.items():
        if counts.get(ck) != expected_val:
            errors.append(f"counts.{ck} drift: facts={counts.get(ck)!r} expected={expected_val}")

    # Optional cross-check against live .so
    if so_path is not None:
        try:
            live = generate_facts(so_path, profile=profile)
        except (ValueError, KeyError, TypeError, OSError, struct.error) as exc:
            errors.append(f"Live ELF verification failed for {so_path}: {exc}")
        else:
            if live != facts:
                errors.append(
                    f"Committed facts snapshot for '{profile.get('profile_id')}' is out of date vs live {so_path.name}; "
                    "re-run tools/gen_binding_facts_snapshot.py --generate with this profile and ELF"
                )

    return errors


def discover_local_so_by_build_id() -> Dict[str, pathlib.Path]:
    """Best-effort local .so discovery (baseline + OtherGameLibVersion) for live cross-checking."""
    candidates: List[pathlib.Path] = []
    for base_so in (
        ROOT / "libcocos2dcpp.so",
        ROOT / "Others" / "game_binaries" / "baseline" / "libcocos2dcpp.so",
    ):
        if base_so.is_file():
            candidates.append(base_so)
    for other_root in (
        ROOT / "OtherGameLibVersion",
        ROOT / "Others" / "game_binaries" / "OtherGameLibVersion",
    ):
        if other_root.is_dir():
            candidates.extend(sorted(other_root.rglob("libcocos2dcpp.so")))
            candidates.extend(sorted(other_root.rglob("Arc-mobile")))
    by_bid: Dict[str, pathlib.Path] = {}
    for p in candidates:
        if not p.is_file():
            continue
        try:
            bid = open_binary_analyzer(p).get_build_id()
            if bid:
                by_bid[bid.lower()] = p
        except Exception:
            continue
    return by_bid


def verify_all_profiles(verify_local_sos: bool = False) -> Tuple[List[str], List[Dict[str, Any]]]:
    errors: List[str] = []
    summaries: List[Dict[str, Any]] = []
    profiles = discover_profile_paths()
    if not profiles:
        return ["No bindings/profiles/*.profile.json found"], summaries
    local_sos = discover_local_so_by_build_id() if verify_local_sos else {}
    for ppath in profiles:
        fpath = facts_path_for_profile(ppath)
        if not fpath.is_file():
            errors.append(f"Missing non-proprietary facts snapshot: {fpath.relative_to(ROOT).as_posix()}")
            continue
        try:
            profile = json.loads(ppath.read_bytes())
            facts = json.loads(fpath.read_bytes())
        except Exception as exc:
            errors.append(f"Failed to parse {ppath.name}/{fpath.name}: {exc}")
            continue
        so_match = local_sos.get(str(profile.get("build_id", "")).lower()) if verify_local_sos else None
        per_errs = verify_facts_dict(facts, profile=profile, so_path=so_match)
        for e in per_errs:
            errors.append(f"[{profile.get('profile_id', ppath.name)}] {e}")
        summaries.append({
            "profile_id": profile.get("profile_id"),
            "game_version": profile.get("game_version", ""),
            "build_id": profile.get("build_id", ""),
            "symbols": facts.get("counts", {}).get("profile_symbols", 0),
            "rtti_total": facts.get("counts", {}).get("total_rtti_classes", 0),
            "special_scenes": facts.get("counts", {}).get("special_scene_count", 0),
            "live_so_verified": so_match is not None,
        })
    return errors, summaries


def run_self_test() -> int:
    if not DEFAULT_FACTS_JSON.exists():
        print(f"[FAIL] Missing {DEFAULT_FACTS_JSON}", file=sys.stderr)
        return 1
    all_errs, summaries = verify_all_profiles(verify_local_sos=False)
    if all_errs:
        print(f"[FAIL] Multi-profile facts snapshot check failed: {all_errs}", file=sys.stderr)
        return 1
    facts = json.loads(DEFAULT_FACTS_JSON.read_bytes())
    errs = verify_facts_dict(facts)
    if errs:
        print(f"[FAIL] Baseline facts snapshot invalid: {errs}", file=sys.stderr)
        return 1

    # Negative 1: proprietary machine-code key injected -> MUST fail
    bad_prop = copy.deepcopy(facts)
    first_sym = next(iter(bad_prop["verified_entries"]))
    bad_prop["verified_entries"][first_sym]["bytes"] = "00" * 16
    if not verify_facts_dict(bad_prop):
        print("[FAIL] Self-test failed to reject proprietary 'bytes' field", file=sys.stderr)
        return 1

    # Negative 2: mutated prologue SHA-256 -> MUST fail
    bad_sha = copy.deepcopy(facts)
    bad_sha["verified_entries"][first_sym]["prologue_sha256"] = "0" * 64
    if not verify_facts_dict(bad_sha):
        print("[FAIL] Self-test failed to reject mutated prologue_sha256", file=sys.stderr)
        return 1

    # Negative 3: missing RTTI target -> MUST fail
    bad_rtti = copy.deepcopy(facts)
    first_rtti = next(iter(bad_rtti["rtti_classes"]))
    del bad_rtti["rtti_classes"][first_rtti]
    if not verify_facts_dict(bad_rtti):
        print("[FAIL] Self-test failed to reject missing RTTI class", file=sys.stderr)
        return 1

    # Negative 4: layout digest drift -> MUST fail
    bad_layout = copy.deepcopy(facts)
    bad_layout["layout_digest_sha256"] = "f" * 64
    if not verify_facts_dict(bad_layout):
        print("[FAIL] Self-test failed to reject layout_digest_sha256 drift", file=sys.stderr)
        return 1

    print(
        f"[PASS] gen_binding_facts_snapshot.py self-test: "
        f"{len(summaries)} profiles verified, {len(facts['verified_entries'])} entries, "
        f"{len(facts['rtti_classes'])} RTTI classes, 0 proprietary bytes, 4/4 tamper rejections verified"
    )
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="ArkModLoader non-proprietary binding fact snapshot tool")
    parser.add_argument("--generate", action="store_true", help="Generate snapshot from a clean libcocos2dcpp.so")
    parser.add_argument("--check", action="store_true", help="Verify committed snapshot matches profile & headers")
    parser.add_argument("--check-all", action="store_true", help="Verify ALL bindings/profiles/*.profile.json + *.facts.json pairs")
    parser.add_argument("--verify-local-sos", action="store_true", help="With --check-all, cross-check against any matching local .so binaries")
    parser.add_argument("--profile", type=pathlib.Path, default=DEFAULT_PROFILE_JSON, help="Target *.profile.json path")
    parser.add_argument("--verify-so", type=pathlib.Path, default=None, help="Also verify snapshot against live .so")
    parser.add_argument("--so", type=pathlib.Path, default=ROOT / "libcocos2dcpp.so", help="Path to clean target .so")
    parser.add_argument("--out", type=pathlib.Path, default=None, help="Output facts JSON path (defaults to <profile>.facts.json)")
    parser.add_argument("--self-test", action="store_true", help="Run built-in tamper & hygiene self-tests")
    args = parser.parse_args()

    out_path = (args.out if args.out is not None else facts_path_for_profile(args.profile)).resolve()

    if args.self_test:
        return run_self_test()

    if args.check_all:
        errs, summaries = verify_all_profiles(verify_local_sos=args.verify_local_sos)
        if errs:
            for e in errs:
                print(f"  [FAIL] {e}", file=sys.stderr)
            return 1
        desc = ", ".join(
            f"{s['profile_id']}({s['game_version'] or '?'}, {s['symbols']} syms, {s['rtti_total']} RTTI, "
            f"{s['special_scenes']} SpecialScene{' +live-so' if s['live_so_verified'] else ''})"
            for s in summaries
        )
        print(f"[PASS] Multi-profile non-proprietary binding facts verified ({len(summaries)} profiles, 0 proprietary bytes): {desc}")
        return 0

    if args.generate:
        if not args.so.exists():
            print(f"[FAIL] Target binary not found: {args.so}", file=sys.stderr)
            return 1
        facts = generate_facts(args.so, profile_path=args.profile)
        text = json.dumps(facts, indent=2, ensure_ascii=False) + "\n"
        out_path.write_text(text, encoding="utf-8")
        print(
            f"[PASS] Generated non-proprietary binding facts snapshot: {out_path.relative_to(ROOT).as_posix()} "
            f"({facts['counts']['profile_symbols']} symbols, {len(facts['rtti_classes'])} RTTI targets, "
            f"{facts['counts']['total_rtti_classes']} total RTTI classes)"
        )
        return 0

    if args.check:
        if not out_path.exists():
            print(f"[FAIL] Binding facts snapshot missing: {out_path}", file=sys.stderr)
            return 1
        profile = json.loads(args.profile.read_bytes())
        facts = json.loads(out_path.read_bytes())
        verify_so = args.verify_so if (args.verify_so and args.verify_so.exists()) else None
        errs = verify_facts_dict(facts, profile=profile, so_path=verify_so)
        if errs:
            for e in errs:
                print(f"  [FAIL] {e}", file=sys.stderr)
            return 1
        print(
            f"[PASS] Non-proprietary binding facts snapshot verified ({profile['profile_id']}): "
            f"{facts['counts']['profile_symbols']} symbols, "
            f"{facts['counts']['core_target_names']} CoreTargetNames + {facts['counts']['vn_script_classes']} VNScript*, "
            f"{facts['counts']['vtable_slots']} slots / {facts['counts']['struct_offsets']} offsets / "
            f"{facts['counts']['data_rvas']} data RVAs (0 proprietary bytes)"
        )
        return 0

    parser.print_help()
    return 2


if __name__ == "__main__":
    raise SystemExit(main())
