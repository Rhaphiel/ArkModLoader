"""Self-contained Mach-O 64-bit ARM64 RTTI vtable scanner for iOS AOT Static VTable Bridge.

Discovers hookable C++ virtual table slots inside `__DATA_CONST,__const` (or `__DATA,__const`)
that are rebased by `LC_DYLD_INFO` / `LC_DYLD_INFO_ONLY`, so `macho_ipa.py` can rewrite them
offline to `__ARK_TEXT` stubs controlled atomically from RW `__ARK_DATA`. This avoids any
runtime writes to kernel/TPRO-protected `__DATA_CONST` pages on iOS 17–27+ devices.
"""

from __future__ import annotations

import struct
from dataclasses import dataclass, field
from typing import Any, Dict, List, Optional, Sequence, Set, Tuple

if __package__:
    from .aot_bridge_emitter import StaticVTableSpec
else:
    from aot_bridge_emitter import StaticVTableSpec

_MH_MAGIC_64 = 0xFEEDFACF
_CPU_TYPE_ARM64 = 0x0100000C
_LC_SEGMENT_64 = 0x19
_LC_DYLD_INFO = 0x22
_LC_DYLD_INFO_ONLY = 0x80000022
_LC_DYLD_CHAINED_FIXUPS = 0x80000034
_APPLE_NON_UNIQUE_RTTI_BIT = 1 << 63

# Default scenes hooked by SceneLifecycleService::install_default_scenes()
_SCENE_LIFECYCLE_CLASSES: Tuple[str, ...] = (
    "StartScene",
    "MainMenuScene",
    "TopBar",
    "SongSelectScene",
    "NormalGameResultScene",
    "CourseGameResultScene",
    "WorldGameResultScene",
    "ParallelGameResultScene",
    "HiddenSongIntroLayer",
    "FinaleSongIntroLayer",
    "StorySceneV2",
    "VNScene",
    "ChapterSelectScene",
    "MapSelectScene",
    "MapScene",
    "CourseSelectScene",
    "GameScene",
    "SettingsLayerV2",
    "PauseLayer",
    "PartnerSelectDialog",
    "KonzetsuChallengeHubLayer",
    "KonzetsuSongIntroLayer",
    "KonzetsuChallengeDialog",
)

_RENDER_NOTE_CLASSES: Tuple[str, ...] = (
    "RenderTapNote",
    "RenderHoldNote",
    "RenderArcNote",
    "RenderArcTapNote",
    "RenderFlickNote",
)

_LOGIC_NOTE_CLASSES: Tuple[str, ...] = (
    "LogicTapNote",
    "LogicHoldNote",
    "LogicArcNote",
    "LogicArcTapNote",
    "LogicFlickNote",
)


@dataclass
class MachOVTableInfo:
    class_name: str
    typeinfo_rva: int
    vtable_rva: int
    vfuncs: List[int] = field(default_factory=list)
    bases: List[Tuple[str, int]] = field(default_factory=list)


def _read_uleb128(data: bytes, pos: int) -> Tuple[int, int]:
    result = 0
    shift = 0
    while pos < len(data):
        byte = data[pos]
        pos += 1
        result |= (byte & 0x7F) << shift
        if (byte & 0x80) == 0:
            break
        shift += 7
    return result, pos


def _read_sleb128(data: bytes, pos: int) -> Tuple[int, int]:
    result = 0
    shift = 0
    while pos < len(data):
        byte = data[pos]
        pos += 1
        result |= (byte & 0x7F) << shift
        shift += 7
        if (byte & 0x80) == 0:
            if byte & 0x40:
                result |= -(1 << shift)
            break
    return result, pos


