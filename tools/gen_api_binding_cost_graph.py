#!/usr/bin/env python3
"""Deterministic API -> Binding Maintenance Cost Graph Generator (`docs/API_BINDING_COST_GRAPH.md`).

Correlates ArkModLoader's single-source contracts to quantify the game version-adaptation
maintenance cost of every kernel module, standalone extension, Lua namespace (682 functions),
and C-ABI table (22 headers):
  1. `bindings/profiles/*.profile.json` — full binding universe + empirical cross-version churn
  2. `bindings/generated/` and `bindings/game/views/` — symbol and typed View provenance
  3. `runtime/**/module.yaml` + `extensions/*/mod.json` — declared `required_binding_keys` & DAG
  4. `sdk/idl/*.yaml` — authoritative Lua namespaces, C-ABI tables, stability tiers
  5. `mods_builtin/` + `examples/` — empirical Lua & C-ABI usage coverage

Zero third-party dependencies (Python 3.10+ stdlib + repo helpers).

Usage:
  python tools/gen_api_binding_cost_graph.py             # Write docs/API_BINDING_COST_GRAPH.md
  python tools/gen_api_binding_cost_graph.py --check     # Drift gate (exit 1 if out of sync)
  python tools/gen_api_binding_cost_graph.py --json      # Emit structured JSON to stdout
  python tools/gen_api_binding_cost_graph.py --self-test # Run synthetic invariant self-tests
"""

from __future__ import annotations

import argparse
import json
import pathlib
import re
import sys
from collections import defaultdict
from typing import Any

TOOLS_DIR = pathlib.Path(__file__).resolve().parent
ROOT = TOOLS_DIR.parent
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import mini_yaml  # noqa: E402
from check_c_abi import collect_snapshot_from_dir  # noqa: E402
from gen_binding_profile import binding_declarations  # noqa: E402
from gen_module_topology import discover_and_validate_manifests  # noqa: E402

OUTPUT_PATH = ROOT / "docs" / "API_BINDING_COST_GRAPH.md"

# Maintenance cost weights per unique binding key (reflecting empirical version-upgrade effort):
# - code_patch: exact AArch64 opcode verification + manual fallback on instruction drift
# - struct_offset: silent-corruption risk + lowest automated recovery rate
# - data_rva: GOT/ADRP or vtable-address recovery
# - vtable_slot: mostly auto-recovered via RTTI vtables
# - symbol / rtti: mostly auto-recovered via FunctionRelocator & Itanium RTTI
COST_WEIGHTS: dict[str, int] = {
    "code_patch": 12,
    "struct_offset": 5,
    "data_rva": 4,
    "vtable_slot": 2,
    "symbol": 1,
    "rtti": 1,
}

CHURN_BONUS: dict[str, int] = {
    "code_patch": 4,
    "struct_offset": 3,
    "vtable_slot": 2,
    "data_rva": 0,
    "symbol": 0,
    "rtti": 0,
}

# Explicit backing-component bindings for core/host C-ABI tables exported by ark_loader / core.
HOST_C_ABI_BACKING: dict[str, tuple[str, ...]] = {
    "ark_api.h": ("ark_loader",),
    "ark:vfs": ("ark_loader", "vfs"),
    "ark:lifecycle": ("ark_loader", "scene_lifecycle", "director_tick"),
    "ark:hook": ("ark_loader", "registry"),
    "ark:binding": ("ark_loader",),
    "ark:lua_bridge": ("ark_loader", "script_host"),
    "ark:capabilities": ("ark_loader",),
    "ark:gameplay": ("gameplay", "telemetry", "timing", "note_pipeline", "anomaly"),
    "ark:geometry": ("gameplay", "chart_pipeline"),
    "ark:chart_pipeline": ("chart_pipeline", "catalog"),
    "ark:live_catalog": ("live_catalog", "catalog"),
    "ark:input_pipeline": ("input_pipeline", "touch"),
    "ark:ui_tree": ("ui_bridge", "native_menu", "scene_lifecycle"),
    "ark:graphics_media": ("gfx",),
    "ark:platform_bridge": ("platform_bridge", "storage"),
    "ark:webview": ("webview",),
    "ark:i18n_theme": ("i18n_theme",),
    "ark:runtime_services": ("c_abi_bridge", "storage", "registry", "audio", "catalog", "vfs"),
    "ark:live_art": ("ark.live_art",),
    "ark:partners": ("ark.partners",),
    "ark:story_vn": ("ark.story",),
    "ark:modes": ("ark.modes",),
    "ark:replay": ("ark.replay",),
}

# Known CocosNode / GameScene / RenderNote raw offsets that have a matching virtual getter slot.
# Used to highlight raw-offset reduction opportunities for M12.6.
OFFSET_TO_VGETTER_PAIRS: tuple[tuple[str, str], ...] = (
    ("CocosNodeOffsets.Rotation3D", "CocosNodeSlots.GetRotation3D"),
    ("CocosNodeOffsets.ScaleX", "CocosNodeSlots.GetScaleX"),
    ("CocosNodeOffsets.ScaleY", "CocosNodeSlots.GetScaleY"),
    ("CocosNodeOffsets.ScaleZ", "CocosNodeSlots.GetScaleZ"),
    ("CocosNodeOffsets.Position", "CocosNodeSlots.GetPositionX"),
    ("CocosNodeOffsets.SkewX", "CocosNodeSlots.GetSkewX"),
    ("CocosNodeOffsets.SkewY", "CocosNodeSlots.GetSkewY"),
    ("CocosNodeOffsets.ChildrenPtr", "CocosNodeSlots.GetChildren"),
    ("CocosNodeOffsets.Parent", "CocosNodeSlots.GetParent"),
    ("CocosNodeOffsets.Tag", "CocosNodeSlots.GetTag"),
    ("CocosNodeOffsets.Name", "CocosNodeSlots.GetName"),
    ("CocosNodeOffsets.Visible", "CocosNodeSlots.IsVisible"),
    ("CocosNodeOffsets.IgnoreAnchorPoint", "CocosNodeSlots.IsIgnoreAnchor"),
    ("CocosNodeOffsets.DisplayedOpacity", "CocosNodeSlots.GetDisplayedOpacity"),
    ("CocosNodeOffsets.RealOpacity", "CocosNodeSlots.GetOpacity"),
    ("CocosNodeOffsets.DisplayedColor", "CocosNodeSlots.GetDisplayedColor"),
    ("CocosNodeOffsets.RealColor", "CocosNodeSlots.GetColor"),
    ("CocosNodeOffsets.CascadeColor", "CocosNodeSlots.IsCascadeColor"),
    ("CocosNodeOffsets.CascadeOpacity", "CocosNodeSlots.IsCascadeOpacity"),
    ("GameplaySeams.GameSceneIsFinishedOffset", "GameplaySeams.GameSceneIsFinishedSlot"),
    ("GameplaySeams.RenderNoteLogicNoteOffset", "GameplaySeams.RenderNoteGetLogicNoteSlot"),
)


