#!/usr/bin/env python3
"""
Pure-Python Mach-O 64-bit ARM64 & iOS IPA Verifier / Injector for ArkModLoader.

Provides zero-dependency cross-platform support (Windows, Linux, macOS) for:
  - Verifying iOS ARM64 Mach-O `.dylib` loader and standalone first-party extensions
    (`MH_MAGIC_64`, `CPU_TYPE_ARM64`, `MH_DYLIB`, `LC_BUILD_VERSION` iOS, `@rpath/`
    `LC_ID_DYLIB`, strict exported symbol hygiene, zero `libark*` link dependencies).
  - Inspecting `.ipa` bundles (Bundle ID, version, `UIFileSharingEnabled`, main binary
    `LC_UUID`, FairPlay `cryptid`, `LC_RPATH`, `LC_LOAD_DYLIB`, `Frameworks/*.dylib`).
  - Injecting `LC_LOAD_DYLIB` (`@rpath/libarkloader.dylib`) into decrypted ARM64 Mach-O
    executables, stripping stale `LC_CODE_SIGNATURE` / `_CodeSignature/` / `SC_Info/`,
    bundling `libarkloader.dylib` + `libark_*_ext.dylib` into `Frameworks/`, and emitting
    a clean unsigned `.ipa` ready for AltStore / SideStore / Sideloadly / Feather / TrollStore.
"""

from __future__ import annotations

import json
import plistlib
import re
import shutil
import struct
import sys
import tempfile
import zipfile
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

if __package__:
    from . import aot_bridge_emitter as emitter
    from .ios_branding import (
        apply_ios_app_icon,
        apply_ios_app_label,
        build_ios_icon_files,
        patch_infoplist_strings,
    )
    from .macho_vtable_scanner import discover_macho_vtable_targets
else:
    import aot_bridge_emitter as emitter
    from ios_branding import (
        apply_ios_app_icon,
        apply_ios_app_label,
        build_ios_icon_files,
        patch_infoplist_strings,
    )
    from macho_vtable_scanner import discover_macho_vtable_targets

ARM64_PAGE_SIZE = emitter.ARM64_PAGE_SIZE
StaticBridgePlan = emitter.StaticBridgePlan
StaticGateSpec = emitter.StaticGateSpec
StaticImmSpec = emitter.StaticImmSpec
StaticInlineSpec = emitter.StaticInlineSpec
StaticVTableSpec = emitter.StaticVTableSpec
load_static_bridge_plan_from_profile = emitter.load_static_bridge_plan_from_profile
load_static_bridge_plan_from_profile_dict = emitter.load_static_bridge_plan_from_profile_dict
relocate_arm64_insn = emitter.relocate_arm64_insn

DEFAULT_AML_BUNDLE_ID = "gem.arc.aml"
IPA_BUNDLED_PROFILES_SUBDIR = "Frameworks/ark_profiles"
IPA_UPDATER_SETTINGS = "ArkUpdaterConfig.json"
FIRST_PARTY_EXTENSION_DYLIBS = frozenset(
    f"libark_{name}_ext.dylib"
    for name in (
        "live_art",
        "world",
        "partners",
        "story",
        "modes",
        "replay",
        "diagnostics",
        "updater",
    )
)
_BUNDLE_ID_RE = re.compile(r"^[A-Za-z][A-Za-z0-9_-]*(?:\.[A-Za-z0-9_-]+)+$")


def is_monolithic_loader_dir(loader_dylib: Path) -> bool:
    """Return True when only libarkloader.dylib is present (no sibling standalone first-party extension .dylibs)."""
    parent = loader_dylib.parent
    return not any((parent / name).is_file() for name in FIRST_PARTY_EXTENSION_DYLIBS)


def is_valid_ios_bundle_id(bundle_id: str) -> bool:
    return bool(bundle_id and len(bundle_id) <= 120 and _BUNDLE_ID_RE.fullmatch(bundle_id))


def has_low_segment(bundle_id: str) -> bool:
    return any("low" in seg.lower() for seg in bundle_id.split("."))


def has_aml_segment(bundle_id: str) -> bool:
    return any(seg.lower() in ("aml", "arkmodloader") or "aml" in seg.lower() for seg in bundle_id.split("."))


def derive_aml_bundle_id(orig_bundle_id: str) -> str:
    """Derive the default non-official AML iOS CFBundleIdentifier (`gem.arc.aml` / `gem.arc.aml.cn`)."""
    raw = (orig_bundle_id or "").strip()
    if not is_valid_ios_bundle_id(raw):
        return DEFAULT_AML_BUNDLE_ID
    if not has_low_segment(raw) and has_aml_segment(raw):
        return raw
    segs = raw.split(".")
    if segs[-1].lower() == "cn":
        return f"{DEFAULT_AML_BUNDLE_ID}.cn"
    return DEFAULT_AML_BUNDLE_ID


def validate_target_bundle_id(bundle_id: str, *, allow_official: bool = False) -> None:
    if not is_valid_ios_bundle_id(bundle_id):
        raise ValueError(f"Invalid iOS CFBundleIdentifier: {bundle_id!r}")
    if not allow_official and has_low_segment(bundle_id):
        raise ValueError(
            f"Refusing iOS bundle ID {bundle_id!r} containing 'low' segment (use --keep-bundle-id to opt out)"
        )

MH_MAGIC_64 = 0xFEEDFACF
CPU_TYPE_ARM64 = 0x0100000C
MH_EXECUTE = 0x2
MH_DYLIB = 0x6

LC_REQ_DYLD = 0x80000000
LC_SYMTAB = 0x2
LC_DYSYMTAB = 0xB
LC_LOAD_DYLIB = 0xC
LC_ID_DYLIB = 0xD
LC_LOAD_WEAK_DYLIB = 0x18 | LC_REQ_DYLD
LC_SEGMENT_64 = 0x19
LC_UUID = 0x1B
LC_RPATH = 0x1C | LC_REQ_DYLD
LC_CODE_SIGNATURE = 0x1D
LC_SEGMENT_SPLIT_INFO = 0x1E
LC_DYLD_INFO = 0x22
LC_DYLD_INFO_ONLY = 0x22 | LC_REQ_DYLD
LC_VERSION_MIN_IPHONEOS = 0x25
LC_FUNCTION_STARTS = 0x26
LC_DATA_IN_CODE = 0x29
LC_DYLIB_CODE_SIGN_DRS = 0x2B
LC_ENCRYPTION_INFO_64 = 0x2C
LC_BUILD_VERSION = 0x32
LC_DYLD_EXPORTS_TRIE = 0x33 | LC_REQ_DYLD
LC_DYLD_CHAINED_FIXUPS = 0x34 | LC_REQ_DYLD

PLATFORM_IOS = 2
PLATFORM_IOSSIMULATOR = 7

N_EXT = 0x01
N_TYPE = 0x0E
N_SECT = 0x0E


# Section flags (Mach-O <mach-o/loader.h>)
S_REGULAR = 0x0
S_ATTR_PURE_INSTRUCTIONS = 0x80000000
S_ATTR_SOME_INSTRUCTIONS = 0x00000400

ARK_TEXT_SEGNAME = "__ARK_TEXT"
ARK_TEXT_SECTNAME = "__ark_stubs"
ARK_DATA_SEGNAME = "__ARK_DATA"
ARK_DATA_SECTNAME = "__ark_bridge"

@dataclass
class StaticBridgeInfo:
    present: bool = False
    version: int = 0
    inline_count: int = 0
    gate_count: int = 0
    imm_count: int = 0
    vtable_count: int = 0
    text_vmaddr: int = 0
    text_vmsize: int = 0
    data_vmaddr: int = 0
    data_vmsize: int = 0
    target_uuid: str = ""


@dataclass
class MachOInfo:
    cputype: int
    cpusubtype: int
    filetype: int
    ncmds: int
    sizeofcmds: int
    flags: int
    uuid: str = ""
    dylib_id: str = ""
    load_dylibs: List[str] = field(default_factory=list)
    rpaths: List[str] = field(default_factory=list)
    exports: List[str] = field(default_factory=list)
    cryptid: int = 0
    has_encryption_info: bool = False
    has_code_signature: bool = False
    code_sig_off: int = 0
    code_sig_size: int = 0
    build_platform: Optional[int] = None
    minos: str = ""
    sdk: str = ""
    min_section_fileoff: int = 0
    header_free_bytes: int = 0
    segments: Dict[str, Tuple[int, int, int, int]] = field(default_factory=dict)
    static_bridge: StaticBridgeInfo = field(default_factory=StaticBridgeInfo)


