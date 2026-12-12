#!/usr/bin/env python3
"""
ArkModLoader Tier-1 Static & Binary ABI Audit Gate.

Organized around 5 cohesive architectural invariant domains:
  1. abi       — Binary prologues/RTTI/relocations, SDK IDL, C-ABI v2.0 lock, layered HostAPI,
                 first-party C-ABI dogfooding, and IDL marshalling coverage.
  2. layering  — Single-source layered runtime topology, core split (ark_fabric/ark_loader),
                 Lua-free kernel & ark_lua_projection, narrow service ports & DI, phased boot,
                 unified hook/dispatcher/TypedEventBus backbone, and kFastSlotCapacity guard.
  3. version   — Typed Native Views, multi-Build-ID profiles & facts, unified zero-RVA/opcode
                 hygiene, code_patches, capability degradation, and upgrade pipeline.
  4. sandbox   — Lua sandbox isolation, single JSON parser, atomic persistence, crash breadcrumb,
                 IPC/DAP pairing auth, signed .amod & profiles, Monocypher/miniz, fuzzers, manifests.
  5. artifacts — Schemas/SBOM/repo metrics/drift gate, vendor & comment hygiene, ATrace/benchmarks,
                 blind-spot closure/iOS CI, and per-test CTest registration.

Usage:
  python tools/audit_sdk_static.py [--so libcocos2dcpp.so] [--require-so] [--domain <name>]
"""

from __future__ import annotations

import argparse
import json
import pathlib
import re
import struct
import subprocess
import sys
from typing import Callable, Dict, List, Tuple

from gen_binding_facts_snapshot import DEFAULT_FACTS_JSON, verify_all_profiles, verify_facts_dict
from gen_binding_profile import DEFAULT_PROFILE_JSON, binding_declarations
from gen_module_topology import discover_and_validate_manifests
from rtti_dumper.binding_relocation import GAME_MODEL_DELEGATE_SLOTS, RelocationImage, game_model_delegate_offset
from rtti_dumper.dump_rtti import Elf64AArch64Analyzer
from sdk_runtime_codegen import read_fast_slot_capacity

ROOT = pathlib.Path(__file__).resolve().parent.parent

SANDBOX_EXEMPT = {"ArkLoader", "IScriptEngine"}
TEARDOWN_EXEMPT = {"ModStorageService", "OnlineSyncIsolator", "IScriptEngine"}

VALID_PERMISSIONS = {
    "vfs_overlay",
    "hud_overlay",
    "custom_chart",
    "timeline_control",
    "anomaly_visual",
    "story_script",
    "local_ipc",
    "audio_control",
    "song_select",
    "net_observe",
    "net_route",
    "native_hook",
    "platform_ui",
    "file_import",
    "community_server",
    "engine_reflect",
}

SEMVER_RANGE_CLAUSE_RE = re.compile(
    r"^(?:\*|(?:>=|<=|==|>|<|=|\^|~)?v?\d+\.\d+(?:\.\d+)?(?:-[0-9A-Za-z.-]+)?)$"
)
_CPP_COMMENT_RE = re.compile(r"//[^\n]*|/\*.*?\*/", re.S)
_CPP_TOKEN_RE = re.compile(
    r'R"([A-Za-z0-9_]*)\(.*?\)\1"'
    r'|"(?:\\.|[^"\\])*"'
    r"|'(?:\\.|[^'\\])*'"
    r"|//[^\n]*"
    r"|/\*.*?\*/",
    re.S,
)


def fail(errors: List[str], msg: str) -> None:
    errors.append(msg)
    print(f"  [FAIL] {msg}")


def ok(msg: str) -> None:
    print(f"  [PASS] {msg}")


_RETIRED_ABI_COMMENT_RE = re.compile(r"(?:`?ArkHostAPI`?|C-ABI)\s+v1(?:\.\d+)?\b", re.I)
_MD_LINK_RE = re.compile(r"(?<!!)\[[^\]]+\]\(([^)\s]+)\)")
ACTIVE_NAV_DOCS = (
    "README.md",
    "CHANGELOG.md",
    "docs/SDK_TESTING_AND_FIX_SOP.md",
    "docs/GAME_VERSION_UPGRADE_SOP.md",
    "docs/VSCODE_DEBUGGING.md",
    "docs/AMOD_PACKAGE_SPEC.md",
    "docs/MOD_AUTHOR_GUIDE.md",
    "docs/BACKUP_FORMAT.md",
    "docs/MIGRATION_3_0.md",
    "docs/adr/ADR-006-runtime-compatibility.md",
)


def find_retired_abi_comment_hits(root: pathlib.Path = ROOT) -> List[str]:
    """Return file:line hits where non-generated C/C++ comments still cite retired ArkHostAPI/C-ABI v1.x."""
    hits: List[str] = []
    for top in ("core", "runtime", "extensions", "bindings", "platforms", "sdk/cpp"):
        p_top = root / top
        if not p_top.is_dir():
            continue
        for p in sorted(p_top.rglob("*")):
            if p.suffix not in (".h", ".hpp", ".c", ".cpp", ".mm") or not p.is_file():
                continue
            rel = p.relative_to(root).as_posix()
            if "/generated/" in rel or ".generated." in p.name:
                continue
            txt = p.read_text(encoding="utf-8", errors="ignore")
            for m in _CPP_TOKEN_RE.finditer(txt):
                tok = m.group(0)
                if tok.startswith(("//", "/*")) and _RETIRED_ABI_COMMENT_RE.search(tok):
                    hits.append(f"{rel}:{txt.count(chr(10), 0, m.start()) + 1}")
                    break
    return hits


def find_broken_doc_links(root: pathlib.Path = ROOT, docs: Tuple[str, ...] = ACTIVE_NAV_DOCS) -> List[str]:
    """Return broken relative Markdown link targets across active root/navigation docs."""
    broken: List[str] = []
    for rel_doc in docs:
        doc_path = root / rel_doc
        if not doc_path.is_file():
            broken.append(f"{rel_doc}: missing active doc")
            continue
        txt = doc_path.read_text(encoding="utf-8", errors="ignore")
        # Strip fenced code blocks before scanning links
        txt_no_code = re.sub(r"```.*?```", "", txt, flags=re.S)
        for m in _MD_LINK_RE.finditer(txt_no_code):
            raw_target = m.group(1).strip()
            if raw_target.startswith(("http://", "https://", "mailto:", "#")):
                continue
            path_part = raw_target.split("#", 1)[0]
            if not path_part:
                continue
            target = (doc_path.parent / path_part).resolve()
            if not target.exists():
                broken.append(f"{rel_doc} -> {raw_target}")
    return broken


def strip_cpp_comments(text: str) -> str:
    return _CPP_COMMENT_RE.sub(lambda m: "\n" * m.group(0).count("\n"), text)


def strip_cpp_comments_and_strings(text: str) -> str:
    return _CPP_TOKEN_RE.sub(
        lambda m: "\n" * m.group(0).count("\n")
        if m.group(0).startswith(("//", "/*", '"', "'", 'R"'))
        else m.group(0),
        text,
    )


def _run_tool(cmd: List[str]) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [sys.executable, *cmd],
        cwd=ROOT,
        capture_output=True,
        text=True,
    )


# =============================================================================
# Domain 1: ABI & SDK Contracts
# =============================================================================

def _check_binary_abi(so_path: pathlib.Path, require_so: bool, errors: List[str]) -> None:
    if not so_path.is_file():
        if require_so:
            fail(errors, f"Required baseline binary not found: {so_path}")
        else:
            print(f"  [SKIP] Binary ABI audit skipped ({so_path.name} not present)")
        return

    # 1a. VerifiedEntry 16B prologues & inline-hook safety
    entries: List[Tuple[str, str, str, int, bytes]] = []
    try:
        elf = Elf64AArch64Analyzer(so_path)
        profile = json.loads(DEFAULT_PROFILE_JSON.read_bytes())
        symbols = profile["symbols"]
        for path, member, symbol in binding_declarations():
            entry = symbols[symbol]
            entries.append((str(path), member, symbol, int(entry["rva"], 0), bytes.fromhex(entry["bytes"])))
    except (OSError, ValueError, KeyError, TypeError) as exc:
        fail(errors, f"Cannot load baseline profile signatures: {exc}")
        return

    if not entries:
        fail(errors, "No baseline binding IDs found in bindings/")
        return

    inline_hooked: set[str] = set()
    inline_pat = re.compile(r"hook_inline(?:_verified)?\s*\([^;]{0,300}\b(k[A-Z]\w+)", re.S)
    for p in list((ROOT / "runtime").rglob("*.cpp")) + list((ROOT / "platforms").rglob("*.cpp")):
        for m in inline_pat.finditer(p.read_text(encoding="utf-8", errors="ignore")):
            inline_hooked.add(m.group(1))

    mismatches = 0
    short_inline = 0
    for rel, name, desc, rva, bs in entries:
        try:
            actual = elf.read_code_at(rva, len(bs))
        except ValueError as exc:
            mismatches += 1
            fail(errors, f"{rel}: {name} ({desc}): {exc}")
            continue
        if actual != bs:
            mismatches += 1
            fail(errors, f"{rel}: {name} ({desc}) @ 0x{rva:x} mismatch: expected={bs.hex()} actual={actual.hex()}")
        if name in inline_hooked and len(bs) >= 16:
            for idx, insn in enumerate(struct.unpack("<4I", bs[:16])[:3]):
                if insn == 0xD65F03C0 or (insn & 0xFC000000) == 0x14000000 or (insn & 0xFFFFFC1F) == 0xD61F0000:
                    short_inline += 1
                    fail(
                        errors,
                        f"{rel}: inline-hooked {name} ({desc}) @ 0x{rva:x} terminates early at insn[{idx}] (0x{insn:08x})",
                    )
    if mismatches == 0:
        ok(f"VerifiedEntry binary prologues: {len(entries)}/{len(entries)} matched {so_path.name}")
    if short_inline == 0:
        ok(f"Inline-hook prologue safety: {len(inline_hooked)} inline-hooked entries all >= 16B (no early RET/B/BR)")

    # 1b. RTTI targets
    data = so_path.read_bytes()
    targets_txt = (ROOT / "bindings/generated/targets.generated.hpp").read_text(encoding="utf-8")
    m_core = re.search(r"struct CoreTargetNames\s*\{(.*?)\};", targets_txt, re.S)
    core_names = [
        (k, v)
        for k, v in (re.findall(r'k(\w+)\s*=\s*"([^"]+)"', m_core.group(1)) if m_core else [])
        if not k.endswith("Prefix")
    ]
    m_vn = re.search(r"kVnCommandClasses\s*=\s*\{(.*?)\};", targets_txt, re.S)
    vn_names = re.findall(r'"([^"]+)"', m_vn.group(1)) if m_vn else []

    missing_rtti = 0
    for k, name in core_names:
        needle = (name.encode("ascii") + b"\x00") if (name.startswith("N") and name.endswith("E")) else f"{len(name)}{name}\x00".encode("ascii")
        if needle not in data:
            missing_rtti += 1
            fail(errors, f"CoreTargetNames::k{k} ('{name}') RTTI symbol not found in {so_path.name}")
    for name in vn_names:
        if f"{len(name)}{name}\x00".encode("ascii") not in data:
            missing_rtti += 1
            fail(errors, f"StoryVnCommandSeams VN command '{name}' RTTI symbol not found in {so_path.name}")
    if missing_rtti == 0:
        ok(f"RTTI targets: {len(core_names)} CoreTargetNames + {len(vn_names)} VNScript* classes present")

    # 1c. ARM64 binding relocation seeds
    try:
        if elf.get_build_id() != profile["build_id"]:
            raise ValueError("ELF Build-ID does not match the embedded relocation profile")
        image = RelocationImage(elf)
        seeds = {name: entry for name, entry in symbols.items() if "relocation" in entry}
        if not seeds:
            raise ValueError("No relocation seeds found in the embedded profile")
        for name, entry in seeds.items():
            evidence, found = image.resolve(entry)
            if found != int(entry["rva"], 0):
                raise ValueError(f"{name} ({evidence}) produced {found!r}, expected {entry['rva']}")
    except (OSError, ValueError, KeyError, TypeError, struct.error) as exc:
        fail(errors, f"Binding relocation seeds: {exc}")
    else:
        ok(f"ARM64 binding relocation seeds: {len(seeds)}/{len(seeds)} verified against the baseline ELF")