def strip_cpp_comments(text: str) -> str:
    """Remove // and /* ... */ comments while preserving string literals."""
    pattern = re.compile(
        r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|//[^\n]*|/\*[\s\S]*?\*/'
    )
    return pattern.sub(lambda m: m.group(0) if m.group(0)[0] in ('"', "'") else " ", text)


def _load_profiles() -> list[dict[str, Any]]:
    profiles = []
    for pf in sorted((ROOT / "bindings" / "profiles").glob("*.profile.json")):
        profiles.append(json.loads(pf.read_text(encoding="utf-8")))
    return profiles


def _compute_profile_universe_and_churn(
    profiles: list[dict[str, Any]],
) -> tuple[dict[str, set[str]], dict[str, int]]:
    """Return (section_kind -> set of keys, binding_key -> distinct value count - 1)."""
    universe: dict[str, set[str]] = {
        "symbol": set(),
        "vtable_slot": set(),
        "struct_offset": set(),
        "data_rva": set(),
        "code_patch": set(),
        "rtti": set(),
    }
    observed_values: dict[str, set[str]] = defaultdict(set)

    sec_map = (
        ("symbols", "symbol"),
        ("vtable_slots", "vtable_slot"),
        ("struct_offsets", "struct_offset"),
        ("data_rvas", "data_rva"),
        ("code_patches", "code_patch"),
    )
    for prof in profiles:
        for sec, kind in sec_map:
            entries = prof.get(sec) or {}
            for k, val in entries.items():
                universe[kind].add(k)
                bkey = f"{kind}:{k}"
                if kind == "symbol" and isinstance(val, dict):
                    norm = f"{val.get('rva', '')}|{bool(val.get('disabled', False))}"
                elif kind == "code_patch" and isinstance(val, dict):
                    sites = [
                        (s.get("symbol"), s.get("word_offset"), s.get("expected_word"), s.get("patch_word"))
                        for s in (val.get("sites") or [])
                    ]
                    norm = json.dumps({"disabled": bool(val.get("disabled", False)), "sites": sites}, sort_keys=True)
                else:
                    norm = json.dumps(val, sort_keys=True)
                observed_values[bkey].add(norm)
        for alias_val in (prof.get("rtti_aliases") or {}).values():
            universe["rtti"].add(str(alias_val))

    # Also include CoreTargetNames & VNScript RTTI targets from targets.hpp
    targets_txt = strip_cpp_comments((ROOT / "bindings/generated/targets.generated.hpp").read_text(encoding="utf-8"))
    for m in re.finditer(r'static\s+constexpr\s+std::string_view\s+k\w+\s*=\s*"([^"]+)"', targets_txt):
        val = m.group(1)
        if not val.endswith("Prefix") and len(val) >= 3 and " " not in val and val != "74c3213a586506c8178cce7b5e21e6abe2cc01df":
            universe["rtti"].add(val)

    churn: dict[str, int] = {}
    for bkey, vals in observed_values.items():
        churn[bkey] = max(0, len(vals) - 1)
    return universe, churn


def _parse_resolved_bindings_map() -> dict[tuple[str, str], str]:
    """Map (ResolvedBindings section, field_name) -> 'kind:ProfileKey'."""
    rb_text = strip_cpp_comments(
        (ROOT / "bindings/generated/resolved_bindings.generated.cpp").read_text(encoding="utf-8")
    )
    aliases: dict[str, str] = {}
    for m in re.finditer(r"auto&\s+(\w+)\s*=\s*b\.(\w+)\s*;", rb_text):
        aliases[m.group(1)] = m.group(2)

    kind_map = {"slot": "vtable_slot", "off": "struct_offset", "rva": "data_rva"}
    field_to_key: dict[tuple[str, str], str] = {}
    assign_re = re.compile(
        r"\b(\w+)\.(\w+)(?:\.(\w+))?\s*=\s*(slot|off|rva)\(\s*\"([^\"]+)\"",
        re.MULTILINE,
    )
    for m in assign_re.finditer(rb_text):
        a, b_part, c_part, fn, key = m.groups()
        if a == "b" and c_part:
            sec, fld = b_part, c_part
        elif a in aliases and c_part is None:
            sec, fld = aliases[a], b_part
        else:
            continue
        field_to_key[(sec, fld)] = f"{kind_map[fn]}:{key}"
    return field_to_key


def _extract_brace_body(text: str, open_idx: int) -> tuple[str, int]:
    depth = 0
    for i in range(open_idx, len(text)):
        ch = text[i]
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                return text[open_idx + 1 : i], i
    return text[open_idx + 1 :], len(text) - 1