def _parse_itanium_zts(raw: bytes) -> Optional[str]:
    if not raw or len(raw) > 200:
        return None
    try:
        s = raw.decode("ascii")
    except UnicodeDecodeError:
        return None

    def _is_ident_start(ch: str) -> bool:
        return ch.isalpha() or ch == "_"

    def _is_ident_char(ch: str) -> bool:
        return ch.isalnum() or ch == "_"

    if s[0] == "N":
        if len(s) < 4 or s[-1] != "E":
            return None
        pos = 1
        if not s[pos].isdigit():
            return None
        length = 0
        while pos < len(s) - 1 and s[pos].isdigit():
            length = length * 10 + (ord(s[pos]) - ord("0"))
            pos += 1
            if length > len(s):
                return None
        if length == 0 or pos + length > len(s) - 1:
            return None
        if not _is_ident_start(s[pos]):
            return None
        if not all(_is_ident_char(ch) for ch in s[pos + 1 : pos + length]):
            return None
        if not all(_is_ident_char(ch) for ch in s[pos + length : -1]):
            return None
        return s

    if not s[0].isdigit():
        return None
    pos = 0
    length = 0
    while pos < len(s) and s[pos].isdigit():
        length = length * 10 + (ord(s[pos]) - ord("0"))
        pos += 1
        if length > len(s):
            return None
    if length == 0 or pos + length != len(s):
        return None
    if not _is_ident_start(s[pos]):
        return None
    if not all(_is_ident_char(ch) for ch in s[pos + 1 :]):
        return None
    return s[pos : pos + length]


def _parse_macho_layout(data: bytes) -> Optional[Dict[str, Any]]:
    if len(data) < 32:
        return None
    magic, cputype, _sub, _ft, ncmds, sizeofcmds, _flags, _res = struct.unpack_from("<IIIIIIII", data, 0)
    if magic != _MH_MAGIC_64 or cputype != _CPU_TYPE_ARM64 or 32 + sizeofcmds > len(data):
        return None

    segments: List[Dict[str, Any]] = []
    sections: Dict[Tuple[str, str], Dict[str, Any]] = {}
    base_vmaddr: Optional[int] = None
    dyld_info: Optional[Tuple[int, ...]] = None
    has_chained_fixups = False

    pos = 32
    end_cmds = 32 + sizeofcmds
    for _ in range(ncmds):
        if pos + 8 > end_cmds:
            return None
        cmd, cmdsize = struct.unpack_from("<II", data, pos)
        if cmdsize < 8 or pos + cmdsize > end_cmds:
            return None
        if cmd == _LC_SEGMENT_64 and cmdsize >= 72:
            segname = data[pos + 8 : pos + 24].split(b"\x00", 1)[0].decode("ascii", errors="replace")
            vmaddr, vmsize, fileoff, filesize, maxprot, initprot, nsects, sflags = struct.unpack_from(
                "<QQQQIIII", data, pos + 24
            )
            if segname == "__TEXT":
                base_vmaddr = vmaddr
            segments.append(
                {
                    "name": segname,
                    "vmaddr": vmaddr,
                    "vmsize": vmsize,
                    "fileoff": fileoff,
                    "filesize": filesize,
                    "maxprot": maxprot,
                    "initprot": initprot,
                    "flags": sflags,
                }
            )
            spos = pos + 72
            for _ in range(nsects):
                if spos + 80 > pos + cmdsize:
                    break
                sectname = data[spos : spos + 16].split(b"\x00", 1)[0].decode("ascii", errors="replace")
                ssegname = data[spos + 16 : spos + 32].split(b"\x00", 1)[0].decode("ascii", errors="replace")
                addr, size, foff = struct.unpack_from("<QQI", data, spos + 32)
                sections[(ssegname, sectname)] = {
                    "segname": ssegname,
                    "sectname": sectname,
                    "vmaddr": addr,
                    "size": size,
                    "offset": foff,
                }
                spos += 80
        elif cmd in (_LC_DYLD_INFO, _LC_DYLD_INFO_ONLY) and cmdsize >= 48:
            dyld_info = struct.unpack_from("<10I", data, pos + 8)
        elif cmd == _LC_DYLD_CHAINED_FIXUPS:
            has_chained_fixups = True
        pos += cmdsize

    if base_vmaddr is None:
        return None

    return {
        "base_vmaddr": base_vmaddr,
        "segments": segments,
        "sections": sections,
        "dyld_info": dyld_info,
        "has_chained_fixups": has_chained_fixups,
    }