def is_macho64_bytes(data: bytes) -> bool:
    return len(data) >= 32 and struct.unpack_from("<I", data, 0)[0] == MH_MAGIC_64


def is_macho64_file(path: Path) -> bool:
    try:
        with path.open("rb") as fp:
            hdr = fp.read(4)
        return len(hdr) == 4 and struct.unpack("<I", hdr)[0] == MH_MAGIC_64
    except OSError:
        return False


def _fmt_packed_version(v: int) -> str:
    major = (v >> 16) & 0xFFFF
    minor = (v >> 8) & 0xFF
    patch = v & 0xFF
    return f"{major}.{minor}.{patch}"


def _read_cstr(blob: bytes, offset: int) -> str:
    if offset < 0 or offset >= len(blob):
        return ""
    end = blob.find(b"\x00", offset)
    if end < 0:
        end = len(blob)
    return blob[offset:end].decode("utf-8", errors="replace")


def inspect_macho(data: bytes) -> MachOInfo:
    if len(data) < 32:
        raise ValueError("File too small to be a 64-bit Mach-O binary")
    magic, cputype, cpusubtype, filetype, ncmds, sizeofcmds, flags, _reserved = struct.unpack_from(
        "<IIIIIIII", data, 0
    )
    if magic != MH_MAGIC_64:
        raise ValueError(f"Unsupported Mach-O magic: 0x{magic:08x} (expected thin 64-bit MH_MAGIC_64)")
    if 32 + sizeofcmds > len(data):
        raise ValueError("Mach-O load commands exceed file length")

    info = MachOInfo(
        cputype=cputype,
        cpusubtype=cpusubtype,
        filetype=filetype,
        ncmds=ncmds,
        sizeofcmds=sizeofcmds,
        flags=flags,
    )

    symtab_info: Optional[Tuple[int, int, int, int]] = None
    min_sect_off = len(data)

    pos = 32
    end_cmds = 32 + sizeofcmds
    for _ in range(ncmds):
        if pos + 8 > end_cmds:
            raise ValueError("Truncated Mach-O load command")
        cmd, cmdsize = struct.unpack_from("<II", data, pos)
        if cmdsize < 8 or pos + cmdsize > end_cmds:
            raise ValueError(f"Invalid Mach-O load command size {cmdsize} at offset 0x{pos:x}")

        if cmd == LC_SEGMENT_64 and cmdsize >= 72:
            segname = data[pos + 8 : pos + 24].split(b"\x00", 1)[0].decode("ascii", errors="replace")
            vmaddr, vmsize, fileoff, filesize, _maxprot, _initprot, nsects, _segflags = struct.unpack_from(
                "<QQQQIIII", data, pos + 24
            )
            info.segments[segname] = (vmaddr, vmsize, fileoff, filesize)
            spos = pos + 72
            for _s in range(nsects):
                if spos + 80 > pos + cmdsize:
                    break
                _sectname = data[spos : spos + 16]
                _sseg = data[spos + 16 : spos + 32]
                _addr, ssize, soff = struct.unpack_from("<QQI", data, spos + 32)
                if soff > 0 and ssize > 0 and soff < min_sect_off:
                    min_sect_off = soff
                spos += 80
        elif cmd == LC_UUID and cmdsize >= 24:
            info.uuid = data[pos + 8 : pos + 24].hex()
        elif cmd == LC_ID_DYLIB and cmdsize >= 24:
            name_off = struct.unpack_from("<I", data, pos + 8)[0]
            info.dylib_id = _read_cstr(data[pos : pos + cmdsize], name_off)
        elif cmd in (LC_LOAD_DYLIB, LC_LOAD_WEAK_DYLIB) and cmdsize >= 24:
            name_off = struct.unpack_from("<I", data, pos + 8)[0]
            info.load_dylibs.append(_read_cstr(data[pos : pos + cmdsize], name_off))
        elif cmd == LC_RPATH and cmdsize >= 12:
            path_off = struct.unpack_from("<I", data, pos + 8)[0]
            info.rpaths.append(_read_cstr(data[pos : pos + cmdsize], path_off))
        elif cmd == LC_ENCRYPTION_INFO_64 and cmdsize >= 24:
            _cryptoff, _cryptsize, cryptid = struct.unpack_from("<III", data, pos + 8)
            info.has_encryption_info = True
            info.cryptid = cryptid
        elif cmd == LC_CODE_SIGNATURE and cmdsize >= 16:
            sig_off, sig_sz = struct.unpack_from("<II", data, pos + 8)
            info.has_code_signature = True
            info.code_sig_off = sig_off
            info.code_sig_size = sig_sz
        elif cmd == LC_BUILD_VERSION and cmdsize >= 24:
            platform, minos, sdk, _ntools = struct.unpack_from("<IIII", data, pos + 8)
            info.build_platform = platform
            info.minos = _fmt_packed_version(minos)
            info.sdk = _fmt_packed_version(sdk)
        elif cmd == LC_VERSION_MIN_IPHONEOS and cmdsize >= 16:
            version, sdk = struct.unpack_from("<II", data, pos + 8)
            info.build_platform = PLATFORM_IOS
            info.minos = _fmt_packed_version(version)
            info.sdk = _fmt_packed_version(sdk)
        elif cmd == LC_SYMTAB and cmdsize >= 24:
            symtab_info = struct.unpack_from("<IIII", data, pos + 8)

        pos += cmdsize

    info.min_section_fileoff = min_sect_off if min_sect_off < len(data) else 0
    if info.min_section_fileoff > (32 + sizeofcmds):
        info.header_free_bytes = info.min_section_fileoff - (32 + sizeofcmds)

    if symtab_info is not None:
        symoff, nsyms, stroff, strsize = symtab_info
        if symoff + nsyms * 16 <= len(data) and stroff + strsize <= len(data):
            strtab = data[stroff : stroff + strsize]
            seen = set()
            for idx in range(nsyms):
                n_strx, n_type, _n_sect, _n_desc, _n_value = struct.unpack_from("<IBBHQ", data, symoff + idx * 16)
                if (n_type & 0xE0) != 0:
                    continue  # skip STAB debug entries
                if (n_type & N_EXT) and (n_type & N_TYPE) == N_SECT:
                    name = _read_cstr(strtab, n_strx)
                    if name and name not in seen:
                        seen.add(name)
                        info.exports.append(name)

    if ARK_DATA_SEGNAME in info.segments and ARK_TEXT_SEGNAME in info.segments:
        t_vm, t_vmsz, _t_fo, _t_fsz = info.segments[ARK_TEXT_SEGNAME]
        d_vm, d_vmsz, d_fo, d_fsz = info.segments[ARK_DATA_SEGNAME]
        bridge_blob = data[d_fo : d_fo + d_fsz]
        header = emitter.read_bridge_header(bridge_blob)
        if header is not None:
            version, in_cnt, g_cnt, im_cnt, identity = header
            vt_cnt = emitter.read_bridge_vtable_count(bridge_blob)
            info.static_bridge = StaticBridgeInfo(
                present=True, version=version, inline_count=in_cnt, gate_count=g_cnt,
                imm_count=im_cnt, vtable_count=vt_cnt, text_vmaddr=t_vm, text_vmsize=t_vmsz,
                data_vmaddr=d_vm, data_vmsize=d_vmsz, target_uuid=identity.hex(),
            )

    return info


def verify_loader_macho(loader_dylib: Path, verbose: bool = True) -> bool:
    if not loader_dylib.is_file():
        print(f"[ERROR] Loader .dylib not found: {loader_dylib}", file=sys.stderr)
        return False
    info = inspect_macho(loader_dylib.read_bytes())
    is_arm64 = info.cputype == CPU_TYPE_ARM64 and info.filetype == MH_DYLIB
    is_ios = info.build_platform == PLATFORM_IOS
    expected_id = f"@rpath/{loader_dylib.name}"
    id_ok = info.dylib_id == expected_id
    exports_set = set(info.exports)
    has_api = "_ark_get_host_api" in exports_set
    clean_exports = exports_set == {"_ark_get_host_api"}

    if verbose:
        print(f"=== Verify iOS Loader: {loader_dylib} ({loader_dylib.stat().st_size:,} B) ===")
        print(f"  Mach-O ARM64 DYLIB : {'OK' if is_arm64 else 'FAIL'}")
        print(f"  iOS Platform       : {'OK' if is_ios else 'FAIL'} (platform={info.build_platform}, minos={info.minos}, sdk={info.sdk})")
        print(f"  LC_ID_DYLIB        : {info.dylib_id!r} ({'OK' if id_ok else 'FAIL'})")
        print(f"  Exported Symbols   : {sorted(info.exports)} ({'CLEAN' if clean_exports else 'FAIL'})")

    return is_arm64 and is_ios and id_ok and has_api and clean_exports