def _parse_views_provenance(
    field_to_key: dict[tuple[str, str], str],
) -> tuple[dict[str, dict[str, set[str]]], dict[str, str | None], dict[str, dict[str, str]]]:
    """Parse bindings/game/views/*.hpp.

    Returns:
      - view_method_keys: ViewClass -> {method_name -> set of 'kind:key'}
      - view_bases: ViewClass -> base_class_name or None
      - view_method_returns: ViewClass -> {method_name -> returned_ViewClass}
    """
    view_method_keys: dict[str, dict[str, set[str]]] = {}
    view_bases: dict[str, str | None] = {}
    view_method_returns: dict[str, dict[str, str]] = {}

    for vp in sorted((ROOT / "bindings" / "game" / "views").glob("*.hpp")):
        expanded = re.sub(
            r'^#include "(generated/views/\w+\.generated\.hpp)"$',
            lambda match: (ROOT / "bindings" / match[1]).read_text(encoding="utf-8"),
            vp.read_text(encoding="utf-8"),
            flags=re.M,
        )
        txt = strip_cpp_comments(expanded)
        for cm in re.finditer(r"class\s+(\w+View)\b(?:\s*:\s*public\s+(\w+))?\s*\{", txt):
            cls, base = cm.group(1), cm.group(2)
            body, _ = _extract_brace_body(txt, cm.end() - 1)
            view_bases[cls] = base if (base and base.endswith("View")) else None

            # Layout helper methods inside this View (e.g., gl() -> gameplay, layout() -> cocos_node)
            helper_sec: dict[str, str] = {}
            for hm in re.finditer(
                r"const\s+ResolvedBindings::\w+&\s+(\w+)\(\)\s*const[^{]*\{\s*return\s+bindings\(\)\.(\w+)\s*;",
                body,
            ):
                helper_sec[hm.group(1)] = hm.group(2)

            methods: dict[str, set[str]] = defaultdict(set)
            returns: dict[str, str] = {}
            # Match method headers inside class body
            meth_re = re.compile(
                r"(?:\[\[nodiscard\]\]\s*)?(?:static\s+)?([\w:<>\s*&]+?)\s+(\w+)\s*\([^)]*\)\s*(?:const\s*)?(?:noexcept\s*)?\{"
            )
            pos = 0
            while pos < len(body):
                mm = meth_re.search(body, pos)
                if not mm:
                    break
                ret_type = mm.group(1).strip()
                mname = mm.group(2)
                mbody, end_i = _extract_brace_body(body, mm.end() - 1)
                pos = end_i + 1
                if mname in helper_sec or mname == cls:
                    continue
                keys: set[str] = set()
                # Track local layout aliases like `const auto& layout = gl();`
                local_aliases: dict[str, str] = {}
                for la in re.finditer(r"(?:const\s+)?auto&\s+(\w+)\s*=\s*(\w+)\(\)\s*;", mbody):
                    if la.group(2) in helper_sec:
                        local_aliases[la.group(1)] = helper_sec[la.group(2)]
                for la2 in re.finditer(r"(?:const\s+)?auto&\s+(\w+)\s*=\s*bindings\(\)\.(\w+)\s*;", mbody):
                    local_aliases[la2.group(1)] = la2.group(2)
                for dm in re.finditer(r"bindings\(\)\.(\w+)\.(\w+)", mbody):
                    k = field_to_key.get((dm.group(1), dm.group(2)))
                    if k:
                        keys.add(k)
                for hname, sec in helper_sec.items():
                    for hm2 in re.finditer(rf"\b{hname}\(\)\.(\w+)", mbody):
                        k = field_to_key.get((sec, hm2.group(1)))
                        if k:
                            keys.add(k)
                for aname, sec in local_aliases.items():
                    for am in re.finditer(rf"\b{aname}\.(\w+)", mbody):
                        k = field_to_key.get((sec, am.group(1)))
                        if k:
                            keys.add(k)
                if keys:
                    methods[mname].update(keys)
                ret_view = re.search(r"\b(\w+View)\b", ret_type)
                if ret_view:
                    returns[mname] = ret_view.group(1)

            # Resolve intra-class helper method calls (e.g. hp() -> active_lifebar_state())
            changed = True
            while changed:
                changed = False
                pos = 0
                while pos < len(body):
                    mm = meth_re.search(body, pos)
                    if not mm:
                        break
                    mname = mm.group(2)
                    mbody, end_i = _extract_brace_body(body, mm.end() - 1)
                    pos = end_i + 1
                    if mname in helper_sec or mname == cls:
                        continue
                    for callee in re.findall(r"\b(\w+)\s*\(", mbody):
                        if callee != mname and callee in methods:
                            before = len(methods[mname])
                            methods[mname].update(methods[callee])
                            if len(methods[mname]) != before:
                                changed = True

            view_method_keys[cls] = dict(methods)
            view_method_returns[cls] = returns

    return view_method_keys, view_bases, view_method_returns


def _collect_symbol_and_rtti_maps() -> tuple[dict[tuple[str, str], str], dict[str, str]]:
    """Return ((StructName, kMember) -> symbol_name, CoreTargetNames_kMember -> rtti_name)."""
    sym_map: dict[tuple[str, str], str] = {}
    for struct_name, member_name, sym_name in binding_declarations():
        sym_map[(struct_name, member_name)] = sym_name

    rtti_map: dict[str, str] = {}
    targets_txt = strip_cpp_comments((ROOT / "bindings" / "game" / "targets.hpp").read_text(encoding="utf-8"))
    ctn_m = re.search(r"struct\s+CoreTargetNames\s*\{", targets_txt)
    if ctn_m:
        ctn_body, _ = _extract_brace_body(targets_txt, ctn_m.end() - 1)
        for m in re.finditer(r'k(\w+)\s*=\s*"([^"]+)"', ctn_body):
            rtti_map[f"k{m.group(1)}"] = m.group(2)
    return sym_map, rtti_map


