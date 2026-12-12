#!/usr/bin/env python3
"""Pure-Python JSON Schema Draft 2020-12 validator & SBOM integrity verifier.

Validates all structured repository contracts against formal schemas under `schemas/`:
  - `schemas/mod.manifest.schema.json`   -> `examples/**/mod.json`, `extensions/**/mod.json`, `mods_builtin/**/mod.json`
  - `schemas/binding_profile.schema.json` -> `bindings/profiles/*.profile.json`
  - `schemas/sdk_idl.schema.json`        -> `sdk/idl/*.yaml`
  - `schemas/runtime_module.schema.json` -> `runtime/**/module.yaml`
  - `schemas/vendor_sbom.schema.json`    -> `third_party/SBOM.json` (+ live per-file SHA-256 verification)

Zero external Python dependencies (stdlib + `tools/mini_yaml.py`).
"""

from __future__ import annotations

import argparse
import hashlib
from importlib import resources
import json
import pathlib
import re
import sys
from typing import Any

TOOLS_DIR = pathlib.Path(__file__).resolve().parent
ROOT = TOOLS_DIR.parent
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import mini_yaml  # noqa: E402

SCHEMA_DRAFT_2020_12 = "https://json-schema.org/draft/2020-12/schema"


class ToolInstallationError(RuntimeError):
    """Raised when packaged tool schema resources are missing or corrupted."""


def _is_type(value: Any, expected: str) -> bool:
    if expected == "null":
        return value is None
    if expected == "boolean":
        return isinstance(value, bool)
    if expected == "integer":
        return isinstance(value, int) and not isinstance(value, bool)
    if expected == "number":
        return isinstance(value, (int, float)) and not isinstance(value, bool)
    if expected == "string":
        return isinstance(value, str)
    if expected == "array":
        return isinstance(value, list)
    if expected == "object":
        return isinstance(value, dict)
    return False


def _resolve_ref(root_schema: dict[str, Any], ref: str) -> dict[str, Any]:
    if not ref.startswith("#/"):
        raise ValueError(f"Only local JSON pointer $ref supported, got: {ref!r}")
    node: Any = root_schema
    for part in ref[2:].split("/"):
        key = part.replace("~1", "/").replace("~0", "~")
        if not isinstance(node, dict) or key not in node:
            raise ValueError(f"Unresolvable $ref pointer: {ref!r}")
        node = node[key]
    if not isinstance(node, dict):
        raise ValueError(f"$ref target is not a schema object: {ref!r}")
    return node