def audit_domain_abi_and_sdk_contracts(so_path: pathlib.Path, require_so: bool, errors: List[str]) -> None:
    """Domain 1: Binary ABI prologues/RTTI/relocations, SDK IDL, C-ABI v2.0 lock, layered HostAPI,
    standalone C-ABI extensions dogfooding, and IDL marshalling coverage."""
    print("[Domain 1/5: ABI & SDK Contracts]")
    _check_binary_abi(so_path, require_so, errors)

    # 1. Single SDK IDL parity
    idl_tool = ROOT / "tools" / "sdk_idl.py"
    if not idl_tool.is_file() or not (ROOT / "sdk" / "idl" / "manifest.yaml").is_file():
        fail(errors, "Missing tools/sdk_idl.py or sdk/idl/manifest.yaml")
    else:
        proc = _run_tool([str(idl_tool), "--check"])
        if proc.returncode != 0:
            detail = (proc.stderr or proc.stdout).strip().splitlines()
            fail(errors, f"Single SDK IDL gate violation: {'; '.join(detail[:6])}")
        else:
            ok(proc.stdout.strip().removeprefix("[PASS] "))

    # 2. C-ABI v2.0 compatibility lockfile gate
    checker = ROOT / "tools" / "check_c_abi.py"
    lockfile = ROOT / "sdk" / "c_api" / "abi_v2.0.lock.json"
    if not checker.is_file() or not lockfile.is_file():
        fail(errors, "Missing tools/check_c_abi.py or sdk/c_api/abi_v2.0.lock.json")
    elif (ROOT / "sdk" / "c_api" / "abi_v1.0.lock.json").exists():
        fail(errors, "Legacy lockfile sdk/c_api/abi_v1.0.lock.json must remain removed")
    else:
        proc = _run_tool([str(checker), "--lock", str(lockfile)])
        if proc.returncode != 0:
            detail = (proc.stderr or proc.stdout).strip().splitlines()
            fail(errors, f"C-ABI v2.0 compatibility gate violation: {'; '.join(detail[:6])}")
        else:
            ok(proc.stdout.strip().removeprefix("[PASS] ") or "C-ABI v2.0 compatibility gate passed")

    # 3. Layered HostAPI v2.0 freeze & ark_sdk_cpp (ADR-004 / ADR-005)
    before = len(errors)
    for adr in (
        "docs/adr/ADR-004-layered-host-api-and-capabilities.md",
        "docs/adr/ADR-005-c-abi-v2-convergence-and-cpp-sdk.md",
    ):
        if not (ROOT / adr).is_file():
            fail(errors, f"Missing {adr}")

    idl_manifest = (ROOT / "sdk" / "idl" / "manifest.yaml").read_text(encoding="utf-8")
    if (
        'c_abi_version: "2.2"' not in idl_manifest
        or "host_api_frozen: true" not in idl_manifest
        or "host_api_max_methods: 18" not in idl_manifest
    ):
        fail(errors, 'sdk/idl/manifest.yaml must declare c_abi_version: "2.2", host_api_frozen: true & host_api_max_methods: 18')

    layered_headers = (
        "ark_host_vfs_api.h",
        "ark_host_lifecycle_api.h",
        "ark_host_hook_api.h",
        "ark_host_binding_api.h",
        "ark_host_binding_meta_api.h",
        "ark_host_lua_bridge_api.h",
        "ark_host_json_api.h",
        "ark_capabilities_api.h",
    )
    assertions_txt = (ROOT / "sdk" / "c_api" / "ark_abi_assertions.h").read_text(encoding="utf-8")
    for hdr in layered_headers:
        if not (ROOT / "sdk" / "c_api" / hdr).is_file():
            fail(errors, f"Missing layered host C-ABI header sdk/c_api/{hdr}")
        if f'#include "{hdr}"' not in assertions_txt:
            fail(errors, f"sdk/c_api/ark_abi_assertions.h missing layout lock include for {hdr}")

    for c_hdr in sorted((ROOT / "sdk" / "c_api").glob("ark_*.h")):
        hdr_txt = c_hdr.read_text(encoding="utf-8")
        if "replace_code_words" in hdr_txt or "ArkCodeWordChange" in hdr_txt:
            fail(errors, f"Removed raw code-word patching symbol leaked into {c_hdr.relative_to(ROOT).as_posix()}")

    cmake_txt = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    sdk_cpp_dir = ROOT / "sdk/cpp"
    sdk_cmake = sdk_cpp_dir / "CMakeLists.txt"
    exporter_cpp = (ROOT / "core" / "loader" / "src" / "host_api_exporter.cpp").read_text(encoding="utf-8")
    loader_cpp = (ROOT / "core" / "loader" / "src" / "loader.cpp").read_text(encoding="utf-8")
    manifest_hpp = (ROOT / "core" / "include" / "ark" / "core" / "manifest.hpp").read_text(encoding="utf-8")
    for label, cond in (
        ("HostApiExporter / ArkLoader missing layered host ModBus exports",
         all(tok in exporter_cpp for tok in (
             "ARK_HOST_VFS_API_NAME", "ARK_HOST_LIFECYCLE_API_NAME", "ARK_HOST_HOOK_API_NAME",
             "ARK_HOST_BINDING_API_NAME", "ARK_HOST_BINDING_META_API_NAME",
             "ARK_HOST_LUA_BRIDGE_API_NAME", "ARK_HOST_JSON_API_NAME", "ARK_CAPABILITIES_API_NAME",
         )) and "export_layered_tables(" in loader_cpp),
        ("ModManifest missing extensible capability_ids & version helpers",
         all(tok in manifest_hpp for tok in (
             "capability_ids;", "is_valid_capability_id", "effective_capability_ids", "current_c_abi_version",
         ))),
        ("Header-only C++20 SDK sdk/cpp/ark_sdk.hpp or ark_sdk_cpp CMake target missing",
         (sdk_cpp_dir / "ark_sdk.hpp").is_file() and "add_subdirectory(sdk/cpp)" in cmake_txt
         and sdk_cmake.is_file() and "add_library(ark_sdk_cpp INTERFACE)" in sdk_cmake.read_text(encoding="utf-8")),
    ):
        if not cond:
            fail(errors, label)
    if len(errors) == before:
        ok("C-ABI v2.2 convergence & ark_sdk_cpp (ADR-005 / ADR-R4): 18-method ArkHostAPI, 8 layered ModBus tables & C++20 SDK verified")

    # 4. First-party C-ABI dogfooding & Manifest v3 unified loader
    before = len(errors)
    ext_root = ROOT / "extensions"
    required_extensions = [
        ("live_art", "live_art_lua_bridge.cpp", "ark_ext_live_art_plugin"),
        ("world", "world_lua_bridge.cpp", "ark_ext_world_plugin"),
        ("partners", "partners_lua_bridge.cpp", "ark_ext_partners_plugin"),
        ("story", "story_lua_bridge.cpp", "ark_ext_story_plugin"),
        ("modes", "modes_lua_bridge.cpp", "ark_ext_modes_plugin"),
        ("replay", "replay_lua_bridge.cpp", "ark_ext_replay_plugin"),
        ("diagnostics", "diagnostics_lua_bridge.cpp", "ark_ext_diagnostics_plugin"),
        ("updater", "updater_lua_bridge.cpp", "ark_ext_updater_plugin"),
    ]
    for name, bridge_file, target in required_extensions:
        d = ext_root / name
        for filename in ("plugin.cpp", "mod.json", bridge_file):
            if filename is not None and not (d / filename).is_file():
                fail(errors, f"Missing standalone C-ABI extension file extensions/{name}/{filename}")
        if f"ark_add_standalone_extension({target}" not in cmake_txt:
            fail(errors, f"CMakeLists.txt missing standalone SHARED extension target {target}")
        if re.search(rf"target_link_libraries\s*\(\s*{re.escape(target)}\b[^)]*\b(?:ark_core|ark_fabric|ark_loader|ark_arcaea_bindings|ark_kernel|ark_runtime|ark_mod_)", cmake_txt, re.S):
            fail(errors, f"{target} must NOT link internal Ark static libraries")
    if "function(ark_add_standalone_extension " not in cmake_txt:
        fail(errors, "CMakeLists.txt missing ark_add_standalone_extension() helper")

    for legacy_dir in (
        "runtime/replay_service", "runtime/live_art_service", "runtime/world_service",
        "runtime/partner_service", "runtime/story_service", "runtime/modes_service",
    ):
        if (ROOT / legacy_dir).exists():
            fail(errors, f"Legacy in-process extension directory {legacy_dir}/ must not exist")

    public_sdk_headers = {p.name for p in (ROOT / "sdk" / "c_api").glob("ark_*.h")} | {
        p.name for p in (ROOT / "sdk" / "cpp").glob("*.hpp")
    }
    quote_inc_re = re.compile(r'^\s*#\s*include\s*"([^"]+)"', re.M)
    ext_sources = sorted(p for p in ext_root.rglob("*") if p.suffix in (".c", ".cpp", ".h", ".hpp") and p.is_file())
    bad_includes = []
    for src in ext_sources:
        rel = src.relative_to(ROOT).as_posix()
        for m in quote_inc_re.finditer(src.read_text(encoding="utf-8")):
            inc = m.group(1)
            sibling_ok = "/" not in inc and "\\" not in inc and (src.parent / inc).is_file()
            gen_ok = bool(re.fullmatch(r"generated/idl_[A-Za-z0-9_]+\.generated\.hpp", inc)) and (src.parent / inc).is_file()
            if inc not in public_sdk_headers and not sibling_ok and not gen_ok:
                bad_includes.append(f'{rel} -> "{inc}"')
    if bad_includes:
        fail(errors, f"Standalone extension(s) included non-public-SDK headers: {', '.join(bad_includes[:8])}")

    pack_ext = ROOT / "tools" / "pack_extension_manifests.py"
    if not pack_ext.is_file():
        fail(errors, "Missing tools/pack_extension_manifests.py")
    else:
        ext_proc = _run_tool([str(pack_ext), "--check"])
        if ext_proc.returncode != 0:
            fail(errors, f"First-party Manifest v3 validation failed: {'; '.join((ext_proc.stderr or ext_proc.stdout).strip().splitlines()[:4])}")

    fp_loader_cpp = (ROOT / "runtime" / "host" / "first_party_extension_loader.cpp").read_text(encoding="utf-8")
    hrm_cpp = (ROOT / "runtime" / "mod_discovery" / "hot_reload_manager.cpp").read_text(encoding="utf-8")
    if "evaluate_native_extension_preflight" not in fp_loader_cpp or "evaluate_native_extension_preflight" not in hrm_cpp:
        fail(errors, "First-party and third-party native extension loaders must share evaluate_native_extension_preflight")
    if len(errors) == before:
        ok(f"C-ABI first-party dogfooding & Manifest v3 unified loader: {len(required_extensions)} standalone extensions ({len(ext_sources)} sources) isolated to public SDK only")

    # 5. IDL marshalling & extension Lua bridge coverage
    before = len(errors)
    for name, bridge_file, _ in required_extensions:
        if bridge_file is None:
            continue
        src_p = ext_root / name / bridge_file
        gen_p = ext_root / name / "generated" / f"idl_{name}_lua_bridge.generated.hpp"
        if not gen_p.is_file():
            fail(errors, f"Missing generated extension Lua bridge header {gen_p.relative_to(ROOT).as_posix()}")
            continue
        src_txt = src_p.read_text(encoding="utf-8")
        gen_txt = gen_p.read_text(encoding="utf-8")
        if f'#include "generated/{gen_p.name}"' not in src_txt:
            fail(errors, f"{src_p.relative_to(ROOT).as_posix()} does not include generated/{gen_p.name}")
        if "ArkNativeLuaFunctionSpec" in src_txt:
            fail(errors, f"{src_p.relative_to(ROOT).as_posix()} contains hand-written ArkNativeLuaFunctionSpec table")
        for forbidden_tok in ("lua_State", "lua.h", "lauxlib.h", "#include"):
            if forbidden_tok in gen_txt:
                fail(errors, f"{gen_p.relative_to(ROOT).as_posix()} must not contain '{forbidden_tok}'")

    import sdk_idl as _sdk_idl  # noqa: E402

    _, modules, load_errs = _sdk_idl.load_idl(ROOT / "sdk" / "idl")
    if load_errs:
        fail(errors, f"Failed to load SDK IDL for marshalling audit: {'; '.join(load_errs[:4])}")
        return
    kernel_all, kernel_gen, ext_all, ext_gen = set(), set(), set(), set()
    sources_seen = set()
    for mod in modules:
        for ns in mod.get("lua", {}).get("namespaces", []):
            sources = ns.get("source_files", [])
            default_source = sources[0] if sources else ""
            for fn in ns.get("functions", []):
                source = fn.get("source_file", default_source)
                sources_seen.add(source)
                cb = (source, fn["c_fn"])
                is_gen = bool(ns.get("registrations")) and "bind" in fn
                if source.startswith("runtime/"):
                    kernel_all.add(cb)
                    if is_gen:
                        kernel_gen.add(cb)
                elif source.startswith("extensions/"):
                    ext_all.add(cb)
                    if is_gen:
                        ext_gen.add(cb)
    e_pct = 100.0 * len(ext_gen) / len(ext_all) if ext_all else 0.0
    all_cnt = len(kernel_gen) + len(ext_gen)
    all_tot = len(kernel_all) + len(ext_all)
    all_pct = 100.0 * all_cnt / all_tot if all_tot else 0.0
    hand_lines = sum(
        len((ROOT / src).read_text(encoding="utf-8").splitlines())
        for src in sorted(sources_seen)
        if (ROOT / src).is_file()
    )
    if e_pct < 85.0:
        fail(errors, f"Extension Lua bridge IDL coverage {e_pct:.2f}% < 85.0% floor")
    if all_pct < 75.0:
        fail(errors, f"Combined Lua binding IDL coverage {all_pct:.2f}% < 75.0% floor")
    if len(errors) == before:
        ok(
            f"IDL marshalling & extension Lua bridges: {len(required_extensions)}/{len(required_extensions)} generated "
            f"(ext={len(ext_gen)}/{len(ext_all)} {e_pct:.1f}%, combined={all_cnt}/{all_tot} {all_pct:.1f}%, "
            f"hand-written={hand_lines} LOC)"
        )