def verify_extension_macho(ext_dylib: Path, verbose: bool = True) -> bool:
    if not ext_dylib.is_file():
        print(f"[ERROR] Extension .dylib not found: {ext_dylib}", file=sys.stderr)
        return False
    info = inspect_macho(ext_dylib.read_bytes())
    is_arm64 = info.cputype == CPU_TYPE_ARM64 and info.filetype == MH_DYLIB
    is_ios = info.build_platform == PLATFORM_IOS
    expected_id = f"@rpath/{ext_dylib.name}"
    id_ok = info.dylib_id == expected_id

    expected_exports = {"_ark_mod_min_api_version", "_ark_mod_init", "_ark_mod_shutdown"}
    clean_exports = set(info.exports) == expected_exports
    no_ark_link = not any(Path(lib).name.startswith("libark") for lib in info.load_dylibs)

    if verbose:
        print(f"=== Verify iOS Extension: {ext_dylib} ({ext_dylib.stat().st_size:,} B) ===")
        print(f"  Mach-O ARM64 DYLIB : {'OK' if is_arm64 else 'FAIL'}")
        print(f"  iOS Platform       : {'OK' if is_ios else 'FAIL'} (platform={info.build_platform}, minos={info.minos}, sdk={info.sdk})")
        print(f"  LC_ID_DYLIB        : {info.dylib_id!r} ({'OK' if id_ok else 'FAIL'})")
        print(f"  Exported Symbols   : {sorted(info.exports)} ({'OK' if clean_exports else 'FAIL'})")
        print(f"  LC_LOAD_DYLIB Clean: {'OK' if no_ark_link else 'FAIL'} ({info.load_dylibs})")

    return is_arm64 and is_ios and id_ok and clean_exports and no_ark_link


def _align8(n: int) -> int:
    return (n + 7) & ~7


def _align_up(n: int, align: int) -> int:
    return (n + align - 1) & ~(align - 1)


def _build_lc_load_dylib(dylib_path: str) -> bytes:
    raw = dylib_path.encode("utf-8") + b"\x00"
    cmdsize = _align8(24 + len(raw))
    pad = b"\x00" * (cmdsize - 24 - len(raw))
    # cmd, cmdsize, name.offset=24, timestamp=2, current_version=1.0.0, compat_version=1.0.0
    return struct.pack("<IIIIII", LC_LOAD_DYLIB, cmdsize, 24, 2, 0x00010000, 0x00010000) + raw + pad


def _build_lc_rpath(rpath: str) -> bytes:
    raw = rpath.encode("utf-8") + b"\x00"
    cmdsize = _align8(12 + len(raw))
    pad = b"\x00" * (cmdsize - 12 - len(raw))
    return struct.pack("<III", LC_RPATH, cmdsize, 12) + raw + pad


def _build_lc_segment_64_single_sect(
    segname: str,
    sectname: str,
    *,
    vmaddr: int,
    vmsize: int,
    fileoff: int,
    filesize: int,
    sect_size: int,
    maxprot: int,
    initprot: int,
    sect_align_log2: int,
    sect_flags: int,
) -> bytes:
    seg_b = segname.encode("ascii")[:16].ljust(16, b"\x00")
    sect_b = sectname.encode("ascii")[:16].ljust(16, b"\x00")
    cmdsize = 72 + 80
    seg_hdr = struct.pack(
        "<II16sQQQQIIII",
        LC_SEGMENT_64,
        cmdsize,
        seg_b,
        vmaddr,
        vmsize,
        fileoff,
        filesize,
        maxprot,
        initprot,
        1,  # nsects
        0,  # flags
    )
    sect_hdr = struct.pack(
        "<16s16sQQIIIIIIII",
        sect_b,
        seg_b,
        vmaddr,
        sect_size,
        fileoff,
        sect_align_log2,
        0,  # reloff
        0,  # nreloc
        sect_flags,
        0,  # reserved1
        0,  # reserved2
        0,  # reserved3
    )
    return seg_hdr + sect_hdr


# ---------------------------------------------------------------------------
# ARM64 instruction encoder & single-instruction relocator for AOT Static Bridge
# ---------------------------------------------------------------------------

def _auto_adapt_ios_macho(
    macho_bytes: bytes,
    *,
    exec_name: str = "Arc-mobile",
    game_version: str = "",
    base_profile_path: Optional[Path] = None,
    base_binary_path: Optional[Path] = None,
    profiles_dir: Optional[Path] = None,
) -> Any:
    """Invoke tools/upgrade_game_version.py's in-memory auto-adapt engine on a decrypted Mach-O."""
    tools_dir = str(Path(__file__).resolve().parents[1])
    if tools_dir not in sys.path:
        sys.path.insert(0, tools_dir)
    import upgrade_game_version

    with tempfile.TemporaryDirectory(prefix="ark_ios_adapt_") as tmp_str:
        target_bin = Path(tmp_str) / (exec_name or "Arc-mobile")
        target_bin.write_bytes(macho_bytes)
        return upgrade_game_version.auto_adapt_binary(
            target_bin,
            base_profile_path=base_profile_path,
            old_binary=base_binary_path,
            profiles_dir=profiles_dir,
            game_version=game_version,
            use_function_evidence=True,
            check_exact_match=False,
        )


def find_ios_profile_for_uuid(uuid_hex: str, profiles_dir: Optional[Path] = None) -> Optional[Path]:
    if not uuid_hex:
        return None
    target = uuid_hex.lower()
    if profiles_dir is None:
        profiles_dir = Path(__file__).resolve().parents[2] / "bindings" / "profiles"
    if not profiles_dir.is_dir():
        return None
    for p in sorted(profiles_dir.glob("*.profile.json")):
        try:
            prof = json.loads(p.read_text(encoding="utf-8"))
        except Exception:
            continue
        if str(prof.get("platform", "")).startswith("ios") and str(prof.get("build_id", "")).lower() == target:
            return p
    return None


def _shift_linkedit_load_command(cmd: int, blob: bytes, old_le_fo: int, delta: int) -> bytes:
    """Shifts every file offset inside a load command that points into __LINKEDIT (>= old_le_fo)."""
    mut = bytearray(blob)
    if cmd in (LC_DYLD_INFO, LC_DYLD_INFO_ONLY) and len(mut) >= 48:
        for field_off in (8, 16, 24, 32, 40):
            val = struct.unpack_from("<I", mut, field_off)[0]
            if val >= old_le_fo and val != 0:
                struct.pack_into("<I", mut, field_off, val + delta)
    elif cmd == LC_SYMTAB and len(mut) >= 24:
        for field_off in (8, 16):  # symoff, stroff
            val = struct.unpack_from("<I", mut, field_off)[0]
            if val >= old_le_fo and val != 0:
                struct.pack_into("<I", mut, field_off, val + delta)
    elif cmd == LC_DYSYMTAB and len(mut) >= 80:
        # tocoff(+32), modtaboff(+40), extrefsymoff(+48), indirectsymoff(+56), extreloff(+64), locreloff(+72)
        for field_off in (32, 40, 48, 56, 64, 72):
            val = struct.unpack_from("<I", mut, field_off)[0]
            if val >= old_le_fo and val != 0:
                struct.pack_into("<I", mut, field_off, val + delta)
    elif cmd in (
        LC_FUNCTION_STARTS,
        LC_DATA_IN_CODE,
        LC_SEGMENT_SPLIT_INFO,
        LC_DYLIB_CODE_SIGN_DRS,
        LC_DYLD_EXPORTS_TRIE,
        LC_DYLD_CHAINED_FIXUPS,
    ) and len(mut) >= 16:
        val = struct.unpack_from("<I", mut, 8)[0]
        if val >= old_le_fo and val != 0:
            struct.pack_into("<I", mut, 8, val + delta)
    return bytes(mut)


