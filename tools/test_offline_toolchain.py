#!/usr/bin/env python3
"""
End-to-end offline tests for WP-1.5.0-A (`--auto-adapt` for Android APK & iOS IPA + AOT static bridge)
and WP-1.5.0-B (unified `ark` CLI + pure-Python Cocos2d-x `.plist + .png` sprite atlas bundler).

Runnable under both `pytest` (`python_files = ["test_*.py"]`) and `python -m unittest`.
"""

from __future__ import annotations

import argparse
import json
import pathlib
import plistlib
import struct
import sys
import tempfile
import unittest
import zipfile
import zlib
from unittest.mock import patch

TOOLS_DIR = pathlib.Path(__file__).resolve().parent
REPO_ROOT = TOOLS_DIR.parent
for _p in (str(TOOLS_DIR), str(TOOLS_DIR / "patcher"), str(TOOLS_DIR / "ipc_client")):
    if _p not in sys.path:
        sys.path.insert(0, _p)

import amod_packager  # noqa: E402
import ark_cli  # noqa: E402
import ark_dev_cli  # noqa: E402
import ark_patcher  # noqa: E402
import macho_ipa  # noqa: E402
import sprite_atlas  # noqa: E402
import upgrade_game_version  # noqa: E402
import validate_schemas  # noqa: E402
from rtti_dumper.dump_rtti import Elf64AArch64Analyzer  # noqa: E402


def _encode_adrp_add(pc_addr: int, target_addr: int, reg: int = 0) -> bytes:
    pages = ((target_addr & ~4095) - (pc_addr & ~4095)) >> 12
    u_pages = pages & ((1 << 21) - 1)
    immlo = u_pages & 3
    immhi = (u_pages >> 2) & 0x7FFFF
    adrp = 0x90000000 | (immlo << 29) | (immhi << 5) | reg
    add = 0x91000000 | ((target_addr & 0xFFF) << 10) | (reg << 5) | reg
    return struct.pack("<II", adrp, add)