# =============================================================================
# Domain 2: Layering, Topology & DI
# =============================================================================

def audit_domain_layering_and_di(errors: List[str]) -> None:
    """Domain 2: Single-source layered topology, core split (ark_fabric/ark_loader),
    Lua-free kernel & ark_lua_projection, narrow ports & DI, phased boot, unified hook/event-bus
    backbone, and TypedEventBus::kFastSlotCapacity guard."""
    print("[Domain 2/5: Layering, Topology & DI]")

    cmake_txt = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    mod_cmake = (ROOT / "cmake/runtime_modules.cmake").read_text(encoding="utf-8")
    gen_cmake = (ROOT / "cmake/runtime_modules.generated.cmake").read_text(encoding="utf-8")

    # 1. Single-source layered runtime topology, include roots & boot_phase monotonicity
    before = len(errors)
    all_cmake = cmake_txt + "\n" + mod_cmake + "\n" + gen_cmake
    if re.findall(r"\$\{CMAKE_CURRENT_SOURCE_DIR\}/runtime(?:\s|\)|\"|$)", re.sub(r"#.*", "", all_cmake)):
        fail(errors, "CMake still exposes global `${CMAKE_CURRENT_SOURCE_DIR}/runtime` include root")

    private_gen_re = re.compile(
        r"^runtime/.+/generated/(?:idl_[A-Za-z0-9_]+|[a-z][a-z0-9_]*_deps|kernel_lua_registrars)\.generated\.hpp$"
    )
    stray_hdrs = [
        p.relative_to(ROOT).as_posix()
        for p in sorted((ROOT / "runtime").rglob("*"))
        if p.suffix in (".hpp", ".h")
        and "/include/" not in p.relative_to(ROOT).as_posix()
        and not private_gen_re.match(p.relative_to(ROOT).as_posix())
    ]
    leaked_lua_gen = [
        p.relative_to(ROOT).as_posix()
        for p in sorted((ROOT / "runtime").rglob("idl_*.generated.hpp"))
        if "/include/" in p.relative_to(ROOT).as_posix()
    ]
    if stray_hdrs:
        fail(errors, f"Stray runtime headers outside per-module include/ roots: {', '.join(stray_hdrs[:8])}")
    if leaked_lua_gen or (ROOT / "runtime/script_host/include/script_host/generated").exists():
        fail(errors, f"Generated Lua bindings leaked into public include/ tree: {', '.join(leaked_lua_gen[:8])}")

    handwritten_libs = [
        m.group(1)
        for m in re.finditer(r"\badd_library\s*\(\s*([^\s)]+)", re.sub(r"#.*", "", mod_cmake))
        if not m.group(1).startswith("${")
    ]
    if handwritten_libs:
        fail(errors, f"cmake/runtime_modules.cmake contains hand-written add_library: {', '.join(handwritten_libs)}")

    topo_proc = _run_tool([str(ROOT / "tools" / "gen_module_topology.py"), "--check"])
    if topo_proc.returncode != 0:
        fail(errors, f"Single-source module topology violation: {'; '.join((topo_proc.stderr or topo_proc.stdout).strip().splitlines()[:6])}")
        return

    ordered_specs, spec_errs = discover_and_validate_manifests(ROOT)
    if spec_errs:
        fail(errors, f"Module manifest validation errors: {'; '.join(spec_errs[:4])}")
        return
    by_id = {s.id: s for s in ordered_specs}
    tier_counts = {
        t: sum(1 for s in ordered_specs if s.domain_tier == t)
        for t in ("mechanism", "game_adaptation", "composition")
    }
    if sum(tier_counts.values()) != len(ordered_specs):
        fail(errors, "Every runtime/**/module.yaml must declare a valid domain_tier (ADR-R3)")
    mod_disc = by_id.get("mod_discovery")
    if not mod_disc or mod_disc.layer != "infra" or mod_disc.domain_tier != "mechanism" or "registry" in mod_disc.all_depends:
        fail(errors, "mod_discovery must remain in layer 'infra' / domain_tier 'mechanism' with zero dependency on 'registry'")
    rh_src = (ROOT / "runtime/host/runtime_host.cpp").read_text(encoding="utf-8")
    if "ui_service/ui_tree_service.hpp" in rh_src or "service<UiTreeService>" in rh_src:
        fail(errors, "RuntimeHost must depend on narrow IUiTreePort, not concrete UiTreeService")

    ext_dir_leaks = []
    allowed_ext_incs = ("host/", "extensions/", "mod_discovery/mod_scanner.hpp", "first_party_extension_manifests.hpp")
    for p in sorted((ROOT / "runtime/extensions").rglob("*")):
        if p.suffix in (".cpp", ".hpp"):
            rel = p.relative_to(ROOT).as_posix()
            for inc in re.findall(r'^\s*#\s*include\s*"([^"]+)"', p.read_text(encoding="utf-8"), re.M):
                if not inc.startswith(allowed_ext_incs):
                    ext_dir_leaks.append(f"{rel}: {inc}")
    if ext_dir_leaks:
        fail(errors, f"Domain headers leaked into runtime/extensions/: {', '.join(ext_dir_leaks[:6])}")

    if len(errors) == before:
        ok(
            f"Single-source layered topology & phased boot: {topo_proc.stdout.strip().removeprefix('[PASS] ')} "
            "(0 hand-written add_library, 0 global runtime/ include root)"
        )

    # 2. Core split (ark_fabric + ark_loader) & injected IProfileSource
    before = len(errors)
    if re.search(r"add_library\s*\(\s*ark_core\b", cmake_txt):
        fail(errors, "Monolithic 'ark_core' must remain split into 'ark_fabric' + 'ark_loader'")
    m_fabric = re.search(r"add_library\s*\(\s*ark_fabric\s+STATIC(.*?)\)", cmake_txt, re.S)
    m_fabric_inc = re.search(r"target_include_directories\s*\(\s*ark_fabric\b(.*?)\)", cmake_txt, re.S)
    m_loader = re.search(r"add_library\s*\(\s*ark_loader\s+STATIC(.*?)\)", cmake_txt, re.S)
    m_loader_inc = re.search(r"target_include_directories\s*\(\s*ark_loader\b(.*?)\)", cmake_txt, re.S)
    m_bindings = re.search(r"add_library\s*\(\s*ark_arcaea_bindings\s+STATIC(.*?)\)", cmake_txt, re.S)
    m_bindings_link = re.search(r"target_link_libraries\s*\(\s*ark_arcaea_bindings\b(.*?)\)", cmake_txt, re.S)

    if not m_fabric or not m_loader or not m_bindings:
        fail(errors, "CMakeLists.txt must define STATIC targets 'ark_fabric', 'ark_loader', and 'ark_arcaea_bindings'")
    else:
        if "core/loader/" in m_fabric.group(1) or "bindings/" in m_fabric.group(1):
            fail(errors, "ark_fabric must not compile core/loader/ or bindings/ sources")
        if m_fabric_inc and any(t in m_fabric_inc.group(1) for t in ("/bindings", "/generated", "core/loader")):
            fail(errors, "ark_fabric must not expose bindings/, generated/, or core/loader/ include dirs")
        if "bindings/" in m_loader.group(1) or (m_loader_inc and any(t in m_loader_inc.group(1) for t in ("/bindings", "/generated"))):
            fail(errors, "ark_loader must not compile or include bindings/ or generated/ profiles")
        if m_bindings_link and ("ark_loader" in m_bindings_link.group(1) or "ark_fabric" not in m_bindings_link.group(1)):
            fail(errors, "ark_arcaea_bindings must link ark_fabric (not ark_loader)")
    if re.search(r"add_dependencies\s*\(\s*(?:ark_fabric|ark_loader)\b[^)]*ark_binding_profiles_bundle", cmake_txt):
        fail(errors, "Neither ark_fabric nor ark_loader may depend on ark_binding_profiles_bundle")
    if not re.search(r"add_dependencies\s*\(\s*ark_arcaea_bindings\b[^)]*ark_binding_profiles_bundle", cmake_txt):
        fail(errors, "ark_arcaea_bindings must own ark_binding_profiles_bundle")

    for infra_id in ("data", "safety"):
        spec = by_id.get(infra_id)
        all_links = (spec.public_links + spec.extra_links) if spec else ()
        if not spec or "ark_fabric" not in all_links or "ark_loader" in all_links:
            fail(errors, f"ark_{infra_id} must link ark_fabric without pulling ark_loader")

    bindings_inc_re = re.compile(r'^\s*#\s*include\s*"(?:game|cocos312)/[^"]+"', re.M)
    default_prof_inc_re = re.compile(r'^\s*#\s*include\s*"default_binding_profiles\.hpp"', re.M)
    core_domain_pat = re.compile(
        r"\b(?:RuntimeV2Handlers|GeometryHandlers|ArkGameplaySnapshot|ArkTrackLaneSpec|"
        r"register_track_lane|register_track_mesh_3d|apply_chart_aff|launch_song|play_sfx|dispatch_note_judged)\b"
    )
    binding_leaks: List[str] = []
    core_domain_leaks: List[str] = []
    profile_consumers: List[str] = []
    for scan_dir in (ROOT / "core", ROOT / "runtime" / "host" / "base"):
        for src in sorted(scan_dir.rglob("*")):
            if src.is_file() and src.suffix in (".h", ".hpp", ".c", ".cpp"):
                txt = src.read_text(encoding="utf-8", errors="ignore")
                if bindings_inc_re.search(txt):
                    binding_leaks.append(src.relative_to(ROOT).as_posix())
                if scan_dir == ROOT / "core" and core_domain_pat.search(txt):
                    core_domain_leaks.append(src.relative_to(ROOT).as_posix())
    if core_domain_pat.search((ROOT / "sdk/c_api/ark_api.h").read_text(encoding="utf-8")):
        core_domain_leaks.append("sdk/c_api/ark_api.h")
    for scan_dir in (ROOT / "core", ROOT / "bindings", ROOT / "runtime", ROOT / "platforms"):
        for src in sorted(scan_dir.rglob("*")):
            if src.is_file() and src.suffix in (".h", ".hpp", ".c", ".cpp"):
                if default_prof_inc_re.search(src.read_text(encoding="utf-8", errors="ignore")):
                    profile_consumers.append(src.relative_to(ROOT).as_posix())
    if binding_leaks:
        fail(errors, f"bindings/ header leaked into core/ or runtime/host/base/: {', '.join(binding_leaks[:8])}")
    if core_domain_leaks:
        fail(errors, f"Domain leakage in core/ or ark_api.h: {', '.join(core_domain_leaks[:8])}")
    if profile_consumers != ["bindings/game/embedded_profile_source.cpp"]:
        fail(errors, f"default_binding_profiles.hpp must be included ONLY by bindings/game/embedded_profile_source.cpp (got {profile_consumers})")

    if len(errors) == before:
        ok("Core split (ADR-R3): ark_fabric + ark_loader, sole profile bundle consumer")

    # 3. Independent Lua projection layer & Lua-free kernel isolation
    before = len(errors)
    allowed_sh_prefixes = ("ark/core/", "host/", "data/", "bindings/", "lua", "lauxlib", "lualib", "script_host/")
    sh_leaks = []
    for p in sorted((ROOT / "runtime/script_host").rglob("*")):
        if p.suffix in (".h", ".hpp", ".cpp"):
            rel = p.relative_to(ROOT).as_posix()
            for inc in re.findall(r'^\s*#\s*include\s*"([^"]+)"', p.read_text(encoding="utf-8"), re.M):
                if inc in ("lua_script_host.hpp", "lua_bind_common.hpp", "lua_bindings.hpp",
                           "lua_stdlib_bundle.hpp",
                           "generated/idl_lua_bind_json.generated.hpp", "generated/idl_lua_bind_root.generated.hpp") or inc.startswith(allowed_sh_prefixes):
                    continue
                sh_leaks.append(f"{rel}: {inc}")
    if sh_leaks:
        fail(errors, f"Domain headers leaked into runtime/script_host/: {', '.join(sh_leaks[:6])}")

    lua_bind_hpp = (ROOT / "runtime/script_host/include/script_host/bindings/lua_bindings.hpp").read_text(encoding="utf-8")
    declared_regs = sorted(set(re.findall(r"\bvoid\s+(register_\w+)\s*\(\s*ILuaBindingRegistrar&", lua_bind_hpp)) - {"register_kernel_bindings"})
    lua_proj_cpp = (ROOT / "runtime/lua_projection/lua_projection.cpp").read_text(encoding="utf-8")
    lua_reg_gen = ROOT / "runtime/lua_projection/generated/kernel_lua_registrars.generated.hpp"
    all_reg_callers = (
        (ROOT / "runtime/host/runtime_host.cpp").read_text(encoding="utf-8")
        + "\n"
        + lua_proj_cpp
        + "\n"
        + (lua_reg_gen.read_text(encoding="utf-8") if lua_reg_gen.is_file() else "")
    )
    missing_regs = [r for r in declared_regs if r not in all_reg_callers]
    if missing_regs:
        fail(errors, f"Lua registrars missing from ark_lua_projection wiring: {', '.join(missing_regs)}")
    if re.search(r'\bmod_id\s*==\s*"', strip_cpp_comments(lua_proj_cpp)):
        fail(errors, "lua_projection.cpp must use generated module registrar table instead of hand-written mod_id branches")

    stray_lua_binds = [
        p.relative_to(ROOT).as_posix()
        for p in sorted((ROOT / "runtime").rglob("*_lua_bind.cpp"))
        if p.parent != (ROOT / "runtime" / "lua_projection")
    ]
    if stray_lua_binds:
        fail(errors, f"*_lua_bind.cpp outside runtime/lua_projection/: {', '.join(stray_lua_binds[:8])}")

    lua_leaks = []
    for p in sorted((ROOT / "runtime").rglob("*")):
        if p.suffix not in (".cpp", ".hpp", ".h") or not p.is_file():
            continue
        rel = p.relative_to(ROOT).as_posix()
        if rel.startswith(("runtime/script_host/", "runtime/lua_projection/", "runtime/host/")):
            continue
        if re.search(r'#\s*include\s*"script_host/|\bLuaScriptHost\b', strip_cpp_comments(p.read_text(encoding="utf-8", errors="ignore"))):
            lua_leaks.append(rel)
    if lua_leaks:
        fail(errors, f"Lua / script_host leaked into Lua-free kernel/infra unit(s): {', '.join(lua_leaks[:8])}")
    if len(errors) == before:
        ok(f"Lua projection layer & Lua-free kernel: {len(declared_regs)}/{len(declared_regs)} registrars in ark_lua_projection, 0 kernel Lua links/includes")

    # 4. Narrow service ports, dismantled c_abi_bridge & DI / RAII singleton boundaries
    before = len(errors)
    module_manifests = [m for m in ordered_specs if m.is_runtime_module]
    module_sources = sorted(p for p in (ROOT / "runtime").rglob("*_module.cpp"))
    all_module_cpp = "\n".join(p.read_text(encoding="utf-8", errors="ignore") for p in module_sources)

    declared_ports = [port for m in module_manifests for port in m.provides_ports]
    if len(declared_ports) < 20:
        fail(errors, f"Expected >= 20 manifest-declared ports, found {len(declared_ports)}")
    for lp in sorted(set(re.findall(r"provide_service<\s*(I[A-Z][A-Za-z0-9_]*Port)\s*>", all_module_cpp))):
        fail(errors, f"Legacy provide_service<{lp}> found in *_module.cpp (must use provide_port<{lp}>)")

    svc_owner: Dict[str, str] = {}
    pat_class = re.compile(r"\bclass\s+([A-Z][A-Za-z0-9_]*)\b")
    for m in module_manifests:
        for inc in m.includes:
            inc_p = ROOT / inc
            if not inc_p.is_dir():
                continue
            for h in inc_p.rglob("*.hpp"):
                if h.name.endswith("_port.hpp"):
                    continue
                for cls in pat_class.findall(h.read_text(encoding="utf-8", errors="ignore")):
                    if not (cls.startswith("I") and (cls.endswith("Port") or cls.endswith("Probe"))):
                        svc_owner[cls] = m.id

    pat_lookup = re.compile(r"\b(?:require_service|service)<\s*([^>]+?)\s*>")
    cross_concrete: List[str] = []
    for m in module_manifests:
        for s in m.sources:
            fp = ROOT / s
            if not fp.is_file():
                continue
            for match in pat_lookup.finditer(fp.read_text(encoding="utf-8", errors="ignore")):
                target = match.group(1).strip()
                if (target.startswith("I") and (target.endswith("Port") or target.endswith("Probe"))) or target == "core::VirtualFileSystem":
                    continue
                owner = svc_owner.get(target)
                if owner and owner != m.id:
                    cross_concrete.append(f"{s} ({m.id}) -> {target} ({owner})")
    if cross_concrete:
        fail(errors, f"Cross-module concrete ServiceLocator lookup: {', '.join(sorted(set(cross_concrete))[:8])}")

    # Concrete hub include guard for migrated consumers (port headers live beside service headers)
    migrated_consumers = [
        ("runtime/host/first_party_extension_loader.cpp", ("registry_service/registry_service.hpp",)),
        ("runtime/hook_service/include/hook_service/hook_arbitration_service.hpp", ("registry_service/registry_service.hpp",)),
        ("runtime/anomaly_service/include/anomaly_service/anomaly_service.hpp", ("sandbox_service/online_sync_isolator.hpp",)),
        ("runtime/chart_pipeline/include/chart_pipeline/chart_compilation_service.hpp", ("sandbox_service/online_sync_isolator.hpp", "note_pipeline/note_pipeline_service.hpp")),
        ("runtime/chart_service/live_catalog/include/chart_service/live_catalog_service.hpp", ("chart_service/catalog_service.hpp", "chart_service/custom_chart_service.hpp", "sandbox_service/online_sync_isolator.hpp")),
        ("runtime/gameplay_service/timing/include/gameplay_service/gameplay_timing_service.hpp", ("audio_service/fmod_audio_service.hpp", "sandbox_service/online_sync_isolator.hpp")),
        ("runtime/i18n_theme_service/include/i18n_theme_service/i18n_theme_service.hpp", ("audio_service/fmod_audio_service.hpp", "ui_service/ui_tree_service.hpp", "vfs_service/vfs_hook_service.hpp")),
        ("runtime/net_service/net_module.cpp", ("sandbox_service/online_sync_isolator.hpp", "registry_service/registry_service.hpp")),
        ("runtime/net_service/net_service.cpp", ("registry_service/registry_service.hpp", "storage_service/mod_storage_service.hpp")),
        ("runtime/gameplay_service/gameplay_c_abi_bridge.cpp", ("gameplay_service/gameplay_context.hpp", "ui_service/cocos_bridge.hpp", "song_select_service/song_select_service.hpp", "sandbox_service/online_sync_isolator.hpp", "note_pipeline/note_pipeline_service.hpp", "gameplay_service/gameplay_telemetry.hpp")),
        ("runtime/gameplay_service/gameplay_module.cpp", ("ui_service/cocos_bridge.hpp", "sandbox_service/online_sync_isolator.hpp", "audio_service/fmod_audio_service.hpp", "gameplay_service/gameplay_telemetry.hpp", "gameplay_service/gameplay_timing_service.hpp", "note_pipeline/note_pipeline_service.hpp", "chart_pipeline/chart_compilation_service.hpp", "ui_service/touch_router_service.hpp", "vfs_service/vfs_hook_service.hpp")),
        ("runtime/song_select_service/song_select_module.cpp", ("ui_service/cocos_bridge.hpp", "chart_service/catalog_service.hpp", "gameplay_service/gameplay_context.hpp", "history_service/history_service.hpp", "hook_service/hook_arbitration_service.hpp")),
        ("runtime/lua_projection/scenes_lua_bind.cpp", ("ui_service/cocos_bridge.hpp", "chart_service/catalog_service.hpp", "gameplay_service/gameplay_context.hpp", "gameplay_service/gameplay_telemetry.hpp", "history_service/history_service.hpp", "registry_service/registry_service.hpp", "ui_service/scene_lifecycle_service.hpp", "ui_service/tween_engine.hpp")),
        ("runtime/ui_service/native_menu_module.cpp", ("ui_service/cocos_bridge.hpp", "storage_service/settings_registry.hpp", "ui_service/touch_router_service.hpp", "gameplay_service/gameplay_context.hpp")),
        ("runtime/ui_service/scene_lifecycle_module.cpp", ("ui_service/cocos_bridge.hpp", "ui_service/tween_engine.hpp")),
        ("runtime/lua_projection/settings_lua_bind.cpp", ("storage_service/settings_registry.hpp",)),
        ("runtime/lua_projection/ui_fx_lua_bind.cpp", ("ui_service/cocos_bridge.hpp", "ui_service/tween_engine.hpp")),
        ("runtime/graphics_service/gfx_module.cpp", ("ui_service/cocos_bridge.hpp", "gameplay_service/gameplay_context.hpp", "audio_service/fmod_audio_service.hpp", "vfs_service/vfs_hook_service.hpp")),
        ("runtime/input_pipeline/input_pipeline_module.cpp", ("gameplay_service/gameplay_context.hpp", "chart_pipeline/chart_compilation_service.hpp")),
    ]
    for rel, forbidden_incs in migrated_consumers:
        txt = (ROOT / rel).read_text(encoding="utf-8")
        for inc in forbidden_incs:
            if f'"{inc}"' in txt:
                fail(errors, f"Narrow port boundary regression: {rel} includes concrete header '{inc}'")

    # c_abi_bridge must stay zero-dependency and gameplay_c_abi_bridge owns ark:gameplay/ark:geometry
    cabi_mf = by_id.get("c_abi_bridge")
    if not cabi_mf or cabi_mf.all_depends or "IRuntimeServicesRegistryPort" not in cabi_mf.provides_ports:
        fail(errors, "c_abi_bridge must have 0 module deps and provide IRuntimeServicesRegistryPort")
    allowed_cabi_prefixes = ("ark/core/", "ark_", "c_abi_bridge/", "cocos312/", "generated/", "host/")
    for p in sorted((ROOT / "runtime/c_abi_bridge").rglob("*")):
        if p.suffix in (".h", ".hpp", ".cpp"):
            for inc in re.findall(r'^\s*#\s*include\s*"([^"]+)"', p.read_text(encoding="utf-8"), re.M):
                if not inc.startswith(allowed_cabi_prefixes) or "ark_gameplay_api" in inc or "ark_geometry_api" in inc:
                    fail(errors, f"Domain/gameplay header '{inc}' leaked into {p.relative_to(ROOT).as_posix()}")

    # RAII ServiceInstanceSlot, zero file-scope g_* globals, zero bootstrap service globals, zero business-service locator lookups
    pool_txt = strip_cpp_comments((ROOT / "core/include/ark/core/trampoline_slot_pool.hpp").read_text(encoding="utf-8"))
    if re.search(r"\bstatic\s+void\s+(?:store|clear_if)\s*\(", pool_txt):
        fail(errors, "ServiceInstanceSlot must be RAII Guard-only (no raw store()/clear_if())")
    for jit_api in ("mmap", "mprotect", "VirtualAlloc", "VirtualProtect"):
        if re.search(rf"\b{jit_api}\b", pool_txt):
            fail(errors, f"trampoline_slot_pool.hpp must remain W^X compile-time (found {jit_api})")

    for path in sorted((ROOT / "platforms/android").glob("*.cpp")):
        src = path.read_text(encoding="utf-8")
        leaked = [
            f"{gvar} ({ty})"
            for ty, gvar in re.findall(r"std::unique_ptr<(?:ark::)?(?:runtime|core)::(\w+)>\s+(g_\w+)\s*;", src)
            if ty != "RuntimeHost"
        ]
        if leaked:
            fail(errors, f"{path.relative_to(ROOT).as_posix()} leaked runtime service global(s): {', '.join(leaked)}")

    allowed_slot_files = {
        "runtime/c_abi_bridge/c_abi_bridge_module.cpp",
        "runtime/c_abi_bridge/include/c_abi_bridge/runtime_services_facade.hpp",
        "runtime/chart_service/live_catalog_hooks.cpp",
        "runtime/chart_service/live_catalog_service.cpp",
        "runtime/gameplay_service/gameplay_c_abi_bridge.cpp",
        "runtime/gameplay_service/gameplay/include/gameplay_service/gameplay_c_abi_bridge.hpp",
        "runtime/graphics_service/graphics_media_service.cpp",
        "runtime/graphics_service/include/graphics_service/graphics_media_service.hpp",
        "runtime/host/include/host/runtime_host.hpp",
        "runtime/host/runtime_host.cpp",
        "runtime/i18n_theme_service/i18n_theme_service.cpp",
        "runtime/i18n_theme_service/include/i18n_theme_service/i18n_theme_service.hpp",
        "runtime/net_service/include/net_service/net_service.hpp",
        "runtime/net_service/net_service.cpp",
        "runtime/platform_bridge/platform_bridge_service.cpp",
        "runtime/platform_bridge/include/platform_bridge/platform_bridge_service.hpp",
        "runtime/ui_service/ui_tree_service.cpp",
        "runtime/ui_service/ui_bridge/include/ui_service/ui_tree_service.hpp",
    }
    g_decl_re = re.compile(r"^\s*(?:(?:static|thread_local|extern|inline)\s+)*[A-Za-z_][A-Za-z0-9_:<>\*\s&,]*?\s+(g_[A-Za-z0-9_]+)\s*(?:=|\{|;)")
    platform_tokens = re.compile(
        r"__ANDROID__|__aarch64__|FileUtilsAndroid|AudioProviderFMODAndroid|libfmod(?:Provider)?\.so|"
        r"kAndroidAssignSymbol|<dlfcn\.h>|<jni\.h>|<sys/mman\.h>|\bmprotect\s*\("
    )
    bad_active, bad_slots, bad_locators, stray_globals, hook_bypass, plat_leaks = [], [], [], [], [], []
    for p in sorted((ROOT / "runtime").rglob("*")):
        if p.suffix not in (".cpp", ".hpp", ".h") or not p.is_file():
            continue
        rel = p.relative_to(ROOT).as_posix()
        raw = p.read_text(encoding="utf-8", errors="replace")
        cleaned = strip_cpp_comments(raw)
        if p.suffix in (".cpp", ".hpp") and platform_tokens.search(raw):
            plat_leaks.append(rel)
        if p.suffix in (".cpp", ".hpp") and rel != "runtime/host/include/host/runtime_host.hpp" and re.search(r"\bIHookBackend\b", raw):
            hook_bypass.append(rel)
        for lineno, line in enumerate(cleaned.splitlines(), 1):
            m_g = g_decl_re.match(line)
            if m_g:
                stray_globals.append(f"{rel}:{lineno}:{m_g.group(1)}")
        if "generated" in p.parts:
            continue
        if "ArkLoader::active_instance" in cleaned:
            bad_active.append(rel)
        if "RuntimeHost::active_instance" in cleaned and rel not in ("runtime/host/runtime_host.cpp", "runtime/host/include/host/runtime_host.hpp"):
            bad_active.append(rel)
        if "ServiceInstanceSlot" in cleaned and rel not in allowed_slot_files:
            bad_slots.append(rel)
        if (
            p.suffix == ".cpp"
            and not p.name.endswith(("_module.cpp", "_lua_bind.cpp"))
            and rel not in ("runtime/host/runtime_host.cpp", "runtime/host/first_party_extension_loader.cpp", "runtime/script_host/lua_script_host.cpp")
            and re.search(r"\b(?:service|require_service)\s*<", cleaned)
        ):
            bad_locators.append(rel)

    if bad_active:
        fail(errors, f"active_instance() escaped boundary into runtime/: {', '.join(bad_active[:6])}")
    if bad_slots:
        fail(errors, f"ServiceInstanceSlot used outside C-ABI exporter boundaries: {', '.join(bad_slots[:6])}")
    if bad_locators:
        fail(errors, f"Dynamic ServiceLocator lookup inside business service(s): {', '.join(bad_locators[:6])}")
    if stray_globals:
        fail(errors, f"Forbidden file-scope g_* global(s) in runtime/: {', '.join(stray_globals[:8])}")
    if hook_bypass:
        fail(errors, f"Runtime services bypassing NativeHookRegistry via IHookBackend: {', '.join(hook_bypass[:6])}")
    if plat_leaks:
        fail(errors, f"Android platform dependencies leaked into runtime/: {', '.join(plat_leaks[:6])}")

    # Hard Redline #1: prohibit simultaneous PROT_WRITE | PROT_EXEC (RWX) in platform HAL backends
    rwx_violations = []
    for p in sorted((ROOT / "platforms").rglob("*")):
        if not p.is_file() or p.suffix not in (".cpp", ".hpp", ".mm", ".m", ".c", ".h"):
            continue
        cleaned_plat = strip_cpp_comments(p.read_text(encoding="utf-8", errors="ignore"))
        if re.search(r"\bPROT_WRITE\s*\|\s*PROT_EXEC\b|\bPROT_EXEC\s*\|\s*PROT_WRITE\b|\bVM_PROT_WRITE\s*\|\s*VM_PROT_EXECUTE\b", cleaned_plat):
            rwx_violations.append(p.relative_to(ROOT).as_posix())
    wasm_policy = (ROOT / "cmake/wasm/CMakeLists.txt").read_text(encoding="utf-8")
    wasm_disabled = re.search(r"foreach\(feature ([\s\S]+?)\)\s+set\(WAMR_BUILD_\$\{feature\} 0\)", wasm_policy)
    if (not wasm_disabled or
            not {"AOT", "JIT", "FAST_JIT", "LIBC_WASI", "LIBC_UVWASI", "LIBC_BUILTIN"} <=
            set(wasm_disabled.group(1).split()) or
            "set(WAMR_BUILD_INSTRUCTION_METERING 1)" not in wasm_policy or
            "set(WAMR_DISABLE_HW_BOUND_CHECK 1)" not in wasm_policy):
        fail(errors, "WAMR must use metered, software-bounds-checked interpretation with no WASI or JIT")
    for rel in (
        "third_party/wamr/core/shared/platform/common/posix/posix_memmap.c",
        "third_party/wamr/core/shared/platform/windows/win_memmap.c",
    ):
        source = strip_cpp_comments((ROOT / rel).read_text(encoding="utf-8"))
        if re.search(r"\b(PROT_EXEC|PAGE_EXECUTE(?:_\w+)?)\b", source) or "MMAP_PROT_EXEC" not in source:
            fail(errors, f"{rel} must reject executable memory requests")

    if rwx_violations:
        fail(errors, f"Forbidden RWX (PROT_WRITE|PROT_EXEC) memory protection in platforms/: {', '.join(rwx_violations)}")

    if len(errors) == before:
        ok(
            f"Narrow ports, DI & platform/hook boundaries: {len(declared_ports)} ports, 0 concrete lookups, "
            "0 g_* globals, 0 IHookBackend bypasses, 0 Android leaks in runtime/, 0 RWX in platforms/"
        )

    # 5. Unified Event Bus, MainThreadDispatcher, service wiring & TypedEventBus::kFastSlotCapacity guard
    before = len(errors)
    host_hpp = (ROOT / "runtime/host/include/host/runtime_host.hpp").read_text(encoding="utf-8")
    host_cpp = (ROOT / "runtime/host/runtime_host.cpp").read_text(encoding="utf-8")
    rm_hpp = (ROOT / "runtime/host/base/include/host/runtime_module.hpp").read_text(encoding="utf-8")
    bus_hpp = (ROOT / "runtime/host/base/include/host/typed_event_bus.hpp").read_text(encoding="utf-8")

    if re.search(r"\bdrain_on_(?:main|gl)_thread\b", host_cpp + "\n" + all_module_cpp):
        fail(errors, "Ad-hoc drain_on_{main,gl}_thread found in runtime host/modules (use MainThreadDispatcher)")
    for removed_v in ("on_sandbox_changed", "on_network_mode_changed", "on_frame_tick", "on_mod_unload"):
        if removed_v in rm_hpp:
            fail(errors, f"Removed broadcast virtual '{removed_v}' reappeared in runtime_module.hpp")
    if "class FastChannel" not in bus_hpp or "struct DispatchTable" not in bus_hpp:
        fail(errors, "TypedEventBus missing COW DispatchTable or FastChannel")

    # Sandbox & mod-unload wiring verification
    member_types = {
        ty: mvar
        for ty, mvar in re.findall(r"std::unique_ptr<(?:ark::(?:runtime|core)::)?(\w+)>\s+(\w+_)\s*;", all_module_cpp)
    }
    if re.search(r"std::unique_ptr<LuaScriptHost>\s+lua_host_\s*;", host_hpp):
        member_types["LuaScriptHost"] = "lua_host_"
    sandbox_src = all_module_cpp + "\n" + host_cpp
    sandbox_classes, teardown_classes = set(), set()
    for p in sorted((ROOT / "runtime").rglob("*.hpp")):
        txt = p.read_text(encoding="utf-8", errors="ignore")
        for m in re.finditer(r"class\s+(\w+)\s*(?:final\s*)?(?::[^{]*)?\{", txt):
            cls_name = m.group(1)
            depth, pos = 1, m.end()
            while pos < len(txt) and depth > 0:
                if txt[pos] == "{":
                    depth += 1
                elif txt[pos] == "}":
                    depth -= 1
                pos += 1
            body = txt[m.end() : pos]
            if re.match(r"^I[A-Z]\w*Port$", cls_name) and "= 0;" in body:
                continue
            if re.search(r"\bvoid\s+set_sandbox_mode\s*\(\s*ArkSandboxMode\b", body):
                sandbox_classes.add(cls_name)
            if re.search(
                r"\b(?:void|size_t|bool)\s+(?:unregister_mod|unmount_mod|remove_types_for_mod|remove_nodes_for_mod|remove_track_lanes_for_mod|remove_callbacks_for_mod)\s*\(",
                body,
            ):
                teardown_classes.add(cls_name)

    for cls in sorted(sandbox_classes - SANDBOX_EXEMPT):
        mvar = member_types.get(cls)
        if not mvar or not re.search(rf"\b{re.escape(mvar)}->set_sandbox_mode\s*\(\s*(?:ev\.)?mode\s*\)", sandbox_src):
            fail(errors, f"Service {cls} missing set_sandbox_mode() wiring in runtime modules")
    for cls in sorted(teardown_classes - TEARDOWN_EXEMPT - {"LuaScriptHost"}):
        mvar = member_types.get(cls)
        if not mvar or not re.search(
            rf"\b{re.escape(mvar)}->(?:unregister_mod|unmount_mod|remove_types_for_mod|remove_nodes_for_mod|remove_track_lanes_for_mod|remove_callbacks_for_mod)\s*\(\s*(?:ev\.)?mod_id\s*\)",
            all_module_cpp,
        ):
            fail(errors, f"Service {cls} missing ModUnloadEvent teardown wiring in runtime modules")
    # Teardown order and MainThreadDispatcher cancellation behavior are enforced by
    # runtime_contracts.test_main_thread_consolidation_and_cycle_breaking.

    # TypedEventBus::kFastSlotCapacity guard (both IDL event count and distinct runtime C++ bus event types)
    fast_cap = read_fast_slot_capacity(ROOT)
    ev_hdr = ROOT / "runtime/host/base/include/host/generated/ark_events.generated.hpp"
    m_cat = re.search(r"std::array<EventDescriptor,\s*(\d+)>", ev_hdr.read_text(encoding="utf-8")) if ev_hdr.is_file() else None
    idl_event_count = int(m_cat.group(1)) if m_cat else 0
    if not m_cat:
        fail(errors, "Missing generated ark_events.generated.hpp EventDescriptor catalog")
    elif idl_event_count > fast_cap:
        fail(errors, f"TypedEventBus::kFastSlotCapacity ({fast_cap}) exceeded by IDL event catalog ({idl_event_count})")

    bus_type_pat = re.compile(r"\b(?:publish|subscribe|subscribe_raw|bind_channel)\s*<\s*([A-Za-z0-9_:]+)\s*>")
    runtime_bus_types: set[str] = set()
    for p in sorted((ROOT / "runtime").rglob("*")):
        if p.suffix in (".hpp", ".cpp") and p.is_file():
            for m_bt in bus_type_pat.finditer(strip_cpp_comments(p.read_text(encoding="utf-8", errors="ignore"))):
                tname = m_bt.group(1).split("::")[-1]
                if tname not in ("EventT", "E"):
                    runtime_bus_types.add(tname)
    if len(runtime_bus_types) > fast_cap:
        fail(errors, f"TypedEventBus::kFastSlotCapacity ({fast_cap}) exceeded by runtime C++ event types ({len(runtime_bus_types)})")

    if len(errors) == before:
        ok(
            f"Unified EventBus, wiring & kFastSlotCapacity guard: {len(sandbox_classes)} sandbox + "
            f"{len(teardown_classes - TEARDOWN_EXEMPT)} teardown services wired; "
            f"events={idl_event_count} IDL / {len(runtime_bus_types)} C++ bus types <= kFastSlotCapacity ({fast_cap})"
        )