def inject_static_bridge_into_macho(
    data: bytes,
    plan: StaticBridgePlan,
) -> Tuple[bytes, StaticBridgeInfo]:
    """
    Instruments a decrypted thin ARM64 Mach-O executable with an Apple W^X-compliant
    AOT Static Bridge (`__ARK_TEXT` RX + `__ARK_DATA` RW) placed immediately before
    `__LINKEDIT`.

    Preserves all existing segment & section indices (zero LC_SYMTAB n_sect or
    LC_DYLD_INFO segment-index churn) and requires zero dyld rebase fixups.
    """
    info = inspect_macho(data)
    if info.cputype != CPU_TYPE_ARM64 or info.filetype != MH_EXECUTE:
        raise ValueError("Static bridge requires an ARM64 MH_EXECUTE Mach-O binary")
    if info.cryptid != 0:
        raise ValueError(f"Cannot inject static bridge into FairPlay-encrypted Mach-O (cryptid={info.cryptid})")
    if ARK_TEXT_SEGNAME in info.segments or ARK_DATA_SEGNAME in info.segments:
        raise ValueError("Mach-O already contains __ARK_TEXT/__ARK_DATA static bridge")
    if plan.expected_uuid and info.uuid and plan.expected_uuid != info.uuid.lower():
        raise ValueError(
            f"Profile UUID mismatch: profile expects {plan.expected_uuid}, Mach-O has {info.uuid}"
        )
    if "__TEXT" not in info.segments or "__LINKEDIT" not in info.segments:
        raise ValueError("Mach-O missing required __TEXT or __LINKEDIT segment")

    if not plan.inline_targets and not plan.gate_targets and not plan.imm_targets and not plan.vtable_targets:
        raise ValueError("StaticBridgePlan has no targets to instrument")

    text_vmaddr, _text_vmsize, text_fileoff, text_filesize = info.segments["__TEXT"]
    le_vmaddr, le_vmsize, le_fileoff, le_filesize = info.segments["__LINKEDIT"]
    if (le_vmaddr % ARM64_PAGE_SIZE) != 0 or (le_fileoff % ARM64_PAGE_SIZE) != 0:
        raise ValueError(
            f"__LINKEDIT is not 16KB aligned (vm=0x{le_vmaddr:x}, fileoff=0x{le_fileoff:x})"
        )

    buf = bytearray(data)

    # Strip LC_CODE_SIGNATURE if still present before shifting __LINKEDIT
    cmds: List[Tuple[int, bytes]] = []
    pos = 32
    linkedit_idx: Optional[int] = None
    removed_sig: Optional[Tuple[int, int]] = None
    for _ in range(info.ncmds):
        cmd, cmdsize = struct.unpack_from("<II", buf, pos)
        blob = bytes(buf[pos : pos + cmdsize])
        if cmd == LC_CODE_SIGNATURE:
            sig_off, sig_sz = struct.unpack_from("<II", blob, 8)
            removed_sig = (sig_off, sig_sz)
        else:
            if cmd == LC_SEGMENT_64 and len(blob) >= 72:
                segname = blob[8:24].split(b"\x00", 1)[0]
                if segname == b"__LINKEDIT":
                    linkedit_idx = len(cmds)
            cmds.append((cmd, blob))
        pos += cmdsize

    if linkedit_idx is None:
        raise ValueError("Internal error: __LINKEDIT load command index not found")

    if removed_sig is not None:
        sig_off, sig_sz = removed_sig
        if sig_off > 0 and sig_sz > 0 and sig_off + sig_sz == len(buf):
            del buf[sig_off:]
            if le_fileoff <= sig_off <= le_fileoff + le_filesize:
                le_filesize = sig_off - le_fileoff
                le_vmsize = _align_up(max(le_filesize, 1), ARM64_PAGE_SIZE)

    # Read and verify pristine original instructions at every target RVA before touching anything
    def _read_text_word(rva: int, label: str, expected_bytes: Optional[bytes] = None) -> int:
        if (rva & 3) != 0 or rva + 4 > text_filesize:
            raise ValueError(f"Target RVA 0x{rva:x} ({label}) outside __TEXT file range")
        fo = text_fileoff + rva
        if expected_bytes is not None:
            if fo + len(expected_bytes) > len(buf):
                raise ValueError(f"Target RVA 0x{rva:x} ({label}) truncated")
            actual = bytes(buf[fo : fo + len(expected_bytes)])
            if actual != expected_bytes:
                raise ValueError(
                    f"Prologue mismatch at 0x{rva:x} ({label}): "
                    f"expected {expected_bytes.hex()}, found {actual.hex()}"
                )
        return struct.unpack_from("<I", buf, fo)[0]

    try:
        uuid = bytes.fromhex(info.uuid)
    except ValueError as exc:
        raise ValueError("Mach-O has an invalid UUID") from exc
    if len(uuid) != 16:
        raise ValueError("Mach-O requires a 16-byte UUID for static bridging")
    ark_text_vmaddr = le_vmaddr
    ark_text_fileoff = le_fileoff
    payload = emitter.emit_bridge(plan, _read_text_word, text_vmaddr, ark_text_vmaddr, uuid, emitter.ARK_STATIC_BRIDGE_MACHO)
    ark_text_padded, ark_data_padded = payload.text, payload.data
    ark_text_seg_size, ark_data_seg_size = len(payload.text), len(payload.data)
    ark_data_vmaddr = ark_text_vmaddr + ark_text_seg_size
    ark_data_fileoff = ark_text_fileoff + ark_text_seg_size
    for rva, branch in payload.branches.items():
        struct.pack_into("<I", buf, text_fileoff + rva, branch)

    if payload.vtable_patches:
        def _rva_to_fileoff(rva: int) -> int:
            vm = text_vmaddr + rva
            for segname, (s_vm, _s_vmsz, s_fo, s_fsz) in info.segments.items():
                if segname in ("__PAGEZERO", "__LINKEDIT"):
                    continue
                if s_vm <= vm <= s_vm + s_fsz - 8:
                    return s_fo + (vm - s_vm)
            raise ValueError(f"VTable slot RVA 0x{rva:x} not mapped in any file-backed segment")

        expected_orig_by_slot = {vp.slot_rva: text_vmaddr + vp.orig_fn_rva for vp in plan.vtable_targets}
        for slot_rva, stub_vm in payload.vtable_patches.items():
            fo = _rva_to_fileoff(slot_rva)
            cur_val = struct.unpack_from("<Q", buf, fo)[0]
            exp_val = expected_orig_by_slot[slot_rva]
            if cur_val != exp_val:
                raise ValueError(
                    f"VTable slot mismatch at RVA 0x{slot_rva:x}: "
                    f"expected 0x{exp_val:x}, found 0x{cur_val:x}"
                )
            struct.pack_into("<Q", buf, fo, stub_vm)

    # Shift __LINKEDIT and all load commands referencing file offsets inside __LINKEDIT
    delta = ark_text_seg_size + ark_data_seg_size
    new_cmds: List[Tuple[int, bytes]] = []
    ark_text_cmd = _build_lc_segment_64_single_sect(
        ARK_TEXT_SEGNAME,
        ARK_TEXT_SECTNAME,
        vmaddr=ark_text_vmaddr,
        vmsize=ark_text_seg_size,
        fileoff=ark_text_fileoff,
        filesize=ark_text_seg_size,
        sect_size=payload.text_used,
        maxprot=5,   # VM_PROT_READ | VM_PROT_EXECUTE
        initprot=5,  # VM_PROT_READ | VM_PROT_EXECUTE
        sect_align_log2=4,
        sect_flags=S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS,
    )
    ark_data_cmd = _build_lc_segment_64_single_sect(
        ARK_DATA_SEGNAME,
        ARK_DATA_SECTNAME,
        vmaddr=ark_data_vmaddr,
        vmsize=ark_data_seg_size,
        fileoff=ark_data_fileoff,
        filesize=ark_data_seg_size,
        sect_size=payload.data_used,
        maxprot=3,   # VM_PROT_READ | VM_PROT_WRITE
        initprot=3,  # VM_PROT_READ | VM_PROT_WRITE
        sect_align_log2=3,
        sect_flags=S_REGULAR,
    )

    for idx, (cmd, blob) in enumerate(cmds):
        if idx == linkedit_idx:
            # Insert __ARK_TEXT and __ARK_DATA immediately before __LINKEDIT so all
            # prior segment indices and 1-based section indices remain invariant!
            new_cmds.append((LC_SEGMENT_64, ark_text_cmd))
            new_cmds.append((LC_SEGMENT_64, ark_data_cmd))
            le_mut = bytearray(blob)
            struct.pack_into(
                "<QQQQ",
                le_mut,
                24,
                le_vmaddr + delta,
                le_vmsize,
                le_fileoff + delta,
                le_filesize,
            )
            new_cmds.append((cmd, bytes(le_mut)))
        else:
            new_cmds.append((cmd, _shift_linkedit_load_command(cmd, blob, le_fileoff, delta)))

    new_table = b"".join(b for _, b in new_cmds)
    new_ncmds = len(new_cmds)
    new_sizeofcmds = len(new_table)

    if info.min_section_fileoff > 0 and (32 + new_sizeofcmds) > info.min_section_fileoff:
        raise ValueError(
            f"Insufficient Mach-O header padding for static bridge: need {32 + new_sizeofcmds} bytes, "
            f"first section starts at {info.min_section_fileoff}"
        )
    if new_sizeofcmds > info.sizeofcmds:
        extra_slice = buf[32 + info.sizeofcmds : 32 + new_sizeofcmds]
        if any(b != 0 for b in extra_slice):
            raise ValueError("Refusing to overwrite non-zero bytes after Mach-O load commands")

    buf[32 : 32 + new_sizeofcmds] = new_table
    if new_sizeofcmds < info.sizeofcmds:
        buf[32 + new_sizeofcmds : 32 + info.sizeofcmds] = b"\x00" * (info.sizeofcmds - new_sizeofcmds)
    struct.pack_into("<II", buf, 16, new_ncmds, new_sizeofcmds)

    # Splice __ARK_TEXT + __ARK_DATA right before __LINKEDIT bytes in the file
    out_bytes = bytes(buf[:le_fileoff]) + ark_text_padded + ark_data_padded + bytes(buf[le_fileoff:])

    verified = inspect_macho(out_bytes)
    if not verified.static_bridge.present:
        raise RuntimeError("Internal verification failed: __ARK_TEXT/__ARK_DATA static bridge missing")
    if (
        verified.static_bridge.inline_count != len(plan.inline_targets)
        or verified.static_bridge.gate_count != len(plan.gate_targets)
        or verified.static_bridge.imm_count != len(plan.imm_targets)
        or verified.static_bridge.vtable_count != len(plan.vtable_targets)
    ):
        raise RuntimeError("Internal verification failed: static bridge entry count mismatch")
    return out_bytes, verified.static_bridge


