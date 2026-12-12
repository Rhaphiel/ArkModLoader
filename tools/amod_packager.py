#!/usr/bin/env python3
"""
ArkModLoader Signed `.amod` Package & Repository Index CLI (M8.11).

Zero external dependencies — implements pure-Python RFC 8032 Ed25519 signing/verification
plus SHA-256 package inventory & signed Repository Index v1 generation.

Commands:
  python tools/amod_packager.py keygen --key-id ark-dev-1 --out-dir ./keys [--allow-native] [--allow-profiles]
  python tools/amod_packager.py pack --mod-dir extensions/replay --out ark.replay.amod --key ./keys/ark-dev-1.priv.json
  python tools/amod_packager.py pack-profile --profile bindings/profiles/android-arm64-831159a0.profile.json --out profile-831159a0.amod --key ./keys/ark-dev-1.priv.json
  python tools/amod_packager.py verify ark.replay.amod [--pubkey ./keys/ark-dev-1.pub.json]
  python tools/amod_packager.py index --packages-dir ./dist --base-url https://mods.example.org/repo --out index.json --key ./keys/ark-dev-1.priv.json
  python tools/amod_packager.py --self-test
"""

from __future__ import annotations

import argparse
import hashlib
import json
import secrets
import sys
import tempfile
import urllib.parse
import zipfile
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

_TOOLS_DIR = Path(__file__).resolve().parent
if str(_TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(_TOOLS_DIR))

import validate_schemas  # noqa: E402
import wasm_project  # noqa: E402
from sprite_atlas import (  # noqa: E402
    build_mod_spritesheets,
    make_solid_rgba_png,
    validate_atlas_bundle,
)

AMOD_SIG_DOMAIN = b"ARK-AMOD-SIG-V1\n"
REPO_SIG_DOMAIN = b"ARK-REPO-INDEX-V1\n"


# =============================================================================
# Pure Python RFC 8032 Ed25519 (verified against RFC 8032 §7.1 vectors 1..3)
# =============================================================================