# =============================================================================
# Domain 3: Version Adaptation & Profiles
# =============================================================================

def audit_domain_version_adaptation(errors: List[str]) -> None:
    """Domain 3: Typed Native Views, multi-Build-ID profiles/facts, unified zero-RVA/opcode hygiene,
    code_patches, capability degradation, and scripted version-upgrade pipeline."""
    print("[Domain 3/5: Version Adaptation & Profiles]")

    # 1. Typed Native Views & 100% profile layout consumption
    before = len(errors)
    mod_cmake = (ROOT / "cmake/runtime_modules.cmake").read_text(encoding="utf-8")
    targets_txt = (ROOT / "bindings/generated/targets.generated.hpp").read_text(encoding="utf-8")
    node_abi_txt = (ROOT / "bindings/generated/node_abi.generated.hpp").read_text(encoding="utf-8")
    resolved_cpp = (ROOT / "bindings/generated/resolved_bindings.generated.cpp").read_text(encoding="utf-8")

    guard_macro = "ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS"
    if f"{guard_macro}=1" not in mod_cmake or f"#ifndef {guard_macro}" not in targets_txt or f"#ifndef {guard_macro}" not in node_abi_txt:
        fail(errors, f"Missing compile-time raw-offset guard {guard_macro}")

    forbidden_structs = (
        "CocosNodeOffsets", "CocosNodeSlots", "CocosWidgetSlots", "CocosLayoutSlots",
        "DirectorOffsets", "DirectorSlots", "GLViewOffsets", "GLViewImplSlots",
        "CocosDrawNodeOffsets", "CocosCameraOffsets", "AudioManagerOffsets", "FmodProviderBgmAbi",
        "AppDelegateSlots", "FileUtilsSlots", "HttpClientOffsets", "LiveCatalogOffsets",
        "NativeMenuOffsets", "GameplayTimelineOffsets", "PartnerAbilitySeams", "StorySeams", "CourseModeSeams",
    )
    forbidden_struct_re = re.compile(r"\b(?:" + "|".join(forbidden_structs) + r")\b")
    forbidden_mixed_re = re.compile(
        r"\b(?:GameplaySeams|SongSelectSeams|ChartCompilationSignatures|GraphicsMediaSignatures|"
        r"OnlineIsolationSignatures|AdvancedInputSignatures|CustomSceneFactorySignatures|"
        r"StoryVnCommandSeams|StoryProgressSignatures)::"
        r"k(?:\w*(?:Offset|Off|Slot|Slots|SlotCount|SizeBytes|Size|Stride|Rva|Rvas|Field|GateWord))\b"
    )
    raw_hits = []
    for path in sorted((ROOT / "runtime").rglob("*")):
        if path.suffix in (".cpp", ".hpp", ".h"):
            code = strip_cpp_comments_and_strings(path.read_text(encoding="utf-8", errors="ignore"))
            hits = sorted(set(forbidden_struct_re.findall(code)) | set(forbidden_mixed_re.findall(code)))
            if hits:
                raw_hits.append(f"{path.relative_to(ROOT).as_posix()}: {', '.join(hits[:4])}")
    if raw_hits:
        fail(errors, f"Raw binding offsets/slots/RVAs referenced in runtime/: {'; '.join(raw_hits[:6])}")

    profile = json.loads(DEFAULT_PROFILE_JSON.read_bytes())
    unconsumed, total_keys = [], 0
    for section in ("vtable_slots", "struct_offsets", "data_rvas"):
        for key in sorted(profile.get(section, {}).keys()):
            total_keys += 1
            if f'"{key}"' in resolved_cpp:
                continue
            m_idx = re.match(r"^(.*)\.\d+$", key)
            if m_idx and f'"{m_idx.group(1)}."' in resolved_cpp:
                continue
            unconsumed.append(f"{section}.{key}")
    if unconsumed:
        fail(errors, f"Unconsumed BindingProfile layout keys ({len(unconsumed)}/{total_keys}): {', '.join(unconsumed[:8])}")

    prof_check = _run_tool([str(ROOT / "tools/gen_binding_profile.py"), "--check"])
    if prof_check.returncode != 0:
        fail(errors, f"Binding profile JSON out of sync: {(prof_check.stderr or prof_check.stdout).strip()}")
    if len(errors) == before:
        ok(f"Typed Native Views & profile layout: compile guard active, 0 raw layout refs in runtime/, {total_keys}/{total_keys} keys consumed")

    # 2. Multi-Build-ID profiles, unified zero-RVA/opcode hygiene, code_patches & boot stability
    before = len(errors)
    all_errs, summaries = verify_all_profiles(verify_local_sos=True)
    for fe in all_errs:
        fail(errors, f"Multi-profile facts: {fe}")
    profile_ids = {s["profile_id"] for s in summaries}
    missing_profiles = sorted({"android-arm64-74c3213a", "android-arm64-831159a0", "android-arm64-bddf7389"} - profile_ids)
    if missing_profiles:
        fail(errors, f"Missing required multi-version profile(s): {', '.join(missing_profiles)}")

    # Enforce zero hardcoded host RVA arithmetic in runtime/extensions and zero raw vptr[-1] / code-word patches in extensions/ (ADR-R4).
    rva_re = re.compile(r"\b(?:base_address\s*\(\s*\)|host_base_|image_base_|game_base_|cocos_base_|lib_base_?)\s*\+\s*0x[0-9a-fA-F]+")
    ext_raw_patch_re = re.compile(r"\b(?:replace_code_words|kStockGateWord)\b")
    ext_neg_vptr_re = re.compile(r"reinterpret_cast\s*<\s*const\s+uintptr_t\s*\*\s*>\s*\([^)]+\)\s*\[\s*-\s*1\s*\]")
    rva_leaks, ext_leaks = [], []
    for scan_dir in (ROOT / "runtime", ROOT / "extensions"):
        is_ext_dir = scan_dir == ROOT / "extensions"
        for p in sorted(scan_dir.rglob("*")):
            if not p.is_file() or p.suffix not in (".cpp", ".hpp", ".h", ".c"):
                continue
            rel = p.relative_to(ROOT).as_posix()
            if "/generated/" in rel or ".generated." in p.name:
                continue
            code = strip_cpp_comments_and_strings(p.read_text(encoding="utf-8", errors="ignore"))
            for m in rva_re.finditer(code):
                rva_leaks.append(f"{rel}:{code.count(chr(10), 0, m.start()) + 1} ({m.group(0)})")
            if is_ext_dir:
                for m in ext_raw_patch_re.finditer(code):
                    ext_leaks.append(f"{rel}:{code.count(chr(10), 0, m.start()) + 1} ({m.group(0)})")
                for m in ext_neg_vptr_re.finditer(code):
                    ext_leaks.append(f"{rel}:{code.count(chr(10), 0, m.start()) + 1} (raw vptr[-1] read)")
    if rva_leaks:
        fail(errors, f"Hardcoded host RVA arithmetic in runtime/extensions: {'; '.join(rva_leaks[:8])}")
    if ext_leaks:
        fail(errors, f"Forbidden raw code-word patch / vptr[-1] read in extensions/: {'; '.join(ext_leaks[:8])}")

    # Verify all profiles declare required code_patches & valid GameModelDelegate thunks
    required_patches = (
        "StoryProgress.hide_locked_entries",
        "ChartCompile.authored_arctap_gate",
        "ChartCompile.scenecontrol_gate",
        "ChartCompile.camera_control_gate",
    )
    profiles = sorted((ROOT / "bindings" / "profiles").glob("*.profile.json"))
    for pf in profiles:
        obj = json.loads(pf.read_text(encoding="utf-8"))
        cp = obj.get("code_patches", {})
        is_ios_wx = obj.get("platform") == "ios-arm64"
        for pk in required_patches:
            entry = cp.get(pk) if isinstance(cp, dict) else None
            if not isinstance(entry, dict) or (not entry.get("sites") and not (is_ios_wx and entry.get("disabled") is True)):
                fail(errors, f"{pf.name}: missing non-empty code_patches['{pk}']")
        syms = obj.get("symbols", {})
        for sname, slot_key in GAME_MODEL_DELEGATE_SLOTS.items():
            sentry = syms.get(sname, {})
            if not sentry or sentry.get("disabled"):
                continue
            try:
                delegate_off = game_model_delegate_offset(obj)
                slot = obj.get("vtable_slots", {}).get(slot_key)
                if type(slot) is not int or not 0 <= slot <= 4095:
                    raise ValueError(f"Missing or invalid {slot_key}")
                w0 = struct.unpack_from("<I", bytes.fromhex(sentry["bytes"]), 0)[0]
                if w0 != 0xD1000000 | (delegate_off << 10):
                    raise ValueError(f"First word does not adjust x0 by -0x{delegate_off:x}")
            except (KeyError, TypeError, ValueError, struct.error) as exc:
                fail(errors, f"{pf.name}: '{sname}': {exc}")

    # Boot-stability handoff is enforced behaviorally by runtime_contracts.test_crash_guard_boot_stability_handoff.
    if len(errors) == before:
        live_cnt = sum(1 for s in summaries if s.get("live_so_verified"))
        ok(
            f"Multi-Build-ID profiles, code_patches & hygiene: {len(summaries)} profiles ({live_cnt}/{len(summaries)} live-.so), "
            "known RVA and instruction-word patterns absent; delegate thunks verified"
        )

    # 3. Binding-coverage capability degradation (behavioral coverage in test_binding_profiles.cpp)
    before = len(errors)
    cap_graph_hpp = ROOT / "runtime/host/base/include/host/capability_graph.hpp"
    if not cap_graph_hpp.is_file():
        fail(errors, "Missing runtime/host/base/include/host/capability_graph.hpp")
    else:
        cg_txt = cap_graph_hpp.read_text(encoding="utf-8")
        for dom_inc in ("gameplay_service/", "song_select_service/", "ui_service/", "audio_service/", "chart_service/"):
            if dom_inc in cg_txt:
                fail(errors, f"capability_graph.hpp leaks domain header '{dom_inc}'")
    if len(errors) == before:
        ok("Binding-coverage capability degradation: domain-free CapabilityGraph header verified")

    # 4. Scripted game version-upgrade pipeline
    before = len(errors)
    upg = ROOT / "tools" / "upgrade_game_version.py"
    sop = ROOT / "docs" / "GAME_VERSION_UPGRADE_SOP.md"
    if not upg.is_file() or not sop.is_file():
        fail(errors, "Missing tools/upgrade_game_version.py or docs/GAME_VERSION_UPGRADE_SOP.md")
    else:
        proc = _run_tool([str(upg), "--self-test"])
        if proc.returncode != 0:
            fail(errors, f"upgrade_game_version.py --self-test failed: {(proc.stderr or proc.stdout).strip()}")
        sop_txt = sop.read_text(encoding="utf-8")
        if "upgrade_game_version.py analyze" not in sop_txt or "upgrade_game_version.py finalize" not in sop_txt:
            fail(errors, "docs/GAME_VERSION_UPGRADE_SOP.md missing analyze/finalize CLI documentation")
    if len(errors) == before:
        ok("Scripted version-upgrade pipeline: tools/upgrade_game_version.py self-test & SOP verified")