def inject_dylib_into_macho(
    data: bytes,
    dylib_install_name: str,
    *,
    ensure_rpath: str = "@executable_path/Frameworks",
    strip_code_signature: bool = True,
) -> bytes:
    """
    Inject LC_LOAD_DYLIB (and LC_RPATH if absent) into a decrypted thin ARM64 Mach-O executable,
    optionally stripping a stale LC_CODE_SIGNATURE so downstream signers re-sign cleanly.
    """
    info = inspect_macho(data)
    if info.cputype != CPU_TYPE_ARM64:
        raise ValueError(f"Unsupported Mach-O CPU type 0x{info.cputype:x}; expected ARM64")
    if info.filetype != MH_EXECUTE:
        raise ValueError(f"Expected MH_EXECUTE main binary (got filetype={info.filetype})")
    if info.cryptid != 0:
        raise ValueError(
            f"Target Mach-O is FairPlay encrypted (cryptid={info.cryptid}); provide a decrypted IPA/binary"
        )

    buf = bytearray(data)
    old_ncmds = info.ncmds
    old_sizeofcmds = info.sizeofcmds

    # Parse all existing load command blobs so we can drop LC_CODE_SIGNATURE cleanly
    cmds: List[Tuple[int, bytes]] = []
    pos = 32
    linkedit_cmd_idx: Optional[int] = None
    removed_sig: Optional[Tuple[int, int]] = None

    for _ in range(old_ncmds):
        cmd, cmdsize = struct.unpack_from("<II", buf, pos)
        blob = bytes(buf[pos : pos + cmdsize])
        if strip_code_signature and cmd == LC_CODE_SIGNATURE:
            sig_off, sig_sz = struct.unpack_from("<II", blob, 8)
            removed_sig = (sig_off, sig_sz)
        else:
            if cmd == LC_SEGMENT_64 and len(blob) >= 72:
                segname = blob[8:24].split(b"\x00", 1)[0]
                if segname == b"__LINKEDIT":
                    linkedit_cmd_idx = len(cmds)
            cmds.append((cmd, blob))
        pos += cmdsize

    # Truncate trailing code signature blob if it sits at EOF and adjust __LINKEDIT filesize/vmsize
    if removed_sig is not None:
        sig_off, sig_sz = removed_sig
        if sig_off > 0 and sig_sz > 0 and sig_off + sig_sz == len(buf):
            del buf[sig_off:]
            if linkedit_cmd_idx is not None:
                seg_cmd, seg_blob = cmds[linkedit_cmd_idx]
                seg_mut = bytearray(seg_blob)
                _vmaddr, _vmsize, fileoff, filesize = struct.unpack_from("<QQQQ", seg_mut, 24)
                if fileoff <= sig_off <= fileoff + filesize:
                    new_filesize = sig_off - fileoff
                    new_vmsize = _align_up(max(new_filesize, 1), ARM64_PAGE_SIZE)
                    struct.pack_into("<QQ", seg_mut, 32, new_vmsize, fileoff)
                    struct.pack_into("<Q", seg_mut, 48, new_filesize)
                    cmds[linkedit_cmd_idx] = (seg_cmd, bytes(seg_mut))

    # Append LC_RPATH if requested and absent
    if ensure_rpath and ensure_rpath not in info.rpaths:
        cmds.append((LC_RPATH, _build_lc_rpath(ensure_rpath)))

    # Append LC_LOAD_DYLIB if not already injected
    if dylib_install_name not in info.load_dylibs:
        cmds.append((LC_LOAD_DYLIB, _build_lc_load_dylib(dylib_install_name)))

    new_table = b"".join(blob for _, blob in cmds)
    new_ncmds = len(cmds)
    new_sizeofcmds = len(new_table)

    if info.min_section_fileoff > 0 and (32 + new_sizeofcmds) > info.min_section_fileoff:
        raise ValueError(
            f"Insufficient Mach-O header padding: need {32 + new_sizeofcmds} bytes, "
            f"first section starts at {info.min_section_fileoff}"
        )

    # Verify any newly consumed header space beyond old_sizeofcmds is zero-padded
    if new_sizeofcmds > old_sizeofcmds:
        extra_slice = buf[32 + old_sizeofcmds : 32 + new_sizeofcmds]
        if any(b != 0 for b in extra_slice):
            raise ValueError("Refusing to overwrite non-zero bytes after Mach-O load commands")

    # Write new load command table and zero any freed trailing header bytes
    buf[32 : 32 + new_sizeofcmds] = new_table
    if new_sizeofcmds < old_sizeofcmds:
        buf[32 + new_sizeofcmds : 32 + old_sizeofcmds] = b"\x00" * (old_sizeofcmds - new_sizeofcmds)

    # Patch mach_header_64 (ncmds @ +16, sizeofcmds @ +20)
    struct.pack_into("<II", buf, 16, new_ncmds, new_sizeofcmds)

    # Self-verify patched Mach-O before returning
    out_bytes = bytes(buf)
    verified = inspect_macho(out_bytes)
    if dylib_install_name not in verified.load_dylibs:
        raise RuntimeError("Internal verification failed: injected LC_LOAD_DYLIB missing")
    if ensure_rpath and ensure_rpath not in verified.rpaths:
        raise RuntimeError("Internal verification failed: LC_RPATH missing")
    if strip_code_signature and verified.has_code_signature:
        raise RuntimeError("Internal verification failed: LC_CODE_SIGNATURE still present")
    return out_bytes


def _find_app_dir_in_ipa(zf: zipfile.ZipFile) -> str:
    app_dirs = set()
    for name in zf.namelist():
        parts = name.split("/")
        if len(parts) >= 3 and parts[0] == "Payload" and parts[1].endswith(".app"):
            app_dirs.add(f"Payload/{parts[1]}")
    if not app_dirs:
        raise ValueError("Invalid IPA: no Payload/*.app directory found")
    return sorted(app_dirs)[0]