def _parse_dyld_info_tables(
    data: bytes,
    base_vmaddr: int,
    segments: List[Dict[str, Any]],
    dyld_info: Tuple[int, ...],
) -> Tuple[Dict[int, int], Dict[int, str]]:
    rebase_off, rebase_size, bind_off, bind_size = dyld_info[:4]
    lazy_bind_off, lazy_bind_size = dyld_info[6], dyld_info[7]

    rebased: Dict[int, int] = {}
    bound: Dict[int, str] = {}

    def _record_rebase(seg_idx: int, seg_off: int) -> None:
        if not (0 <= seg_idx < len(segments)):
            return
        seg = segments[seg_idx]
        if not (0 <= seg_off <= seg["filesize"] - 8):
            return
        vm = seg["vmaddr"] + seg_off
        fo = seg["fileoff"] + seg_off
        raw = struct.unpack_from("<Q", data, fo)[0]
        clean = raw & ~_APPLE_NON_UNIQUE_RTTI_BIT
        if clean >= base_vmaddr:
            target = clean - base_vmaddr
            if raw & _APPLE_NON_UNIQUE_RTTI_BIT:
                target |= _APPLE_NON_UNIQUE_RTTI_BIT
            rebased[vm - base_vmaddr] = target

    if rebase_off > 0 and rebase_size > 0 and rebase_off + rebase_size <= len(data):
        p, end = rebase_off, rebase_off + rebase_size
        seg_idx = 0
        seg_off = 0
        while p < end:
            b = data[p]
            p += 1
            op, imm = b & 0xF0, b & 0x0F
            if op == 0x00:
                break
            elif op == 0x10:
                pass
            elif op == 0x20:
                seg_idx = imm
                seg_off, p = _read_uleb128(data, p)
            elif op == 0x30:
                delta, p = _read_uleb128(data, p)
                seg_off = (seg_off + delta) & 0xFFFFFFFFFFFFFFFF
            elif op == 0x40:
                seg_off += imm * 8
            elif op == 0x50:
                for _ in range(imm):
                    _record_rebase(seg_idx, seg_off)
                    seg_off += 8
            elif op == 0x60:
                cnt, p = _read_uleb128(data, p)
                for _ in range(cnt):
                    _record_rebase(seg_idx, seg_off)
                    seg_off += 8
            elif op == 0x70:
                skip, p = _read_uleb128(data, p)
                _record_rebase(seg_idx, seg_off)
                seg_off += 8 + skip
            elif op == 0x80:
                cnt, p = _read_uleb128(data, p)
                skip, p = _read_uleb128(data, p)
                for _ in range(cnt):
                    _record_rebase(seg_idx, seg_off)
                    seg_off += 8 + skip
            else:
                break

    def _parse_bind_stream(start_off: int, size: int, stop_on_done: bool) -> None:
        if start_off <= 0 or size <= 0 or start_off + size > len(data):
            return
        bp, bend = start_off, start_off + size
        bseg_idx = 0
        bseg_off = 0
        sym_name = ""
        while bp < bend:
            b = data[bp]
            bp += 1
            op, imm = b & 0xF0, b & 0x0F
            if op == 0x00:
                if stop_on_done:
                    break
                continue
            elif op == 0x10:
                pass
            elif op == 0x20:
                _, bp = _read_uleb128(data, bp)
            elif op == 0x30:
                pass
            elif op == 0x40:
                nul = data.find(b"\x00", bp, bend)
                if nul < 0:
                    break
                sym_name = data[bp:nul].decode("ascii", errors="replace")
                bp = nul + 1
            elif op == 0x50:
                pass
            elif op == 0x60:
                _, bp = _read_sleb128(data, bp)
            elif op == 0x70:
                bseg_idx = imm
                bseg_off, bp = _read_uleb128(data, bp)
            elif op == 0x80:
                delta, bp = _read_uleb128(data, bp)
                bseg_off = (bseg_off + delta) & 0xFFFFFFFFFFFFFFFF
            elif op == 0x90:
                if 0 <= bseg_idx < len(segments):
                    bound[segments[bseg_idx]["vmaddr"] + bseg_off - base_vmaddr] = sym_name
                bseg_off = (bseg_off + 8) & 0xFFFFFFFFFFFFFFFF
            elif op == 0xA0:
                delta, bp = _read_uleb128(data, bp)
                if 0 <= bseg_idx < len(segments):
                    bound[segments[bseg_idx]["vmaddr"] + bseg_off - base_vmaddr] = sym_name
                bseg_off = (bseg_off + 8 + delta) & 0xFFFFFFFFFFFFFFFF
            elif op == 0xB0:
                if 0 <= bseg_idx < len(segments):
                    bound[segments[bseg_idx]["vmaddr"] + bseg_off - base_vmaddr] = sym_name
                bseg_off = (bseg_off + 8 + imm * 8) & 0xFFFFFFFFFFFFFFFF
            elif op == 0xC0:
                cnt, bp = _read_uleb128(data, bp)
                skip, bp = _read_uleb128(data, bp)
                for _ in range(cnt):
                    if 0 <= bseg_idx < len(segments):
                        bound[segments[bseg_idx]["vmaddr"] + bseg_off - base_vmaddr] = sym_name
                    bseg_off = (bseg_off + 8 + skip) & 0xFFFFFFFFFFFFFFFF
            else:
                break

    _parse_bind_stream(bind_off, bind_size, stop_on_done=True)
    if lazy_bind_size:
        _parse_bind_stream(lazy_bind_off, lazy_bind_size, stop_on_done=False)

    return rebased, bound