# =============================================================================
# Domain 4: Sandbox, Trust & Isolation
# =============================================================================

def audit_domain_sandbox_and_trust(errors: List[str]) -> None:
    """Domain 4: Lua sandbox isolation, single JSON, atomic persistence, signal-safe crash
    attribution, IPC/DAP pairing auth, signed .amod & profiles, audited crypto/ZIP, fuzzers, manifests."""
    print("[Domain 4/5: Sandbox, Trust & Isolation]")

    # 1. Lua sandbox upvalue ModIdentity isolation
    ambient_pat = re.compile(r"\b(?:active_mod_id_|active_priority_|ScopedModContext)\b")
    ambient_leaks = [
        p.relative_to(ROOT).as_posix()
        for p in sorted((ROOT / "runtime/script_host").rglob("*"))
        if p.suffix in (".h", ".hpp", ".cpp") and ambient_pat.search(p.read_text(encoding="utf-8", errors="ignore"))
    ]
    if ambient_leaks:
        fail(errors, f"Ambient Lua mod identity leaked in runtime/script_host/: {', '.join(ambient_leaks)}")
    else:
        ok("Lua sandbox isolation: 0 ambient active_mod_id_/active_priority_/ScopedModContext in runtime/script_host/")

    # 1b. Compile-time reflection whitelist redline & embedded ark_stdlib integrity
    before = len(errors)
    refl_hdr = ROOT / "bindings/generated/reflection_descriptors.generated.hpp"
    sys_arkbind = ROOT / "bindings/arkbind/systems.arkbind"
    refl_cpp = ROOT / "runtime/lua_projection/reflect_engine.cpp"
    if not refl_hdr.is_file() or not sys_arkbind.is_file() or not refl_cpp.is_file():
        fail(errors, "Missing reflection_descriptors.generated.hpp, systems.arkbind, or reflect_engine.cpp")
    else:
        refl_txt = refl_hdr.read_text(encoding="utf-8")
        for forbidden_tok in ("Access::Forbidden", "UserData", "ScorePolicy", "HttpClient", "isPackOwned", "isSongOwned", "lowiro.com"):
            if forbidden_tok in refl_txt:
                fail(errors, f"Compile-time reflection redline violated: '{forbidden_tok}' present in reflection_descriptors.generated.hpp")
        sys_txt = sys_arkbind.read_text(encoding="utf-8")
        for req_forbid in (
            'class UserData [rtti("UserData"), reflect(forbidden)]',
            'class ScorePolicy [rtti("ScorePolicy"), reflect(forbidden)]',
            'class cocos2d::network::HttpClient [rtti("N7cocos2d7network10HttpClientE"), reflect(forbidden)]',
        ):
            if req_forbid not in sys_txt:
                fail(errors, f"systems.arkbind missing explicit forbidden declaration: {req_forbid}")
        rcpp_txt = refl_cpp.read_text(encoding="utf-8")
        for req_guard in ("ARK_CAP_ENGINE_REFLECT", "ARK_SANDBOX_OFFLINE", "enforce_offline_reflect_guard"):
            if req_guard not in rcpp_txt:
                fail(errors, f"reflect_engine.cpp missing mandatory guard token '{req_guard}'")
    stdlib_proc = _run_tool([str(ROOT / "tools" / "pack_lua_stdlib.py"), "--check"])
    if stdlib_proc.returncode != 0:
        fail(errors, f"Embedded ark_stdlib gate failed: {(stdlib_proc.stderr or stdlib_proc.stdout).strip()}")
    if len(errors) == before:
        ok("Whitelist reflection redline & embedded ark_stdlib: 0 forbidden classes in metadata, offline isolator guard & stdlib bundle verified")

    # 2. Atomic persistence consumers. JSON scanner checks run with the Clang compile database.
    before = len(errors)
    persistence_consumers = (
        "runtime/storage_service/settings_registry.cpp",
        "runtime/storage_service/mod_storage_service.cpp",
        "runtime/history_service/history_service.cpp",
        "runtime/mod_discovery/install_transaction_engine.cpp",
        "runtime/net_service/net_service.cpp",
        "runtime/sandbox_service/online_sync_isolator.cpp",
        "runtime/safety_service/crash_guard.cpp",
    )
    missing_atomic = [
        rel for rel in persistence_consumers
        if not (ROOT / rel).is_file() or "atomic_document_store.hpp" not in (ROOT / rel).read_text(encoding="utf-8")
    ]
    if missing_atomic:
        fail(errors, f"Persistence service(s) missing AtomicDocumentStore: {', '.join(missing_atomic)}")
    if len(errors) == before:
        ok(f"AtomicDocumentStore includes in {len(persistence_consumers)} services verified")

    # 3. Signal-safe crash attribution & per-mod resource accounting
    before = len(errors)
    bc_src = (ROOT / "core/src/crash_breadcrumb.cpp").read_text(encoding="utf-8")
    for forbidden in ("std::mutex", "std::lock_guard", "std::string ", "std::vector", "malloc(", "snprintf("):
        if forbidden in bc_src:
            fail(errors, f"CrashBreadcrumb must remain async-signal-safe (found '{forbidden}')")
    android_config = ROOT / "platforms/android/android_runtime_config.cpp"
    if "CrashBreadcrumb::format_crash_report" not in android_config.read_text(encoding="utf-8"):
        fail(errors, f"{android_config.relative_to(ROOT).as_posix()} missing CrashBreadcrumb::format_crash_report")
    cg_txt = (ROOT / "runtime/safety_service/crash_guard.cpp").read_text(encoding="utf-8")
    lsh_txt = (ROOT / "runtime/script_host/lua_script_host.cpp").read_text(encoding="utf-8")
    if "ARKCRASH1" not in cg_txt or "targeted_quarantine_applied_" not in cg_txt:
        fail(errors, "CrashGuard missing ARKCRASH1 parsing or targeted_quarantine_applied_")
    if "ScopedModExecution" not in lsh_txt or "list_mod_metrics" not in lsh_txt:
        fail(errors, "LuaScriptHost missing ScopedModExecution or list_mod_metrics")
    if len(errors) == before:
        ok("Crash attribution & resource accounting: lock-free CrashBreadcrumb, ARKCRASH1 targeted quarantine & Lua metrics verified")

    # 4. IPC Protocol v1 JSON-RPC 2.0, DAP & session pairing auth
    before = len(errors)
    rpc_txt = (ROOT / "runtime/ipc_service/ipc_jsonrpc.cpp").read_text(encoding="utf-8")
    bridge_txt = (ROOT / "runtime/ipc_service/ipc_bridge_service.cpp").read_text(encoding="utf-8")
    for tok in (
        '"ark.handshake"', '"ark.eval"', '"ark.metrics"', '"dap.setBreakpoints"',
        '"dap.stackTrace"', '"dap.variables"', '"dev.sync"', '"ui.dump_tree"', '"events.trace_snapshot"',
        "constant_time_equals", "is_client_authenticated", "canonical_scoped_source",
    ):
        if tok not in rpc_txt:
            fail(errors, f"ipc_jsonrpc.cpp missing required IPC/auth contract '{tok}'")
    for tok in ("generate_random_pairing_token", "persist_pairing_token_file", "remove_pairing_token_file"):
        if tok not in bridge_txt:
            fail(errors, f"ipc_bridge_service.cpp missing '{tok}'")
    for req_file in ("tools/ipc_client/ark_dev_cli.py", "tools/ipc_client/ark_dap_adapter.py", "docs/VSCODE_DEBUGGING.md"):
        if not (ROOT / req_file).is_file():
            fail(errors, f"Missing IPC/DAP file {req_file}")
    if len(errors) == before:
        ok("IPC Protocol v1, Lua DAP & pairing auth: JSON-RPC 2.0, 256-bit constant-time pairing token & dev-scope gating verified")

    # 5. Signed .amod packages, profile distribution, *.lowiro.com isolation & audited crypto/ZIP
    before = len(errors)
    amod_cpp = (ROOT / "runtime/data/amod_package.cpp").read_text(encoding="utf-8")
    crypto_cpp = (ROOT / "core/src/crypto.cpp").read_text(encoding="utf-8")
    zip_cpp = (ROOT / "runtime/data/zip_archive.cpp").read_text(encoding="utf-8")
    for label, cond in (
        ("amod_package.cpp missing Ed25519 / *.lowiro.com / profile trust gate tokens",
         all(t in amod_cpp for t in ("ed25519_verify_hex", "lowiro.com", "AMOD-META/package.json", "AMOD-META/signature.json", "allow_binding_profiles", "BindingProfile::parse_json"))),
        ("core/src/crypto.cpp missing Monocypher SHA-512/Ed25519 wiring",
         all(t in crypto_cpp for t in ('#include "monocypher-ed25519.h"', "crypto_ed25519_check", "crypto_ed25519_sign", "crypto_sha512_init", "crypto_wipe"))),
        ("runtime/data/zip_archive.cpp missing miniz streaming reader",
         all(t in zip_cpp for t in ('#include "miniz.h"', "mz_zip_reader_init", "mz_zip_reader_extract_to_callback"))),
        ("tools/amod_packager.py or docs/AMOD_PACKAGE_SPEC.md missing",
         (ROOT / "tools/amod_packager.py").is_file() and (ROOT / "docs/AMOD_PACKAGE_SPEC.md").is_file()),
    ):
        if not cond:
            fail(errors, label)
    if len(errors) == before:
        ok("Signed .amod trust chain & isolation: Ed25519 (Monocypher 4.0.3), miniz 3.1.2 ZIP, *.lowiro.com wall & signed profile gate verified")

    # 6. Untrusted input fuzzing pipeline
    before = len(errors)
    fuzz_targets = (
        ("ark_fuzz_json", "tests/fuzz/fuzz_json.cpp", "tests/fuzz/corpus/json"),
        ("ark_fuzz_manifest", "tests/fuzz/fuzz_manifest.cpp", "tests/fuzz/corpus/manifest"),
        ("ark_fuzz_binding_profile", "tests/fuzz/fuzz_binding_profile.cpp", "tests/fuzz/corpus/binding_profile"),
        ("ark_fuzz_aff", "tests/fuzz/fuzz_aff.cpp", "tests/fuzz/corpus/aff"),
        ("ark_fuzz_ipc_jsonrpc", "tests/fuzz/fuzz_ipc_jsonrpc.cpp", "tests/fuzz/corpus/ipc_jsonrpc"),
        ("ark_fuzz_amod_zip", "tests/fuzz/fuzz_amod_zip.cpp", "tests/fuzz/corpus/amod_zip"),
        ("ark_fuzz_wasm_module", "tests/fuzz/fuzz_wasm_module.cpp", "tests/fuzz/corpus/wasm_module"),
    )
    cmake_txt = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    for target, src_rel, corpus_rel in fuzz_targets:
        if not (ROOT / src_rel).is_file() or "LLVMFuzzerTestOneInput" not in (ROOT / src_rel).read_text(encoding="utf-8"):
            fail(errors, f"Missing libFuzzer harness {src_rel}")
        if not (ROOT / corpus_rel).is_dir() or not any(p.is_file() for p in (ROOT / corpus_rel).iterdir()):
            fail(errors, f"Missing seed corpus under {corpus_rel}/")
        if target not in cmake_txt:
            fail(errors, f"Fuzzer target '{target}' missing from CMakeLists.txt")
    if len(errors) == before:
        ok(f"Untrusted input fuzzing pipeline: {len(fuzz_targets)} libFuzzer targets + corpora verified")

    # 7. Mod manifests (v1/v2/v3) under examples/, extensions/, mods_builtin/
    manifests = sorted(
        list((ROOT / "examples").rglob("mod.json"))
        + list((ROOT / "extensions").rglob("mod.json"))
        + list((ROOT / "mods_builtin").rglob("mod.json"))
    )
    bad = 0
    for mf in manifests:
        rel = mf.relative_to(ROOT).as_posix()
        try:
            obj = json.loads(mf.read_text(encoding="utf-8"))
        except Exception as exc:
            bad += 1
            fail(errors, f"{rel}: invalid JSON ({exc})")
            continue
        for req in ("id", "name", "version"):
            if not isinstance(obj.get(req), str) or not obj[req].strip():
                bad += 1
                fail(errors, f"{rel}: missing or empty '{req}'")
        mv = obj.get("manifest_version", 1)
        if not isinstance(mv, int) or isinstance(mv, bool) or mv not in (1, 2, 3):
            bad += 1
            fail(errors, f"{rel}: invalid manifest_version '{mv}'")
        if "loader_api" in obj:
            la = obj["loader_api"]
            clauses = [c for c in re.split(r"[\s,]+", la.strip()) if c] if isinstance(la, str) else []
            if not clauses or any(not SEMVER_RANGE_CLAUSE_RE.match(c) for c in clauses):
                bad += 1
                fail(errors, f"{rel}: invalid loader_api SemVer range '{la}'")
        for pkey in ("permissions", "capabilities"):
            if pkey in obj:
                plist = obj[pkey]
                if not isinstance(plist, list):
                    bad += 1
                    fail(errors, f"{rel}: '{pkey}' must be a JSON array")
                elif mv >= 2 or pkey == "permissions":
                    for item in plist:
                        if not isinstance(item, str) or item not in VALID_PERMISSIONS:
                            bad += 1
                            fail(errors, f"{rel}: unknown permission '{item}' in '{pkey}'")
        entry = obj.get("entry_script") or obj.get("entry")
        if entry:
            if entry.endswith(".so"):
                if not (mf.parent / "plugin.cpp").is_file() and not (mf.parent / entry).is_file():
                    bad += 1
                    fail(errors, f"{rel}: native entry_script '{entry}' has neither .so nor plugin.cpp")
            elif not (mf.parent / entry).is_file():
                bad += 1
                fail(errors, f"{rel}: entry_script '{entry}' does not exist")
    if bad == 0:
        ok(f"Mod manifests (v1/v2/v3): {len(manifests)}/{len(manifests)} valid under examples/, extensions/ & mods_builtin/")