def _scan_cpp_files_for_bindings(
    files: list[pathlib.Path],
    field_to_key: dict[tuple[str, str], str],
    view_method_keys: dict[str, dict[str, set[str]]],
    view_bases: dict[str, str | None],
    view_method_returns: dict[str, dict[str, str]],
    sym_map: dict[tuple[str, str], str],
    rtti_map: dict[str, str],
    universe: dict[str, set[str]],
) -> set[str]:
    """Extract all binding keys referenced directly or via typed Views in a set of C++ files."""
    found: set[str] = set()
    valid_syms = universe["symbol"]
    valid_slots = universe["vtable_slot"]
    valid_offs = universe["struct_offset"]
    valid_rvas = universe["data_rva"]
    valid_patches = universe["code_patch"]
    valid_rtti = universe["rtti"]

    combined = "\n".join(
        strip_cpp_comments(p.read_text(encoding="utf-8", errors="ignore"))
        for p in files
        if p.is_file()
    )
    if not combined:
        return found

    # 1. VerifiedEntry symbol references: Struct::kMember
    for sm in re.finditer(r"\b(\w+)::(k\w+)\b", combined):
        sname = sym_map.get((sm.group(1), sm.group(2)))
        if sname:
            found.add(f"symbol:{sname}")
        if sm.group(1) == "CoreTargetNames" and sm.group(2) in rtti_map:
            found.add(f"rtti:{rtti_map[sm.group(2)]}")

    # 2. Direct ResolvedBindings field access: bindings().<sec>.<fld> or <var>.<sec>.<fld>
    # Also map field-name occurrences when prefixed by a known ResolvedBindings section
    known_secs = {sec for sec, _ in field_to_key}
    for bm in re.finditer(r"\b(" + "|".join(sorted(known_secs)) + r")\.(\w+)\b", combined):
        key = field_to_key.get((bm.group(1), bm.group(2)))
        if key:
            found.add(key)

    # 3. Typed View class + method provenance (transitively expanding returned sub-views & base views)
    mentioned_views = {
        vm.group(1)
        for vm in re.finditer(r"\b(\w+View)\b", combined)
        if vm.group(1) in view_method_keys
    }
    invoked_methods = set(re.findall(r"(?:\.|->)\s*(\w+)\s*\(", combined))
    # Expand reachable views via invoked return-view methods + inheritance
    reachable_views = set(mentioned_views)
    queue = list(mentioned_views)
    while queue:
        v = queue.pop()
        base = view_bases.get(v)
        if base and base not in reachable_views and base in view_method_keys:
            reachable_views.add(base)
            queue.append(base)
        for mname, ret_v in view_method_returns.get(v, {}).items():
            if mname in invoked_methods and ret_v not in reachable_views and ret_v in view_method_keys:
                reachable_views.add(ret_v)
                queue.append(ret_v)

    for v in reachable_views:
        for mname, keys in view_method_keys.get(v, {}).items():
            if mname in invoked_methods:
                found.update(keys)

    # 4. Dynamic string-addressed binding queries (e.g., extensions/ using ark:binding or core/)
    for fn, valid_set, prefix in (
        ("query_symbol", valid_syms, "symbol"),
        ("resolve_symbol", valid_syms, "symbol"),
        ("query_vtable_slot", valid_slots, "vtable_slot"),
        ("vtable_slot", valid_slots, "vtable_slot"),
        ("query_struct_offset", valid_offs, "struct_offset"),
        ("struct_offset", valid_offs, "struct_offset"),
        ("query_data_rva", valid_rvas, "data_rva"),
        ("data_rva", valid_rvas, "data_rva"),
        ("apply_code_patch", valid_patches, "code_patch"),
        ("has_code_patch", valid_patches, "code_patch"),
        ("restore_code_patch", valid_patches, "code_patch"),
        ("apply_named_patch", valid_patches, "code_patch"),
        ("has_named_patch", valid_patches, "code_patch"),
        ("resolve_rtti_class", valid_rtti, "rtti"),
        ("find_by_rtti", valid_rtti, "rtti"),
        ("find_vtable", valid_rtti, "rtti"),
    ):
        for m in re.finditer(rf"\b{fn}\s*\([^;)]*\"([^\"]+)\"", combined):
            val = m.group(1)
            if val in valid_set or prefix == "code_patch":
                found.add(f"{prefix}:{val}")

    # Also pick up string-literal constants matching exact profile keys in extensions/ (e.g. constexpr kKey = "StorySeams...")
    for lit in re.findall(r'"([A-Za-z0-9_]+(?:\.[A-Za-z0-9_]+|::[A-Za-z0-9_<>~]+))"', combined):
        if lit in valid_syms:
            found.add(f"symbol:{lit}")
        elif lit in valid_slots:
            found.add(f"vtable_slot:{lit}")
        elif lit in valid_offs:
            found.add(f"struct_offset:{lit}")
        elif lit in valid_rvas:
            found.add(f"data_rva:{lit}")
        elif lit in valid_patches:
            found.add(f"code_patch:{lit}")

    return found


def _score_bindings(keys: set[str], churn: dict[str, int]) -> dict[str, Any]:
    counts: dict[str, int] = {k: 0 for k in COST_WEIGHTS}
    churned_structural: list[str] = []
    score = 0
    for bkey in sorted(keys):
        kind = bkey.split(":", 1)[0]
        if kind not in counts:
            continue
        counts[kind] += 1
        score += COST_WEIGHTS[kind]
        c = churn.get(bkey, 0)
        if c > 0 and CHURN_BONUS[kind] > 0:
            score += CHURN_BONUS[kind] * c
            churned_structural.append(bkey)
    return {
        "score": score,
        "total": sum(counts.values()),
        "counts": counts,
        "churned_count": len(churned_structural),
        "churned_keys": churned_structural,
    }


def _scan_mod_lua_usage() -> dict[str, set[str]]:
    """Scan mods_builtin/ and examples/ for actual `ark.<path>.<fn>` Lua calls."""
    usage: dict[str, set[str]] = defaultdict(set)
    for base in ("mods_builtin", "examples"):
        base_dir = ROOT / base
        if not base_dir.is_dir():
            continue
        for lp in sorted(base_dir.rglob("*.lua")):
            txt = lp.read_text(encoding="utf-8", errors="ignore")
            # Strip Lua -- line comments
            txt = re.sub(r"--[^\n]*", "", txt)
            rel = lp.relative_to(ROOT).as_posix()
            for m in re.finditer(r"\bark\.((?:[a-z_][a-z0-9_]*\.)*[a-z_][a-z0-9_]*)\b", txt):
                usage[m.group(1)].add(rel)
    return usage


def _scan_mod_c_abi_usage() -> dict[str, set[str]]:
    """Scan examples/ and extensions/ for C-ABI ModBus table consumption."""
    usage: dict[str, set[str]] = defaultdict(set)
    for base in ("examples", "extensions"):
        base_dir = ROOT / base
        if not base_dir.is_dir():
            continue
        for cp in sorted(base_dir.rglob("*")):
            if cp.suffix not in (".cpp", ".hpp", ".c", ".h"):
                continue
            txt = strip_cpp_comments(cp.read_text(encoding="utf-8", errors="ignore"))
            rel = cp.relative_to(ROOT).as_posix()
            for m in re.finditer(r'#\s*include\s*[<"](ark_[a-z0-9_]+\.h)[>"]', txt):
                usage[m.group(1)].add(rel)
    return usage