def inspect_ipa(ipa_path: Path) -> Dict[str, object]:
    if not ipa_path.is_file():
        raise FileNotFoundError(f"IPA not found: {ipa_path}")
    with zipfile.ZipFile(ipa_path, "r") as zf:
        app_dir = _find_app_dir_in_ipa(zf)
        plist_path = f"{app_dir}/Info.plist"
        plist = plistlib.loads(zf.read(plist_path))
        exec_name = str(plist.get("CFBundleExecutable", ""))
        exec_zip_path = f"{app_dir}/{exec_name}"
        macho_bytes = zf.read(exec_zip_path)
        macho = inspect_macho(macho_bytes)

        fw_prefix = f"{app_dir}/Frameworks/"
        frameworks = sorted(
            zi.filename[len(fw_prefix) :]
            for zi in zf.infolist()
            if zi.filename.startswith(fw_prefix) and zi.filename.endswith(".dylib")
        )
        prof_prefix = f"{app_dir}/{IPA_BUNDLED_PROFILES_SUBDIR}/"
        bundled_profiles = sorted(
            zi.filename[len(prof_prefix) :]
            for zi in zf.infolist()
            if zi.filename.startswith(prof_prefix) and zi.filename.endswith(".profile.json")
        )
        has_sig_dir = any(name.startswith(f"{app_dir}/_CodeSignature/") for name in zf.namelist())
        has_sc_info = any(name.startswith(f"{app_dir}/SC_Info/") for name in zf.namelist())

        icons_dict = plist.get("CFBundleIcons")
        primary_icon = icons_dict.get("CFBundlePrimaryIcon") if isinstance(icons_dict, dict) else None
        primary_icon_files = (
            list(primary_icon.get("CFBundleIconFiles", []))
            if isinstance(primary_icon, dict) and isinstance(primary_icon.get("CFBundleIconFiles"), list)
            else []
        )
        primary_icon_name = (
            str(primary_icon.get("CFBundleIconName", ""))
            if isinstance(primary_icon, dict)
            else str(plist.get("CFBundleIconName", ""))
        )

        return {
            "ipa_path": str(ipa_path),
            "size_bytes": ipa_path.stat().st_size,
            "app_dir": app_dir,
            "bundle_id": str(plist.get("CFBundleIdentifier", "")),
            "display_name": str(plist.get("CFBundleDisplayName") or plist.get("CFBundleName") or ""),
            "primary_icon_name": primary_icon_name,
            "primary_icon_files": primary_icon_files,
            "version": str(plist.get("CFBundleShortVersionString", "")),
            "build": str(plist.get("CFBundleVersion", "")),
            "executable": exec_name,
            "file_sharing": bool(plist.get("UIFileSharingEnabled", False)),
            "document_browser": bool(plist.get("UISupportsDocumentBrowser", False)),
            "uuid": macho.uuid,
            "cputype": macho.cputype,
            "cryptid": macho.cryptid,
            "minos": macho.minos,
            "sdk": macho.sdk,
            "rpaths": macho.rpaths,
            "injected_dylibs": [d for d in macho.load_dylibs if "@rpath/" in d or "ark" in d.lower()],
            "frameworks_dylibs": frameworks,
            "bundled_profiles": bundled_profiles,
            "has_code_signature": macho.has_code_signature or has_sig_dir,
            "has_sc_info": has_sc_info,
            "header_free_bytes": macho.header_free_bytes,
            "static_bridge": {
                "present": macho.static_bridge.present,
                "version": macho.static_bridge.version,
                "inline_count": macho.static_bridge.inline_count,
                "gate_count": macho.static_bridge.gate_count,
                "imm_count": macho.static_bridge.imm_count,
                "vtable_count": macho.static_bridge.vtable_count,
                "text_vmaddr": macho.static_bridge.text_vmaddr,
                "text_vmsize": macho.static_bridge.text_vmsize,
                "data_vmaddr": macho.static_bridge.data_vmaddr,
                "data_vmsize": macho.static_bridge.data_vmsize,
            },
        }


def cmd_inspect_ipa(ipa_path: Path) -> int:
    try:
        info = inspect_ipa(ipa_path)
    except Exception as exc:
        print(f"[ERROR] {exc}", file=sys.stderr)
        return 1

    print(f"IPA: {info['ipa_path']} ({info['size_bytes']:,} bytes)")
    print(f"  App Bundle         : {info['app_dir']} ({info['bundle_id']})")
    if info.get("display_name"):
        print(f"  Display Name       : {info['display_name']}")
    icon_desc = info.get("primary_icon_name") or ", ".join(info.get("primary_icon_files") or [])
    if icon_desc:
        print(f"  Primary Icon       : {icon_desc}")
    print(f"  Version            : {info['version']} (build {info['build']})")
    print(f"  Main Executable    : {info['executable']} (UUID={info['uuid']})")
    print(f"  Encryption cryptid : {info['cryptid']} ({'DECRYPTED' if info['cryptid'] == 0 else 'ENCRYPTED - CANNOT PATCH'})")
    print(f"  iOS Target / SDK   : minos={info['minos']} sdk={info['sdk']}")
    print(f"  Header Free Pad    : {info['header_free_bytes']:,} bytes")
    print(f"  Files App Sharing  : UIFileSharingEnabled={info['file_sharing']}, UISupportsDocumentBrowser={info['document_browser']}")
    print(f"  Code Signature     : {'present' if info['has_code_signature'] else 'stripped (unsigned)'} (SC_Info={'present' if info['has_sc_info'] else 'stripped'})")
    print(f"  LC_RPATH           : {info['rpaths']}")
    print(f"  @rpath/Ark Dylibs  : {info['injected_dylibs']}")
    print(f"  Frameworks/*.dylib : {info['frameworks_dylibs']}")
    if info.get("bundled_profiles"):
        print(f"  Bundled Profiles   : {info['bundled_profiles']}")
    sb = info.get("static_bridge", {})
    if isinstance(sb, dict) and sb.get("present"):
        print(
            f"  AOT Static Bridge  : v{sb['version']} ENABLED "
            f"(inline={sb['inline_count']}, gates={sb['gate_count']}, imm={sb['imm_count']}, "
            f"vtable={sb.get('vtable_count', 0)}, "
            f"__ARK_TEXT={sb['text_vmsize']:,}B RX @ 0x{sb['text_vmaddr']:x}, "
            f"__ARK_DATA={sb['data_vmsize']:,}B RW @ 0x{sb['data_vmaddr']:x})"
        )
    else:
        print("  AOT Static Bridge  : absent (VTable-only mode)")
    return 0


def _stream_copy_zip_entry(zin: zipfile.ZipFile, item: zipfile.ZipInfo, zout: zipfile.ZipFile) -> None:
    zi = zipfile.ZipInfo(item.filename, date_time=item.date_time)
    zi.compress_type = item.compress_type
    zi.external_attr = item.external_attr
    zi.flag_bits = item.flag_bits & ~0x8  # clear data descriptor bit when zipwriter writes sizes directly
    if item.is_dir():
        zout.writestr(zi, b"")
        return
    with zin.open(item, "r") as src, zout.open(zi, "w", force_zip64=item.file_size >= (1 << 31)) as dst:
        shutil.copyfileobj(src, dst, length=1024 * 1024)


def _write_exec_entry(zout: zipfile.ZipFile, arcname: str, data: bytes, compress_type: int) -> None:
    zi = zipfile.ZipInfo(arcname)
    zi.compress_type = compress_type
    zi.external_attr = (0o100755 << 16)
    zout.writestr(zi, data)


def _write_file_entry(zout: zipfile.ZipFile, arcname: str, data: bytes, compress_type: int) -> None:
    zi = zipfile.ZipInfo(arcname)
    zi.compress_type = compress_type
    zi.external_attr = (0o100644 << 16)
    zout.writestr(zi, data)


def ensure_ios_document_types(plist: Dict[str, Any]) -> bool:
    """Register .amod and .zip CFBundleDocumentTypes + UTImportedTypeDeclarations for Open-In import."""
    modified = False
    if plist.get("LSSupportsOpeningDocumentsInPlace") is not False:
        plist["LSSupportsOpeningDocumentsInPlace"] = False
        modified = True

    doc_types = plist.get("CFBundleDocumentTypes")
    if not isinstance(doc_types, list):
        doc_types = []
        plist["CFBundleDocumentTypes"] = doc_types
        modified = True

    def _has_uti(entries: List[Any], uti: str) -> bool:
        for entry in entries:
            if not isinstance(entry, dict):
                continue
            types = entry.get("LSItemContentTypes")
            if isinstance(types, list) and uti in types:
                return True
        return False

    if not _has_uti(doc_types, "com.arkmodloader.amod"):
        doc_types.append(
            {
                "CFBundleTypeName": "ArkModLoader Mod Package",
                "CFBundleTypeRole": "Viewer",
                "LSHandlerRank": "Owner",
                "LSItemContentTypes": ["com.arkmodloader.amod"],
            }
        )
        modified = True

    if not _has_uti(doc_types, "public.zip-archive"):
        doc_types.append(
            {
                "CFBundleTypeName": "ZIP Archive",
                "CFBundleTypeRole": "Viewer",
                "LSHandlerRank": "Alternate",
                "LSItemContentTypes": ["public.zip-archive"],
            }
        )
        modified = True

    utis = plist.get("UTImportedTypeDeclarations")
    if not isinstance(utis, list):
        utis = []
        plist["UTImportedTypeDeclarations"] = utis
        modified = True

    has_amod_decl = any(
        isinstance(u, dict) and u.get("UTTypeIdentifier") == "com.arkmodloader.amod"
        for u in utis
    )
    if not has_amod_decl:
        utis.append(
            {
                "UTTypeIdentifier": "com.arkmodloader.amod",
                "UTTypeDescription": "ArkModLoader Mod Package",
                "UTTypeConformsTo": ["public.data", "public.zip-archive"],
                "UTTypeTagSpecification": {
                    "public.filename-extension": ["amod"],
                    "public.mime-type": ["application/vnd.arkmodloader.amod"],
                },
            }
        )
        modified = True

    return modified