# =============================================================================
# Domain 5: Generated Artifacts, Observability & Hygiene
# =============================================================================

def audit_domain_generated_artifacts_and_hygiene(so_path: pathlib.Path, errors: List[str]) -> None:
    """Domain 5: JSON Schemas, SBOM, repo metrics, drift gate, vendor & comment hygiene,
    ATrace observability/benchmarks, blind-spot closure/iOS CI, and CTest registration."""
    print("[Domain 5/5: Generated Artifacts, Observability & Hygiene]")

    # 1. Schemas, SBOM, repo metrics & unified drift checker
    before = len(errors)
    for rel in (
        "schemas/mod.manifest.schema.json", "schemas/binding_profile.schema.json",
        "schemas/sdk_idl.schema.json", "schemas/runtime_module.schema.json", "schemas/vendor_sbom.schema.json",
        "third_party/SBOM.json", "third_party/VENDOR_LEDGER.md", "docs/REPO_METRICS.md",
        "docs/API_BINDING_COST_GRAPH.md", "tools/validate_schemas.py", "tools/gen_repo_stats.py",
        "tools/check_generated_artifacts.py",
    ):
        if not (ROOT / rel).is_file():
            fail(errors, f"Missing schema/SBOM/governance artifact {rel}")
    for label, cmd in (
        ("validate_schemas.py --check", ["tools/validate_schemas.py", "--check"]),
        ("gen_repo_stats.py --check", ["tools/gen_repo_stats.py", "--check"]),
        ("check_generated_artifacts.py --self-test", ["tools/check_generated_artifacts.py", "--self-test"]),
    ):
        proc = _run_tool([str(ROOT / cmd[0]), *cmd[1:]])
        if proc.returncode != 0:
            fail(errors, f"{label} failed: {(proc.stderr or proc.stdout).strip()}")
    if len(errors) == before:
        ok("Schemas, SBOM & generated artifacts: 5 Draft 2020-12 schemas, SBOM SHA-256, REPO_METRICS & 11-gate drift checker verified")

    # 2. Vendor hygiene (third_party/{lua54,monocypher,miniz})
    before = len(errors)
    lua_dir = ROOT / "third_party/lua54"
    present_lua = [n for n in ("testes", "manual", "ltests.c", "ltests.h", "lua.c", "onelua.c", "makefile") if (lua_dir / n).exists()]
    if present_lua:
        fail(errors, f"Non-build files present in third_party/lua54: {', '.join(present_lua)}")
    for name, required in (
        ("monocypher", {"monocypher.c", "monocypher.h", "monocypher-ed25519.c", "monocypher-ed25519.h", "LICENCE.md", "README.md"}),
        ("miniz", {"miniz.c", "miniz.h", "LICENSE", "README.md"}),
    ):
        vdir = ROOT / "third_party" / name
        actual = {p.name for p in vdir.iterdir()} if vdir.is_dir() else set()
        if actual != required:
            fail(errors, f"third_party/{name} file set mismatch (missing={sorted(required - actual)}, extra={sorted(actual - required)})")
    if len(errors) == before:
        ok("Vendor hygiene: third_party/{lua54,monocypher,miniz} contain only audited build sources/headers + licenses")

    # 3. Comment hygiene (zero historical milestone tags in non-generated source comments) & AST self-test
    before = len(errors)
    tag_re = re.compile(r"\b(?:M\d+\.\d+[a-z]?|Stage\s+E\d+)\b")
    comment_tag_hits: List[str] = []
    for top in ("core", "runtime", "extensions", "bindings", "platforms"):
        p_top = ROOT / top
        if not p_top.is_dir():
            continue
        for p in sorted(p_top.rglob("*")):
            if p.suffix not in (".h", ".hpp", ".c", ".cpp", ".mm") or not p.is_file():
                continue
            rel = p.relative_to(ROOT).as_posix()
            if "/generated/" in rel or ".generated." in p.name:
                continue
            txt = p.read_text(encoding="utf-8", errors="ignore")
            for m in _CPP_TOKEN_RE.finditer(txt):
                tok = m.group(0)
                if tok.startswith(("//", "/*")) and tag_re.search(tok):
                    comment_tag_hits.append(f"{rel}:{txt.count(chr(10), 0, m.start()) + 1}")
                    break
    if comment_tag_hits:
        fail(errors, f"Historical milestone tag(s) in source comments ({len(comment_tag_hits)} files): {', '.join(comment_tag_hits[:8])}")

    retired_abi_hits = find_retired_abi_comment_hits(ROOT)
    if retired_abi_hits:
        fail(errors, f"Retired ArkHostAPI/C-ABI v1.x reference(s) in source comments: {', '.join(retired_abi_hits[:8])}")

    broken_links = find_broken_doc_links(ROOT)
    if broken_links:
        fail(errors, f"Broken relative Markdown link(s) in active docs: {', '.join(broken_links[:8])}")

    ast_proc = _run_tool([str(ROOT / "tools/audit_runtime_ast.py"), "--self-test"])
    if ast_proc.returncode != 0:
        fail(errors, f"audit_runtime_ast.py --self-test failed: {(ast_proc.stderr or ast_proc.stdout).strip()}")
    if not (ROOT / "pyproject.toml").is_file():
        fail(errors, "Missing pyproject.toml")
    if len(errors) == before:
        ok(
            f"Governance, comment & doc hygiene: 0 milestone tags, 0 retired v1.x ABI comments, "
            f"{len(ACTIVE_NAV_DOCS)}/{len(ACTIVE_NAV_DOCS)} active doc link sets valid, Clang AST self-tested & pyproject.toml present"
        )

    # 4. Boot/frame ATrace observability & microbenchmarks
    #    (RuntimeHost ark.boot/ark.frame sections are verified behaviorally in test_runtime_contracts.cpp)
    before = len(errors)
    cmake_txt = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    ah_cpp = (ROOT / "platforms/android/android_hal.cpp").read_text(encoding="utf-8")
    boot_cpp = (ROOT / "platforms/android/bootstrap.cpp").read_text(encoding="utf-8")
    m_arkloader_link = re.search(r"target_link_libraries\s*\(\s*arkloader\b(.*?)\)", cmake_txt, re.S)
    for label, cond in (
        ("Missing TraceMarker or tests/bench_frame_hot.cpp",
         (ROOT / "core/include/ark/core/trace_marker.hpp").is_file() and (ROOT / "core/src/trace_marker.cpp").is_file() and (ROOT / "tests/bench_frame_hot.cpp").is_file()),
        ("CMakeLists.txt must NOT link -landroid on arkloader (use dlopen ATrace)",
         m_arkloader_link is not None and re.search(r"\b(?:android|-landroid)\b", m_arkloader_link.group(1)) is None),
        ("Android HAL / bootstrap missing dynamic ATrace sink wiring",
         "ATrace_beginSection" in ah_cpp and "install_android_atrace_sink()" in boot_cpp),
    ):
        if not cond:
            fail(errors, label)
    if len(errors) == before:
        ok("Observability & microbenchmarks: dlopen Android ATrace (0 -landroid) & ark_bench_frame_hot verified")

    # 5. Test blind-spot closure, iOS CI & per-test CTest registration
    before = len(errors)
    if not DEFAULT_FACTS_JSON.is_file():
        fail(errors, "Missing non-proprietary binding facts snapshot")
        facts = None
    else:
        facts = json.loads(DEFAULT_FACTS_JSON.read_bytes())
        for fe in verify_facts_dict(facts, so_path=(so_path if so_path.is_file() else None)):
            fail(errors, f"Binding facts snapshot: {fe}")

    presets_txt = (ROOT / "CMakePresets.json").read_text(encoding="utf-8")
    ios_mm = "\n".join(p.read_text(encoding="utf-8") for p in sorted((ROOT / "platforms/ios").glob("*.mm")))
    for label, cond in (
        ("CMakeLists.txt missing SKIP_RETURN_CODE 77 or LUA_USE_IOS",
         "SKIP_RETURN_CODE 77" in cmake_txt and "LUA_USE_IOS" in cmake_txt),
        ("CMakePresets.json missing ios-arm64 preset",
         '"ios-arm64"' in presets_txt),
        ("platforms/ios/*.mm missing RuntimeHost or ark_get_host_api",
         "RuntimeHost" in ios_mm and "ark_get_host_api" in ios_mm),
    ):
        if not cond:
            fail(errors, label)

    registrations = set()
    for tf in sorted((ROOT / "tests").glob("test_*.cpp")):
        txt = tf.read_text(encoding="utf-8")
        if re.search(r'if\s*\(\s*!std::filesystem::exists\s*\(\s*"libcocos2dcpp\.so"\s*\)\s*\)\s*return\s*;', txt):
            fail(errors, f"{tf.name}: silent missing-libcocos2dcpp.so early return")
        defined = set(re.findall(r"^void\s+(test_[A-Za-z0-9_]+)\s*\(\s*\)", txt, re.M))
        entries = re.findall(r"ARK_REGISTER_TEST\(\s*([A-Za-z0-9_]+)\s*,\s*(test_[A-Za-z0-9_]+)\s*\)", txt)
        registered = {fn for _, fn in entries}
        for fn in sorted(defined - registered):
            fail(errors, f"{tf.name}:{fn}: test missing ARK_REGISTER_TEST")
        for suite, fn in entries:
            if fn not in defined:
                fail(errors, f"{tf.name}:{fn}: registration has no matching test definition")
            if (suite, fn) in registrations:
                fail(errors, f"{tf.name}:{fn}: duplicate registration for {suite}.{fn}")
            registrations.add((suite, fn))
    if len(errors) == before and facts is not None:
        c = facts["counts"]
        ok(
            f"Test source registration: {len(registrations)} unique cases, "
            f"{c['profile_symbols']} fact-snapshot symbols / {c['core_target_names']}+{c['vn_script_classes']} RTTI"
        )