def build_cost_graph() -> dict[str, Any]:
    profiles = _load_profiles()
    universe, churn = _compute_profile_universe_and_churn(profiles)
    field_to_key = _parse_resolved_bindings_map()
    view_method_keys, view_bases, view_method_returns = _parse_views_provenance(field_to_key)
    sym_map, rtti_map = _collect_symbol_and_rtti_maps()

    specs, errors = discover_and_validate_manifests()
    if errors:
        raise ValueError("Invalid runtime manifests:\n" + "\n".join(errors))

    # Build component table: runtime modules (infra + kernel) + ark_loader + standalone extensions
    components: dict[str, dict[str, Any]] = {}
    header_file_to_mod: dict[str, str] = {}
    for spec in specs:
        if spec.layer == "composition":
            continue
        files: list[pathlib.Path] = [ROOT / s for s in spec.sources]
        for inc in spec.includes:
            inc_dir = ROOT / inc
            if inc_dir.is_dir():
                for hpp in sorted(inc_dir.rglob("*.hpp")):
                    files.append(hpp)
                    rel_inc = hpp.relative_to(inc_dir).as_posix()
                    header_file_to_mod[rel_inc] = spec.id
        declared = set(spec.all_binding_keys)
        sourced = _scan_cpp_files_for_bindings(
            files, field_to_key, view_method_keys, view_bases, view_method_returns, sym_map, rtti_map, universe
        )
        direct = declared | sourced
        components[spec.id] = {
            "id": spec.id,
            "kind": spec.kind,
            "layer": spec.layer,
            "depends": list(spec.depends) + list(spec.public_depends),
            "declared_keys": sorted(declared),
            "source_keys": sorted(sourced),
            "direct_keys": sorted(direct),
        }

    # Include core loader component (ark_loader + ark_fabric)
    core_files = [
        p for p in sorted((ROOT / "core").rglob("*")) if p.suffix in (".cpp", ".hpp", ".h")
    ]
    core_direct = _scan_cpp_files_for_bindings(
        core_files, field_to_key, view_method_keys, view_bases, view_method_returns, sym_map, rtti_map, universe
    )
    components["ark_loader"] = {
        "id": "ark_loader",
        "kind": "core",
        "layer": "core",
        "depends": [],
        "declared_keys": [],
        "source_keys": sorted(core_direct),
        "direct_keys": sorted(core_direct),
    }

    # Standalone first-party extensions under extensions/*/
    for mf in sorted((ROOT / "extensions").glob("*/mod.json")):
        ext_dir = mf.parent
        manifest = json.loads(mf.read_text(encoding="utf-8"))
        ext_id = str(manifest["id"])
        files = [p for p in sorted(ext_dir.rglob("*")) if p.suffix in (".cpp", ".hpp", ".h")]
        declared = set(manifest.get("required_binding_keys") or [])
        sourced = _scan_cpp_files_for_bindings(
            files, field_to_key, view_method_keys, view_bases, view_method_returns, sym_map, rtti_map, universe
        )
        # Detect consumed C-ABI headers so extension transitive cost includes backing kernel modules
        ext_text = "\n".join(strip_cpp_comments(p.read_text(encoding="utf-8", errors="ignore")) for p in files)
        consumed_deps = list(manifest.get("depends") or [])
        for hdr_m in re.finditer(r'#\s*include\s*[<"](ark_[a-z0-9_]+_api\.h)[>"]', ext_text):
            hdr = hdr_m.group(1)
            for table_key, backing in HOST_C_ABI_BACKING.items():
                if table_key.startswith("ark:"):
                    stem = table_key.split(":", 1)[1]
                    if hdr in (f"ark_{stem}_api.h", f"ark_host_{stem}_api.h") or (
                        stem == "partners" and hdr == "ark_partner_api.h"
                    ):
                        for b in backing:
                            if b != ext_id and b not in consumed_deps:
                                consumed_deps.append(b)
        direct = declared | sourced
        components[ext_id] = {
            "id": ext_id,
            "kind": "extension",
            "layer": "extension",
            "depends": consumed_deps,
            "declared_keys": sorted(declared),
            "source_keys": sorted(sourced),
            "direct_keys": sorted(direct),
        }

    # Compute transitive closure over component dependencies
    memo_trans: dict[str, set[str]] = {}

    def transitive_keys(cid: str, visiting: set[str] | None = None) -> set[str]:
        if cid in memo_trans:
            return memo_trans[cid]
        if visiting is None:
            visiting = set()
        if cid in visiting or cid not in components:
            return set()
        visiting.add(cid)
        keys = set(components[cid]["direct_keys"])
        for dep in components[cid]["depends"]:
            keys.update(transitive_keys(dep, visiting))
        visiting.remove(cid)
        memo_trans[cid] = keys
        return keys

    for cid, comp in components.items():
        direct_set = set(comp["direct_keys"])
        trans_set = transitive_keys(cid)
        comp["direct_metrics"] = _score_bindings(direct_set, churn)
        comp["transitive_metrics"] = _score_bindings(trans_set, churn)
        comp["transitive_keys"] = sorted(trans_set)

    # Attribute every profile key to its direct consumers (to expose unreferenced/dead offsets!)
    key_consumers: dict[str, list[str]] = defaultdict(list)
    for cid, comp in sorted(components.items()):
        for bkey in comp["direct_keys"]:
            key_consumers[bkey].append(cid)

    # Also check lua_projection/*_lua_bind.cpp for direct bindings & module backing
    lua_usage = _scan_mod_lua_usage()
    c_abi_usage = _scan_mod_c_abi_usage()

    idl_manifest = mini_yaml.load_yaml((ROOT / "sdk" / "idl" / "manifest.yaml").read_text(encoding="utf-8"))
    snapshot, abi_errors = collect_snapshot_from_dir(ROOT / "sdk/c_api")
    if abi_errors:
        raise ValueError("\n".join(abi_errors))
    abi_headers = snapshot["headers"]
    lua_namespaces_report: list[dict[str, Any]] = []
    c_abi_report: list[dict[str, Any]] = []

    for mod_file in idl_manifest.get("modules") or []:
        doc = mini_yaml.load_yaml((ROOT / "sdk" / "idl" / mod_file).read_text(encoding="utf-8"))
        domain = str(doc.get("domain", ""))
        dom_stab = str(doc.get("stability", "stable"))

        # C-ABI table
        c_api = doc.get("c_api")
        if c_api:
            hdr = str(c_api.get("header", ""))
            mod_id = str(c_api.get("mod_id", ""))
            api_name = str(c_api.get("api_name", ""))
            table_id = f"{mod_id}:{api_name}" if (mod_id and api_name) else hdr
            backing = list(HOST_C_ABI_BACKING.get(table_id, HOST_C_ABI_BACKING.get(hdr, ())))
            # Count current fields, including append-only additions since the ABI lock.
            fn_count = 0
            for sname, sinfo in (abi_headers[hdr].get("structs") or {}).items():
                if str(sname).endswith("API") and isinstance(sinfo, dict):
                    flds = sinfo.get("fields") or []
                    fn_count += sum(
                        1
                        for fld in flds
                        if isinstance(fld, dict) and fld.get("name") not in ("struct_size", "api_version")
                    )
            direct_keys: set[str] = set()
            trans_keys: set[str] = set()
            for cid in backing:
                if cid in components:
                    direct_keys.update(components[cid]["direct_keys"])
                    trans_keys.update(components[cid]["transitive_keys"])
            c_abi_report.append(
                {
                    "table_id": table_id,
                    "header": hdr,
                    "domain": domain,
                    "stability": dom_stab,
                    "methods": fn_count,
                    "backing": backing,
                    "direct_metrics": _score_bindings(direct_keys, churn),
                    "transitive_metrics": _score_bindings(trans_keys, churn),
                    "example_or_ext_consumers": len(c_abi_usage.get(hdr, set())),
                }
            )

        # Lua namespaces
        for ns in (doc.get("lua") or {}).get("namespaces") or []:
            path = str(ns.get("path", "") or "")
            display_path = f"ark.{path}" if path else "ark"
            srcs = [str(s) for s in (ns.get("source_files") or [])]
            fns = ns.get("functions") or []
            c_table = str(ns.get("c_abi_table") or "")

            # Determine backing components from source_files (#include prefixes + extensions/ dir + c_abi_table)
            backing_set: set[str] = set()
            src_paths: list[pathlib.Path] = []
            for s in srcs:
                sp = ROOT / s
                src_paths.append(sp)
                parts = pathlib.PurePosixPath(s).parts
                if len(parts) >= 2 and parts[0] == "extensions":
                    backing_set.add(f"ark.{parts[1]}")
                elif len(parts) >= 2 and parts[0] == "runtime" and parts[1] == "script_host":
                    backing_set.add("script_host")
                elif sp.is_file():
                    stxt = strip_cpp_comments(sp.read_text(encoding="utf-8", errors="ignore"))
                    for inc in re.findall(r'#\s*include\s*"([^"]+)"', stxt):
                        owner = header_file_to_mod.get(inc)
                        if owner and owner not in ("host_base", "script_host"):
                            backing_set.add(owner)
                    # Specific bindings that wrap core/mod_discovery ports
                    if "HotReloadManager" in stxt or "ModScanner" in stxt:
                        backing_set.add("mod_discovery")
                    if "IVfsCachePort" in stxt or "VfsOverlay" in stxt:
                        backing_set.add("vfs")
            if c_table and c_table in HOST_C_ABI_BACKING and not backing_set:
                backing_set.update(HOST_C_ABI_BACKING[c_table])

            # Direct bindings from backing components + any direct binding calls in the lua_bind file itself
            direct_keys = _scan_cpp_files_for_bindings(
                src_paths, field_to_key, view_method_keys, view_bases, view_method_returns, sym_map, rtti_map, universe
            )
            trans_keys = set(direct_keys)
            for cid in sorted(backing_set):
                if cid in components:
                    direct_keys.update(components[cid]["direct_keys"])
                    trans_keys.update(components[cid]["transitive_keys"])

            # Mod usage coverage for this namespace
            used_fn_names: list[str] = []
            stab_counts = {"stable": 0, "experimental": 0, "deprecated": 0}
            for fn in fns:
                fname = str(fn.get("name", ""))
                fstab = str(fn.get("stability") or ns.get("stability") or dom_stab)
                stab_counts[fstab] = stab_counts.get(fstab, 0) + 1
                full_call = f"{path}.{fname}" if path else fname
                if full_call in lua_usage:
                    used_fn_names.append(fname)

            lua_namespaces_report.append(
                {
                    "namespace": display_path,
                    "path": path,
                    "domain": domain,
                    "c_abi_table": c_table or "-",
                    "function_count": len(fns),
                    "used_in_mods_count": len(used_fn_names),
                    "stability_counts": stab_counts,
                    "backing": sorted(backing_set),
                    "direct_metrics": _score_bindings(direct_keys, churn),
                    "transitive_metrics": _score_bindings(trans_keys, churn),
                }
            )

    # Identify redundant raw struct_offsets (paired with a vtable getter) & unreferenced offsets
    all_struct_offsets = universe["struct_offset"]
    all_vtable_slots = universe["vtable_slot"]
    redundant_offsets = []
    for off_key, slot_key in OFFSET_TO_VGETTER_PAIRS:
        if off_key in all_struct_offsets and slot_key in all_vtable_slots:
            bkey = f"struct_offset:{off_key}"
            redundant_offsets.append(
                {
                    "struct_offset": off_key,
                    "vtable_getter": slot_key,
                    "consumers": sorted(key_consumers.get(bkey, [])),
                    "churn": churn.get(bkey, 0),
                }
            )

    unreferenced_offsets = sorted(
        k for k in all_struct_offsets if not key_consumers.get(f"struct_offset:{k}")
    )
    high_churn_offsets = sorted(
        (
            {
                "key": k,
                "churn": churn.get(f"struct_offset:{k}", 0),
                "consumers": sorted(key_consumers.get(f"struct_offset:{k}", [])),
            }
            for k in all_struct_offsets
            if churn.get(f"struct_offset:{k}", 0) > 0
        ),
        key=lambda row: (-row["churn"], row["key"]),
    )

    # Group summary of struct_offsets
    offset_group_stats: dict[str, dict[str, int]] = defaultdict(lambda: {"total": 0, "churned": 0, "referenced": 0})
    for k in all_struct_offsets:
        grp = k.split(".", 1)[0]
        offset_group_stats[grp]["total"] += 1
        if churn.get(f"struct_offset:{k}", 0) > 0:
            offset_group_stats[grp]["churned"] += 1
        if key_consumers.get(f"struct_offset:{k}"):
            offset_group_stats[grp]["referenced"] += 1

    return {
        "schema_version": 1,
        "profiles_analyzed": [
            {"profile_id": p["profile_id"], "game_version": p.get("game_version", "")}
            for p in profiles
        ],
        "weights": COST_WEIGHTS,
        "churn_bonus": CHURN_BONUS,
        "universe_counts": {k: len(v) for k, v in universe.items()},
        "churn_summary": {
            kind: sum(1 for k in universe[kind] if churn.get(f"{kind}:{k}", 0) > 0)
            for kind in ("vtable_slot", "struct_offset", "code_patch")
        },
        "components": sorted(
            components.values(),
            key=lambda c: (-c["direct_metrics"]["score"], -c["transitive_metrics"]["score"], c["id"]),
        ),
        "lua_namespaces": sorted(
            lua_namespaces_report,
            key=lambda n: (-n["direct_metrics"]["score"], -n["function_count"], n["namespace"]),
        ),
        "c_abi_tables": sorted(
            c_abi_report,
            key=lambda t: (-t["direct_metrics"]["score"], -t["methods"], t["table_id"]),
        ),
        "offset_groups": [
            {"group": grp, **vals}
            for grp, vals in sorted(offset_group_stats.items(), key=lambda kv: (-kv[1]["churned"], -kv[1]["total"], kv[0]))
        ],
        "redundant_raw_offsets": redundant_offsets,
        "unreferenced_struct_offsets": unreferenced_offsets,
        "high_churn_offsets": high_churn_offsets,
    }