def validate_instance(
    value: Any,
    schema: dict[str, Any],
    *,
    root_schema: dict[str, Any] | None = None,
    path: str = "$",
) -> list[str]:
    """Validate `value` against a Draft 2020-12 JSON Schema subset; returns error list."""
    root = root_schema if root_schema is not None else schema
    errors: list[str] = []

    if "$ref" in schema:
        target = _resolve_ref(root, schema["$ref"])
        errors.extend(validate_instance(value, target, root_schema=root, path=path))
        return errors

    if "const" in schema:
        expected_const = schema["const"]
        if value != expected_const or type(value) is not type(expected_const):
            errors.append(f"{path}: expected const {expected_const!r}, got {value!r}")

    if "enum" in schema:
        allowed = schema["enum"]
        if not any(value == opt and type(value) is type(opt) for opt in allowed):
            errors.append(f"{path}: value {value!r} not in enum {allowed!r}")

    if "type" in schema:
        t = schema["type"]
        types = [t] if isinstance(t, str) else list(t)
        if not any(_is_type(value, exp) for exp in types):
            errors.append(f"{path}: expected type {'|'.join(types)}, got {type(value).__name__}")
            return errors

    if "oneOf" in schema:
        branch_errors = [
            validate_instance(value, sub, root_schema=root, path=path) for sub in schema["oneOf"]
        ]
        matches = sum(1 for errs in branch_errors if not errs)
        if matches != 1:
            non_empty = [errs for errs in branch_errors if errs]
            best = min(non_empty, key=len) if non_empty else []
            detail = best[0] if best else "branch mismatch"
            errors.append(f"{path}: expected exactly 1 matching oneOf branch, matched {matches} ({detail})")

    if "anyOf" in schema:
        branch_errors = [
            validate_instance(value, sub, root_schema=root, path=path) for sub in schema["anyOf"]
        ]
        if not any(not errs for errs in branch_errors):
            non_empty = [errs for errs in branch_errors if errs]
            best = min(non_empty, key=len) if non_empty else []
            detail = best[0] if best else "no branch matched"
            errors.append(f"{path}: value did not match anyOf ({detail})")

    if "allOf" in schema:
        for sub in schema["allOf"]:
            errors.extend(validate_instance(value, sub, root_schema=root, path=path))

    if isinstance(value, str):
        if "minLength" in schema and len(value) < schema["minLength"]:
            errors.append(f"{path}: string shorter than minLength {schema['minLength']}")
        if "maxLength" in schema and len(value) > schema["maxLength"]:
            errors.append(f"{path}: string longer than maxLength {schema['maxLength']}")
        if "pattern" in schema and re.search(schema["pattern"], value) is None:
            errors.append(f"{path}: string {value!r} does not match pattern {schema['pattern']!r}")

    if isinstance(value, (int, float)) and not isinstance(value, bool):
        if "minimum" in schema and value < schema["minimum"]:
            errors.append(f"{path}: value {value} < minimum {schema['minimum']}")
        if "maximum" in schema and value > schema["maximum"]:
            errors.append(f"{path}: value {value} > maximum {schema['maximum']}")

    if isinstance(value, list):
        if "minItems" in schema and len(value) < schema["minItems"]:
            errors.append(f"{path}: array length {len(value)} < minItems {schema['minItems']}")
        if "items" in schema and isinstance(schema["items"], dict):
            item_schema = schema["items"]
            for idx, item in enumerate(value):
                errors.extend(validate_instance(item, item_schema, root_schema=root, path=f"{path}[{idx}]"))

    if isinstance(value, dict):
        for req in schema.get("required", []):
            if req not in value:
                errors.append(f"{path}: missing required property '{req}'")
        for key, dependent in schema.get("dependentSchemas", {}).items():
            if key in value:
                for error in validate_instance(value, dependent, root_schema=root, path=path):
                    errors.append(f"{path}.{key}: {error}")
        props = schema.get("properties", {})
        addl = schema.get("additionalProperties", True)
        for key, prop_val in value.items():
            child_path = f"{path}.{key}"
            if key in props:
                errors.extend(validate_instance(prop_val, props[key], root_schema=root, path=child_path))
            elif addl is False:
                errors.append(f"{path}: unexpected additional property '{key}'")
            elif isinstance(addl, dict):
                errors.extend(validate_instance(prop_val, addl, root_schema=root, path=child_path))

    return errors