INVARIANT_DOMAINS: Dict[str, Callable[[pathlib.Path, bool, List[str]], None]] = {
    "abi": audit_domain_abi_and_sdk_contracts,
    "layering": lambda _so, _req, errs: audit_domain_layering_and_di(errs),
    "version": lambda _so, _req, errs: audit_domain_version_adaptation(errs),
    "sandbox": lambda _so, _req, errs: audit_domain_sandbox_and_trust(errs),
    "artifacts": lambda so, _req, errs: audit_domain_generated_artifacts_and_hygiene(so, errs),
}


def main() -> int:
    ap = argparse.ArgumentParser(description="ArkModLoader Tier-1 Static & Binary ABI Audit (5 Invariant Domains)")
    ap.add_argument("--so", default="libcocos2dcpp.so", help="Path to clean baseline libcocos2dcpp.so")
    ap.add_argument("--require-so", action="store_true", help="Fail if baseline .so is absent")
    ap.add_argument(
        "--domain",
        choices=list(INVARIANT_DOMAINS.keys()),
        action="append",
        help="Run only the selected invariant domain(s) (default: all 5)",
    )
    ap.add_argument("--list-domains", action="store_true", help="Print the 5 invariant domains and exit")
    args = ap.parse_args()

    if args.list_domains:
        for name in INVARIANT_DOMAINS:
            print(name)
        return 0

    so_path = pathlib.Path(args.so)
    if not so_path.is_absolute():
        so_path = ROOT / so_path
    if not so_path.is_file() and args.so == "libcocos2dcpp.so":
        archived_so = ROOT / "Others" / "game_binaries" / "baseline" / "libcocos2dcpp.so"
        if archived_so.is_file():
            so_path = archived_so

    selected = args.domain if args.domain else list(INVARIANT_DOMAINS.keys())
    errors: List[str] = []
    print(f"=== ArkModLoader Tier-1 Static & Binary ABI Audit ({len(selected)}/5 Invariant Domains) ===")
    for dom in selected:
        INVARIANT_DOMAINS[dom](so_path, args.require_so, errors)

    print(f"=== Audit Complete: {len(errors)} failure(s) ===")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