def render_markdown(graph: dict[str, Any]) -> str:
    u = graph["universe_counts"]
    ch = graph["churn_summary"]
    profs = ", ".join(f"`{p['profile_id']}` ({p['game_version']})" for p in graph["profiles_analyzed"])
    total_lua_fns = sum(n["function_count"] for n in graph["lua_namespaces"])
    total_used_fns = sum(n["used_in_mods_count"] for n in graph["lua_namespaces"])
    zero_cost_ns = sum(1 for n in graph["lua_namespaces"] if n["direct_metrics"]["score"] == 0)

    lines: list[str] = [
        "# ArkModLoader API → Binding Maintenance Cost Graph",
        "",
        "> **AUTO-GENERATED — DO NOT HAND-EDIT.**",
        "> Regenerate with `python tools/gen_api_binding_cost_graph.py`.",
        "> Verified automatically by `python tools/check_generated_artifacts.py`.",
        "",
        "## 1. Methodology & Binding Universe",
        "",
        f"- **Profiles Analyzed ({len(graph['profiles_analyzed'])})**: {profs}",
        "- **Cost Score Formula (per unique binding key)**:",
        f"  - Base weights: `code_patch={COST_WEIGHTS['code_patch']}`, `struct_offset={COST_WEIGHTS['struct_offset']}`, "
        f"`data_rva={COST_WEIGHTS['data_rva']}`, `vtable_slot={COST_WEIGHTS['vtable_slot']}`, "
        f"`symbol={COST_WEIGHTS['symbol']}`, `rtti={COST_WEIGHTS['rtti']}`.",
        f"  - Empirical cross-version churn bonus (per structural value shift observed across verified profiles): "
        f"`code_patch=+{CHURN_BONUS['code_patch']}`, `struct_offset=+{CHURN_BONUS['struct_offset']}`, "
        f"`vtable_slot=+{CHURN_BONUS['vtable_slot']}`.",
        "- **Provenance Sources**: `module.yaml` / `extensions/*/mod.json` (`required_binding_keys` + DAG), "
        "`bindings/generated/` and `bindings/game/views/` (typed View method attribution), "
        f"`sdk/idl/*.yaml` ({len(graph['lua_namespaces'])} Lua namespaces, {len(graph['c_abi_tables'])} C-ABI headers), "
        "and `mods_builtin/` + `examples/` Lua call sites.",
        "",
        "| Binding Category | Profile Universe | Structural Cross-Version Churn (6.x ↔ 7.3.1 ↔ 7.3.1c) |",
        "| :--- | ---: | ---: |",
        f"| Verified Symbols (`symbols`) | {u['symbol']} | *(RVA relocates every build; handled by `FunctionRelocator`)* |",
        f"| VTable Slots (`vtable_slots`) | {u['vtable_slot']} | **{ch['vtable_slot']}** |",
        f"| Struct Offsets (`struct_offsets`) | {u['struct_offset']} | **{ch['struct_offset']}** |",
        f"| Data RVAs (`data_rvas`) | {u['data_rva']} | *(RVA relocates every build)* |",
        f"| Code Patches (`code_patches`) | {u['code_patch']} | **{ch['code_patch']}** |",
        f"| RTTI Targets (`rtti`) | {u['rtti']} | 0 missing |",
        "",
        f"- **Lua API Coverage Snapshot**: **{total_used_fns}/{total_lua_fns}** functions "
        f"({(100.0 * total_used_fns / total_lua_fns) if total_lua_fns else 0.0:.1f}%) referenced across "
        f"`mods_builtin/` + `examples/`; **{zero_cost_ns}/{len(graph['lua_namespaces'])}** Lua namespaces carry "
        f"zero direct game-binary binding cost (pure host/infra services).",
        "",
        "## 2. Runtime Modules & Standalone Extensions Ranked by Direct Binding Cost",
        "",
        "| Component | Layer | Direct Cost | Transitive Cost | Symbols | VTables | Offsets | Data RVAs | Patches | RTTI | Churned Keys |",
        "| :--- | :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |",
    ]

    for comp in graph["components"]:
        dm = comp["direct_metrics"]
        tm = comp["transitive_metrics"]
        if dm["score"] == 0 and tm["score"] == 0:
            continue
        c = dm["counts"]
        lines.append(
            f"| `{comp['id']}` | `{comp['layer']}` | **{dm['score']}** | {tm['score']} | "
            f"{c['symbol']} | {c['vtable_slot']} | {c['struct_offset']} | {c['data_rva']} | "
            f"{c['code_patch']} | {c['rtti']} | {dm['churned_count']} |"
        )

    zero_comps = [comp["id"] for comp in graph["components"] if comp["direct_metrics"]["score"] == 0 and comp["transitive_metrics"]["score"] == 0]
    lines.extend(
        [
            "",
            f"> Zero-binding pure-host components ({len(zero_comps)}): "
            + ", ".join(f"`{cid}`" for cid in sorted(zero_comps))
            + ".",
            "",
            "## 3. Lua SDK Namespaces Ranked by Binding Cost & Mod Coverage",
            "",
            "| Lua Namespace | Domain | Functions | Used in Built-in/Examples | Direct Cost | Transitive Cost | Direct Offsets | Direct VTables | Direct Symbols | Direct Patches | Churned | Backing Component(s) |",
            "| :--- | :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | :--- |",
        ]
    )

    for ns in graph["lua_namespaces"]:
        dm = ns["direct_metrics"]
        tm = ns["transitive_metrics"]
        c = dm["counts"]
        used_pct = (100.0 * ns["used_in_mods_count"] / ns["function_count"]) if ns["function_count"] else 0.0
        backing_str = ", ".join(f"`{b}`" for b in ns["backing"]) or "—"
        lines.append(
            f"| `{ns['namespace']}` | `{ns['domain']}` | {ns['function_count']} | "
            f"{ns['used_in_mods_count']}/{ns['function_count']} ({used_pct:.0f}%) | "
            f"**{dm['score']}** | {tm['score']} | {c['struct_offset']} | {c['vtable_slot']} | "
            f"{c['symbol']} | {c['code_patch']} | {dm['churned_count']} | {backing_str} |"
        )

    lines.extend(
        [
            "",
            "## 4. C-ABI Tables (v2.0) Ranked by Binding Cost",
            "",
            "| C-ABI Table | Header | Methods | Direct Cost | Transitive Cost | Offsets | VTables | Symbols | Patches | Churned | Backing Component(s) |",
            "| :--- | :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | :--- |",
        ]
    )

    for tbl in graph["c_abi_tables"]:
        dm = tbl["direct_metrics"]
        tm = tbl["transitive_metrics"]
        c = dm["counts"]
        backing_str = ", ".join(f"`{b}`" for b in tbl["backing"]) or "—"
        lines.append(
            f"| `{tbl['table_id']}` | `{tbl['header']}` | {tbl['methods']} | "
            f"**{dm['score']}** | {tm['score']} | {c['struct_offset']} | {c['vtable_slot']} | "
            f"{c['symbol']} | {c['code_patch']} | {dm['churned_count']} | {backing_str} |"
        )

    lines.extend(
        [
            "",
            "## 5. Struct-Offset Concentration & Reduction Targets (Inputs for M12.6 & M12.10)",
            "",
            "### 5.1 Struct-Offset Groups by Empirical Churn & Size",
            "",
            "| Profile Offset Group | Total Keys | Cross-Version Churned | Attributed to Runtime/Ext |",
            "| :--- | ---: | ---: | ---: |",
        ]
    )
    for grp in graph["offset_groups"]:
        lines.append(
            f"| `{grp['group']}` | {grp['total']} | **{grp['churned']}** | {grp['referenced']}/{grp['total']} |"
        )

    lines.extend(
        [
            "",
            "### 5.2 Raw Struct Offsets With Paired Virtual Getters (Candidate VCall Conversions)",
            "",
            "| Raw `struct_offset` Key | Paired `vtable_slot` Getter | Direct Consumers | Churn |",
            "| :--- | :--- | :--- | ---: |",
        ]
    )
    for item in graph["redundant_raw_offsets"]:
        cons = ", ".join(f"`{c}`" for c in item["consumers"]) or "*(0 direct runtime consumers)*"
        lines.append(
            f"| `{item['struct_offset']}` | `{item['vtable_getter']}` | {cons} | {item['churn']} |"
        )

    # High-cost, low-usage Lua namespaces (direct input for M12.10 stability review)
    high_cost_low_usage = [
        ns
        for ns in graph["lua_namespaces"]
        if (ns["direct_metrics"]["score"] >= 15 or ns["transitive_metrics"]["score"] >= 1000)
        and ns["function_count"] > 0
        and (ns["used_in_mods_count"] / ns["function_count"]) < 0.25
    ]
    lines.extend(
        [
            "",
            "### 5.3 High-Cost / Low-Coverage Lua Namespaces (<25% Built-in/Example Coverage; Inputs for M12.10)",
            "",
        ]
    )
    if high_cost_low_usage:
        for ns in high_cost_low_usage:
            pct = 100.0 * ns["used_in_mods_count"] / ns["function_count"]
            lines.append(
                f"- `{ns['namespace']}` (`{ns['domain']}`, {ns['used_in_mods_count']}/{ns['function_count']} = {pct:.0f}% used, "
                f"direct cost=**{ns['direct_metrics']['score']}**, transitive=**{ns['transitive_metrics']['score']}**, "
                f"offsets={ns['direct_metrics']['counts']['struct_offset']}, "
                f"churned={ns['direct_metrics']['churned_count']})"
            )
    else:
        lines.append("- None.")

    lines.extend(
        [
            "",
            f"### 5.4 Profile Offsets With Zero Direct Runtime/Extension Consumers ({len(graph['unreferenced_struct_offsets'])})",
            "",
            "> Offsets below are materialized in `ResolvedBindings` / typed Views or reserved for layout tests/diagnostics, "
            "without direct runtime service call sites (prime pruning candidates when trimming cross-version burden).",
            "",
        ]
    )
    if graph["unreferenced_struct_offsets"]:
        grouped_unref: dict[str, list[str]] = defaultdict(list)
        for k in graph["unreferenced_struct_offsets"]:
            g, _, fld = k.partition(".")
            grouped_unref[g].append(fld or k)
        for grp, flds in sorted(grouped_unref.items()):
            preview = ", ".join(f"`{f}`" for f in flds[:8])
            more = f" *(+{len(flds) - 8} more)*" if len(flds) > 8 else ""
            lines.append(f"- **`{grp}`** ({len(flds)}): {preview}{more}")
    else:
        lines.append("- None.")

    lines.append("")
    return "\n".join(lines)