def _extract_macho_rtti(
    data: bytes,
    layout: Dict[str, Any],
    rebased: Dict[int, int],
    bound: Dict[int, str],
) -> Tuple[Dict[str, MachOVTableInfo], Tuple[int, int, int], Tuple[int, int]]:
    base_vmaddr: int = layout["base_vmaddr"]
    sections: Dict[Tuple[str, str], Dict[str, Any]] = layout["sections"]

    text_sec = sections.get(("__TEXT", "__text"))
    relro_sec = sections.get(("__DATA_CONST", "__const")) or sections.get(("__DATA", "__const"))
    ro_parts = [s for k in (("__TEXT", "__const"), ("__TEXT", "__cstring")) if (s := sections.get(k)) is not None]
    if not text_sec or not relro_sec or not ro_parts:
        return {}, (0, 0, 0), (0, 0)

    text_rva = text_sec["vmaddr"] - base_vmaddr
    text_end = text_rva + text_sec["size"]

    dr_rva = relro_sec["vmaddr"] - base_vmaddr
    dr_off = relro_sec["offset"]
    dr_size = relro_sec["size"]
    dr_end = dr_rva + dr_size

    ro_spans = [
        (s["vmaddr"] - base_vmaddr, s["vmaddr"] - base_vmaddr + s["size"], s["offset"])
        for s in ro_parts
    ]

    def _read_ro_cstr(rva: int, max_len: int = 220) -> Optional[bytes]:
        for start, end, off in ro_spans:
            if start <= rva < end:
                fo = off + (rva - start)
                limit = min(len(data), fo + min(max_len, end - rva))
                nul = data.find(b"\x00", fo, limit)
                if nul < 0:
                    return None
                return data[fo:nul]
        return None

    # Filter rebased pointers inside relro_sec
    dr_ptrs: Dict[int, int] = {}
    for slot_rva, target_rva in rebased.items():
        if dr_rva <= slot_rva <= dr_end - 8:
            dr_ptrs[slot_rva] = target_rva & ~_APPLE_NON_UNIQUE_RTTI_BIT

    pure_virtual_slots: Set[int] = {
        slot_rva
        for slot_rva, sym in bound.items()
        if dr_rva <= slot_rva <= dr_end - 8 and "pure_virtual" in sym
    }

    # Pass 1: typeinfo -> mangled/unqualified RTTI name
    ti_to_name: Dict[int, str] = {}
    for addr, target in dr_ptrs.items():
        if addr < dr_rva + 8:
            continue
        raw = _read_ro_cstr(target)
        if raw is None:
            continue
        parsed = _parse_itanium_zts(raw)
        if parsed is not None:
            ti_to_name[addr - 8] = parsed

    if not ti_to_name:
        return {}, (dr_rva, dr_off, dr_size), (text_rva, text_end)

    # Pass 2: SI and VMI base classes
    ti_bases: Dict[int, List[Tuple[str, int]]] = {}
    for ti in ti_to_name:
        b1 = dr_ptrs.get(ti + 16, 0)
        if b1 in ti_to_name:
            ti_bases[ti] = [(ti_to_name[b1], 0)]
            continue
        file_off = dr_off + (ti + 16 - dr_rva)
        if 0 <= file_off <= len(data) - 8:
            _vmi_flags, base_cnt = struct.unpack_from("<II", data, file_off)
            if 1 <= base_cnt <= 24:
                bases: List[Tuple[str, int]] = []
                valid = True
                for idx in range(base_cnt):
                    bti = dr_ptrs.get(ti + 24 + idx * 16, 0)
                    if bti not in ti_to_name:
                        valid = False
                        break
                    boff_file = dr_off + (ti + 32 + idx * 16 - dr_rva)
                    if not (0 <= boff_file <= len(data) - 8):
                        valid = False
                        break
                    offset_flags = struct.unpack_from("<q", data, boff_file)[0]
                    bases.append((ti_to_name[bti], offset_flags >> 8))
                if valid and bases:
                    ti_bases[ti] = bases

    # Pass 3: Primary vtables (offset_to_top == 0)
    results: Dict[str, MachOVTableInfo] = {}
    for addr, target in dr_ptrs.items():
        if target not in ti_to_name:
            continue
        first_vf = dr_ptrs.get(addr + 8, 0)
        if not (text_rva <= first_vf < text_end or (addr + 8) in pure_virtual_slots):
            continue
        ott_file = dr_off + (addr - 8 - dr_rva)
        if ott_file < 0 or ott_file + 8 > len(data):
            continue
        offset_to_top = struct.unpack_from("<q", data, ott_file)[0]
        if offset_to_top != 0:
            continue

        cname = ti_to_name[target]
        vfuncs: List[int] = []
        cur = addr + 8
        while cur + 8 <= dr_end:
            if cur in pure_virtual_slots:
                vfuncs.append(-1)
                cur += 8
                continue
            vf = dr_ptrs.get(cur, 0)
            if text_rva <= vf < text_end:
                vfuncs.append(vf)
                cur += 8
            else:
                break

        existing = results.get(cname)
        if existing is None or len(vfuncs) > len(existing.vfuncs):
            results[cname] = MachOVTableInfo(
                class_name=cname,
                typeinfo_rva=target,
                vtable_rva=addr + 8,
                vfuncs=vfuncs,
                bases=ti_bases.get(target, []),
            )

    return results, (dr_rva, dr_off, dr_size), (text_rva, text_end)