def load_schema(schema_rel: str) -> dict[str, Any]:
    relative = pathlib.PurePosixPath(schema_rel)
    if len(relative.parts) != 2 or relative.parent.name != "schemas" or not relative.name.endswith(".schema.json"):
        raise ValueError(f"Invalid schema resource: {schema_rel}")
    if TOOLS_DIR.name == "tools" and (ROOT / "pyproject.toml").is_file():
        schema_path = ROOT / schema_rel
    else:
        try:
            schema_path = resources.files("ark_schemas").joinpath(relative.name)
        except ModuleNotFoundError as exc:
            raise ToolInstallationError("Incomplete tool installation: missing ark_schemas") from exc
    if not schema_path.is_file():
        raise ToolInstallationError(f"Incomplete tool installation: missing resource {schema_rel}")
    try:
        data = json.loads(schema_path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise ToolInstallationError(f"Corrupted tool resource {schema_rel}: {exc}") from exc
    if not isinstance(data, dict) or data.get("$schema") != SCHEMA_DRAFT_2020_12:
        raise ToolInstallationError(f"Corrupted tool resource {schema_rel}: $schema must be '{SCHEMA_DRAFT_2020_12}'")
    if not data.get("$id") or not data.get("title"):
        raise ToolInstallationError(f"Corrupted tool resource {schema_rel}: missing $id or title")
    return data


def read_mod_manifest(path: pathlib.Path) -> dict[str, Any]:
    """Common structural and entry checks for loose directories and packages."""
    try:
        manifest = json.loads(path.read_text(encoding="utf-8"))
    except json.JSONDecodeError as exc:
        raise ValueError(f"Invalid JSON in {path.name}: {exc}") from exc
    if not isinstance(manifest, dict):
        raise ValueError(f"mod.json root must be a JSON object in {path}")
    errors = validate_instance(manifest, load_schema("schemas/mod.manifest.schema.json"))
    if errors:
        raise ValueError("mod.json schema validation failed: " + "; ".join(errors))
    entry = manifest.get("entry_script", manifest.get("entry", ""))
    if "wasm_entry" in manifest and ("native_entry" in manifest or entry.endswith((".so", ".dll", ".dylib"))):
        raise ValueError("wasm_entry and a native binary entry are mutually exclusive")
    return manifest


def verify_vendor_sbom_integrity(sbom_data: dict[str, Any]) -> list[str]:
    """Verify every vendored file under third_party/ matches SBOM.json digests."""
    errors: list[str] = []
    recorded: dict[str, tuple[int, str]] = {}
    for comp in sbom_data.get("components", []):
        for entry in comp.get("files", []):
            rel = entry["path"]
            if rel in recorded:
                errors.append(f"third_party/SBOM.json: duplicate file entry '{rel}'")
            recorded[rel] = (int(entry["bytes"]), str(entry["sha256"]))

    actual_files: set[str] = set()
    for lib_dir in sorted((ROOT / "third_party").iterdir()):
        if not lib_dir.is_dir():
            continue
        for p in sorted(lib_dir.rglob("*")):
            if p.is_file():
                actual_files.add(p.relative_to(ROOT).as_posix())

    missing_in_sbom = sorted(actual_files - set(recorded.keys()))
    extra_in_sbom = sorted(set(recorded.keys()) - actual_files)
    if missing_in_sbom:
        errors.append(f"third_party/SBOM.json missing vendored file(s): {', '.join(missing_in_sbom[:6])}")
    if extra_in_sbom:
        errors.append(f"third_party/SBOM.json references non-existent file(s): {', '.join(extra_in_sbom[:6])}")

    for rel, (expected_bytes, expected_sha) in sorted(recorded.items()):
        p = ROOT / rel
        if not p.is_file():
            continue
        raw = p.read_bytes()
        actual_sha = hashlib.sha256(raw).hexdigest()
        if len(raw) != expected_bytes or actual_sha != expected_sha:
            errors.append(
                f"third_party/SBOM.json digest mismatch for {rel}: "
                f"expected ({expected_bytes}B, {expected_sha[:12]}), got ({len(raw)}B, {actual_sha[:12]})"
            )
    return errors


def check_all_repo_contracts() -> tuple[dict[str, int], list[str]]:
    counts: dict[str, int] = {}
    errors: list[str] = []

    mod_schema = load_schema("schemas/mod.manifest.schema.json")
    profile_schema = load_schema("schemas/binding_profile.schema.json")
    idl_schema = load_schema("schemas/sdk_idl.schema.json")
    module_schema = load_schema("schemas/runtime_module.schema.json")
    sbom_schema = load_schema("schemas/vendor_sbom.schema.json")

    mod_files = [
        p
        for base in ("examples", "extensions", "mods_builtin")
        if (ROOT / base).is_dir()
        for p in sorted((ROOT / base).rglob("mod.json"))
    ]
    counts["mod_manifests"] = len(mod_files)
    for mf in mod_files:
        rel = mf.relative_to(ROOT).as_posix()
        data = json.loads(mf.read_text(encoding="utf-8"))
        for err in validate_instance(data, mod_schema):
            errors.append(f"{rel}: {err}")

    profile_files = sorted((ROOT / "bindings" / "profiles").glob("*.profile.json"))
    counts["binding_profiles"] = len(profile_files)
    for pf in profile_files:
        rel = pf.relative_to(ROOT).as_posix()
        data = json.loads(pf.read_text(encoding="utf-8"))
        for err in validate_instance(data, profile_schema):
            errors.append(f"{rel}: {err}")

    idl_files = sorted((ROOT / "sdk" / "idl").glob("*.yaml"))
    counts["sdk_idl"] = len(idl_files)
    for idl_f in idl_files:
        rel = idl_f.relative_to(ROOT).as_posix()
        data = mini_yaml.load_yaml(idl_f.read_text(encoding="utf-8"))
        for err in validate_instance(data, idl_schema):
            errors.append(f"{rel}: {err}")

    module_files = sorted((ROOT / "runtime").rglob("module.yaml"))
    counts["runtime_modules"] = len(module_files)
    for mod_f in module_files:
        rel = mod_f.relative_to(ROOT).as_posix()
        data = mini_yaml.load_yaml(mod_f.read_text(encoding="utf-8"))
        for err in validate_instance(data, module_schema):
            errors.append(f"{rel}: {err}")

    sbom_path = ROOT / "third_party" / "SBOM.json"
    counts["vendor_sbom"] = 1 if sbom_path.is_file() else 0
    if not sbom_path.is_file():
        errors.append("Missing third_party/SBOM.json")
    else:
        sbom_data = json.loads(sbom_path.read_text(encoding="utf-8"))
        for err in validate_instance(sbom_data, sbom_schema):
            errors.append(f"third_party/SBOM.json: {err}")
        errors.extend(verify_vendor_sbom_integrity(sbom_data))

    return counts, errors


def run_self_test() -> int:
    mod_schema = load_schema("schemas/mod.manifest.schema.json")
    profile_schema = load_schema("schemas/binding_profile.schema.json")
    idl_schema = load_schema("schemas/sdk_idl.schema.json")
    module_schema = load_schema("schemas/runtime_module.schema.json")
    sbom_schema = load_schema("schemas/vendor_sbom.schema.json")

    # 1. Manifest positive & negative checks
    valid_mod = {"manifest_version": 3, "id": "demo.ok", "version": "1.0.0", "abi_min": "2.0"}
    assert validate_instance(valid_mod, mod_schema) == []
    bare = {"id": "demo.budget", "version": "1.0.0"}
    for field, entry, path in [("lua_memory_limit_mb", "entry_script", "main.lua"),
                               ("wasm_memory_limit_mb", "wasm_entry", "main.wasm")]:
        assert validate_instance({**bare, field: 16}, mod_schema)
        assert not validate_instance({**bare, field: 16, entry: path}, mod_schema)
    assert validate_instance({**bare, "lua_memory_limit_mb": 16, "entry_script": "plugin.so"}, mod_schema)
    assert validate_instance({"id": "demo.bad", "version": "not-semver"}, mod_schema)
    assert validate_instance({**valid_mod, "unknown_key": True}, mod_schema)
    assert validate_instance({**valid_mod, "required_binding_keys": ["invalid_prefix:Foo"]}, mod_schema)

    # 2. Binding profile positive & negative checks
    valid_prof = {
        "schema_version": 2,
        "profile_id": "android-arm64-demo",
        "platform": "android-arm64",
        "arch": "arm64-v8a",
        "build_id": "0" * 40,
        "game_version": "7.3.1",
        "rtti_aliases": {},
        "platform_symbols": {},
        "vtable_slots": {"SlotA": 2},
        "struct_offsets": {"OffA": 16},
        "symbols": {"SymA": {"rva": "0x1000", "bytes": "fd 7b bf a9"}},
        "code_patches": {},
    }
    assert validate_instance(valid_prof, profile_schema) == []
    assert validate_instance({**valid_prof, "schema_version": 99}, profile_schema)
    assert validate_instance({**valid_prof, "build_id": "not-hex"}, profile_schema)
    assert validate_instance({**valid_prof, "extra_field": 1}, profile_schema)

    # 3. Runtime module / library target positive & negative checks
    valid_rt = {
        "schema_version": 1,
        "id": "demo_mod",
        "kind": "kernel",
        "layer": "kernel",
        "domain_tier": "mechanism",
        "factory": "create_demo_mod_module",
        "sources": ["demo.cpp"],
        "provides_ports": ["IDemoPort"],
    }
    valid_infra = {
        "schema_version": 1,
        "id": "demo_infra",
        "kind": "library",
        "layer": "infra",
        "domain_tier": "mechanism",
        "cmake_target": "ark_demo_infra",
        "sources": ["demo.cpp"],
    }
    assert validate_instance(valid_rt, module_schema) == []
    assert validate_instance({**valid_rt, "core_facets": ["hook", "rtti"], "optional_ports": ["IOtherPort"], "optional_script_debug": True}, module_schema) == []
    assert validate_instance({**valid_rt, "provided_capabilities": ["demo_cap"], "capability_binding_keys": {"demo_cap": ["symbol:Foo::bar"]}}, module_schema) == []
    assert validate_instance({**valid_rt, "lua_registrars": ["demo_ns", "demo_extra"]}, module_schema) == []
    assert validate_instance(valid_infra, module_schema) == []
    assert validate_instance({**valid_rt, "kind": "plugin"}, module_schema)
    assert validate_instance({**valid_rt, "layer": "unknown_layer"}, module_schema)
    assert validate_instance({**valid_rt, "domain_tier": "unknown_tier"}, module_schema)
    assert validate_instance({**valid_rt, "provides_ports": ["NotAPort"]}, module_schema)
    assert validate_instance({**valid_rt, "core_facets": ["not_a_facet"]}, module_schema)
    assert validate_instance({**valid_rt, "capability_binding_keys": {"demo_cap": ["bogus:Foo"]}}, module_schema)
    assert validate_instance({**valid_rt, "lua_registrars": ["InvalidCamel"]}, module_schema)

    # 4. SDK IDL positive & negative checks
    valid_idl = {"domain": "demo", "summary": "Demo domain"}
    assert validate_instance(valid_idl, idl_schema) == []
    assert validate_instance({"domain": "demo", "summary": "Bad", "bogus": 1}, idl_schema)

    # 5. SBOM schema negative check
    assert validate_instance({"sbom_format": "wrong", "schema_version": 1}, sbom_schema)

    counts, errs = check_all_repo_contracts()
    assert not errs, f"Live repository schema validation failed: {errs[:5]}"
    assert counts["mod_manifests"] >= 12 and counts["runtime_modules"] > 0
    print("JSON Schema validator & SBOM integrity self-test: PASS")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--check", action="store_true", help="Validate all repository files against schemas/")
    ap.add_argument("--self-test", action="store_true", help="Run synthetic positive/negative schema tests")
    args = ap.parse_args()

    if args.self_test:
        return run_self_test()

    counts, errors = check_all_repo_contracts()
    if errors:
        for err in errors[:30]:
            print(f"[FAIL] {err}", file=sys.stderr)
        if len(errors) > 30:
            print(f"... ({len(errors) - 30} more errors)", file=sys.stderr)
        return 1

    print(
        f"[PASS] JSON Schema (Draft 2020-12) validation: "
        f"{counts['mod_manifests']} mod manifests, {counts['binding_profiles']} profiles, "
        f"{counts['sdk_idl']} IDL files, {counts['runtime_modules']} module manifests, "
        f"{counts['vendor_sbom']} vendor SBOM verified"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