def _build_synthetic_elf_with_node_getters(
    build_id_hex: str,
    *,
    tag_offset: int,
    visible_offset: int,
    touch_offset: int,
    fn_shift: int = 0,
    gate_word: int = 0x34000088,
    semantic_variant: bool | None = None,
) -> tuple[bytes, dict[str, int]]:
    """Construct an AArch64 ELF64 with Node/Widget direct getters, seeded symbol, and code patch."""
    build_id = bytes.fromhex(build_id_hex)
    note_bytes = struct.pack("<III", 4, len(build_id), 3) + b"GNU\x00" + build_id

    note_off = 0x0400
    rodata_off = 0x1000
    text_off = 0x2000
    relro_off = 0x4000
    rela_off = 0x5000
    dynsym_off = 0x6000
    dynstr_off = 0x6100
    dynamic_off = 0x6200
    shstr_off = 0x6300
    shdr_off = 0x6800
    text_addr = 0x12000
    relro_addr = 0x24000

    classes = [
        ("GameScene", 2),
        ("N7cocos2d4NodeE", 4),
        ("N7cocos2d2ui6WidgetE", 2),
    ]
    rodata = bytearray(b"\x00")
    anchor_rva = rodata_off + len(rodata)
    rodata += b"ark/auto_adapt/android_anchor\x00"
    gate_anchor_rva = rodata_off + len(rodata)
    rodata += b"ark/auto_adapt/gate_anchor\x00"
    zts_rvas: dict[str, int] = {}
    for cname, _ in classes:
        zts_rvas[cname] = rodata_off + len(rodata)
        if cname.startswith("N") and cname.endswith("E"):
            rodata += cname.encode("ascii") + b"\x00"
        else:
            rodata += f"{len(cname)}{cname}".encode("ascii") + b"\x00"

    text = bytearray(b"\x1f\x20\x03\xd5" * (16 + fn_shift // 4))
    fn_rvas: dict[str, int] = {}

    # Seeded GameScene::init (RTTI + pattern + rodata anchor)
    gs_rva = text_addr + len(text)
    fn_rvas["GameScene::init"] = gs_rva
    gs_prologue = struct.pack("<IIII", 0xD10083FF, 0xA9017BFD, 0x910043FD, 0xAA0003F3)
    gs_body = _encode_adrp_add(gs_rva + 16, anchor_rva, reg=0) + struct.pack("<II", 0xAA1303E0, 0xD65F03C0)
    text += gs_prologue + gs_body

    # Seeded StoryGate::check (pattern + rodata anchor + code patch word at +12)
    sg_rva = text_addr + len(text)
    fn_rvas["StoryGate::check"] = sg_rva
    sg_prologue = struct.pack("<IIII", 0xD10043FF, 0xA9007BFD, 0xB9400808, gate_word)
    sg_body = _encode_adrp_add(sg_rva + 16, gate_anchor_rva, reg=1) + struct.pack("<II", 0xAA0103E0, 0xD65F03C0)
    text += sg_prologue + sg_body

    # Unseeded helper (only 16B prologue, must stay disabled in auto-adapt)
    uh_rva = text_addr + len(text)
    fn_rvas["Unseeded::helper"] = uh_rva
    text += struct.pack("<IIIIII", 0xD100C3FF, 0xA9027BFD, 0x910083FD, 0x52800080, 0xA9427BFD, 0xD65F03C0)

    # Direct 8-byte Node::getTag getter: ldr w0, [x0, #tag_offset]; ret
    get_tag_rva = text_addr + len(text)
    text += struct.pack("<II", 0xB9400000 | ((tag_offset // 4) << 10), 0xD65F03C0)

    # Direct 8-byte Node::isVisible getter: ldrb w0, [x0, #visible_offset]; ret
    is_vis_rva = text_addr + len(text)
    text += struct.pack("<II", 0x39400000 | (visible_offset << 10), 0xD65F03C0)

    # Direct 8-byte Widget::isTouchEnabled getter: ldrb w0, [x0, #touch_offset]; ret
    is_touch_rva = text_addr + len(text)
    text += struct.pack("<II", 0x39400000 | (touch_offset << 10), 0xD65F03C0)

    stub_rva = text_addr + len(text)
    text += struct.pack("<II", 0x52800020, 0xD65F03C0)

    frame_off, header_off = 0x3000, 0x3800
    cie = b"\0\0\0\0\x01zR\0\x01\x7c\x1e\x01\x1b"
    frame = bytearray(struct.pack("<I", len(cie)) + cie)
    table = bytearray()

    def add_function_range(addr: int, size: int) -> None:
        fde = len(frame)
        frame.extend(struct.pack("<IIii", 12, fde + 4, addr - frame_off - fde - 8, size))
        table.extend(struct.pack("<ii", addr - header_off, frame_off + fde - header_off))

    if semantic_variant is not None:
        add_function_range(gs_rva, len(gs_prologue) + len(gs_body))
        for i in range(30):
            string_rva = rodata_off + len(rodata)
            rodata += f"synthetic/layout/{i:02d}\0".encode("ascii")
            rodata += bytes(-len(rodata) % 8)
            float_rva = rodata_off + len(rodata)
            rodata += struct.pack("<d", 1.25 + i / 8)
            for clone in range(2 if semantic_variant and i >= 24 else 1):
                name = f"Synthetic::{i:02d}" + ("_clone" if clone else "")
                addr = text_addr + len(text)
                fn_rvas[name] = addr
                reg = 9 if semantic_variant and i % 4 != 1 else 3
                field = 0x38 + (8 if i % 2 else 16) if semantic_variant else 0x38
                if i == 0:
                    # No literal references for this candidate: require the ArkBind virtual role.
                    code = bytearray(struct.pack("<III", 0x52800280 | reg, 0x52800340 | reg, 0x1E6E1000 | reg))
                else:
                    code = bytearray(_encode_adrp_add(addr, string_rva, reg))
                    code += struct.pack("<I", 0x5C000000 | (((float_rva - addr - 8) // 4 & 0x7FFFF) << 5) | reg)
                # Conditional edge into the common tail; inserted code shifts the edge target.
                inserted = semantic_variant and i % 4 >= 2
                code += struct.pack("<I", 0xB4000000 | ((4 + int(inserted)) << 5) | reg)
                code += struct.pack("<III", 0xF9400000 | ((field // 8) << 10) | (reg << 5) | reg,
                                    0x52800280 | reg, 0x11000C00 | (reg << 5) | reg)
                if inserted:
                    code += struct.pack("<I", 0x5280CAA0 | reg)
                code += struct.pack("<IIIIIII", 0x52802100 | reg, 0xD2805540 | reg, 0xA9007BFD,
                                    0x5280F0C0 | reg, 0xA9407BFD, 0xAA0003E0 | (reg << 16), 0xD65F03C0)
                text += code
                add_function_range(addr, len(code))
    frame_header = struct.pack("<BBBBiI", 1, 0x1B, 3, 0x3B, frame_off - header_off - 4, len(table) // 8) + table

    relro = bytearray()
    relas: list[tuple[int, int, int]] = []

    def add_qword(val: int, reloc_target: int | None = None) -> int:
        addr = relro_addr + len(relro)
        relro.extend(struct.pack("<Q", val))
        if reloc_target is not None:
            relas.append((addr, Elf64AArch64Analyzer.R_AARCH64_RELATIVE, reloc_target))
        return addr

    ti_rvas: dict[str, int] = {}
    for cname, _ in classes:
        ti_addr = add_qword(0)
        add_qword(0, zts_rvas[cname])
        add_qword(0)
        ti_rvas[cname] = ti_addr

    vtable_targets = {
        "GameScene": [gs_rva, stub_rva],
        "N7cocos2d4NodeE": [stub_rva, get_tag_rva, is_vis_rva, stub_rva],
        "N7cocos2d2ui6WidgetE": [stub_rva, is_touch_rva],
    }
    if semantic_variant is not None:
        relas.append((ti_rvas["GameScene"] + 16, Elf64AArch64Analyzer.R_AARCH64_RELATIVE,
                      ti_rvas["N7cocos2d4NodeE"]))
        vtable_targets["GameScene"] = [fn_rvas["Synthetic::00"], gs_rva]
    for cname, _ in classes:
        add_qword(0)  # offset_to_top == 0
        add_qword(0, ti_rvas[cname])
        for target in vtable_targets[cname]:
            add_qword(0, target)

    rela_bytes = b"".join(struct.pack("<QQq", r_off, r_info, r_add) for r_off, r_info, r_add in relas)
    dynsym_bytes = b"\x00" * 24
    dynstr_bytes = b"\x00"
    dynamic_bytes = struct.pack("<qQ", 0, 0)

    sec_defs = [
        ("", 0, 0, 0, 0, 0, 0, 0),
        (".note.gnu.build-id", 7, 2, note_off, note_off, len(note_bytes), 0, 0),
        (".rodata", 1, 2, rodata_off, rodata_off, len(rodata), 0, 0),
        (".text", 1, 6, text_addr, text_off, len(text), 0, 0),
        (".data.rel.ro", 1, 3, relro_addr, relro_off, len(relro), 0, 0),
        (".rela.dyn", 4, 2, rela_off, rela_off, len(rela_bytes), 6, 24),
        (".dynsym", 11, 2, dynsym_off, dynsym_off, len(dynsym_bytes), 7, 24),
        (".dynstr", 3, 2, dynstr_off, dynstr_off, len(dynstr_bytes), 0, 0),
        (".dynamic", 6, 3, dynamic_off, dynamic_off, len(dynamic_bytes), 7, 16),
    ]
    if semantic_variant is not None:
        sec_defs.extend((
            (".eh_frame", 1, 2, frame_off, frame_off, len(frame), 0, 0),
            (".eh_frame_hdr", 1, 2, header_off, header_off, len(frame_header), 0, 0),
        ))
    shstr = bytearray(b"\x00")
    sh_name_offs: list[int] = []
    for name, *_ in sec_defs:
        if not name:
            sh_name_offs.append(0)
        else:
            sh_name_offs.append(len(shstr))
            shstr += name.encode("ascii") + b"\x00"
    shstr_name_off = len(shstr)
    shstr += b".shstrtab\x00"
    sec_defs.append((".shstrtab", 3, 0, shstr_off, shstr_off, len(shstr), 0, 0))
    sh_name_offs.append(shstr_name_off)

    shstrndx = len(sec_defs) - 1
    buf = bytearray(shdr_off + len(sec_defs) * 64)
    buf[0:64] = b"\x7fELF\x02\x01\x01" + b"\x00" * 9 + struct.pack(
        "<HHIQQQIHHHHHH", 3, 183, 1, 0, 0, shdr_off, 0, 64, 0, 0, 64, len(sec_defs), shstrndx
    )
    for off, blob in (
        (note_off, note_bytes),
        (rodata_off, rodata),
        (text_off, text),
        (relro_off, relro),
        (rela_off, rela_bytes),
        (dynsym_off, dynsym_bytes),
        (dynstr_off, dynstr_bytes),
        (dynamic_off, dynamic_bytes),
        (shstr_off, shstr),
    ):
        buf[off : off + len(blob)] = blob
    for idx, (_name, stype, flags, addr, off, size, link, entsize) in enumerate(sec_defs):
        struct.pack_into(
            "<IIQQQQIIQQ", buf, shdr_off + idx * 64, sh_name_offs[idx], stype, flags, addr, off, size, link, 0, 8, entsize
        )
    if semantic_variant is not None:
        buf[frame_off:frame_off + len(frame)] = frame
        buf[header_off:header_off + len(frame_header)] = frame_header
    return bytes(buf), fn_rvas


def _build_synthetic_ios_macho_exe(
    uuid_hex: str,
    *,
    fn_shift: int = 0,
    add_code_sig: bool = True,
) -> tuple[bytes, dict[str, int]]:
    """Construct a decrypted thin ARM64 Mach-O executable with __text, __cstring, and __LINKEDIT."""
    base_vm = 0x100000000
    text_rva = 0x4000
    text_size = 0x1000
    cstr_rva = 0x5000
    cstr_size = 0x1000
    linkedit_off = 0x8000

    # __TEXT,__cstring anchors
    cstr = bytearray(b"\x00")
    parse_anchor_rva = cstr_rva + len(cstr)
    cstr += b"ark/ios/parse_ast_anchor\x00"
    gate_anchor_rva = cstr_rva + len(cstr)
    cstr += b"ark/ios/scenecontrol_gate_anchor\x00"
    ambig_anchor_rva = cstr_rva + len(cstr)
    cstr += b"ark/ios/ambig_anchor\x00"

    # __TEXT,__text instructions
    text = bytearray(b"\x1f\x20\x03\xd5" * (fn_shift // 4))
    fn_rvas: dict[str, int] = {}

    # 1. ChartCompile::parse_ast (inline-hookable, seeded via pattern + rodata_anchor)
    pa_rva = text_rva + len(text)
    fn_rvas["ChartCompile::parse_ast"] = pa_rva
    pa_prologue = struct.pack("<IIII", 0xA9BE4FF4, 0xA9017BFD, 0x910043FD, 0xAA0003F3)
    pa_body = _encode_adrp_add(pa_rva + 16, parse_anchor_rva, reg=0) + struct.pack("<II", 0xAA1303E0, 0xD65F03C0)
    text += pa_prologue + pa_body

    # 2. ChartCompile::scenecontrol_gate (code-patch gate at +0, seeded via pattern + rodata_anchor)
    sc_rva = text_rva + len(text)
    fn_rvas["ChartCompile::scenecontrol_gate"] = sc_rva
    sc_prologue = struct.pack("<IIII", 0x37000088, 0xA9007BFD, 0x910003FD, 0xAA0003F4)
    sc_body = _encode_adrp_add(sc_rva + 16, gate_anchor_rva, reg=1) + struct.pack("<II", 0xAA1403E0, 0xD65F03C0)
    text += sc_prologue + sc_body

    # 3. ScorePolicy::online_eligible (unseeded prologue-only -> MUST be disabled by auto-adapt)
    sp_rva = text_rva + len(text)
    fn_rvas["ScorePolicy::online_eligible"] = sp_rva
    text += struct.pack("<IIII", 0xD10083FF, 0xA9017BFD, 0x52800020, 0xD65F03C0)

    # 4. Ambiguous seeded function (appears twice -> MUST be disabled by auto-adapt)
    amb_prologue = struct.pack("<IIII", 0xD100C3FF, 0xA9027BFD, 0x910083FD, 0x52800100)
    amb1_rva = text_rva + len(text)
    fn_rvas["Ambig::dup"] = amb1_rva
    text += amb_prologue + _encode_adrp_add(amb1_rva + 16, ambig_anchor_rva, reg=2) + struct.pack("<II", 0xAA0203E0, 0xD65F03C0)
    amb2_rva = text_rva + len(text)
    text += amb_prologue + _encode_adrp_add(amb2_rva + 16, ambig_anchor_rva, reg=2) + struct.pack("<II", 0xAA0203E0, 0xD65F03C0)

    # Build Mach-O load commands
    cmds: list[bytes] = []
    # LC_SEGMENT_64 __TEXT with 2 sections: __text and __cstring
    seg_text = bytearray(72 + 80 * 2)
    struct.pack_into("<II", seg_text, 0, macho_ipa.LC_SEGMENT_64, len(seg_text))
    seg_text[8:14] = b"__TEXT"
    struct.pack_into("<QQQQIIII", seg_text, 24, base_vm, linkedit_off, 0, linkedit_off, 5, 5, 2, 0)
    # Section 0: __TEXT,__text
    seg_text[72:78] = b"__text"
    seg_text[88:94] = b"__TEXT"
    struct.pack_into("<QQI", seg_text, 104, base_vm + text_rva, text_size, text_rva)
    # Section 1: __TEXT,__cstring
    s2 = 72 + 80
    seg_text[s2 : s2 + 9] = b"__cstring"
    seg_text[s2 + 16 : s2 + 22] = b"__TEXT"
    struct.pack_into("<QQI", seg_text, s2 + 32, base_vm + cstr_rva, cstr_size, cstr_rva)
    cmds.append(bytes(seg_text))

    # __LINKEDIT
    sig_blob = b"\xfa\xde\x0c\xc0" + b"\x00" * 60 if add_code_sig else b""
    strtab = b"\x00_main\x00"
    nlists = struct.pack("<IBBHQ", 1, macho_ipa.N_EXT | macho_ipa.N_SECT, 1, 0, base_vm + text_rva)
    symoff = linkedit_off
    stroff = symoff + len(nlists)
    sigoff = stroff + len(strtab)
    le_size = len(nlists) + len(strtab) + len(sig_blob)

    seg_le = bytearray(72)
    struct.pack_into("<II", seg_le, 0, macho_ipa.LC_SEGMENT_64, 72)
    seg_le[8:18] = b"__LINKEDIT"
    struct.pack_into("<QQQQIIII", seg_le, 24, base_vm + linkedit_off, 0x4000, linkedit_off, le_size, 1, 1, 0, 0)
    cmds.append(bytes(seg_le))

    cmds.append(struct.pack("<II", macho_ipa.LC_UUID, 24) + bytes.fromhex(uuid_hex))
    cmds.append(
        struct.pack("<IIIIII", macho_ipa.LC_BUILD_VERSION, 24, macho_ipa.PLATFORM_IOS, 0x000E0000, 0x00100500, 0)
    )
    cmds.append(struct.pack("<IIIIII", macho_ipa.LC_ENCRYPTION_INFO_64, 24, text_rva, text_size, 0, 0))
    cmds.append(struct.pack("<IIIIII", macho_ipa.LC_SYMTAB, 24, symoff, 1, stroff, len(strtab)))
    if add_code_sig:
        cmds.append(struct.pack("<IIII", macho_ipa.LC_CODE_SIGNATURE, 16, sigoff, len(sig_blob)))

    cmd_blob = b"".join(cmds)
    hdr = struct.pack(
        "<IIIIIIII", macho_ipa.MH_MAGIC_64, macho_ipa.CPU_TYPE_ARM64, 0, macho_ipa.MH_EXECUTE, len(cmds), len(cmd_blob), 0, 0
    )
    out = bytearray(linkedit_off)
    out[0:32] = hdr
    out[32 : 32 + len(cmd_blob)] = cmd_blob
    out[text_rva : text_rva + len(text)] = text
    out[cstr_rva : cstr_rva + len(cstr)] = cstr
    out.extend(nlists)
    out.extend(strtab)
    out.extend(sig_blob)
    return bytes(out), fn_rvas


def _build_synthetic_ios_loader_dylib() -> bytes:
    cmds: list[bytes] = []
    seg_text = bytearray(72 + 80)
    struct.pack_into("<II", seg_text, 0, macho_ipa.LC_SEGMENT_64, len(seg_text))
    seg_text[8:14] = b"__TEXT"
    struct.pack_into("<QQQQIIII", seg_text, 24, 0x100000000, 0x8000, 0, 0x8000, 5, 5, 1, 0)
    seg_text[72:78] = b"__text"
    seg_text[88:94] = b"__TEXT"
    struct.pack_into("<QQI", seg_text, 104, 0x100004000, 0x100, 0x4000)
    cmds.append(bytes(seg_text))

    strtab = b"\x00_ark_get_host_api\x00"
    nlists = struct.pack("<IBBHQ", 1, macho_ipa.N_EXT | macho_ipa.N_SECT, 1, 0, 0x100004000)
    seg_le = bytearray(72)
    struct.pack_into("<II", seg_le, 0, macho_ipa.LC_SEGMENT_64, 72)
    struct.pack_into("<QQQQIIII", seg_le, 24, 0x100008000, 0x4000, 0x8000, len(nlists) + len(strtab), 1, 1, 0, 0)
    seg_le[8:18] = b"__LINKEDIT"
    cmds.append(bytes(seg_le))

    cmds.append(
        struct.pack("<IIIIII", macho_ipa.LC_BUILD_VERSION, 24, macho_ipa.PLATFORM_IOS, 0x000E0000, 0x00100500, 0)
    )
    cmds.append(struct.pack("<IIIIII", macho_ipa.LC_SYMTAB, 24, 0x8000, 1, 0x8000 + len(nlists), len(strtab)))
    dylib_id = b"@rpath/libarkloader.dylib\x00"
    csz = (24 + len(dylib_id) + 7) & ~7
    cmds.append(
        struct.pack("<IIIIII", macho_ipa.LC_ID_DYLIB, csz, 24, 2, 0x10000, 0x10000)
        + dylib_id
        + b"\x00" * (csz - 24 - len(dylib_id))
    )
    cmd_blob = b"".join(cmds)
    hdr = struct.pack(
        "<IIIIIIII", macho_ipa.MH_MAGIC_64, macho_ipa.CPU_TYPE_ARM64, 0, macho_ipa.MH_DYLIB, len(cmds), len(cmd_blob), 0, 0
    )
    out = bytearray(0x8000)
    out[0:32] = hdr
    out[32 : 32 + len(cmd_blob)] = cmd_blob
    out.extend(nlists)
    out.extend(strtab)
    return bytes(out)


class OfflineToolchainTests(unittest.TestCase):
    def test_dev_watch_preflights_and_sends_only_incremental_changes(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            (root / "mod.json").write_text(json.dumps({
                "manifest_version": 2, "id": "demo.watch", "name": "Watch Test", "version": "1.0.0",
                "loader_api": "^1.0.0", "entry_script": "main.lua",
            }), encoding="utf-8")
            entry, atlas = root / "main.lua", root / "frame.plist"
            entry.write_bytes(b"return 1")
            atlas.write_bytes(b"binary plist data")
            args = argparse.Namespace(watch=root, interval=0.5, luac="test-luac", host="127.0.0.1", port=24680,
                                      token="fake-test-token", token_file=None)
            with patch.object(ark_dev_cli, "ArkJsonRpcClient") as client_class, \
                 patch.object(ark_dev_cli.subprocess, "run") as compiler, \
                 patch.object(ark_dev_cli.time, "sleep") as wait:
                client = client_class.return_value
                client.connected = False

                def handshake(_name, *, mod_scope):
                    self.assertEqual(mod_scope, ["demo.watch"])
                    client.connected = True
                    return {"result": {"developer_mode": True}}

                def compile_lua(command, **kwargs):
                    if command[-1] == "-v":
                        return ark_dev_cli.subprocess.CompletedProcess(command, 0, b"Lua 5.4", b"")
                    bad = kwargs["input"] == b"invalid Lua"
                    return ark_dev_cli.subprocess.CompletedProcess(command, int(bad), b"", b"syntax error" if bad else b"")

                def edit(_interval):
                    if wait.call_count == 1:
                        entry.write_bytes(b"invalid Lua")
                    elif wait.call_count == 2:
                        entry.write_bytes(b"return 2")
                        atlas.unlink()
                    else:
                        raise KeyboardInterrupt

                client.handshake.side_effect = handshake
                client.call.return_value = {"result": {"reloaded": ["demo.watch"]}}
                compiler.side_effect = compile_lua
                wait.side_effect = edit
                self.assertEqual(ark_dev_cli.run_watch(args, args.token), 0)
                self.assertEqual(client.call.call_count, 2)
                first, second = (call.args for call in client.call.call_args_list)
                self.assertEqual(first[0], "dev.sync")
                self.assertEqual({item["path"] for item in first[1]["changes"]}, {"mod.json", "main.lua", "frame.plist"})
                self.assertEqual(second[1]["changes"], [
                    {"path": "main.lua", "hex": b"return 2".hex()}, {"path": "frame.plist", "hex": None},
                ])

    def test_semantic_relocation_compiler_variants_and_ambiguity(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            folder = pathlib.Path(td)
            old = folder / "before.so"
            new = folder / "after.so"
            baseline_id = "1234567890abcdef" * 2
            stock, before = _build_synthetic_elf_with_node_getters(
                baseline_id, tag_offset=344, visible_offset=200, touch_offset=412, semantic_variant=False,
            )
            modified, after = _build_synthetic_elf_with_node_getters(
                "fedcba0987654321" * 2, tag_offset=360, visible_offset=216, touch_offset=420,
                fn_shift=96, semantic_variant=True,
            )
            old.write_bytes(stock)
            new.write_bytes(modified)
            analyzer = Elf64AArch64Analyzer(old)
            profile = folder / "base.profile.json"
            profile.write_text(json.dumps({
                "schema_version": 2, "profile_id": "synthetic", "platform": "android-arm64",
                "arch": "arm64-v8a", "build_id": baseline_id, "game_version": "1.0.0",
                "symbols": {name: {"rva": hex(rva), "bytes": analyzer.read_code_at(rva, 16).hex(" ")}
                            for name, rva in before.items() if name.startswith("Synthetic::")},
            }), encoding="utf-8")
            adapted = upgrade_game_version.auto_adapt_binary(new, base_profile_path=profile, old_binary=old)
            results = adapted.report["symbol_relocation"]["symbols"]
            recovered = 0
            for i in range(30):
                name = f"Synthetic::{i:02d}"
                entry = adapted.profile["symbols"][name]
                if i >= 24:
                    self.assertEqual(entry, {"disabled": True})
                    self.assertEqual(results[name]["disabled_reason"], "function_semantic_ambiguous")
                elif not entry.get("disabled"):
                    self.assertEqual(int(entry["rva"], 0), after[name])
                    self.assertIn(results[name]["evidence"], {"function_semantic_cfg", "function_semantic_inlining"})
                    recovered += 1
            self.assertGreaterEqual(recovered / 24, 0.95, results)
            self.assertEqual(results["Synthetic::00"]["evidence"], "function_semantic_cfg")
            self.assertTrue(any(result["evidence"] == "function_semantic_inlining" for result in results.values()))

    def test_android_auto_adapt_standalone_node_widget_and_apk_bundling(self) -> None:
        profile_schema = validate_schemas.load_schema("schemas/binding_profile.schema.json")
        with tempfile.TemporaryDirectory(prefix="ark_android_adapt_") as td:
            tmp = pathlib.Path(td)
            old_bid = "1010101020202020303030304040404050505050"
            new_bid = "f0f0f0f0e0e0e0e0d0d0d0d0c0c0c0c0b0b0b0b0"

            old_bytes, old_rvas = _build_synthetic_elf_with_node_getters(
                old_bid, tag_offset=344, visible_offset=200, touch_offset=412, fn_shift=0
            )
            new_bytes, new_rvas = _build_synthetic_elf_with_node_getters(
                new_bid, tag_offset=352, visible_offset=208, touch_offset=420, fn_shift=0x40
            )
            old_so = tmp / "old_libcocos2dcpp.so"
            new_so = tmp / "new_libcocos2dcpp.so"
            old_so.write_bytes(old_bytes)
            new_so.write_bytes(new_bytes)
            old_elf = Elf64AArch64Analyzer(old_so)

            gs_rva = old_rvas["GameScene::init"]
            sg_rva = old_rvas["StoryGate::check"]
            uh_rva = old_rvas["Unseeded::helper"]
            gs_16 = old_elf.read_code_at(gs_rva, 16)
            gs_tail = old_elf.read_code_at(gs_rva + 24, 8)
            sg_16 = old_elf.read_code_at(sg_rva, 16)
            sg_tail = old_elf.read_code_at(sg_rva + 24, 8)

            profiles_dir = tmp / "profiles"
            profiles_dir.mkdir()
            base_prof = {
                "schema_version": 2,
                "profile_id": f"android-arm64-{old_bid[:8]}",
                "platform": "android-arm64",
                "arch": "arm64-v8a",
                "build_id": old_bid,
                "game_version": "7.3.1",
                "rtti_aliases": {"game_scene": "GameScene"},
                "platform_symbols": {"fmod_lib": "libfmod.so"},
                "vtable_slots": {
                    "CocosNodeSlots.ExpectedSlotCount": 4,
                    "CocosNodeSlots.GetTag": 1,
                    "CocosNodeSlots.IsVisible": 2,
                    "CocosWidgetSlots.ExpectedSlotCount": 2,
                    "CocosWidgetSlots.IsTouchEnabled": 1,
                },
                "struct_offsets": {
                    "CocosNodeOffsets.Tag": 344,
                    "CocosNodeOffsets.Visible": 200,
                    "CocosWidgetSlots.TouchEnabledOffset": 412,
                },
                "data_rvas": {},
                "symbols": {
                    "GameScene::init": {
                        "rva": hex(gs_rva),
                        "bytes": gs_16.hex(" "),
                        "relocation": {
                            "pattern": f"{gs_16.hex(' ')} ?? ?? ?? ?? ?? ?? ?? ?? {gs_tail.hex(' ')}",
                            "rtti": {"name": "GameScene", "slot": 0},
                            "rodata_anchor": "ark/auto_adapt/android_anchor",
                        },
                    },
                    "StoryGate::check": {
                        "rva": hex(sg_rva),
                        "bytes": sg_16.hex(" "),
                        "relocation": {
                            "pattern": f"{sg_16.hex(' ')} ?? ?? ?? ?? ?? ?? ?? ?? {sg_tail.hex(' ')}",
                            "rodata_anchor": "ark/auto_adapt/gate_anchor",
                        },
                    },
                    "Unseeded::helper": {
                        "rva": hex(uh_rva),
                        "bytes": old_elf.read_code_at(uh_rva, 16).hex(" "),
                    },
                },
                "code_patches": {
                    "StoryGate.bypass": {
                        "sites": [
                            {
                                "symbol": "StoryGate::check",
                                "word_offset": 12,
                                "expected_word": "0x34000088",
                                "replacement_word": "0xd503201f",
                            }
                        ]
                    }
                },
            }
            (profiles_dir / f"android-arm64-{old_bid[:8]}.profile.json").write_text(
                json.dumps(base_prof, indent=2), encoding="utf-8"
            )

            # 1. Run standalone auto_adapt_binary WITHOUT old_binary (proves Node/Widget direct-getter recovery)
            res = upgrade_game_version.auto_adapt_binary(new_so, profiles_dir=profiles_dir)
            self.assertIsNone(res.exact_match_path)
            self.assertEqual(res.profile_id, f"auto-{new_bid[:8]}")
            self.assertEqual(res.profile_filename, f"auto-{new_bid[:8]}.profile.json")
            self.assertNotIn("review_required", res.profile)
            self.assertEqual(validate_schemas.validate_instance(res.profile, profile_schema), [])
            # High-confidence relocated symbols enabled; low-confidence unseeded symbol forced disabled
            self.assertEqual(res.profile["symbols"]["GameScene::init"]["rva"], hex(new_rvas["GameScene::init"]))
            self.assertEqual(res.profile["symbols"]["StoryGate::check"]["rva"], hex(new_rvas["StoryGate::check"]))
            self.assertEqual(res.profile["symbols"]["Unseeded::helper"], {"disabled": True})
            self.assertFalse(res.profile["code_patches"]["StoryGate.bypass"].get("disabled", False))
            # Shifted Node & Widget struct offsets recovered directly from target getters
            self.assertEqual(res.profile["struct_offsets"]["CocosNodeOffsets.Tag"], 352)
            self.assertEqual(res.profile["struct_offsets"]["CocosNodeOffsets.Visible"], 208)
            self.assertEqual(res.profile["struct_offsets"]["CocosWidgetSlots.TouchEnabledOffset"], 420)

            # 2. APK patcher prepare_apk_auto_adapt + repackage_apk_zip bundling into assets/ark_profiles/
            in_apk = tmp / "base.apk"
            out_apk = tmp / "patched-unsigned.apk"
            fake_loader = tmp / "libarkloader.so"
            fake_loader.write_bytes(b"\x7fELF" + b"\x00" * 60)
            with zipfile.ZipFile(in_apk, "w") as zf:
                zf.writestr("classes.dex", b"dex\n035\x00arkloader\x00")
                zf.writestr("lib/arm64-v8a/libcocos2dcpp.so", new_bytes)
                zf.writestr("assets/songs/songlist", b"stock")

            # Without auto_adapt: unmatched, nothing injected
            arc0, raw0, info0 = ark_patcher.prepare_apk_auto_adapt(
                in_apk, auto_adapt=False, profiles_dir=profiles_dir
            )
            self.assertIsNone(arc0)
            self.assertIsNone(raw0)
            self.assertEqual(info0["status"], "unmatched")

            # With auto_adapt=True: generates & injects assets/ark_profiles/auto-<short_id>.profile.json
            arc1, raw1, info1 = ark_patcher.prepare_apk_auto_adapt(
                in_apk, auto_adapt=True, profiles_dir=profiles_dir
            )
            expected_arc = f"assets/ark_profiles/auto-{new_bid[:8]}.profile.json"
            self.assertEqual(arc1, expected_arc)
            self.assertIsNotNone(raw1)
            self.assertEqual(info1["status"], "auto_adapted")
            ark_patcher.repackage_apk_zip(
                in_apk,
                out_apk,
                {"lib/arm64-v8a/libarkloader.so": fake_loader},
                extra_bytes_map={arc1: raw1},
                strip_assets=True,
            )
            with zipfile.ZipFile(out_apk, "r") as zout:
                self.assertIn(expected_arc, zout.namelist())
                self.assertNotIn("assets/songs/songlist", zout.namelist())
                bundled_prof = json.loads(zout.read(expected_arc).decode("utf-8"))
                self.assertEqual(bundled_prof["profile_id"], f"auto-{new_bid[:8]}")
                self.assertEqual(bundled_prof["symbols"]["Unseeded::helper"], {"disabled": True})
            self.assertEqual(ark_patcher.cmd_inspect(out_apk), 0)

            # 3. Exact Build-ID match in profiles_dir skips auto-adaptation
            (profiles_dir / f"android-arm64-{new_bid[:8]}.profile.json").write_bytes(raw1)
            arc2, raw2, info2 = ark_patcher.prepare_apk_auto_adapt(
                in_apk, auto_adapt=True, profiles_dir=profiles_dir
            )
            self.assertIsNone(arc2)
            self.assertIsNone(raw2)
            self.assertEqual(info2["status"], "matched")

    def test_ios_patch_ipa_auto_adapt_emits_bundled_profile_and_static_bridge(self) -> None:
        profile_schema = validate_schemas.load_schema("schemas/binding_profile.schema.json")
        with tempfile.TemporaryDirectory(prefix="ark_ios_adapt_") as td:
            tmp = pathlib.Path(td)
            old_uuid = "11223344556677889900aabbccddeeff"
            new_uuid = "fedcba98765432100123456789abcdef"

            old_exe, old_rvas = _build_synthetic_ios_macho_exe(old_uuid, fn_shift=0)
            new_exe, new_rvas = _build_synthetic_ios_macho_exe(new_uuid, fn_shift=0x40)

            pa_rva = old_rvas["ChartCompile::parse_ast"]
            sc_rva = old_rvas["ChartCompile::scenecontrol_gate"]
            sp_rva = old_rvas["ScorePolicy::online_eligible"]
            am_rva = old_rvas["Ambig::dup"]

            pa_16 = old_exe[pa_rva : pa_rva + 16]
            pa_tail = old_exe[pa_rva + 24 : pa_rva + 32]
            sc_16 = old_exe[sc_rva : sc_rva + 16]
            sc_tail = old_exe[sc_rva + 24 : sc_rva + 32]
            am_16 = old_exe[am_rva : am_rva + 16]
            am_tail = old_exe[am_rva + 24 : am_rva + 32]

            profiles_dir = tmp / "profiles"
            profiles_dir.mkdir()
            base_ios_prof = {
                "schema_version": 2,
                "profile_id": f"ios-arm64-{old_uuid[:8]}",
                "platform": "ios-arm64",
                "arch": "arm64",
                "build_id": old_uuid,
                "game_version": "7.3.1",
                "rtti_aliases": {"file_utils": "N7cocos2d14FileUtilsAppleE"},
                "platform_symbols": {"fmod_lib": "Arc-mobile"},
                "vtable_slots": {},
                "struct_offsets": {},
                "data_rvas": {},
                "symbols": {
                    "ChartCompile::parse_ast": {
                        "rva": hex(pa_rva),
                        "bytes": pa_16.hex(" "),
                        "relocation": {
                            "pattern": f"{pa_16.hex(' ')} ?? ?? ?? ?? ?? ?? ?? ?? {pa_tail.hex(' ')}",
                            "rodata_anchor": "ark/ios/parse_ast_anchor",
                        },
                    },
                    "ChartCompile::scenecontrol_gate": {
                        "rva": hex(sc_rva),
                        "bytes": sc_16.hex(" "),
                        "relocation": {
                            "pattern": f"{sc_16.hex(' ')} ?? ?? ?? ?? ?? ?? ?? ?? {sc_tail.hex(' ')}",
                            "rodata_anchor": "ark/ios/scenecontrol_gate_anchor",
                        },
                    },
                    "ScorePolicy::online_eligible": {
                        "rva": hex(sp_rva),
                        "bytes": old_exe[sp_rva : sp_rva + 16].hex(" "),
                    },
                    "Ambig::dup": {
                        "rva": hex(am_rva),
                        "bytes": am_16.hex(" "),
                        "relocation": {
                            "pattern": f"{am_16.hex(' ')} ?? ?? ?? ?? ?? ?? ?? ?? {am_tail.hex(' ')}",
                            "rodata_anchor": "ark/ios/ambig_anchor",
                        },
                    },
                },
                "code_patches": {
                    "ChartCompile.scenecontrol_gate": {
                        "disabled": False,
                        "sites": [
                            {
                                "symbol": "ChartCompile::scenecontrol_gate",
                                "word_offset": 0,
                                "expected_word": "0x37000088",
                                "replacement_word": "0x14000004",
                            }
                        ],
                    }
                },
            }
            (profiles_dir / f"ios-arm64-{old_uuid[:8]}.profile.json").write_text(
                json.dumps(base_ios_prof, indent=2), encoding="utf-8"
            )

            loader_dylib = tmp / "libarkloader.dylib"
            loader_dylib.write_bytes(_build_synthetic_ios_loader_dylib())

            orig_ipa = tmp / "unknown-ios.ipa"
            plist_bytes = plistlib.dumps(
                {
                    "CFBundleExecutable": "Arc-mobile",
                    "CFBundleIdentifier": "moe.low.arc",
                    "CFBundleShortVersionString": "7.4.0",
                    "CFBundleVersion": "42",
                },
                fmt=plistlib.FMT_BINARY,
            )
            with zipfile.ZipFile(orig_ipa, "w") as zf:
                zf.writestr("Payload/Arc-mobile.app/Info.plist", plist_bytes)
                zf.writestr("Payload/Arc-mobile.app/Arc-mobile", new_exe)
                zf.writestr("Payload/Arc-mobile.app/_CodeSignature/CodeResources", b"stale")

            # 1. Explicit VTable-only mode skips both adaptation and static bridge emission
            out_no_adapt = tmp / "out-no-adapt.ipa"
            rc0 = ark_cli.main(
                [
                    "patch-ipa",
                    "--ipa",
                    str(orig_ipa),
                    "--loader",
                    str(loader_dylib),
                    "--out",
                    str(out_no_adapt),
                    "--aot-bridge",
                    "off",
                    "--profiles-dir",
                    str(profiles_dir),
                ]
            )
            self.assertEqual(rc0, 0)
            info0 = macho_ipa.inspect_ipa(out_no_adapt)
            self.assertFalse(info0["static_bridge"]["present"])
            self.assertEqual(info0["bundled_profiles"], [])

            # 2. Default `ark patch-ipa`: adapts the unknown UUID and bundles auto-<short_id>.profile.json
            #    AND immediately consumes it to inject __ARK_TEXT + __ARK_DATA static bridge!
            out_adapted = tmp / "out-adapted.ipa"
            rc1 = ark_cli.main(
                [
                    "patch-ipa",
                    "--ipa",
                    str(orig_ipa),
                    "--loader",
                    str(loader_dylib),
                    "--out",
                    str(out_adapted),
                    "--profiles-dir",
                    str(profiles_dir),
                ]
            )
            self.assertEqual(rc1, 0)
            info1 = macho_ipa.inspect_ipa(out_adapted)
            expected_prof_name = f"auto-{new_uuid[:8]}.profile.json"
            self.assertEqual(info1["bundled_profiles"], [expected_prof_name])
            self.assertTrue(info1["static_bridge"]["present"])
            self.assertEqual(info1["static_bridge"]["inline_count"], 1)
            self.assertEqual(info1["static_bridge"]["gate_count"], 1)
            self.assertEqual(info1["bundle_id"], "gem.arc.aml")

            # Inspect bundled auto-adapted profile & patched Mach-O inside the output IPA
            with zipfile.ZipFile(out_adapted, "r") as zf:
                prof_arc = f"Payload/Arc-mobile.app/Frameworks/ark_profiles/{expected_prof_name}"
                prof_doc = json.loads(zf.read(prof_arc).decode("utf-8"))
                self.assertEqual(validate_schemas.validate_instance(prof_doc, profile_schema), [])
                self.assertNotIn("review_required", prof_doc)
                self.assertEqual(prof_doc["profile_id"], f"auto-{new_uuid[:8]}")
                self.assertEqual(prof_doc["build_id"], new_uuid)
                self.assertEqual(prof_doc["symbols"]["ChartCompile::parse_ast"]["rva"], hex(new_rvas["ChartCompile::parse_ast"]))
                self.assertEqual(prof_doc["symbols"]["ChartCompile::scenecontrol_gate"]["rva"], hex(new_rvas["ChartCompile::scenecontrol_gate"]))
                # Low-confidence unseeded and ambiguous symbols MUST be disabled
                self.assertEqual(prof_doc["symbols"]["ScorePolicy::online_eligible"], {"disabled": True})
                self.assertEqual(prof_doc["symbols"]["Ambig::dup"], {"disabled": True})

                patched_macho = zf.read("Payload/Arc-mobile.app/Arc-mobile")
                m_info = macho_ipa.inspect_macho(patched_macho)
                self.assertIn("_main", m_info.exports)
                self.assertIn("__ARK_TEXT", m_info.segments)
                self.assertIn("__ARK_DATA", m_info.segments)

    def test_sprite_atlas_png_variants_multipage_and_cross_mod_isolation(self) -> None:
        # 1. Grayscale (0), GrayAlpha (4), 16-bit RGBA (6), and Average/Up/Paeth filters + Adam7
        # 2x2 Grayscale+Alpha with Up filter on row 1
        ga_scan = bytes((0, 100, 255, 50, 128, 2, 10, 0, 20, 64))
        ga_png = (
            sprite_atlas.PNG_SIGNATURE
            + sprite_atlas._png_chunk(b"IHDR", struct.pack(">IIBBBBB", 2, 2, 8, 4, 0, 0, 0))
            + sprite_atlas._png_chunk(b"IDAT", zlib.compress(ga_scan))
            + sprite_atlas._png_chunk(b"IEND", b"")
        )
        ga_img = sprite_atlas.decode_png(ga_png)
        self.assertEqual(ga_img.pixel_at(0, 0), (100, 100, 100, 255))
        self.assertEqual(ga_img.pixel_at(0, 1), (110, 110, 110, 255))
        self.assertEqual(ga_img.pixel_at(1, 1), (70, 70, 70, 192))

        # 2x1 16-bit RGBA
        rgba16_row = bytes((0,)) + struct.pack(">8H", 0xAB00, 0xCD00, 0xEF00, 0xFF00, 0x1200, 0x3400, 0x5600, 0x8000)
        rgba16_png = (
            sprite_atlas.PNG_SIGNATURE
            + sprite_atlas._png_chunk(b"IHDR", struct.pack(">IIBBBBB", 2, 1, 16, 6, 0, 0, 0))
            + sprite_atlas._png_chunk(b"IDAT", zlib.compress(rgba16_row))
            + sprite_atlas._png_chunk(b"IEND", b"")
        )
        rgba16_img = sprite_atlas.decode_png(rgba16_png)
        self.assertEqual(rgba16_img.pixel_at(0, 0), (0xAB, 0xCD, 0xEF, 0xFF))
        self.assertEqual(rgba16_img.pixel_at(1, 0), (0x12, 0x34, 0x56, 0x80))

        # 2. Multi-page overflow with pixel-exact verification and zero rect overlap
        sprites = [
            sprite_atlas.SpriteInput(
                f"demo.multi/s_{i}.png",
                f"assets/s_{i}.png",
                sprite_atlas.RgbaImage(36, 36, bytes(((i * 37) & 0xFF, 100, 200, 255)) * (36 * 36)),
            )
            for i in range(5)
        ]
        pages, skipped = sprite_atlas.pack_spritesheet_pages(
            "cards", sprites, max_size=64, padding=2, trim_alpha=False, power_of_two=True
        )
        self.assertEqual(skipped, [])
        self.assertEqual(len(pages), 5)  # 40x40 padded per sprite -> 1 per 64x64 page -> 5 pages
        seen_names = set()
        for idx, page in enumerate(pages):
            self.assertEqual(page.plist_filename, f"cards_{idx}.plist")
            self.assertEqual(page.texture_filename, f"cards_{idx}.png")
            self.assertEqual(sprite_atlas.validate_atlas_bundle(page.plist_bytes, page.png_bytes, expected_prefix="demo.multi/"), [])
            for pl in page.placements:
                seen_names.add(pl.sprite.frame_name)
        self.assertEqual(len(seen_names), 5)

        # 3. Cross-Mod same-filename collision prevention + tamper rejection inside .amod
        with tempfile.TemporaryDirectory(prefix="ark_mod_iso_") as td:
            tmp = pathlib.Path(td)
            priv_p, pub_p = amod_packager.cmd_keygen("ark-iso-test", "ark.test", tmp / "keys", allow_native=False)
            key_doc = json.loads(priv_p.read_text(encoding="utf-8"))
            pub_doc = json.loads(pub_p.read_text(encoding="utf-8"))

            frame_sets: dict[str, set[str]] = {}
            amod_paths: dict[str, pathlib.Path] = {}
            for mod_id, color in (("mod.alpha", (255, 0, 0, 255)), ("mod.beta", (0, 0, 255, 255))):
                mdir = tmp / mod_id
                (mdir / "assets" / "ui").mkdir(parents=True)
                (mdir / "mod.json").write_text(
                    json.dumps(
                        {
                            "manifest_version": 2,
                            "id": mod_id,
                            "name": mod_id,
                            "version": "1.0.0",
                            "loader_api": "^1.2.0",
                            "entry_script": "main.lua",
                            "asset_root": "assets",
                            "permissions": ["hud_overlay"],
                            "spritesheets": {"ui": ["assets/ui/*.png"]},
                        }
                    ),
                    encoding="utf-8",
                )
                (mdir / "main.lua").write_text("ark.log('ok')\n", encoding="utf-8")
                (mdir / "assets" / "ui" / "button.png").write_bytes(sprite_atlas.make_solid_rgba_png(32, 32, color))
                out_amod = tmp / f"{mod_id}.amod"
                amod_packager.pack_amod(mdir, out_amod, key_doc)
                amod_paths[mod_id] = out_amod
                pkg = amod_packager.verify_amod(out_amod, expected_pubkey_hex=pub_doc["public_key"])
                with zipfile.ZipFile(out_amod, "r") as zf:
                    idx_doc = json.loads(zf.read(pkg["spritesheets_index"]).decode("utf-8"))
                    frame_sets[mod_id] = set(idx_doc["virtual_path_map"].keys())

            self.assertEqual(frame_sets["mod.alpha"], {"mod.alpha/ui/button.png"})
            self.assertEqual(frame_sets["mod.beta"], {"mod.beta/ui/button.png"})
            self.assertTrue(frame_sets["mod.alpha"].isdisjoint(frame_sets["mod.beta"]))

            # Tampering a byte in bundled .plist must fail verify_amod
            tampered = tmp / "tampered_atlas.amod"
            with zipfile.ZipFile(amod_paths["mod.alpha"], "r") as zin, zipfile.ZipFile(tampered, "w") as zout:
                for item in zin.infolist():
                    data = zin.read(item.filename)
                    if item.filename.endswith(".plist"):
                        data = data.replace(b"mod.alpha/ui/button.png", b"mod.alpha/ui/hacked.png")
                    zout.writestr(item, data)
            with self.assertRaises(ValueError):
                amod_packager.verify_amod(tampered, expected_pubkey_hex=pub_doc["public_key"])

    def test_ark_cli_and_pyproject_console_script(self) -> None:
        # 1. pyproject.toml registers `ark = "ark_cli:main"`
        pyproject_text = (REPO_ROOT / "pyproject.toml").read_text(encoding="utf-8")
        if sys.version_info >= (3, 11):
            import tomllib

            pyproject = tomllib.loads(pyproject_text)
            self.assertEqual(pyproject["project"]["scripts"]["ark"], "ark_cli:main")
        else:
            self.assertIn('ark = "ark_cli:main"', pyproject_text)

        # 2. Full ark CLI self-test & dev-key quick pack
        self.assertEqual(ark_cli.run_self_test(), 0)
        with tempfile.TemporaryDirectory(prefix="ark_cli_extra_") as td:
            tmp = pathlib.Path(td)
            self.assertEqual(ark_cli.main(["new", "demo.quick", "--lua", "--out-dir", str(tmp)]), 0)
            out_amod = tmp / "demo.quick.amod"
            self.assertEqual(
                ark_cli.main(["pack", "--mod-dir", str(tmp / "demo.quick"), "--dev-key", "--out", str(out_amod)]),
                0,
            )
            self.assertEqual(ark_cli.main(["verify", str(out_amod)]), 0)

            # 3. `ark upgrade-profile auto-adapt` CLI end-to-end
            old_bid = "1212121234343434565656567878787890909090"
            new_bid = "ababababcdcdcdcdefefefef0101010123232323"
            old_bytes, old_rvas = _build_synthetic_elf_with_node_getters(
                old_bid, tag_offset=344, visible_offset=200, touch_offset=412, fn_shift=0
            )
            new_bytes, _ = _build_synthetic_elf_with_node_getters(
                new_bid, tag_offset=360, visible_offset=216, touch_offset=428, fn_shift=0x40
            )
            old_so = tmp / "old.so"
            new_so = tmp / "new.so"
            old_so.write_bytes(old_bytes)
            new_so.write_bytes(new_bytes)
            old_elf = Elf64AArch64Analyzer(old_so)
            gs_rva = old_rvas["GameScene::init"]
            gs_16 = old_elf.read_code_at(gs_rva, 16)
            gs_tail = old_elf.read_code_at(gs_rva + 24, 8)
            base_prof_path = tmp / "base.profile.json"
            base_prof_path.write_text(
                json.dumps(
                    {
                        "schema_version": 2,
                        "profile_id": f"android-arm64-{old_bid[:8]}",
                        "platform": "android-arm64",
                        "arch": "arm64-v8a",
                        "build_id": old_bid,
                        "game_version": "7.3.1",
                        "rtti_aliases": {},
                        "platform_symbols": {},
                        "vtable_slots": {"CocosNodeSlots.ExpectedSlotCount": 4, "CocosNodeSlots.GetTag": 1},
                        "struct_offsets": {"CocosNodeOffsets.Tag": 344},
                        "data_rvas": {},
                        "symbols": {
                            "GameScene::init": {
                                "rva": hex(gs_rva),
                                "bytes": gs_16.hex(" "),
                                "relocation": {
                                    "pattern": f"{gs_16.hex(' ')} ?? ?? ?? ?? ?? ?? ?? ?? {gs_tail.hex(' ')}",
                                    "rtti": {"name": "GameScene", "slot": 0},
                                    "rodata_anchor": "ark/auto_adapt/android_anchor",
                                },
                            }
                        },
                        "code_patches": {},
                    }
                ),
                encoding="utf-8",
            )
            out_prof = tmp / f"auto-{new_bid[:8]}.profile.json"
            rc = ark_cli.main(
                [
                    "upgrade-profile",
                    "auto-adapt",
                    "--binary",
                    str(new_so),
                    "--base-profile",
                    str(base_prof_path),
                    "--out",
                    str(out_prof),
                ]
            )
            self.assertEqual(rc, 0)
            adapted_doc = json.loads(out_prof.read_text(encoding="utf-8"))
            self.assertEqual(adapted_doc["profile_id"], f"auto-{new_bid[:8]}")
            self.assertEqual(adapted_doc["struct_offsets"]["CocosNodeOffsets.Tag"], 360)

    def test_ios_monolithic_patch_ipa_skips_missing_first_party_dylibs(self) -> None:
        with tempfile.TemporaryDirectory(prefix="ark_ios_mono_") as td:
            tmp = pathlib.Path(td)
            macho_bytes, _ = _build_synthetic_ios_macho_exe(
                "0123456789abcdef0123456789abcdef", add_code_sig=True
            )
            in_ipa = tmp / "base.ipa"
            with zipfile.ZipFile(in_ipa, "w") as zf:
                zf.writestr(
                    "Payload/Arc-mobile.app/Info.plist",
                    plistlib.dumps(
                        {
                            "CFBundleIdentifier": "moe.low.arc",
                            "CFBundleExecutable": "Arc-mobile",
                            "CFBundleShortVersionString": "7.3.1",
                            "CFBundleVersion": "1",
                        }
                    ),
                )
                zf.writestr("Payload/Arc-mobile.app/Arc-mobile", macho_bytes)

            loader_dir = tmp / "monolithic_build"
            loader_dir.mkdir()
            loader_dylib = loader_dir / "libarkloader.dylib"
            loader_dylib.write_bytes(_build_synthetic_ios_loader_dylib())
            self.assertTrue(macho_ipa.is_monolithic_loader_dir(loader_dylib))

            # Passing legacy 8 missing first-party extension paths auto-skips in monolithic mode
            missing_first_party = [
                loader_dir / f"libark_{name}_ext.dylib"
                for name in ("live_art", "world", "partners", "story", "modes", "replay", "diagnostics", "updater")
            ]
            out_ipa = tmp / "monolithic.ipa"
            rc = macho_ipa.cmd_patch_ipa(
                in_ipa,
                loader_dylib,
                missing_first_party,
                out_ipa,
                enable_static_bridge=False,
            )
            self.assertEqual(rc, 0)
            info = macho_ipa.inspect_ipa(out_ipa)
            self.assertEqual(info["frameworks_dylibs"], ["libarkloader.dylib"])

            # Missing third-party dylib MUST still fail even in monolithic mode
            out_fail = tmp / "monolithic-fail.ipa"
            rc_fail = macho_ipa.cmd_patch_ipa(
                in_ipa,
                loader_dylib,
                [loader_dir / "libcustom_missing.dylib"],
                out_fail,
                enable_static_bridge=False,
            )
            self.assertNotEqual(rc_fail, 0)

    def test_ios_patch_ipa_app_name_and_icon_branding(self) -> None:
        from patcher import ios_branding

        with tempfile.TemporaryDirectory(prefix="ark_ios_brand_") as td:
            tmp = pathlib.Path(td)
            macho_bytes, _ = _build_synthetic_ios_macho_exe(
                "fedcba9876543210fedcba9876543210", add_code_sig=True
            )
            in_ipa = tmp / "base.ipa"
            with zipfile.ZipFile(in_ipa, "w") as zf:
                zf.writestr(
                    "Payload/Arc-mobile.app/Info.plist",
                    plistlib.dumps(
                        {
                            "CFBundleIdentifier": "moe.low.arc",
                            "CFBundleExecutable": "Arc-mobile",
                            "CFBundleDisplayName": "Arcaea",
                            "CFBundleName": "Arc-mobile",
                            "CFBundleShortVersionString": "7.3.1",
                            "CFBundleVersion": "1",
                            "CFBundleIconName": "AppIcon",
                            "CFBundleIcons": {
                                "CFBundlePrimaryIcon": {
                                    "CFBundleIconFiles": ["AppIcon60x60"],
                                    "CFBundleIconName": "AppIcon",
                                },
                                "CFBundleAlternateIcons": {"Alt": {"CFBundleIconName": "Alt"}},
                            },
                            "CFBundleIcons~ipad": {
                                "CFBundlePrimaryIcon": {
                                    "CFBundleIconFiles": ["AppIcon60x60", "AppIcon76x76"],
                                    "CFBundleIconName": "AppIcon",
                                }
                            },
                        }
                    ),
                )
                zf.writestr("Payload/Arc-mobile.app/Arc-mobile", macho_bytes)
                zf.writestr("Payload/Arc-mobile.app/AppIcon60x60@2x.png", b"old-icon-bytes")
                zf.writestr("Payload/Arc-mobile.app/AppIcon76x76@2x~ipad.png", b"old-ipad-bytes")
                zf.writestr(
                    "Payload/Arc-mobile.app/en.lproj/InfoPlist.strings",
                    '"CFBundleDisplayName" = "Arcaea";\n"CFBundleName" = "Arc-mobile";\n'.encode("utf-8"),
                )
                zf.writestr(
                    "Payload/Arc-mobile.app/zh_CN.lproj/InfoPlist.strings",
                    plistlib.dumps({"CFBundleDisplayName": "Arcaea"}, fmt=plistlib.FMT_BINARY),
                )

            # Build a 256x256 RGB PNG via the pure-Python encoder to validate both paths.
            src_rgb = bytes([200, 60, 120] * (256 * 256))
            icon_png = tmp / "custom_icon.png"
            icon_png.write_bytes(ios_branding._encode_rgb_png(256, 256, src_rgb))

            # Verify pure-Python decode + downscale directly (for PyInstaller bundles without PIL).
            dec = ios_branding._decode_png_rgb_pure(icon_png.read_bytes())
            self.assertIsNotNone(dec)
            assert dec is not None
            resized = ios_branding._resize_rgb_pure(dec[0], dec[1], dec[2], 120)
            self.assertEqual(len(resized), 120 * 120 * 3)
            self.assertEqual(resized[:3], bytes([200, 60, 120]))

            loader_dylib = tmp / "libarkloader.dylib"
            loader_dylib.write_bytes(_build_synthetic_ios_loader_dylib())
            out_ipa = tmp / "branded.ipa"
            rc = macho_ipa.cmd_patch_ipa(
                in_ipa,
                loader_dylib,
                [],
                out_ipa,
                enable_static_bridge=False,
                app_label="AMLoader",
                app_icon=icon_png,
            )
            self.assertEqual(rc, 0)

            info = macho_ipa.inspect_ipa(out_ipa)
            self.assertEqual(info["display_name"], "AMLoader")
            self.assertEqual(info["primary_icon_name"], "")
            self.assertEqual(info["primary_icon_files"], ["ArkAppIcon60x60"])

            with zipfile.ZipFile(out_ipa, "r") as zout:
                plist = plistlib.loads(zout.read("Payload/Arc-mobile.app/Info.plist"))
                self.assertEqual(plist["CFBundleDisplayName"], "AMLoader")
                self.assertEqual(plist["CFBundleName"], "AMLoader")
                self.assertEqual(plist["CFBundleExecutable"], "Arc-mobile")
                self.assertNotIn("CFBundleIconName", plist)
                self.assertNotIn("CFBundleIconName", plist["CFBundleIcons"]["CFBundlePrimaryIcon"])
                self.assertNotIn("CFBundleIconName", plist["CFBundleIcons~ipad"]["CFBundlePrimaryIcon"])
                self.assertIn("Alt", plist["CFBundleIcons"]["CFBundleAlternateIcons"])

                en_str = zout.read("Payload/Arc-mobile.app/en.lproj/InfoPlist.strings").decode("utf-8")
                self.assertIn('"CFBundleDisplayName" = "AMLoader";', en_str)
                zh_plist = plistlib.loads(zout.read("Payload/Arc-mobile.app/zh_CN.lproj/InfoPlist.strings"))
                self.assertEqual(zh_plist["CFBundleDisplayName"], "AMLoader")

                for name, expected_px in (
                    ("ArkAppIcon60x60@2x.png", 120),
                    ("ArkAppIcon60x60@3x.png", 180),
                    ("ArkAppIcon76x76@2x~ipad.png", 152),
                    ("ArkAppIcon83.5x83.5@2x~ipad.png", 167),
                    ("AppIcon60x60@2x.png", 120),
                    ("AppIcon76x76@2x~ipad.png", 152),
                ):
                    raw = zout.read(f"Payload/Arc-mobile.app/{name}")
                    self.assertTrue(raw.startswith(b"\x89PNG\r\n\x1a\n"), name)
                    w, h, bd, ct = struct.unpack_from(">IIBB", raw, 16)
                    self.assertEqual((w, h, bd, ct), (expected_px, expected_px, 8, 2), name)

    def test_ios_aot_vtable_bridge_emission_and_scanner(self) -> None:
        from patcher import aot_bridge_emitter as emitter
        from patcher import macho_vtable_scanner as mvs

        uuid_hex = "aabbccddeeff00112233445566778899"
        base_vm = 0x100000000
        text_rva = 0x4000
        cstr_rva = 0x5000
        data_const_rva = 0x8000
        linkedit_off = 0xC000

        # Build __TEXT,__cstring with _ZTS name for AppDelegate
        cstr = bytearray(b"\x00")
        zts_rva = cstr_rva + len(cstr)
        cstr += b"11AppDelegate\x00"

        # Build __TEXT,__text with 4 simple functions (slots 0..3)
        text = bytearray()
        fn_rvas = []
        for idx in range(4):
            fn_rvas.append(text_rva + len(text))
            text += struct.pack("<II", 0x52800000 | (idx << 5), 0xD65F03C0)  # mov w0, #idx; ret

        # Build __DATA_CONST,__const with typeinfo + AppDelegate primary vtable (4 slots)
        dc = bytearray(0x100)
        ti_off = 0x10
        vt_hdr_off = 0x40
        vt_off = vt_hdr_off + 16
        struct.pack_into("<Q", dc, ti_off + 8, base_vm + zts_rva)
        struct.pack_into("<qQ", dc, vt_hdr_off, 0, base_vm + data_const_rva + ti_off)
        for idx, fn_rva in enumerate(fn_rvas):
            struct.pack_into("<Q", dc, vt_off + idx * 8, base_vm + fn_rva)

        # Build LC_DYLD_INFO_ONLY rebase stream for __DATA_CONST (segment index 1)
        def _uleb(val: int) -> bytes:
            out = bytearray()
            while True:
                b = val & 0x7F
                val >>= 7
                if val:
                    out.append(b | 0x80)
                else:
                    out.append(b)
                    return bytes(out)

        rebase = bytearray()
        rebase.append(0x10 | 1)  # REBASE_OPCODE_SET_TYPE_IMM(POINTER)
        rebase.append(0x20 | 1)  # SET_SEGMENT_AND_OFFSET_ULEB(seg=1)
        rebase.extend(_uleb(ti_off + 8))
        rebase.append(0x50 | 1)  # DO_REBASE_IMM_TIMES(1) -> typeinfo.__type_name
        rebase.append(0x20 | 1)
        rebase.extend(_uleb(vt_hdr_off + 8))
        rebase.append(0x50 | 5)  # DO_REBASE_IMM_TIMES(5) -> typeinfo* + 4 vfuncs
        rebase.append(0x00)      # DONE

        cmds: list[bytes] = []
        # Segment 0: __TEXT
        seg_text = bytearray(72 + 80 * 2)
        struct.pack_into("<II", seg_text, 0, macho_ipa.LC_SEGMENT_64, len(seg_text))
        seg_text[8:14] = b"__TEXT"
        struct.pack_into("<QQQQIIII", seg_text, 24, base_vm, data_const_rva, 0, data_const_rva, 5, 5, 2, 0)
        seg_text[72:78] = b"__text"
        seg_text[88:94] = b"__TEXT"
        struct.pack_into("<QQI", seg_text, 104, base_vm + text_rva, 0x1000, text_rva)
        s2 = 72 + 80
        seg_text[s2 : s2 + 9] = b"__cstring"
        seg_text[s2 + 16 : s2 + 22] = b"__TEXT"
        struct.pack_into("<QQI", seg_text, s2 + 32, base_vm + cstr_rva, 0x1000, cstr_rva)
        cmds.append(bytes(seg_text))

        # Segment 1: __DATA_CONST (SG_READ_ONLY = 0x10)
        seg_dc = bytearray(72 + 80)
        struct.pack_into("<II", seg_dc, 0, macho_ipa.LC_SEGMENT_64, len(seg_dc))
        seg_dc[8:20] = b"__DATA_CONST"
        struct.pack_into("<QQQQIIII", seg_dc, 24, base_vm + data_const_rva, 0x4000, data_const_rva, 0x4000, 3, 3, 1, 0x10)
        seg_dc[72:79] = b"__const"
        seg_dc[88:100] = b"__DATA_CONST"
        struct.pack_into("<QQI", seg_dc, 104, base_vm + data_const_rva, len(dc), data_const_rva)
        cmds.append(bytes(seg_dc))

        # Segment 2: __LINKEDIT
        le_size = len(rebase)
        seg_le = bytearray(72)
        struct.pack_into("<II", seg_le, 0, macho_ipa.LC_SEGMENT_64, 72)
        seg_le[8:18] = b"__LINKEDIT"
        struct.pack_into("<QQQQIIII", seg_le, 24, base_vm + linkedit_off, 0x4000, linkedit_off, le_size, 1, 1, 0, 0)
        cmds.append(bytes(seg_le))

        cmds.append(struct.pack("<II", macho_ipa.LC_UUID, 24) + bytes.fromhex(uuid_hex))
        cmds.append(struct.pack("<II10I", macho_ipa.LC_DYLD_INFO_ONLY, 48, linkedit_off, len(rebase), 0, 0, 0, 0, 0, 0, 0, 0))

        table = b"".join(cmds)
        buf = bytearray(linkedit_off + le_size)
        struct.pack_into("<IIIIIIII", buf, 0, macho_ipa.MH_MAGIC_64, macho_ipa.CPU_TYPE_ARM64, 0, macho_ipa.MH_EXECUTE, len(cmds), len(table), 0, 0)
        buf[32 : 32 + len(table)] = table
        buf[text_rva : text_rva + len(text)] = text
        buf[cstr_rva : cstr_rva + len(cstr)] = cstr
        buf[data_const_rva : data_const_rva + len(dc)] = dc
        buf[linkedit_off : linkedit_off + len(rebase)] = rebase
        macho_bytes = bytes(buf)

        # Scanner discovers AppDelegate slots [2] and [3] (slot 4 out of range)
        targets = mvs.discover_macho_vtable_targets(macho_bytes, {"rtti_aliases": {"app_delegate": "AppDelegate"}})
        self.assertEqual([t.name for t in targets], ["AppDelegate[2]", "AppDelegate[3]"])
        self.assertEqual([t.slot_rva for t in targets], [data_const_rva + vt_off + 16, data_const_rva + vt_off + 24])
        self.assertEqual([t.orig_fn_rva for t in targets], [fn_rvas[2], fn_rvas[3]])

        # Emit static bridge with vtable targets and verify round-trip + patched __DATA_CONST slot pointers
        plan = macho_ipa.StaticBridgePlan(profile_id="synthetic-vt", expected_uuid=uuid_hex, vtable_targets=targets)
        patched, sb = macho_ipa.inject_static_bridge_into_macho(macho_bytes, plan)
        self.assertTrue(sb.present)
        self.assertEqual(sb.version, 2)
        self.assertEqual(sb.vtable_count, 2)
        self.assertEqual(sb.inline_count, 0)

        # Slot 2 & 3 in __DATA_CONST,__const now point into __ARK_TEXT stubs; slot 0 & 1 remain pristine
        slot0_val, slot1_val, slot2_val, slot3_val = struct.unpack_from("<4Q", patched, data_const_rva + vt_off)
        self.assertEqual(slot0_val, base_vm + fn_rvas[0])
        self.assertEqual(slot1_val, base_vm + fn_rvas[1])
        self.assertEqual(slot2_val, sb.text_vmaddr)
        self.assertEqual(slot3_val, sb.text_vmaddr + 24)

        # Verify __ARK_DATA header_size == 88 and entries match
        _d_vm, _d_vmsz, d_fo, d_fsz = macho_ipa.inspect_macho(patched).segments["__ARK_DATA"]
        bridge_data = patched[d_fo : d_fo + d_fsz]
        self.assertEqual(emitter.read_bridge_header(bridge_data), (2, 0, 0, 0, bytes.fromhex(uuid_hex)))
        self.assertEqual(emitter.read_bridge_vtable_count(bridge_data), 2)


if __name__ == "__main__":
    unittest.main()