def _is_derived_from(classes: Dict[str, MachOVTableInfo], derived: str, base: str) -> bool:
    if derived == base:
        return True
    stack = [derived]
    visited: Set[str] = set()
    while stack:
        cur = stack.pop()
        if cur in visited:
            continue
        visited.add(cur)
        info = classes.get(cur)
        if info is None:
            continue
        for bname, _off in info.bases:
            if bname == base:
                return True
            stack.append(bname)
    return False


def discover_macho_vtable_targets(
    macho_bytes: bytes,
    profile_dict: Optional[Dict[str, Any]] = None,
) -> List[StaticVTableSpec]:
    """Discover all hookable C++ vtable slots in a decrypted ARM64 Mach-O executable.

    Returns deterministically sorted `StaticVTableSpec` entries whose slots reside inside
    `__DATA_CONST,__const` (or `__DATA,__const`), are rebased via `LC_DYLD_INFO`/`LC_DYLD_INFO_ONLY`,
    and point to valid 4-byte-aligned functions inside `__TEXT,__text`.
    """
    layout = _parse_macho_layout(macho_bytes)
    if layout is None:
        return []
    dyld_info = layout["dyld_info"]
    if dyld_info is None:
        # Chained fixups or synthetic minimal Mach-O without LC_DYLD_INFO: skip cleanly.
        return []

    rebased, bound = _parse_dyld_info_tables(
        macho_bytes, layout["base_vmaddr"], layout["segments"], dyld_info
    )
    if not rebased:
        return []

    classes, (dr_rva, dr_off, dr_size), (text_rva, text_end) = _extract_macho_rtti(
        macho_bytes, layout, rebased, bound
    )
    if not classes or dr_size == 0:
        return []

    prof = profile_dict or {}
    vslots = prof.get("vtable_slots", {}) if isinstance(prof.get("vtable_slots"), dict) else {}
    aliases = prof.get("rtti_aliases", {}) if isinstance(prof.get("rtti_aliases"), dict) else {}
    offsets = prof.get("struct_offsets", {}) if isinstance(prof.get("struct_offsets"), dict) else {}

    def _slot(key: str, default: int) -> int:
        val = vslots.get(key)
        if isinstance(val, int) and val >= 0:
            return val
        return default

    specs_by_slot: Dict[int, StaticVTableSpec] = {}
    dr_end = dr_rva + dr_size

    def _add_slot_rva(label: str, slot_rva: int) -> None:
        if slot_rva in specs_by_slot:
            return
        if (slot_rva & 7) != 0 or not (dr_rva <= slot_rva <= dr_end - 8):
            return
        if slot_rva in bound or slot_rva not in rebased:
            return
        orig_rva = rebased[slot_rva]
        if (orig_rva & _APPLE_NON_UNIQUE_RTTI_BIT) != 0:
            return
        if (orig_rva & 3) != 0 or not (text_rva <= orig_rva < text_end):
            return
        specs_by_slot[slot_rva] = StaticVTableSpec(name=label, slot_rva=slot_rva, orig_fn_rva=orig_rva)

    def _add_class_slots(cname: str, slot_indices: Sequence[int]) -> None:
        info = classes.get(cname)
        if info is None:
            return
        nfuncs = len(info.vfuncs)
        for idx in slot_indices:
            if 0 <= idx < nfuncs and info.vfuncs[idx] >= 0:
                _add_slot_rva(f"{cname}[{idx}]", info.vtable_rva + idx * 8)

    # 1. FileUtils (VfsHookService + LiveCatalogHooks + common mod hooks)
    fu_names = {
        str(aliases.get("file_utils", "")),
        str(aliases.get("file_utils_base", "")),
        "N7cocos2d14FileUtilsAppleE",
        "N7cocos2d9FileUtilsE",
    }
    fu_slots = (
        _slot("FileUtilsSlots.GetStringFromFile", 5),
        _slot("FileUtilsSlots.GetDataFromFile", 6),
        _slot("FileUtilsSlots.GetContents", 7),
        _slot("FileUtilsSlots.GetFileData", 8),
        _slot("FileUtilsSlots.FullPathForFilename", 10),
        _slot("FileUtilsSlots.IsFileExistInternal", 46),
        _slot("FileUtilsSlots.IsDirectoryExistInternal", 47),
    )
    for cname in sorted(n for n in fu_names if n):
        _add_class_slots(cname, fu_slots)

    # 2. AppDelegate (LifecycleHookService)
    app_name = str(aliases.get("app_delegate", "AppDelegate")) or "AppDelegate"
    _add_class_slots(
        app_name,
        (
            _slot("AppDelegateSlots.ApplicationDidFinishLaunching", 2),
            _slot("AppDelegateSlots.ApplicationDidEnterBackground", 3),
            _slot("AppDelegateSlots.ApplicationWillEnterForeground", 4),
        ),
    )

    # 3. DisplayLinkDirector (DirectorTickService)
    _add_class_slots(
        "N7cocos2d19DisplayLinkDirectorE",
        (_slot("DirectorSlots.MainLoop", 7),),
    )

    # 4. GLViewImpl (TouchRouterService)
    _add_class_slots(
        "N7cocos2d10GLViewImplE",
        (
            _slot("GLViewImplSlots.HandleTouchesBegin", 29),
            _slot("GLViewImplSlots.HandleTouchesMove", 30),
            _slot("GLViewImplSlots.HandleTouchesEnd", 31),
            _slot("GLViewImplSlots.HandleTouchesCancel", 32),
        ),
    )

    # 5. SceneLifecycleService default scenes + PauseLayer/CourseMode hooks
    scene_slots = (
        _slot("CocosNodeSlots.OnEnter", 96),
        _slot("CocosNodeSlots.OnEnterTransFinish", 97),
        _slot("CocosNodeSlots.OnExit", 98),
        _slot("CocosNodeSlots.OnExitTransStart", 99),
        _slot("CocosNodeSlots.Cleanup", 100),
        _slot("CocosNodeSlots.Visit", 103),
        _slot("CocosNodeSlots.Update", 119),
        _slot("CocosNodeSlots.Init", 155),
    )
    for cname in _SCENE_LIFECYCLE_CLASSES:
        _add_class_slots(cname, scene_slots)
    _add_class_slots("PauseLayer", (_slot("GameplaySeams.PauseLayerCreateOverlaySlot", 197),))

    # 6. SongSelectScene (SongSelectService)
    _add_class_slots(
        "SongSelectScene",
        (
            _slot("SongSelectSeams.SongSelectOnDiffChangedSlot", 172),
            _slot("SongSelectSeams.SongSelectSongSelectedSlot", 190),
            _slot("SongSelectSeams.SongSelectSelectSongSlot", 191),
        ),
    )

    # 7. I18nThemeService (moFileReaderSingleton + BinLocalizationManager)
    _add_class_slots("N9moFileLib21moFileReaderSingletonE", (2,))
    _add_class_slots("N10cocostudio22BinLocalizationManagerE", (3,))

    # 8. GameScene primary + secondary GameModelDelegate vtable (GameplayTelemetryService + GameplayModule)
    gs_name = str(aliases.get("game_scene", "GameScene")) or "GameScene"
    _add_class_slots(
        gs_name,
        (
            _slot("GameplaySeams.GameSceneOnEnterSlot", 96),
            _slot("GameplaySeams.GameSceneOnExitSlot", 98),
            _slot("GameplaySeams.GameSceneVisitSlot", 103),
            _slot("GameplaySeams.GameSceneUpdateSlot", 119),
            _slot("GameplaySeams.GameSceneInitSlot", 155),
            _slot("GameplaySeams.GameSceneSetPausedSlot", 162),
            _slot("GameplaySeams.GameSceneSpecialModSlot", 163),
            _slot("GameplaySeams.GameSceneIsFinishedSlot", 164),
            _slot("GameplaySeams.GameSceneQuitRequestedSlot", 165),
            _slot("GameplaySeams.GameSceneNoteEventSlot", 166),
            _slot("GameplaySeams.GameSceneNoteJudgedSlot", 167),
            _slot("GameplaySeams.GameSceneFinishSlot", 168),
        ),
    )
    gs_info = classes.get(gs_name)
    if gs_info is not None:
        delegate_off = offsets.get("GameplaySeams.GameModelDelegateOffset")
        if not isinstance(delegate_off, int) or delegate_off <= 0:
            for bname, boff in gs_info.bases:
                if bname == "GameModelDelegate" and boff > 0:
                    delegate_off = boff
                    break
        if isinstance(delegate_off, int) and delegate_off > 0:
            sec_hdr_rva = gs_info.vtable_rva + len(gs_info.vfuncs) * 8
            sec_hdr_fo = dr_off + (sec_hdr_rva - dr_rva)
            if dr_rva <= sec_hdr_rva <= dr_end - 32 and 0 <= sec_hdr_fo <= len(macho_bytes) - 16:
                off_to_top = struct.unpack_from("<q", macho_bytes, sec_hdr_fo)[0]
                sec_ti = rebased.get(sec_hdr_rva + 8, 0) & ~_APPLE_NON_UNIQUE_RTTI_BIT
                if off_to_top == -delegate_off and sec_ti == gs_info.typeinfo_rva:
                    sec_table_rva = sec_hdr_rva + 16
                    for key, dflt in (
                        ("GameplaySeams.ModelDelegateNoteMissedSlot", 0),
                        ("GameplaySeams.ModelDelegateNoteJudgedSlot", 1),
                    ):
                        idx = _slot(key, dflt)
                        _add_slot_rva(f"{gs_name}::GameModelDelegate[{idx}]", sec_table_rva + idx * 8)

    # 9. Render*Note & Logic*Note & LogicChart (NotePipelineService)
    render_slots = (
        _slot("GameplaySeams.RenderNoteGetLogicNoteSlot", 161),
        _slot("GameplaySeams.RenderNoteUpdatePosSlot", 162),
        _slot("GameplaySeams.RenderNoteUpdateSlot", 163),
    )
    for cname in _RENDER_NOTE_CLASSES:
        _add_class_slots(cname, render_slots)
    _add_class_slots("RenderArcNote", (_slot("GameplaySeams.RenderArcEnableClipSlot", 166),))

    logic_slots = (
        _slot("GameplaySeams.LogicNoteUpdateSlot", 3),
        _slot("GameplaySeams.LogicLongNoteOnHeldSlot", 12),
    )
    for cname in _LOGIC_NOTE_CLASSES:
        _add_class_slots(cname, logic_slots)
    _add_class_slots("LogicChart", (_slot("GameplaySeams.LogicChartParseAffSlot", 2),))

    # 10. AnomalyHookService (SpecialScene*)
    anomaly_slots = (
        _slot("GameplaySeams.SpecialSceneAnomalyTickSlot", 161),
        _slot("GameplaySeams.SpecialSceneAnomalyTriggerSlot", 162),
        _slot("GameplaySeams.SpecialSceneAudioFadeSlot", 163),
        _slot("GameplaySeams.SpecialSceneFinishDelaySlot", 164),
    )
    for cname in sorted(k for k in classes if k.startswith("SpecialScene")):
        _add_class_slots(cname, anomaly_slots)

    # 11. LiveArtExtension (BackgroundCharacter)
    _add_class_slots("BackgroundCharacter", (_slot("PartnerAbilitySeams.BackgroundCharSetCharSlot", 197),))

    # 12. PartnersExtension (CharacterAbility*)
    ability_slots = (
        _slot("PartnerAbilitySeams.AbilityGetGaugeTypeSlot", 11),
        _slot("PartnerAbilitySeams.AbilityGetGaugeVisualSlot", 12),
        _slot("PartnerAbilitySeams.AbilityGetExtraLostDamageSlot", 18),
        _slot("PartnerAbilitySeams.AbilityGetDrainIntervalSlot", 31),
    )
    for cname in sorted(k for k in classes if k.startswith("CharacterAbility")):
        _add_class_slots(cname, ability_slots)

    # 13. StoryExtension (StorySceneV2, VNScene, VNScript, VNScriptElement subclasses)
    _add_class_slots("StorySceneV2", (_slot("StorySeams.StorySceneOpenEntrySlot", 162),))
    _add_class_slots("VNScene", (_slot("StorySeams.VNSceneInitWithScriptSlot", 162),))
    _add_class_slots("VNScript", (_slot("StorySeams.VNScriptLoadSlot", 2),))
    vn_exec_slot = _slot("StoryVnCommandSeams.VnCommandExecuteSlot", 2)
    for cname in sorted(classes):
        if cname != "VNScriptElement" and (
            cname.startswith("VNScript") or _is_derived_from(classes, cname, "VNScriptElement")
        ):
            _add_class_slots(cname, (vn_exec_slot,))

    return [specs_by_slot[k] for k in sorted(specs_by_slot)]