def cmd_patch_ipa(
    ipa_path: Path,
    loader_dylib: Path,
    extra_dylibs: List[Path],
    out_ipa: Path,
    *,
    strip_plugins: bool = False,
    enable_file_sharing: bool = True,
    profile_path: Optional[Path] = None,
    enable_static_bridge: bool = True,
    require_static_bridge: bool = True,
    bundle_id: Optional[str] = None,
    keep_bundle_id: bool = False,
    auto_adapt: bool = False,
    base_profile_path: Optional[Path] = None,
    base_binary_path: Optional[Path] = None,
    profiles_dir: Optional[Path] = None,
    updater_config: Optional[bytes] = None,
    app_label: str = "",
    app_icon: Optional[Path] = None,
) -> int:
    if not ipa_path.is_file():
        print(f"[ERROR] Input IPA not found: {ipa_path}", file=sys.stderr)
        return 1
    if profile_path is not None and not profile_path.is_file():
        print(f"[ERROR] Binding profile not found: {profile_path}", file=sys.stderr)
        return 1
    if base_profile_path is not None and not base_profile_path.is_file():
        print(f"[ERROR] Base profile not found: {base_profile_path}", file=sys.stderr)
        return 1
    if base_binary_path is not None and not base_binary_path.is_file():
        print(f"[ERROR] Base binary not found: {base_binary_path}", file=sys.stderr)
        return 1
    if keep_bundle_id and bundle_id:
        print("[ERROR] Cannot combine --keep-bundle-id with --bundle-id", file=sys.stderr)
        return 1
    if not verify_loader_macho(loader_dylib, verbose=True):
        print("[ERROR] Loader .dylib verification failed; aborting IPA patch", file=sys.stderr)
        return 1

    monolithic_mode = is_monolithic_loader_dir(loader_dylib)
    effective_extra_dylibs: List[Path] = []
    skipped_monolithic: List[str] = []
    for ext in extra_dylibs:
        if monolithic_mode and not ext.is_file() and ext.name in FIRST_PARTY_EXTENSION_DYLIBS:
            skipped_monolithic.append(ext.name)
            continue
        effective_extra_dylibs.append(ext)
    if skipped_monolithic:
        print(
            f"[MONOLITHIC] Single-binary {loader_dylib.name} detected; "
            f"skipping {len(skipped_monolithic)} standalone first-party extension .dylib(s)"
        )
    elif monolithic_mode and not effective_extra_dylibs:
        print(
            f"[MONOLITHIC] Single-binary {loader_dylib.name} mode; "
            "injecting loader only into Frameworks/"
        )

    for ext in effective_extra_dylibs:
        if not verify_extension_macho(ext, verbose=True):
            print(f"[ERROR] Extension .dylib verification failed ({ext}); aborting IPA patch", file=sys.stderr)
            return 1

    out_ipa.parent.mkdir(parents=True, exist_ok=True)
    tmp_out = out_ipa.with_suffix(out_ipa.suffix + ".tmp")

    try:
        with zipfile.ZipFile(ipa_path, "r") as zin:
            app_dir = _find_app_dir_in_ipa(zin)
            plist_arc = f"{app_dir}/Info.plist"
            plist = plistlib.loads(zin.read(plist_arc))
            orig_bundle_id = str(plist.get("CFBundleIdentifier", "")).strip()
            if keep_bundle_id:
                target_bundle_id = orig_bundle_id
                print(f"[BUNDLE] Keeping original CFBundleIdentifier: {orig_bundle_id or '<unset>'}")
            else:
                target_bundle_id = (bundle_id or "").strip() or derive_aml_bundle_id(orig_bundle_id)
                validate_target_bundle_id(target_bundle_id, allow_official=False)

            exec_name = str(plist.get("CFBundleExecutable", ""))
            if not exec_name:
                raise ValueError(f"CFBundleExecutable missing from {plist_arc}")
            exec_arc = f"{app_dir}/{exec_name}"

            # Patch main executable Mach-O with LC_LOAD_DYLIB @rpath/<loader>
            orig_macho = zin.read(exec_arc)
            install_name = f"@rpath/{loader_dylib.name}"
            patched_macho = inject_dylib_into_macho(
                orig_macho,
                install_name,
                ensure_rpath="@executable_path/Frameworks",
                strip_code_signature=True,
            )
            print(f"[MACHO] Injected {install_name} into {exec_arc} ({len(orig_macho):,} -> {len(patched_macho):,} B)")

            # Resolve built-in / explicit profile or run patch-time --auto-adapt on unknown UUID
            macho_meta = inspect_macho(patched_macho)
            resolved_profile = profile_path or find_ios_profile_for_uuid(
                macho_meta.uuid, profiles_dir=profiles_dir
            )
            inject_extra_bytes: Dict[str, bytes] = {}
            if updater_config is not None:
                inject_extra_bytes[f"{app_dir}/{IPA_UPDATER_SETTINGS}"] = updater_config
            if profile_path is not None:
                raw = profile_path.read_bytes()
                profile = json.loads(raw)
                if (not isinstance(profile, dict) or profile.get("schema_version") not in (2, 3)
                        or profile.get("platform") != "ios-arm64" or profile.get("arch") != "arm64"
                        or "review_required" in profile or not macho_meta.uuid
                        or str(profile.get("build_id", "")).lower() != macho_meta.uuid
                        or len(raw) > 4 * 1024 * 1024):
                    raise ValueError("Selected iOS profile does not match this IPA's UUID")
                inject_extra_bytes[f"{app_dir}/{IPA_BUNDLED_PROFILES_SUBDIR}/00-selected.profile.json"] = raw
            adapted_profile_dict: Optional[Dict[str, Any]] = None
            adapted_profile_label = ""

            if resolved_profile is None and (auto_adapt or (enable_static_bridge and require_static_bridge)):
                adapted = _auto_adapt_ios_macho(
                    orig_macho,
                    exec_name=exec_name,
                    game_version=str(plist.get("CFBundleShortVersionString", "")),
                    base_profile_path=base_profile_path,
                    base_binary_path=base_binary_path,
                    profiles_dir=profiles_dir,
                )
                adapted_profile_dict = adapted.profile
                adapted_profile_label = adapted.profile_filename
                prof_arc = f"{app_dir}/{IPA_BUNDLED_PROFILES_SUBDIR}/{adapted.profile_filename}"
                inject_extra_bytes[prof_arc] = (
                    json.dumps(adapted.profile, indent=2, ensure_ascii=False) + "\n"
                ).encode("utf-8")
                print(
                    f"[AUTO-ADAPT] Generated {adapted.profile_filename} for unknown iOS UUID {macho_meta.uuid} "
                    f"(base={adapted.base_profile_id}, relocated={adapted.relocated_symbols}/{adapted.total_symbols}, "
                    f"disabled={adapted.disabled_symbols}, slots={adapted.recovered_vtable_slots}, "
                    f"offsets={adapted.recovered_struct_offsets}, code_patches={adapted.verified_code_patches})"
                )

            # Optionally emit AOT Static Bridge (__ARK_TEXT RX + __ARK_DATA RW) for full W^X-safe feature parity
            if enable_static_bridge:
                plan: Optional[StaticBridgePlan] = None
                plan_profile_dict: Optional[Dict[str, Any]] = None
                plan_label = ""
                if resolved_profile is not None:
                    plan_profile_dict = json.loads(resolved_profile.read_text(encoding="utf-8"))
                    plan = load_static_bridge_plan_from_profile_dict(
                        plan_profile_dict, label=resolved_profile.stem
                    )
                    plan_label = resolved_profile.name
                elif adapted_profile_dict is not None:
                    plan_profile_dict = adapted_profile_dict
                    plan = load_static_bridge_plan_from_profile_dict(
                        adapted_profile_dict, label=adapted_profile_label
                    )
                    plan_label = f"{adapted_profile_label} (auto-adapted)"

                if plan is not None:
                    plan.vtable_targets = discover_macho_vtable_targets(patched_macho, plan_profile_dict)
                    if plan.inline_targets or plan.gate_targets or plan.imm_targets or plan.vtable_targets:
                        before_len = len(patched_macho)
                        patched_macho, sb_info = inject_static_bridge_into_macho(patched_macho, plan)
                        print(
                            f"[BRIDGE] Emitted AOT static bridge from {plan_label} "
                            f"({before_len:,} -> {len(patched_macho):,} B): "
                            f"inline={sb_info.inline_count}, gates={sb_info.gate_count}, "
                            f"imm={sb_info.imm_count}, vtable={sb_info.vtable_count}, "
                            f"__ARK_TEXT={sb_info.text_vmsize:,}B RX, __ARK_DATA={sb_info.data_vmsize:,}B RW"
                        )
                    else:
                        if require_static_bridge:
                            raise ValueError(f"Profile {plan_label} has no static bridge sites")
                        print(
                            f"[BRIDGE] Profile {plan_label} defines no static-bridge sites; "
                            "keeping VTable-only mode"
                        )
                else:
                    if require_static_bridge:
                        raise ValueError(f"No static bridge profile for iOS UUID {macho_meta.uuid}")
                    print(
                        f"[WARN] No iOS binding profile matching UUID {macho_meta.uuid}; "
                        "emitting VTable-only IPA (pass --auto-adapt or --profile <path> to enable AOT static bridge)"
                    )

            # Rewrite CFBundleIdentifier (default: gem.arc.aml / gem.arc.aml.cn) and ensure Files app sharing
            plist_modified = False
            renamed_bundle_id = bool(target_bundle_id and target_bundle_id != orig_bundle_id)
            if renamed_bundle_id:
                plist["CFBundleIdentifier"] = target_bundle_id
                plist_modified = True
                print(f"[BUNDLE] Renamed CFBundleIdentifier: {orig_bundle_id or '<unset>'} -> {target_bundle_id}")
            if not keep_bundle_id and "ALTBundleIdentifier" in plist:
                del plist["ALTBundleIdentifier"]
                plist_modified = True
            if enable_file_sharing:
                if not plist.get("UIFileSharingEnabled"):
                    plist["UIFileSharingEnabled"] = True
                    plist_modified = True
                if not plist.get("UISupportsDocumentBrowser"):
                    plist["UISupportsDocumentBrowser"] = True
                    plist_modified = True
            if ensure_ios_document_types(plist):
                plist_modified = True
            label_changed, orig_label = apply_ios_app_label(plist, app_label)
            if label_changed:
                plist_modified = True
                print(f"[BRAND] Renamed iOS app display name: {orig_label or '<unset>'} -> {app_label.strip()}")
            if app_icon is not None:
                root_prefix = f"{app_dir}/"
                existing_root_names = [
                    name[len(root_prefix):]
                    for name in zin.namelist()
                    if name.startswith(root_prefix) and "/" not in name[len(root_prefix):]
                ]
                icon_entries = build_ios_icon_files(app_icon, existing_root_names)
                for filename, png_bytes in icon_entries.items():
                    inject_extra_bytes[f"{app_dir}/{filename}"] = png_bytes
                if apply_ios_app_icon(plist):
                    plist_modified = True
                print(
                    f"[BRAND] Replaced iOS primary AppIcon from {app_icon.name} "
                    f"({len(icon_entries)} PNG files, detached Assets.car CFBundleIconName)"
                )
            plist_bytes = plistlib.dumps(plist, fmt=plistlib.FMT_BINARY) if plist_modified else None

            nested_plist_overrides: Dict[str, bytes] = {}
            if app_label.strip():
                root_prefix = f"{app_dir}/"
                for item in zin.infolist():
                    fn = item.filename
                    if not fn.startswith(root_prefix) or not fn.endswith(".lproj/InfoPlist.strings"):
                        continue
                    rel = fn[len(root_prefix):]
                    if rel.count("/") != 1:
                        continue
                    patched_strings = patch_infoplist_strings(zin.read(fn), app_label)
                    if patched_strings is not None:
                        nested_plist_overrides[fn] = patched_strings
                        print(f"[BRAND] Updated localized app label: {fn}")
            if renamed_bundle_id and orig_bundle_id and not strip_plugins:
                orig_prefix = f"{orig_bundle_id}."
                plugins_prefix = f"{app_dir}/PlugIns/"
                watch_prefix = f"{app_dir}/Watch/"
                for item in zin.infolist():
                    fn = item.filename
                    if not fn.endswith("/Info.plist"):
                        continue
                    if not (fn.startswith(plugins_prefix) or fn.startswith(watch_prefix)):
                        continue
                    try:
                        sub_plist = plistlib.loads(zin.read(fn))
                    except Exception:
                        continue
                    sub_changed = False
                    sub_bid = sub_plist.get("CFBundleIdentifier")
                    if isinstance(sub_bid, str) and sub_bid.startswith(orig_prefix):
                        sub_plist["CFBundleIdentifier"] = f"{target_bundle_id}.{sub_bid[len(orig_prefix):]}"
                        sub_changed = True
                    if sub_plist.get("WKCompanionAppBundleIdentifier") == orig_bundle_id:
                        sub_plist["WKCompanionAppBundleIdentifier"] = target_bundle_id
                        sub_changed = True
                    if "ALTBundleIdentifier" in sub_plist:
                        del sub_plist["ALTBundleIdentifier"]
                        sub_changed = True
                    if sub_changed:
                        nested_plist_overrides[fn] = plistlib.dumps(sub_plist, fmt=plistlib.FMT_BINARY)
                        print(f"[BUNDLE] Updated nested extension Info.plist: {fn} -> {sub_plist.get('CFBundleIdentifier', '')}")

            fw_prefix = f"{app_dir}/Frameworks/"
            inject_dylibs: Dict[str, Path] = {f"{fw_prefix}{loader_dylib.name}": loader_dylib}
            for ext in effective_extra_dylibs:
                inject_dylibs[f"{fw_prefix}{ext.name}"] = ext

            stripped_count = 0
            with zipfile.ZipFile(tmp_out, "w", compression=zipfile.ZIP_DEFLATED, allowZip64=True) as zout:
                for item in zin.infolist():
                    fn = item.filename
                    # Strip stale Apple code signature, FairPlay metadata, and provisioning profiles
                    if (
                        "/_CodeSignature/" in fn
                        or fn.endswith("/_CodeSignature")
                        or f"{app_dir}/SC_Info/" in fn
                        or fn == f"{app_dir}/SC_Info"
                        or fn == f"{app_dir}/embedded.mobileprovision"
                        or fn == f"{app_dir}/CodeResources"
                        or fn == "iTunesMetadata.plist"
                    ):
                        stripped_count += 1
                        continue
                    if strip_plugins and (
                        fn.startswith(f"{app_dir}/PlugIns/")
                        or fn == f"{app_dir}/PlugIns/"
                        or fn.startswith(f"{app_dir}/Watch/")
                        or fn == f"{app_dir}/Watch/"
                    ):
                        stripped_count += 1
                        continue
                    if fn in inject_dylibs or fn in inject_extra_bytes:
                        continue
                    if fn == exec_arc:
                        _write_exec_entry(zout, exec_arc, patched_macho, zipfile.ZIP_DEFLATED)
                        continue
                    if fn == plist_arc and plist_bytes is not None:
                        zi = zipfile.ZipInfo(plist_arc, date_time=item.date_time)
                        zi.compress_type = zipfile.ZIP_DEFLATED
                        zi.external_attr = item.external_attr
                        zout.writestr(zi, plist_bytes)
                        continue
                    if fn in nested_plist_overrides:
                        zi = zipfile.ZipInfo(fn, date_time=item.date_time)
                        zi.compress_type = zipfile.ZIP_DEFLATED
                        zi.external_attr = item.external_attr
                        zout.writestr(zi, nested_plist_overrides[fn])
                        continue
                    _stream_copy_zip_entry(zin, item, zout)

                for arc_name, host_path in inject_dylibs.items():
                    _write_exec_entry(zout, arc_name, host_path.read_bytes(), zipfile.ZIP_DEFLATED)
                    print(f"[INJECT] {arc_name} <- {host_path} ({host_path.stat().st_size:,} B)")

                for arc_name, raw_bytes in sorted(inject_extra_bytes.items()):
                    _write_file_entry(zout, arc_name, raw_bytes, zipfile.ZIP_DEFLATED)
                    print(f"[INJECT] {arc_name} ({len(raw_bytes):,} B)")

        tmp_out.replace(out_ipa)
        print(f"[STRIP] Removed {stripped_count} stale signature/metadata entries")
        print(f"[DONE] Unsigned injected IPA written to: {out_ipa} ({out_ipa.stat().st_size:,} B)")
        return cmd_inspect_ipa(out_ipa)
    except Exception as exc:
        if tmp_out.exists():
            tmp_out.unlink(missing_ok=True)
        print(f"[ERROR] IPA patching failed: {exc}", file=sys.stderr)
        return 1