def run_self_test() -> int:
    graph = build_cost_graph()
    assert len(graph["lua_namespaces"]) == 49, f"Expected 49 Lua namespaces, got {len(graph['lua_namespaces'])}"
    assert len(graph["c_abi_tables"]) == 28, f"Expected 28 C-ABI tables, got {len(graph['c_abi_tables'])}"
    total_fns = sum(n["function_count"] for n in graph["lua_namespaces"])
    assert total_fns >= 650, f"Unexpectedly low Lua function count: {total_fns}"
    # Gameplay must rank as the highest-cost component due to GameplaySeams offsets + churn
    top_comp = graph["components"][0]["id"]
    assert top_comp == "gameplay", f"Expected gameplay to lead direct binding cost, got {top_comp}"
    # Pure host services must carry zero direct binding cost
    by_id = {c["id"]: c for c in graph["components"]}
    for pure_id in ("ipc", "registry", "data", "safety", "webview"):
        assert by_id[pure_id]["direct_metrics"]["score"] == 0, f"{pure_id} should have 0 direct binding cost"
    assert graph["churn_summary"]["struct_offset"] >= 40, "Expected >=40 empirical cross-version struct_offset shifts"
    assert len(graph["redundant_raw_offsets"]) >= 15, "Expected >=15 raw-offset/vgetter pairs"
    md1 = render_markdown(graph)
    md2 = render_markdown(build_cost_graph())
    assert md1 == md2, "Markdown rendering must be strictly deterministic"
    print(
        f"API->Binding cost graph self-test: PASS "
        f"(components={len(graph['components'])}, lua_ns={len(graph['lua_namespaces'])}, "
        f"c_abi={len(graph['c_abi_tables'])}, top={top_comp}={graph['components'][0]['direct_metrics']['score']})"
    )
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--check", action="store_true", help="Fail if docs/API_BINDING_COST_GRAPH.md is out of date")
    ap.add_argument("--json", action="store_true", help="Print structured cost graph JSON to stdout")
    ap.add_argument("--self-test", action="store_true", help="Run invariant and determinism self-tests")
    args = ap.parse_args()

    if args.self_test:
        return run_self_test()

    graph = build_cost_graph()
    if args.json:
        print(json.dumps(graph, indent=2, ensure_ascii=False))
        return 0

    rendered = render_markdown(graph)
    if args.check:
        if not OUTPUT_PATH.is_file():
            print(f"[FAIL] Missing {OUTPUT_PATH.relative_to(ROOT).as_posix()}", file=sys.stderr)
            return 1
        actual = OUTPUT_PATH.read_text(encoding="utf-8")
        if actual != rendered:
            print(
                f"[FAIL] {OUTPUT_PATH.relative_to(ROOT).as_posix()} is out of sync. "
                "Run `python tools/gen_api_binding_cost_graph.py`.",
                file=sys.stderr,
            )
            return 1
        print(f"[OK] {OUTPUT_PATH.relative_to(ROOT).as_posix()} is in sync")
        return 0

    OUTPUT_PATH.write_text(rendered, encoding="utf-8")
    print(f"[OK] Wrote {OUTPUT_PATH.relative_to(ROOT).as_posix()}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