_P = 2**255 - 19
_L = 2**252 + 27742317777372353535851937790883648493
_D = (-121665 * pow(121666, _P - 2, _P)) % _P
_I = pow(2, (_P - 1) // 4, _P)


def _ed_recover_x(y: int, sign: int) -> Optional[int]:
    if y >= _P:
        return None
    x2 = ((y * y - 1) * pow(_D * y * y + 1, _P - 2, _P)) % _P
    if x2 == 0:
        return None if sign else 0
    x = pow(x2, (_P + 3) // 8, _P)
    if (x * x - x2) % _P != 0:
        x = (x * _I) % _P
    if (x * x - x2) % _P != 0:
        return None
    if (x & 1) != sign:
        x = _P - x
    return x


_BY = (4 * pow(5, _P - 2, _P)) % _P
_BX = _ed_recover_x(_BY, 0)
assert _BX is not None
_B = (_BX, _BY, 1, (_BX * _BY) % _P)
_NEUTRAL = (0, 1, 1, 0)


def _pt_add(p: Tuple[int, int, int, int], q: Tuple[int, int, int, int]) -> Tuple[int, int, int, int]:
    x1, y1, z1, t1 = p
    x2, y2, z2, t2 = q
    a = ((y1 - x1) * (y2 - x2)) % _P
    b = ((y1 + x1) * (y2 + x2)) % _P
    c = (2 * t1 * t2 * _D) % _P
    d = (2 * z1 * z2) % _P
    e = (b - a) % _P
    f = (d - c) % _P
    g = (d + c) % _P
    h = (b + a) % _P
    return ((e * f) % _P, (g * h) % _P, (f * g) % _P, (e * h) % _P)


def _pt_mul(s: int, p: Tuple[int, int, int, int]) -> Tuple[int, int, int, int]:
    r = _NEUTRAL
    q = p
    while s > 0:
        if s & 1:
            r = _pt_add(r, q)
        q = _pt_add(q, q)
        s >>= 1
    return r


def _pt_encode(p: Tuple[int, int, int, int]) -> bytes:
    x, y, z, _ = p
    zi = pow(z, _P - 2, _P)
    x = (x * zi) % _P
    y = (y * zi) % _P
    return (y | ((x & 1) << 255)).to_bytes(32, "little")


def _pt_decode(b: bytes) -> Optional[Tuple[int, int, int, int]]:
    if len(b) != 32:
        return None
    y = int.from_bytes(b, "little")
    sign = (y >> 255) & 1
    y &= (1 << 255) - 1
    x = _ed_recover_x(y, sign)
    if x is None:
        return None
    return (x, y, 1, (x * y) % _P)


def _ed_clamp(digest32: bytes) -> int:
    a = bytearray(digest32)
    a[0] &= 248
    a[31] &= 127
    a[31] |= 64
    return int.from_bytes(a, "little")


def ed25519_public_key(seed: bytes) -> bytes:
    if len(seed) != 32:
        raise ValueError("Ed25519 seed must be 32 bytes")
    h = hashlib.sha512(seed).digest()
    s = _ed_clamp(h[:32])
    return _pt_encode(_pt_mul(s, _B))


def ed25519_sign(seed: bytes, msg: bytes) -> bytes:
    if len(seed) != 32:
        raise ValueError("Ed25519 seed must be 32 bytes")
    h = hashlib.sha512(seed).digest()
    s = _ed_clamp(h[:32])
    prefix = h[32:]
    pub = _pt_encode(_pt_mul(s, _B))
    r = int.from_bytes(hashlib.sha512(prefix + msg).digest(), "little") % _L
    r_enc = _pt_encode(_pt_mul(r, _B))
    k = int.from_bytes(hashlib.sha512(r_enc + pub + msg).digest(), "little") % _L
    sig_s = (r + k * s) % _L
    return r_enc + sig_s.to_bytes(32, "little")


def ed25519_verify(sig: bytes, msg: bytes, pub: bytes) -> bool:
    if len(sig) != 64 or len(pub) != 32:
        return False
    r_pt = _pt_decode(sig[:32])
    a_pt = _pt_decode(pub)
    if r_pt is None or a_pt is None:
        return False
    s_int = int.from_bytes(sig[32:], "little")
    if s_int >= _L:
        return False
    k = int.from_bytes(hashlib.sha512(sig[:32] + pub + msg).digest(), "little") % _L
    lhs = _pt_mul(s_int, _B)
    rhs = _pt_add(r_pt, _pt_mul(k, a_pt))
    return _pt_encode(lhs) == _pt_encode(rhs)


# =============================================================================
# Package & Repository Helpers
# =============================================================================

def is_allowed_repo_url(url: str) -> bool:
    parsed = urllib.parse.urlparse(url)
    if parsed.scheme.lower() not in ("https", "http", "file"):
        return False
    host = (parsed.hostname or "").lower()
    if parsed.scheme.lower() != "file" and not host:
        return False
    if host == "lowiro.com" or host.endswith(".lowiro.com"):
        return False
    return True


def canonical_json_bytes(obj: Any) -> bytes:
    return json.dumps(obj, separators=(",", ":"), ensure_ascii=False).encode("utf-8")


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def cmd_keygen(
    key_id: str,
    publisher: str,
    out_dir: Path,
    allow_native: bool,
    allow_profiles: bool = False,
) -> Tuple[Path, Path]:
    out_dir.mkdir(parents=True, exist_ok=True)
    seed = secrets.token_bytes(32)
    pub = ed25519_public_key(seed)
    priv_path = out_dir / f"{key_id}.priv.json"
    pub_path = out_dir / f"{key_id}.pub.json"
    priv_doc = {
        "algorithm": "ed25519",
        "key_id": key_id,
        "publisher": publisher,
        "seed": seed.hex(),
        "public_key": pub.hex(),
        "allow_native_code": allow_native,
        "allow_binding_profiles": allow_profiles,
    }
    pub_doc = {
        "algorithm": "ed25519",
        "key_id": key_id,
        "publisher": publisher,
        "public_key": pub.hex(),
        "allow_native_code": allow_native,
        "allow_binding_profiles": allow_profiles,
    }
    priv_path.write_text(json.dumps(priv_doc, indent=2) + "\n", encoding="utf-8")
    pub_path.write_text(json.dumps(pub_doc, indent=2) + "\n", encoding="utf-8")
    return priv_path, pub_path


def _is_allowed_profile_payload_path(rel: str) -> bool:
    low = rel.lower()
    return low.endswith((".profile.json", ".facts.json", ".md", ".txt"))


def _write_signed_amod(
    out_amod: Path,
    package_doc: Dict[str, Any],
    payload_map: Dict[str, bytes],
    key_doc: Dict[str, Any],
    compress: bool = False,
) -> Dict[str, Any]:
    key_id = str(key_doc["key_id"])
    seed = bytes.fromhex(str(key_doc["seed"]))
    pub_hex = ed25519_public_key(seed).hex()

    package_bytes = canonical_json_bytes(package_doc)
    sig_bytes = ed25519_sign(seed, AMOD_SIG_DOMAIN + package_bytes)
    sig_doc = {
        "algorithm": "ed25519",
        "key_id": key_id,
        "public_key": pub_hex,
        "package_sha256": sha256_bytes(package_bytes),
        "signature": sig_bytes.hex(),
    }
    sig_bytes_json = canonical_json_bytes(sig_doc)

    out_amod.parent.mkdir(parents=True, exist_ok=True)
    comp = zipfile.ZIP_DEFLATED if compress else zipfile.ZIP_STORED
    with zipfile.ZipFile(out_amod, "w", compression=comp) as zf:
        for rel in sorted(payload_map.keys()):
            zi = zipfile.ZipInfo(rel, date_time=(2026, 1, 1, 0, 0, 0))
            zi.compress_type = comp
            zf.writestr(zi, payload_map[rel])
        for meta_rel, meta_bytes in (
            ("AMOD-META/package.json", package_bytes),
            ("AMOD-META/signature.json", sig_bytes_json),
        ):
            zi = zipfile.ZipInfo(meta_rel, date_time=(2026, 1, 1, 0, 0, 0))
            zi.compress_type = zipfile.ZIP_STORED
            zf.writestr(zi, meta_bytes)
    return package_doc


def pack_profile_amod(
    profile_path: Path,
    out_amod: Path,
    key_doc: Dict[str, Any],
    version: str = "1.0.0",
    loader_api: str = "^1.0.0",
    publisher: str = "",
    facts_path: Optional[Path] = None,
    package_id: str = "",
    name: str = "",
    compress: bool = False,
) -> Dict[str, Any]:
    if not profile_path.is_file():
        raise FileNotFoundError(f"Missing binding profile: {profile_path}")
    prof_bytes = profile_path.read_bytes()
    prof_doc = json.loads(prof_bytes.decode("utf-8"))
    if "review_required" in prof_doc:
        raise ValueError("Binding profile draft requires review")
    if int(prof_doc.get("schema_version", 0)) != 2:
        raise ValueError("BindingProfile schema_version must be 2")
    platform = str(prof_doc.get("platform", "")).strip()
    arch = str(prof_doc.get("arch", "")).strip()
    build_id = str(prof_doc.get("build_id", "")).strip().lower()
    profile_id = str(prof_doc.get("profile_id", "")).strip()
    game_version = str(prof_doc.get("game_version", "")).strip()
    if not platform or not arch or len(build_id) < 16 or not profile_id:
        raise ValueError("BindingProfile must declare valid platform, arch, build_id, and profile_id")
    if not isinstance(prof_doc.get("symbols"), dict) or not prof_doc["symbols"]:
        raise ValueError("BindingProfile must contain a non-empty symbols map")

    profile_rel = f"profiles/{profile_id}.profile.json"
    payload_map: Dict[str, bytes] = {profile_rel: prof_bytes}
    if facts_path is not None:
        if not facts_path.is_file():
            raise FileNotFoundError(f"Missing facts snapshot: {facts_path}")
        payload_map[f"profiles/{profile_id}.facts.json"] = facts_path.read_bytes()

    files_inventory: Dict[str, Dict[str, Any]] = {
        rel: {"size": len(data), "sha256": sha256_bytes(data)}
        for rel, data in sorted(payload_map.items())
    }
    key_id = str(key_doc["key_id"])
    pub_name = publisher or str(key_doc.get("publisher", "ark.official"))
    pkg_id = package_id or f"ark.profile.{profile_id}"
    pkg_name = name or f"Ark Binding Profile ({profile_id})"

    package_doc: Dict[str, Any] = {
        "amod_schema": 1,
        "package_type": "profile",
        "id": pkg_id,
        "name": pkg_name,
        "version": version,
        "loader_api": loader_api,
        "publisher": pub_name,
        "key_id": key_id,
        "native_abi": arch,
        "permissions": [],
        "dependencies": [],
        "profile_target": {
            "platform": platform,
            "arch": arch,
            "build_id": build_id,
            "profile_id": profile_id,
            "game_version": game_version,
            "profile_file": profile_rel,
        },
        "files": files_inventory,
    }
    return _write_signed_amod(out_amod, package_doc, payload_map, key_doc, compress=compress)


def pack_amod(
    mod_dir: Path,
    out_amod: Path,
    key_doc: Dict[str, Any],
    publisher: str = "",
    native_abi: str = "",
    extra_files: Optional[Dict[str, Path]] = None,
    compress: bool = False,
    *,
    pack_spritesheets: bool = True,
    auto_spritesheets: bool = False,
    auto_sprite_threshold: int = 256,
    max_atlas_size: int = 2048,
    atlas_padding: int = 2,
    keep_source_sprites: bool = False,
) -> Dict[str, Any]:
    mod_json_path = mod_dir / "mod.json"
    if not mod_json_path.is_file():
        raise FileNotFoundError(f"Missing mod.json in {mod_dir}")
    manifest = validate_schemas.read_mod_manifest(mod_json_path)
    if int(manifest.get("manifest_version", 1)) < 2:
        raise ValueError(".amod requires Manifest v2 (manifest_version >= 2)")
    mod_id = str(manifest.get("id", ""))
    version = str(manifest.get("version", ""))
    loader_api = str(manifest.get("loader_api", ""))
    if not mod_id or not version or not loader_api:
        raise ValueError("mod.json must define id, version, and loader_api")

    perms = sorted({str(p) for p in manifest.get("permissions", []) if str(p)})
    deps = manifest.get("dependencies", [])

    # Collect payload files deterministically (excluding AMOD-META and dotfiles)
    payload_map: Dict[str, bytes] = {}
    for p in sorted(mod_dir.rglob("*")):
        if not p.is_file():
            continue
        rel = p.relative_to(mod_dir).as_posix()
        if rel.startswith("AMOD-META/") or rel.startswith("."):
            continue
        payload_map[rel] = p.read_bytes()

    if extra_files:
        for rel, src_path in sorted(extra_files.items()):
            payload_map[rel] = src_path.read_bytes()

    if "wasm_entry" in manifest:
        wasm_entry = wasm_project.entry_path(manifest["wasm_entry"])
        if wasm_entry not in payload_map:
            raise ValueError(f"Missing WebAssembly payload {wasm_entry}; run ark build first")
        wasm_project.validate_binary(payload_map[wasm_entry])

    spritesheets_index_rel: Optional[str] = None
    if pack_spritesheets and (manifest.get("spritesheets") or auto_spritesheets):
        atlas_res = build_mod_spritesheets(
            mod_id,
            manifest,
            payload_map,
            auto_scan=auto_spritesheets,
            auto_max_dim=auto_sprite_threshold,
            max_size=max_atlas_size,
            padding=atlas_padding,
            keep_sources=keep_source_sprites,
        )
        if atlas_res.atlas_count > 0:
            for consumed in atlas_res.consumed_sources:
                payload_map.pop(consumed, None)
            payload_map.update(atlas_res.generated_files)
            spritesheets_index_rel = atlas_res.index_rel_path

    files_inventory: Dict[str, Dict[str, Any]] = {}
    for rel in sorted(payload_map.keys()):
        data = payload_map[rel]
        files_inventory[rel] = {"size": len(data), "sha256": sha256_bytes(data)}

    key_id = str(key_doc["key_id"])
    seed = bytes.fromhex(str(key_doc["seed"]))
    pub = ed25519_public_key(seed)
    pub_hex = pub.hex()
    pub_name = publisher or str(key_doc.get("publisher", "community"))

    package_doc: Dict[str, Any] = {
        "amod_schema": 1,
        "id": mod_id,
        "name": str(manifest.get("name", mod_id)),
        "version": version,
        "loader_api": loader_api,
        "publisher": pub_name,
        "key_id": key_id,
        "native_abi": native_abi,
        "permissions": perms,
        "dependencies": deps,
        "files": files_inventory,
    }
    if spritesheets_index_rel is not None:
        package_doc["spritesheets_index"] = spritesheets_index_rel
    package_bytes = canonical_json_bytes(package_doc)
    sig_bytes = ed25519_sign(seed, AMOD_SIG_DOMAIN + package_bytes)
    sig_doc = {
        "algorithm": "ed25519",
        "key_id": key_id,
        "public_key": pub_hex,
        "package_sha256": sha256_bytes(package_bytes),
        "signature": sig_bytes.hex(),
    }
    sig_bytes_json = canonical_json_bytes(sig_doc)

    out_amod.parent.mkdir(parents=True, exist_ok=True)
    comp = zipfile.ZIP_DEFLATED if compress else zipfile.ZIP_STORED
    with zipfile.ZipFile(out_amod, "w", compression=comp) as zf:
        for rel in sorted(payload_map.keys()):
            zi = zipfile.ZipInfo(rel, date_time=(2026, 1, 1, 0, 0, 0))
            zi.compress_type = comp
            zf.writestr(zi, payload_map[rel])
        for meta_rel, meta_bytes in (
            ("AMOD-META/package.json", package_bytes),
            ("AMOD-META/signature.json", sig_bytes_json),
        ):
            zi = zipfile.ZipInfo(meta_rel, date_time=(2026, 1, 1, 0, 0, 0))
            zi.compress_type = zipfile.ZIP_STORED
            zf.writestr(zi, meta_bytes)

    return package_doc


def read_revocations(path: Path | None) -> tuple[set[str], set[str]]:
    if path is None:
        return set(), set()
    with path.open("rb") as stream:
        raw = stream.read(256 * 1024 + 1)
    if len(raw) > 256 * 1024:
        raise ValueError("AMOD revocations exceed size limit")
    doc = json.loads(raw)
    if not isinstance(doc, dict) or isinstance(doc.get("schema_version"), bool) or doc.get("schema_version") != 1:
        raise ValueError("Invalid local AMOD revocations (expected schema version 1)")
    ids, keys = doc.get("key_ids"), doc.get("public_keys")
    if not isinstance(ids, list) or not all(isinstance(item, str) and 0 < len(item.encode()) <= 128 for item in ids):
        raise ValueError("Invalid revoked key_ids")
    if not isinstance(keys, list) or not all(
        isinstance(item, str) and len(item) == 64 and all(c in "0123456789abcdefABCDEF" for c in item) for item in keys
    ):
        raise ValueError("Invalid revoked public_keys")
    return set(ids), {item.lower() for item in keys}


def read_public_keyring(paths: list[Path]) -> dict[str, str]:
    keys = {}
    for path in paths:
        doc = json.loads(path.read_text(encoding="utf-8"))
        key_id, public_key = doc["key_id"], doc["public_key"].lower()
        if not key_id or len(public_key) != 64 or any(c not in "0123456789abcdef" for c in public_key):
            raise ValueError("Invalid AMOD public key document")
        if keys.setdefault(key_id, public_key) != public_key:
            raise ValueError(f"Conflicting public keys for key_id {key_id!r}")
    return keys


def verify_amod(
    amod_path: Path, expected_pubkey_hex: str = "", *, trusted_keys: dict[str, str] | None = None,
    revocations: Path | None = None,
) -> Dict[str, Any]:
    revoked_ids, revoked_keys = read_revocations(revocations)
    if trusted_keys:
        revoked_keys.update(trusted_keys[key_id].lower() for key_id in revoked_ids if key_id in trusted_keys)
    with zipfile.ZipFile(amod_path, "r") as zf:
        names = set(zf.namelist())
        if "AMOD-META/package.json" not in names or "AMOD-META/signature.json" not in names:
            raise ValueError("Missing AMOD-META/package.json or signature.json")
        pkg_bytes = zf.read("AMOD-META/package.json")
        sig_doc = json.loads(zf.read("AMOD-META/signature.json").decode("utf-8"))
        if sig_doc.get("algorithm") != "ed25519":
            raise ValueError("Unsupported signature algorithm")
        pub_hex = str(sig_doc["public_key"]).lower()
        key_id = sig_doc.get("key_id")
        if not isinstance(key_id, str) or not key_id:
            raise ValueError("Missing signing key_id")
        if key_id in revoked_ids or pub_hex in revoked_keys:
            raise ValueError("AMOD signing key is locally revoked")
        if trusted_keys is not None and trusted_keys.get(key_id, "").lower() != pub_hex:
            raise ValueError("Public key does not match trusted keyring entry")
        if expected_pubkey_hex and pub_hex != expected_pubkey_hex.lower():
            raise ValueError("Public key does not match trusted publisher key")
        if sig_doc.get("package_sha256", "").lower() != sha256_bytes(pkg_bytes):
            raise ValueError("package_sha256 mismatch")
        if not ed25519_verify(bytes.fromhex(sig_doc["signature"]), AMOD_SIG_DOMAIN + pkg_bytes, bytes.fromhex(pub_hex)):
            raise ValueError("Ed25519 signature verification failed")

        pkg_doc = json.loads(pkg_bytes.decode("utf-8"))
        if pkg_doc.get("key_id") != key_id:
            raise ValueError("Signing key_id does not match signed metadata")
        files_map = pkg_doc.get("files", {})
        payload_names = {n for n in names if not n.startswith("AMOD-META/") and not n.endswith("/")}
        if payload_names != set(files_map.keys()):
            raise ValueError("Payload file list does not match signed AMOD-META/package.json")
        for rel, meta in files_map.items():
            raw = zf.read(rel)
            if len(raw) != int(meta["size"]) or sha256_bytes(raw) != str(meta["sha256"]).lower():
                raise ValueError(f"File integrity mismatch for {rel}")
        pkg_type = str(pkg_doc.get("package_type", "mod")).lower()
        if pkg_type not in ("mod", "profile"):
            raise ValueError(f"Unsupported package_type: {pkg_type}")
        if pkg_type == "profile":
            target = pkg_doc.get("profile_target")
            if not isinstance(target, dict):
                raise ValueError("Profile .amod missing profile_target")
            pfile = str(target.get("profile_file", ""))
            if pfile not in files_map or not pfile.lower().endswith(".profile.json"):
                raise ValueError("Profile .amod profile_target.profile_file missing from inventory")
            prof_files = [r for r in files_map if r.lower().endswith(".profile.json")]
            if len(prof_files) != 1:
                raise ValueError("Profile .amod must contain exactly one .profile.json")
            for rel in files_map:
                if not _is_allowed_profile_payload_path(rel):
                    raise ValueError(f"Disallowed payload file in profile .amod: {rel}")
            prof_doc = json.loads(zf.read(pfile).decode("utf-8"))
            if (
                str(prof_doc.get("platform", "")) != str(target.get("platform", ""))
                or str(prof_doc.get("arch", "")) != str(target.get("arch", ""))
                or str(prof_doc.get("build_id", "")).lower() != str(target.get("build_id", "")).lower()
                or str(prof_doc.get("profile_id", "")) != str(target.get("profile_id", ""))
            ):
                raise ValueError("Bundled BindingProfile target metadata disagrees with profile_target")
        else:
            ss_idx = pkg_doc.get("spritesheets_index")
            if ss_idx is not None:
                if not isinstance(ss_idx, str) or ss_idx not in files_map:
                    raise ValueError("spritesheets_index missing from signed .amod inventory")
                ss_doc = json.loads(zf.read(ss_idx).decode("utf-8"))
                mod_id = str(pkg_doc.get("id", ""))
                expected_prefix = f"{mod_id}/"
                if ss_doc.get("mod_id") != mod_id or ss_doc.get("virtual_prefix") != expected_prefix:
                    raise ValueError("spritesheets.json mod_id/virtual_prefix mismatch")
                for atlas in ss_doc.get("atlases", []):
                    plist_rel = str(atlas.get("plist", ""))
                    tex_rel = str(atlas.get("texture", ""))
                    if plist_rel not in files_map or tex_rel not in files_map:
                        raise ValueError(f"Atlas files missing from inventory: {plist_rel}, {tex_rel}")
                    atlas_errs = validate_atlas_bundle(
                        zf.read(plist_rel), zf.read(tex_rel), expected_prefix=expected_prefix
                    )
                    if atlas_errs:
                        raise ValueError(f"Invalid bundled spritesheet {plist_rel}: {'; '.join(atlas_errs)}")
        return pkg_doc


def build_repository_index(
    packages_dir: Path,
    base_url: str,
    repo_id: str,
    repo_name: str,
    key_doc: Optional[Dict[str, Any]] = None,
) -> Dict[str, Any]:
    if not is_allowed_repo_url(base_url):
        raise ValueError(f"Forbidden repository base URL (official *.lowiro.com hosts prohibited): {base_url}")
    base = base_url.rstrip("/")
    entries: List[Dict[str, Any]] = []
    for amod in sorted(packages_dir.glob("*.amod")):
        pkg_doc = verify_amod(amod)
        raw_bytes = amod.read_bytes()
        entry: Dict[str, Any] = {
            "package_type": pkg_doc.get("package_type", "mod"),
            "id": pkg_doc["id"],
            "name": pkg_doc.get("name", pkg_doc["id"]),
            "version": pkg_doc["version"],
            "loader_api": pkg_doc["loader_api"],
            "permissions": pkg_doc.get("permissions", []),
            "dependencies": pkg_doc.get("dependencies", []),
            "native_abi": pkg_doc.get("native_abi", ""),
            "publisher": pkg_doc.get("publisher", ""),
            "key_id": pkg_doc.get("key_id", ""),
            "download_url": f"{base}/{amod.name}",
            "sha256": sha256_bytes(raw_bytes),
            "size_bytes": len(raw_bytes),
        }
        if entry["package_type"] == "profile" and isinstance(pkg_doc.get("profile_target"), dict):
            entry["profile_target"] = pkg_doc["profile_target"]
        entries.append(entry)
    index_doc: Dict[str, Any] = {
        "repo_schema": 1,
        "repository_id": repo_id,
        "name": repo_name,
        "base_url": base,
        "packages": entries,
    }
    if key_doc:
        seed = bytes.fromhex(str(key_doc["seed"]))
        pub_hex = ed25519_public_key(seed).hex()
        body = canonical_json_bytes(index_doc)
        sig = ed25519_sign(seed, REPO_SIG_DOMAIN + body).hex()
        index_doc["signature"] = {
            "algorithm": "ed25519",
            "key_id": str(key_doc["key_id"]),
            "public_key": pub_hex,
            "signature": sig,
        }
    return index_doc


def run_self_test() -> int:
    # 1. Official RFC 8032 §7.1 Ed25519 Test Vectors 1, 2, 3
    vectors = [
        (
            "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",
            "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a",
            "",
            "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
            "5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b",
        ),
        (
            "4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb",
            "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c",
            "72",
            "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da"
            "085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00",
        ),
        (
            "c5aa8df43f9f837bedb7442f31dcb7b166d38535076f094b85ce3a2e0b4458f7",
            "fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025",
            "af82",
            "6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac"
            "18ff9b538d16f290ae67f760984dc6594a7c15e9716ed28dc027beceea1ec40a",
        ),
    ]
    for seed_hex, pub_hex, msg_hex, sig_hex in vectors:
        seed = bytes.fromhex(seed_hex)
        msg = bytes.fromhex(msg_hex)
        assert ed25519_public_key(seed).hex() == pub_hex
        sig = ed25519_sign(seed, msg)
        assert sig.hex() == sig_hex
        assert ed25519_verify(sig, msg, bytes.fromhex(pub_hex))
        bad_sig = bytes([sig[0] ^ 1]) + sig[1:]
        assert not ed25519_verify(bad_sig, msg, bytes.fromhex(pub_hex))

    # 2. End-to-end .amod pack, verify, tamper rejection & repository index
    with tempfile.TemporaryDirectory(prefix="ark_amod_test_") as td:
        tmp = Path(td)
        priv_p, pub_p = cmd_keygen("ark-test-1", "ark.official", tmp / "keys", allow_native=True)
        key_doc = json.loads(priv_p.read_text(encoding="utf-8"))
        pub_doc = json.loads(pub_p.read_text(encoding="utf-8"))

        mod_dir = tmp / "sample_mod"
        mod_dir.mkdir()
        (mod_dir / "mod.json").write_text(
            json.dumps(
                {
                    "manifest_version": 2,
                    "id": "ark.sample_ext",
                    "name": "Sample Signed Package",
                    "version": "1.0.0",
                    "loader_api": "^1.0.0",
                    "entry_script": "main.lua",
                    "permissions": ["hud_overlay"],
                }
            ),
            encoding="utf-8",
        )
        (mod_dir / "main.lua").write_text("ark.log('hello amod')\n", encoding="utf-8")

        dist_dir = tmp / "dist"
        amod_file = dist_dir / "ark.sample_ext-1.0.0.amod"
        pack_amod(mod_dir, amod_file, key_doc, publisher="ark.official")
        verified = verify_amod(amod_file, expected_pubkey_hex=pub_doc["public_key"])
        assert verified["id"] == "ark.sample_ext"

        next_priv, next_pub = cmd_keygen("ark-test-2", "ark.official", tmp / "keys", allow_native=True)
        rotated_file = tmp / "rotated.amod"
        pack_amod(mod_dir, rotated_file, json.loads(next_priv.read_bytes()), publisher="ark.official")
        keyring = read_public_keyring([pub_p, next_pub])
        assert verify_amod(amod_file, trusted_keys=keyring)["key_id"] == "ark-test-1"
        assert verify_amod(rotated_file, trusted_keys=keyring)["key_id"] == "ark-test-2"
        deny = tmp / "amod_revocations.json"
        deny.write_text('{"schema_version":1,"key_ids":["ark-test-1"],"public_keys":[]}', encoding="utf-8")
        try:
            verify_amod(amod_file, trusted_keys=keyring, revocations=deny)
        except ValueError as error:
            assert "locally revoked" in str(error)
        else:
            raise AssertionError("Revoked AMOD signing key accepted")
        assert verify_amod(rotated_file, trusted_keys=keyring, revocations=deny)["key_id"] == "ark-test-2"

        # Tamper detection: corrupt a byte in main.lua inside a copy
        tampered = tmp / "tampered.amod"
        with zipfile.ZipFile(amod_file, "r") as zin, zipfile.ZipFile(tampered, "w") as zout:
            for item in zin.infolist():
                data = zin.read(item.filename)
                if item.filename == "main.lua":
                    data = b"ark.log('TAMPERED')\n"
                zout.writestr(item, data)
        tamper_caught = False
        try:
            verify_amod(tampered, expected_pubkey_hex=pub_doc["public_key"])
        except ValueError:
            tamper_caught = True
        assert tamper_caught, "Tampered .amod must fail verification"

        # 3. Signed BindingProfile .amod (M9.7) + mixed mod/profile repository index
        priv_prof_p, pub_prof_p = cmd_keygen(
            "ark-profile-1", "ark.official", tmp / "keys", allow_native=False, allow_profiles=True
        )
        prof_key_doc = json.loads(priv_prof_p.read_text(encoding="utf-8"))
        prof_pub_doc = json.loads(pub_prof_p.read_text(encoding="utf-8"))
        assert prof_pub_doc["allow_binding_profiles"] is True

        sample_profile = tmp / "android-arm64-831159a0.profile.json"
        sample_profile.write_text(
            json.dumps(
                {
                    "schema_version": 2,
                    "profile_id": "android-arm64-831159a0",
                    "platform": "android-arm64",
                    "arch": "arm64-v8a",
                    "build_id": "831159a0f34cdb35295c9c190968ac75686ed23c",
                    "game_version": "7.3.1",
                    "symbols": {
                        "Director::getInstance": {
                            "rva": "0x1000",
                            "bytes": "fd 7b bf a9 fd 03 00 91 00 00 80 52 fd 7b c1 a8",
                        }
                    },
                }
            ),
            encoding="utf-8",
        )
        prof_amod = dist_dir / "ark.profile.android-arm64-831159a0-1.0.0.amod"
        pack_profile_amod(sample_profile, prof_amod, prof_key_doc, version="1.0.0", loader_api="^1.0.0")
        verified_prof = verify_amod(prof_amod, expected_pubkey_hex=prof_pub_doc["public_key"])
        assert verified_prof["package_type"] == "profile"
        assert verified_prof["profile_target"]["build_id"] == "831159a0f34cdb35295c9c190968ac75686ed23c"

        # Repository index generation + official-server red line check (mixed mod + profile)
        idx = build_repository_index(dist_dir, "https://mods.example.org/ark", "community.main", "Community Repo", key_doc)
        assert idx["repo_schema"] == 1 and len(idx["packages"]) == 2 and "signature" in idx
        prof_entries = [p for p in idx["packages"] if p.get("package_type") == "profile"]
        assert len(prof_entries) == 1 and prof_entries[0]["profile_target"]["profile_id"] == "android-arm64-831159a0"

        blocked_lowiro = False
        try:
            build_repository_index(dist_dir, "https://arcapi.lowiro.com/mods", "bad", "Bad", key_doc)
        except ValueError:
            blocked_lowiro = True
        assert blocked_lowiro, "*.lowiro.com repository URL must be rejected"

        # 4. Build-time Cocos2d-x .plist + .png spritesheet batching & <mod_id>/ prefixing inside .amod
        atlas_mod_dir = tmp / "atlas_mod"
        (atlas_mod_dir / "assets" / "ui").mkdir(parents=True)
        (atlas_mod_dir / "mod.json").write_text(
            json.dumps(
                {
                    "manifest_version": 2,
                    "id": "ark.atlas_demo",
                    "name": "Atlas Demo",
                    "version": "1.0.0",
                    "loader_api": "^1.2.0",
                    "entry_script": "main.lua",
                    "asset_root": "assets",
                    "permissions": ["hud_overlay"],
                    "spritesheets": {
                        "hud": {"sources": ["assets/ui/*.png"], "max_size": 256, "padding": 2},
                    },
                }
            ),
            encoding="utf-8",
        )
        (atlas_mod_dir / "main.lua").write_text("ark.log('atlas demo')\n", encoding="utf-8")
        (atlas_mod_dir / "assets" / "ui" / "play.png").write_bytes(make_solid_rgba_png(32, 32, (255, 0, 0, 255)))
        (atlas_mod_dir / "assets" / "ui" / "pause.png").write_bytes(make_solid_rgba_png(32, 32, (0, 255, 0, 255)))

        atlas_amod = tmp / "ark.atlas_demo-1.0.0.amod"
        atlas_pkg = pack_amod(atlas_mod_dir, atlas_amod, key_doc, publisher="ark.official")
        assert atlas_pkg["spritesheets_index"] == "assets/ark.atlas_demo/atlases/spritesheets.json"
        assert "assets/ark.atlas_demo/atlases/hud_0.plist" in atlas_pkg["files"]
        assert "assets/ark.atlas_demo/atlases/hud_0.png" in atlas_pkg["files"]
        assert "assets/ui/play.png" not in atlas_pkg["files"]
        verified_atlas = verify_amod(atlas_amod, expected_pubkey_hex=pub_doc["public_key"])
        assert verified_atlas["spritesheets_index"] == "assets/ark.atlas_demo/atlases/spritesheets.json"

    print("[PASS] amod_packager.py self-test: RFC 8032 Ed25519 vectors 1..3, mod+profile+atlas .amod pack/verify/tamper & repo index verified")
    return 0


def main(argv: List[str]) -> int:
    ap = argparse.ArgumentParser(description="ArkModLoader Signed .amod Packager & Repository Index CLI (M8.11)")
    ap.add_argument("--self-test", action="store_true")
    sub = ap.add_subparsers(dest="cmd")

    p_kg = sub.add_parser("keygen")
    p_kg.add_argument("--key-id", required=True)
    p_kg.add_argument("--publisher", default="ark.community")
    p_kg.add_argument("--out-dir", type=Path, required=True)
    p_kg.add_argument("--allow-native", action="store_true")
    p_kg.add_argument("--allow-profiles", action="store_true")

    p_pack = sub.add_parser("pack")
    p_pack.add_argument("--mod-dir", type=Path, required=True)
    p_pack.add_argument("--out", type=Path, required=True)
    p_pack.add_argument("--key", type=Path, required=True)
    p_pack.add_argument("--publisher", default="")
    p_pack.add_argument("--native-abi", default="")
    p_pack.add_argument("--add-file", action="append", default=[], help="Extra rel=host_path entry (e.g. libark_replay_ext.so=build/.../libark_replay_ext.so)")
    p_pack.add_argument("--compress", action="store_true")
    p_pack.add_argument("--no-spritesheets", action="store_true", help="Disable build-time .plist + .png spritesheet batching")
    p_pack.add_argument("--auto-spritesheets", action="store_true", help="Automatically pack small loose PNGs under asset_root into an atlas")
    p_pack.add_argument("--auto-sprite-threshold", type=int, default=256, help="Max width/height in pixels for auto-scanned loose PNGs (default: 256)")
    p_pack.add_argument("--max-atlas-size", type=int, default=2048, help="Max atlas page width/height in pixels (default: 2048)")
    p_pack.add_argument("--atlas-padding", type=int, default=2, help="Transparent padding around each packed sprite in pixels (default: 2)")
    p_pack.add_argument("--keep-source-sprites", action="store_true", help="Keep original loose source PNGs alongside packed atlases")

    p_pprof = sub.add_parser("pack-profile")
    p_pprof.add_argument("--profile", type=Path, required=True, help="Path to Schema v2/v3 *.profile.json")
    p_pprof.add_argument("--facts", type=Path, default=None, help="Optional non-proprietary *.facts.json snapshot")
    p_pprof.add_argument("--out", type=Path, required=True)
    p_pprof.add_argument("--key", type=Path, required=True)
    p_pprof.add_argument("--version", default="1.0.0")
    p_pprof.add_argument("--loader-api", default="^1.0.0")
    p_pprof.add_argument("--publisher", default="")
    p_pprof.add_argument("--package-id", default="")
    p_pprof.add_argument("--name", default="")
    p_pprof.add_argument("--compress", action="store_true")

    p_ver = sub.add_parser("verify")
    p_ver.add_argument("amod", type=Path)
    p_ver.add_argument("--pubkey", type=Path, action="append", help="Trusted public key JSON (repeatable)")
    p_ver.add_argument("--revocations", type=Path, help="Local AMOD revocations JSON")

    p_idx = sub.add_parser("index")
    p_idx.add_argument("--packages-dir", type=Path, required=True)
    p_idx.add_argument("--base-url", required=True)
    p_idx.add_argument("--repo-id", default="ark.community")
    p_idx.add_argument("--name", default="ArkModLoader Mod Repository")
    p_idx.add_argument("--out", type=Path, required=True)
    p_idx.add_argument("--key", type=Path, default=None)

    args = ap.parse_args(argv)
    if args.self_test:
        return run_self_test()
    if not args.cmd:
        ap.print_help()
        return 2

    if args.cmd == "keygen":
        priv_p, pub_p = cmd_keygen(
            args.key_id, args.publisher, args.out_dir, args.allow_native, args.allow_profiles
        )
        print(f"[OK] Generated Ed25519 keypair: {priv_p} & {pub_p}")
        return 0
    if args.cmd == "pack":
        key_doc = json.loads(args.key.read_text(encoding="utf-8"))
        extras: Dict[str, Path] = {}
        for item in args.add_file:
            rel, host_p = item.split("=", 1)
            extras[rel] = Path(host_p)
        pkg = pack_amod(
            args.mod_dir,
            args.out,
            key_doc,
            args.publisher,
            args.native_abi,
            extras,
            args.compress,
            pack_spritesheets=not args.no_spritesheets,
            auto_spritesheets=args.auto_spritesheets,
            auto_sprite_threshold=args.auto_sprite_threshold,
            max_atlas_size=args.max_atlas_size,
            atlas_padding=args.atlas_padding,
            keep_source_sprites=args.keep_source_sprites,
        )
        extra_note = f", spritesheets={pkg['spritesheets_index']}" if "spritesheets_index" in pkg else ""
        print(f"[OK] Packed signed .amod: {args.out} ({pkg['id']}@{pkg['version']}, {len(pkg['files'])} files{extra_note})")
        return 0
    if args.cmd == "pack-profile":
        key_doc = json.loads(args.key.read_text(encoding="utf-8"))
        pkg = pack_profile_amod(
            args.profile,
            args.out,
            key_doc,
            version=args.version,
            loader_api=args.loader_api,
            publisher=args.publisher,
            facts_path=args.facts,
            package_id=args.package_id,
            name=args.name,
            compress=args.compress,
        )
        pt = pkg["profile_target"]
        print(
            f"[OK] Packed signed profile .amod: {args.out} "
            f"({pt['profile_id']} {pt['platform']}/{pt['arch']} build={pt['build_id'][:12]}...)"
        )
        return 0
    if args.cmd == "verify":
        keys = read_public_keyring(args.pubkey) if args.pubkey else None
        pkg = verify_amod(args.amod, trusted_keys=keys, revocations=args.revocations)
        print(json.dumps(pkg, indent=2, ensure_ascii=False))
        return 0
    if args.cmd == "index":
        key_doc = json.loads(args.key.read_text(encoding="utf-8")) if args.key else None
        idx = build_repository_index(args.packages_dir, args.base_url, args.repo_id, args.name, key_doc)
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(idx, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
        print(f"[OK] Wrote repository index: {args.out} ({len(idx['packages'])} package(s))")
        return 0
    return 2


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
