"""Container-independent ARM64 static bridge validation and emission."""

from __future__ import annotations

import json
import struct
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Dict, List, Optional, Sequence, Tuple

ARM64_PAGE_SIZE = 0x4000


def align_up(value: int, alignment: int = ARM64_PAGE_SIZE) -> int:
    return (value + alignment - 1) & -alignment


# AOT Static Bridge ABI constants (must match core/include/ark/core/aot_static_bridge.hpp)
ARK_STATIC_BRIDGE_MAGIC = 0x424B5241  # "ARKB" little-endian
ARK_STATIC_BRIDGE_VERSION = 2
ARK_STATIC_BRIDGE_V1_HEADER_SIZE = 64
ARK_STATIC_BRIDGE_HEADER = struct.Struct("<7I4H3I32s")
ARK_STATIC_BRIDGE_HEADER_SIZE = ARK_STATIC_BRIDGE_HEADER.size
ARK_STATIC_BRIDGE_VTABLE_EXT = struct.Struct("<II")
ARK_STATIC_BRIDGE_VTABLE_HEADER_SIZE = ARK_STATIC_BRIDGE_HEADER_SIZE + ARK_STATIC_BRIDGE_VTABLE_EXT.size
ARK_STATIC_BRIDGE_MACHO = 1
ARK_STATIC_BRIDGE_ELF = 2
ARK_STATIC_INLINE_ENTRY_SIZE = 24
ARK_STATIC_GATE_ENTRY_SIZE = 16
ARK_STATIC_IMM_ENTRY_SIZE = 16
ARK_STATIC_VTABLE_ENTRY_SIZE = 16
ARK_STATIC_IMM_MOVZ_W = 1
ARK_STATIC_IMM_LDR_64 = 2

def _read_manifest() -> dict:
    manifest = Path(__file__).with_name("generated") / "aot_bridge_manifest.generated.json"
    return json.loads(manifest.read_bytes())


_MANIFEST = _read_manifest()
STATIC_BRIDGE_INLINE_SYMBOLS = tuple(_MANIFEST["inline_symbols"])
STATIC_BRIDGE_GATE_KEYS = frozenset(_MANIFEST["code_patch_gates"])
_IMMEDIATE_KINDS = {"movz_w": ARK_STATIC_IMM_MOVZ_W, "ldr64": ARK_STATIC_IMM_LDR_64}
STATIC_BRIDGE_IMM_DATA_RVAS = tuple(
    (key, _IMMEDIATE_KINDS[kind]) for key, kind in _MANIFEST["immediates"].items()
)


_ARM64_NOP = 0xD503201F
_ARM64_STP_X16_X17_PRE = 0xA9BF47F0   # stp x16, x17, [sp, #-16]!
_ARM64_LDP_X16_X17_POST = 0xA8C147F0  # ldp x16, x17, [sp], #16


def _sext(val: int, bits: int) -> int:
    sign = 1 << (bits - 1)
    return (val & (sign - 1)) - (val & sign)


def _arm64_b(pc: int, target: int) -> int:
    diff = target - pc
    if (diff & 3) != 0 or diff < -(1 << 27) or diff >= (1 << 27):
        raise ValueError(f"ARM64 B target out of +-128MiB range: pc=0x{pc:x} target=0x{target:x}")
    return 0x14000000 | ((diff >> 2) & 0x03FFFFFF)


def _arm64_adrp(pc: int, target: int, rd: int) -> int:
    page_diff = ((target & ~0xFFF) - (pc & ~0xFFF)) >> 12
    if page_diff < -(1 << 20) or page_diff >= (1 << 20):
        raise ValueError(f"ARM64 ADRP target out of +-4GiB range: pc=0x{pc:x} target=0x{target:x}")
    imm21 = page_diff & 0x1FFFFF
    immlo = imm21 & 0x3
    immhi = (imm21 >> 2) & 0x7FFFF
    return 0x90000000 | (immlo << 29) | (immhi << 5) | (rd & 0x1F)


def _arm64_add_imm64(rd: int, rn: int, imm12: int) -> int:
    if not (0 <= imm12 <= 0xFFF):
        raise ValueError(f"ARM64 ADD imm12 out of range: {imm12}")
    return 0x91000000 | (imm12 << 10) | ((rn & 0x1F) << 5) | (rd & 0x1F)


def _arm64_add_reg32(rd: int, rn: int, rm: int) -> int:
    return 0x0B000000 | ((rm & 0x1F) << 16) | ((rn & 0x1F) << 5) | (rd & 0x1F)


def _arm64_add_reg64(rd: int, rn: int, rm: int) -> int:
    return 0x8B000000 | ((rm & 0x1F) << 16) | ((rn & 0x1F) << 5) | (rd & 0x1F)


def _arm64_movz_w(rd: int, imm16: int) -> int:
    return 0x52800000 | ((imm16 & 0xFFFF) << 5) | (rd & 0x1F)


def _arm64_movz_x(rd: int, imm16: int) -> int:
    return 0xD2800000 | ((imm16 & 0xFFFF) << 5) | (rd & 0x1F)


def _arm64_ldr_uimm64(rt: int, rn: int, byte_off: int) -> int:
    if (byte_off & 7) != 0 or not (0 <= byte_off < 32768):
        raise ValueError(f"ARM64 LDR64 unsigned offset invalid: {byte_off}")
    return 0xF9400000 | ((byte_off >> 3) << 10) | ((rn & 0x1F) << 5) | (rt & 0x1F)


def _arm64_ldr_uimm32(rt: int, rn: int, byte_off: int) -> int:
    if (byte_off & 3) != 0 or not (0 <= byte_off < 16384):
        raise ValueError(f"ARM64 LDR32 unsigned offset invalid: {byte_off}")
    return 0xB9400000 | ((byte_off >> 2) << 10) | ((rn & 0x1F) << 5) | (rt & 0x1F)


def _arm64_ldrsw_uimm(rt: int, rn: int, byte_off: int) -> int:
    if (byte_off & 3) != 0 or not (0 <= byte_off < 16384):
        raise ValueError(f"ARM64 LDRSW unsigned offset invalid: {byte_off}")
    return 0xB9800000 | ((byte_off >> 2) << 10) | ((rn & 0x1F) << 5) | (rt & 0x1F)


def _arm64_ldr_reg64_lsl3(rt: int, rn: int, rm: int) -> int:
    return 0xF8607800 | ((rm & 0x1F) << 16) | ((rn & 0x1F) << 5) | (rt & 0x1F)


def _arm64_cbz(rt: int, *, is64: bool, is_nz: bool, rel_bytes: int) -> int:
    if (rel_bytes & 3) != 0 or rel_bytes < -(1 << 20) or rel_bytes >= (1 << 20):
        raise ValueError(f"ARM64 CBZ/CBNZ offset out of range: {rel_bytes}")
    op = (0xB4000000 if is64 else 0x34000000) | (0x01000000 if is_nz else 0)
    return op | (((rel_bytes >> 2) & 0x7FFFF) << 5) | (rt & 0x1F)


def _arm64_br(rn: int) -> int:
    return 0xD61F0000 | ((rn & 0x1F) << 5)


def _arm64_ldar(rt: int, rn: int, *, is64: bool) -> int:
    return (0xC8DFFC00 if is64 else 0x88DFFC00) | (rn << 5) | rt


def relocate_arm64_insn(orig_word: int, orig_pc: int, stub_pc: int) -> List[int]:
    """
    Relocates a single 32-bit ARM64 instruction originally located at `orig_pc` so that it
    executes equivalently from `stub_pc`, followed by `B (orig_pc + 4)` whenever execution
    can fall through. Preserves all GP registers and NZCV condition flags.
    """
    if orig_word == _ARM64_NOP:
        return [_arm64_b(stub_pc, orig_pc + 4)]

    # Unconditional B
    if (orig_word & 0xFC000000) == 0x14000000:
        target = orig_pc + (_sext(orig_word & 0x03FFFFFF, 26) << 2)
        return [_arm64_b(stub_pc, target)]

    # Call BL
    if (orig_word & 0xFC000000) == 0x94000000:
        target = orig_pc + (_sext(orig_word & 0x03FFFFFF, 26) << 2)
        resume = orig_pc + 4
        return [_arm64_adrp(stub_pc, resume, 30),
                _arm64_add_imm64(30, 30, resume & 0xFFF),
                _arm64_b(stub_pc + 8, target)]

    # ADRP Xd, #page
    if (orig_word & 0x9F000000) == 0x90000000:
        rd = orig_word & 0x1F
        imm21 = _sext((((orig_word >> 5) & 0x7FFFF) << 2) | ((orig_word >> 29) & 0x3), 21)
        target_page = (orig_pc & ~0xFFF) + (imm21 << 12)
        return [_arm64_adrp(stub_pc, target_page, rd), _arm64_b(stub_pc + 4, orig_pc + 4)]

    # ADR Xd, #offset -> ADRP + ADD
    if (orig_word & 0x9F000000) == 0x10000000:
        rd = orig_word & 0x1F
        imm21 = _sext((((orig_word >> 5) & 0x7FFFF) << 2) | ((orig_word >> 29) & 0x3), 21)
        target = orig_pc + imm21
        return [
            _arm64_adrp(stub_pc, target, rd),
            _arm64_add_imm64(rd, rd, target & 0xFFF),
            _arm64_b(stub_pc + 8, orig_pc + 4),
        ]

    # CBZ / CBNZ
    if (orig_word & 0x7E000000) == 0x34000000:
        target = orig_pc + (_sext((orig_word >> 5) & 0x7FFFF, 19) << 2)
        inv = ((orig_word ^ 0x01000000) & ~(0x7FFFF << 5)) | (2 << 5)
        return [inv, _arm64_b(stub_pc + 4, target), _arm64_b(stub_pc + 8, orig_pc + 4)]

    # TBZ / TBNZ
    if (orig_word & 0x7E000000) == 0x36000000:
        target = orig_pc + (_sext((orig_word >> 5) & 0x3FFF, 14) << 2)
        inv = ((orig_word ^ 0x01000000) & ~(0x3FFF << 5)) | (2 << 5)
        return [inv, _arm64_b(stub_pc + 4, target), _arm64_b(stub_pc + 8, orig_pc + 4)]

    # B.cond
    if (orig_word & 0xFF000010) == 0x54000000:
        cond = orig_word & 0xF
        target = orig_pc + (_sext((orig_word >> 5) & 0x7FFFF, 19) << 2)
        if cond in (0xE, 0xF):
            return [_arm64_b(stub_pc, target)]
        inv = (orig_word & ~((0x7FFFF << 5) | 0xF)) | (2 << 5) | (cond ^ 1)
        return [inv, _arm64_b(stub_pc + 4, target), _arm64_b(stub_pc + 8, orig_pc + 4)]

    # LDR (literal) - GPR only
    if (orig_word & 0x3B000000) == 0x18000000:
        is_fp = bool((orig_word >> 26) & 1)
        opc = (orig_word >> 30) & 3
        if is_fp or opc == 3:
            raise ValueError(f"Unsupported FP/PRFM literal load at 0x{orig_pc:x}: 0x{orig_word:08x}")
        rt = orig_word & 0x1F
        target = orig_pc + (_sext((orig_word >> 5) & 0x7FFFF, 19) << 2)
        ldr0 = (
            _arm64_ldr_uimm32(rt, rt, 0)
            if opc == 0
            else (_arm64_ldr_uimm64(rt, rt, 0) if opc == 1 else _arm64_ldrsw_uimm(rt, rt, 0))
        )
        return [
            _arm64_adrp(stub_pc, target, rt),
            _arm64_add_imm64(rt, rt, target & 0xFFF),
            ldr0,
            _arm64_b(stub_pc + 12, orig_pc + 4),
        ]

    # Non-PC-relative instruction: copy verbatim + branch back to orig_pc + 4
    return [orig_word, _arm64_b(stub_pc + 4, orig_pc + 4)]


@dataclass
class StaticInlineSpec:
    name: str
    target_rva: int
    expected_bytes: Optional[bytes] = None


@dataclass
class StaticGateSpec:
    name: str
    target_rva: int
    expected_word: int
    replacement_word: int


@dataclass
class StaticImmSpec:
    name: str
    target_rva: int
    kind: int  # ARK_STATIC_IMM_MOVZ_W or ARK_STATIC_IMM_LDR_64


@dataclass
class StaticVTableSpec:
    name: str
    slot_rva: int
    orig_fn_rva: int


@dataclass
class StaticBridgePlan:
    profile_id: str
    expected_uuid: str
    inline_targets: List[StaticInlineSpec] = field(default_factory=list)
    gate_targets: List[StaticGateSpec] = field(default_factory=list)
    imm_targets: List[StaticImmSpec] = field(default_factory=list)
    vtable_targets: List[StaticVTableSpec] = field(default_factory=list)


def load_static_bridge_plan_from_profile_dict(
    prof: Dict[str, Any],
    *,
    label: str = "<memory>",
    inline_symbols: Sequence[str] = STATIC_BRIDGE_INLINE_SYMBOLS,
    platform: str = "ios",
) -> StaticBridgePlan:
    if prof.get("platform") != f"{platform}-arm64":
        raise ValueError(f"Profile {label} does not target {platform}-arm64")

    symbols = prof.get("symbols", {})
    code_patches = prof.get("code_patches", {})
    data_rvas = prof.get("data_rvas", {})

    plan = StaticBridgePlan(
        profile_id=str(prof.get("profile_id", label)),
        expected_uuid=str(prof.get("build_id", "")).lower(),
    )

    seen_rvas: Dict[int, str] = {}

    # 1. Code-patch gates (added first so we guarantee zero overlap with inline entries)
    for patch_name, patch_cfg in sorted(code_patches.items()):
        if prof.get("schema_version") == 3 and patch_name not in STATIC_BRIDGE_GATE_KEYS:
            continue
        if not isinstance(patch_cfg, dict) or patch_cfg.get("disabled"):
            continue
        for idx, site in enumerate(patch_cfg.get("sites", [])):
            sym_name = site.get("symbol", "")
            sym_cfg = symbols.get(sym_name)
            if not sym_cfg or sym_cfg.get("disabled"):
                continue
            rva = int(str(sym_cfg["rva"]), 0) + int(site.get("word_offset", 0))
            exp_word = int(site["expected_word"], 16)
            rep_word = int(site["replacement_word"], 16)
            if rva in seen_rvas:
                raise ValueError(f"Static bridge RVA collision at 0x{rva:x}: {patch_name} vs {seen_rvas[rva]}")
            seen_rvas[rva] = f"gate:{patch_name}[{idx}]"
            plan.gate_targets.append(StaticGateSpec(f"{patch_name}[{idx}]", rva, exp_word, rep_word))

    # 2. Dynamic immediate relocation words (NativeMenuService)
    for key, imm_kind in STATIC_BRIDGE_IMM_DATA_RVAS:
        raw_rva = data_rvas.get(key)
        if not raw_rva:
            continue
        rva = int(raw_rva, 16) if isinstance(raw_rva, str) else int(raw_rva)
        if rva == 0:
            continue
        if rva in seen_rvas:
            raise ValueError(f"Static bridge RVA collision at 0x{rva:x}: {key} vs {seen_rvas[rva]}")
        seen_rvas[rva] = f"imm:{key}"
        plan.imm_targets.append(StaticImmSpec(key, rva, imm_kind))

    # 3. Inline-hookable functions
    for sym_name in inline_symbols:
        sym_cfg = symbols.get(sym_name)
        if not sym_cfg or sym_cfg.get("disabled"):
            continue
        rva = int(str(sym_cfg["rva"]), 0)
        if rva == 0:
            continue
        if rva in seen_rvas:
            # Duplicate alias pointing to the same function RVA is safely deduplicated
            if seen_rvas[rva].startswith("inline:"):
                continue
            raise ValueError(f"Static bridge RVA collision at 0x{rva:x}: {sym_name} vs {seen_rvas[rva]}")
        exp_hex = sym_cfg.get("bytes", "")
        exp_bytes = bytes.fromhex(exp_hex) if exp_hex else None
        seen_rvas[rva] = f"inline:{sym_name}"
        plan.inline_targets.append(StaticInlineSpec(sym_name, rva, exp_bytes))

    # Sort deterministically by RVA so binary search tables are canonical
    plan.inline_targets.sort(key=lambda s: s.target_rva)
    plan.gate_targets.sort(key=lambda s: s.target_rva)
    plan.imm_targets.sort(key=lambda s: s.target_rva)
    return plan


def load_static_bridge_plan_from_profile(
    profile_path: Path,
    inline_symbols: Sequence[str] = STATIC_BRIDGE_INLINE_SYMBOLS,
) -> StaticBridgePlan:
    prof = json.loads(profile_path.read_text(encoding="utf-8"))
    return load_static_bridge_plan_from_profile_dict(
        prof,
        label=profile_path.stem,
        inline_symbols=inline_symbols,
    )


def _emit_inline_dispatch_stub(
    stub_vm: int,
    slot_vm: int,
    orig_word: int,
    target_vm: int,
) -> Tuple[List[int], int]:
    """
    Emits a zero-clobber race-free indirect inline dispatch stub + orig_trampoline.
    Returns (instruction_words, trampoline_vmaddr).
    """
    words = [
        _ARM64_STP_X16_X17_PRE,
        _arm64_adrp(stub_vm + 4, slot_vm, 16),
        _arm64_add_imm64(16, 16, slot_vm & 0xFFF),
        _arm64_ldar(16, 16, is64=True),
        _arm64_cbz(16, is64=True, is_nz=False, rel_bytes=20),
        _arm64_ldar(16, 16, is64=True),
        _arm64_cbz(16, is64=True, is_nz=False, rel_bytes=12),
        _arm64_add_imm64(31, 31, 16),
        _arm64_br(16),
        _ARM64_LDP_X16_X17_POST,
    ]
    # Indirect callers and the dispatch slot may enter the original trampoline.
    tramp_vm = stub_vm + len(words) * 4
    words.extend(relocate_arm64_insn(orig_word, target_vm, tramp_vm))
    return words, tramp_vm


def _emit_gate_stub(
    stub_vm: int,
    flag_vm: int,
    orig_word: int,
    repl_word: int,
    target_vm: int,
) -> List[int]:
    """
    Emits a register- & NZCV-preserving gate stub toggling between relocated orig_word
    and relocated repl_word based on uint32_t flag at `flag_vm`.
    """
    orig_reloc = relocate_arm64_insn(orig_word, target_vm, stub_vm + 24)
    active_pc = stub_vm + 24 + len(orig_reloc) * 4
    repl_reloc = relocate_arm64_insn(repl_word, target_vm, active_pc + 4)
    words = [
        _ARM64_STP_X16_X17_PRE,
        _arm64_adrp(stub_vm + 4, flag_vm, 16),
        _arm64_add_imm64(16, 16, flag_vm & 0xFFF),
        _arm64_ldar(17, 16, is64=False),
        _arm64_cbz(17, is64=False, is_nz=True, rel_bytes=active_pc - (stub_vm + 16)),
        _ARM64_LDP_X16_X17_POST,
        *orig_reloc,
        _ARM64_LDP_X16_X17_POST,
        *repl_reloc,
    ]
    return words


def _emit_imm_stub(
    stub_vm: int,
    delta_vm: int,
    base_word: int,
    kind: int,
    target_vm: int,
) -> List[int]:
    """
    Emits a register- & NZCV-preserving dynamic immediate stub computing base_imm + delta
    from int32_t delta at `delta_vm`.
    """
    if kind == ARK_STATIC_IMM_MOVZ_W:
        if (base_word & 0xFFE00000) != 0x52800000:
            raise ValueError(f"Expected MOVZ Wd, #imm16 at 0x{target_vm:x}, got 0x{base_word:08x}")
        rd = base_word & 0x1F
        base_imm = (base_word >> 5) & 0xFFFF
        if rd in (16, 17, 31):
            raise ValueError(f"Unsupported MOVZ destination register w{rd} at 0x{target_vm:x}")
        return [
            _ARM64_STP_X16_X17_PRE,
            _arm64_adrp(stub_vm + 4, delta_vm, 16),
            _arm64_ldr_uimm32(17, 16, delta_vm & 0xFFF),
            _arm64_movz_w(16, base_imm),
            _arm64_add_reg32(rd, 16, 17),
            _ARM64_LDP_X16_X17_POST,
            _arm64_b(stub_vm + 24, target_vm + 4),
        ]
    if kind == ARK_STATIC_IMM_LDR_64:
        if (base_word & 0xFFC00000) != 0xF9400000:
            raise ValueError(f"Expected LDR Xd, [Xn, #imm12*8] at 0x{target_vm:x}, got 0x{base_word:08x}")
        rd = base_word & 0x1F
        rn = (base_word >> 5) & 0x1F
        base_imm = (base_word >> 10) & 0xFFF
        if rd in (16, 17, 31) or rn in (16, 17, 31):
            raise ValueError(f"Unsupported LDR64 registers rd=x{rd}, rn=x{rn} at 0x{target_vm:x}")
        return [
            _ARM64_STP_X16_X17_PRE,
            _arm64_adrp(stub_vm + 4, delta_vm, 16),
            _arm64_ldrsw_uimm(17, 16, delta_vm & 0xFFF),
            _arm64_movz_x(16, base_imm),
            _arm64_add_reg64(16, 16, 17),
            _arm64_ldr_reg64_lsl3(rd, rn, 16),
            _ARM64_LDP_X16_X17_POST,
            _arm64_b(stub_vm + 28, target_vm + 4),
        ]
    raise ValueError(f"Unknown StaticImmKind={kind} at 0x{target_vm:x}")


def _emit_vtable_dispatch_stub(
    stub_vm: int,
    entry_vm: int,
    orig_fn_vm: int,
) -> List[int]:
    """
    Emits a 6-instruction (24-byte) race-free ARM64 vtable dispatch stub using only IP0 (x16).
    Loads `detour_fn_ptr` with acquire ordering from `entry_vm` inside RW `__ARK_DATA`;
    branches to the detour when non-zero, otherwise tail-branches to pristine `orig_fn_vm`.
    """
    return [
        _arm64_adrp(stub_vm, entry_vm, 16),
        _arm64_add_imm64(16, 16, entry_vm & 0xFFF),
        _arm64_ldar(16, 16, is64=True),
        _arm64_cbz(16, is64=True, is_nz=False, rel_bytes=8),
        _arm64_br(16),
        _arm64_b(stub_vm + 20, orig_fn_vm),
    ]


@dataclass
class BridgePayload:
    text: bytes
    data: bytes
    text_used: int
    data_used: int
    branches: Dict[int, int]
    vtable_patches: Dict[int, int] = field(default_factory=dict)


def emit_bridge(plan, read_text_word, image_base, ark_text_vmaddr, build_id, bridge_flags) -> BridgePayload:
    """Validate all profile sites and emit RX/RW payloads before any container writes."""
    if not 1 <= len(build_id) <= 32 or not any(build_id):
        raise ValueError("Missing or invalid static bridge build identity")
    if plan.expected_uuid != build_id.hex():
        raise ValueError(f"Bridge build identity mismatch for {plan.profile_id}")
    vtable_targets: List[StaticVTableSpec] = sorted(
        getattr(plan, "vtable_targets", ()), key=lambda s: s.slot_rva
    )
    if not (plan.inline_targets or plan.gate_targets or plan.imm_targets or vtable_targets):
        raise ValueError("Static bridge plan has no targets")
    inline_orig_words: List[int] = []
    for sp in plan.inline_targets:
        inline_orig_words.append(read_text_word(sp.target_rva, sp.name, sp.expected_bytes))

    gate_orig_words: List[int] = []
    for gp in plan.gate_targets:
        w = read_text_word(gp.target_rva, gp.name)
        if w != gp.expected_word:
            raise ValueError(
                f"Gate word mismatch at 0x{gp.target_rva:x} ({gp.name}): "
                f"expected 0x{gp.expected_word:08x}, found 0x{w:08x}"
            )
        gate_orig_words.append(w)

    imm_base_words: List[int] = []
    for ip in plan.imm_targets:
        w = read_text_word(ip.target_rva, ip.name)
        imm_base_words.append(w)

    seen_vt_slots = set()
    ark_text_rva = ark_text_vmaddr - image_base
    for vp in vtable_targets:
        if (vp.slot_rva & 7) != 0 or vp.slot_rva >= ark_text_rva:
            raise ValueError(f"Invalid vtable slot RVA 0x{vp.slot_rva:x} ({vp.name})")
        if (vp.orig_fn_rva & 3) != 0 or vp.orig_fn_rva >= ark_text_rva:
            raise ValueError(f"Invalid vtable original target RVA 0x{vp.orig_fn_rva:x} ({vp.name})")
        if vp.slot_rva in seen_vt_slots:
            raise ValueError(f"Duplicate vtable slot RVA 0x{vp.slot_rva:x} ({vp.name})")
        seen_vt_slots.add(vp.slot_rva)

    # Compute deterministic __ARK_DATA internal table offsets (all 8-byte aligned)
    header_size = ARK_STATIC_BRIDGE_VTABLE_HEADER_SIZE if vtable_targets else ARK_STATIC_BRIDGE_HEADER_SIZE
    inline_off = header_size
    gate_off = inline_off + len(plan.inline_targets) * ARK_STATIC_INLINE_ENTRY_SIZE
    imm_off = gate_off + len(plan.gate_targets) * ARK_STATIC_GATE_ENTRY_SIZE
    vtable_off = imm_off + len(plan.imm_targets) * ARK_STATIC_IMM_ENTRY_SIZE
    data_used_size = vtable_off + len(vtable_targets) * ARK_STATIC_VTABLE_ENTRY_SIZE
    ark_data_seg_size = align_up(max(data_used_size, 1), ARM64_PAGE_SIZE)

    def _emit_all_stubs(
        ark_data_vmaddr: int,
    ) -> Tuple[bytes, List[int], List[int], List[int], List[int], List[int]]:
        """
        Emits all __ARK_TEXT stubs targeting `ark_data_vmaddr`.
        Returns (stub_bytes, inline_stub_vms, inline_tramp_vms, gate_stub_vms, imm_stub_vms, vtable_stub_vms).
        """
        out_words: List[int] = []
        inline_stub_vms: List[int] = []
        inline_tramp_vms: List[int] = []
        gate_stub_vms: List[int] = []
        imm_stub_vms: List[int] = []
        vtable_stub_vms: List[int] = []

        for idx, sp in enumerate(plan.inline_targets):
            stub_vm = ark_text_vmaddr + len(out_words) * 4
            slot_vm = ark_data_vmaddr + inline_off + idx * ARK_STATIC_INLINE_ENTRY_SIZE
            words, tramp_vm = _emit_inline_dispatch_stub(
                stub_vm, slot_vm, inline_orig_words[idx], image_base + sp.target_rva
            )
            inline_stub_vms.append(stub_vm)
            inline_tramp_vms.append(tramp_vm)
            out_words.extend(words)

        for idx, gp in enumerate(plan.gate_targets):
            stub_vm = ark_text_vmaddr + len(out_words) * 4
            flag_vm = ark_data_vmaddr + gate_off + idx * ARK_STATIC_GATE_ENTRY_SIZE
            words = _emit_gate_stub(
                stub_vm, flag_vm, gate_orig_words[idx], gp.replacement_word, image_base + gp.target_rva
            )
            gate_stub_vms.append(stub_vm)
            out_words.extend(words)

        for idx, ip in enumerate(plan.imm_targets):
            stub_vm = ark_text_vmaddr + len(out_words) * 4
            delta_vm = ark_data_vmaddr + imm_off + idx * ARK_STATIC_IMM_ENTRY_SIZE
            words = _emit_imm_stub(
                stub_vm, delta_vm, imm_base_words[idx], ip.kind, image_base + ip.target_rva
            )
            imm_stub_vms.append(stub_vm)
            out_words.extend(words)

        for idx, vp in enumerate(vtable_targets):
            stub_vm = ark_text_vmaddr + len(out_words) * 4
            entry_vm = ark_data_vmaddr + vtable_off + idx * ARK_STATIC_VTABLE_ENTRY_SIZE
            words = _emit_vtable_dispatch_stub(stub_vm, entry_vm, image_base + vp.orig_fn_rva)
            vtable_stub_vms.append(stub_vm)
            out_words.extend(words)

        return (
            struct.pack(f"<{len(out_words)}I", *out_words),
            inline_stub_vms,
            inline_tramp_vms,
            gate_stub_vms,
            imm_stub_vms,
            vtable_stub_vms,
        )

    # Two-pass emission: pass 1 computes exact __ARK_TEXT size; pass 2 binds true __ARK_DATA vmaddr.
    stub_pass1, *_ = _emit_all_stubs(ark_text_vmaddr + ARM64_PAGE_SIZE)
    ark_text_seg_size = align_up(max(len(stub_pass1), 1), ARM64_PAGE_SIZE)
    ark_data_vmaddr = ark_text_vmaddr + ark_text_seg_size

    stub_bytes, inline_stub_vms, inline_tramp_vms, gate_stub_vms, imm_stub_vms, vtable_stub_vms = (
        _emit_all_stubs(ark_data_vmaddr)
    )
    if len(stub_bytes) != len(stub_pass1):
        raise RuntimeError("Internal static bridge layout mismatch between pass 1 and pass 2")

    # Build __ARK_DATA payload (header [+ vtable ext] + inline + gate + imm + vtable tables)
    data_blob = bytearray()
    inline_count = len(plan.inline_targets)
    gate_count = len(plan.gate_targets)
    imm_count = len(plan.imm_targets)
    if max(inline_count, gate_count, imm_count) > 0xFFFF:
        raise ValueError("Static bridge table count exceeds ABI v2 limits")
    data_blob.extend(ARK_STATIC_BRIDGE_HEADER.pack(
        ARK_STATIC_BRIDGE_MAGIC, ARK_STATIC_BRIDGE_VERSION, header_size,
        bridge_flags, inline_off, gate_off, imm_off, inline_count, gate_count, imm_count, 0,
        ark_text_vmaddr - image_base, ark_text_seg_size, len(build_id), build_id.ljust(32, b"\0"),
    ))
    if vtable_targets:
        data_blob.extend(ARK_STATIC_BRIDGE_VTABLE_EXT.pack(vtable_off, len(vtable_targets)))
    for idx, sp in enumerate(plan.inline_targets):
        data_blob.extend(
            struct.pack(
                "<QIIII",
                0,  # head_slot_ptr = NULL (transparent passthrough until hooked)
                sp.target_rva,
                inline_tramp_vms[idx] - image_base,
                inline_orig_words[idx],
                0,
            )
        )
    for idx, gp in enumerate(plan.gate_targets):
        data_blob.extend(
            struct.pack(
                "<IIII",
                0,  # active_flag = 0 (stock behavior until enabled)
                gp.target_rva,
                gate_orig_words[idx],
                gp.replacement_word,
            )
        )
    for idx, ip in enumerate(plan.imm_targets):
        data_blob.extend(
            struct.pack(
                "<iIII",
                0,  # delta = 0 (stock immediate until relocated)
                ip.target_rva,
                imm_base_words[idx],
                ip.kind,
            )
        )
    for vp in vtable_targets:
        data_blob.extend(
            struct.pack(
                "<QII",
                0,  # detour_fn_ptr = NULL (transparent tail-branch to orig_fn until hooked)
                vp.slot_rva,
                vp.orig_fn_rva,
            )
        )
    if len(data_blob) != data_used_size:
        raise RuntimeError("Internal __ARK_DATA size accounting mismatch")

    ark_text_padded = stub_bytes + b"\x00" * (ark_text_seg_size - len(stub_bytes))
    ark_data_padded = bytes(data_blob) + b"\x00" * (ark_data_seg_size - len(data_blob))

    branches = {}
    for targets, stubs in (
        (plan.inline_targets, inline_stub_vms),
        (plan.gate_targets, gate_stub_vms),
        (plan.imm_targets, imm_stub_vms),
    ):
        for target, stub in zip(targets, stubs, strict=True):
            if target.target_rva in branches:
                raise ValueError(f"Duplicate bridge RVA 0x{target.target_rva:x}")
            branches[target.target_rva] = _arm64_b(image_base + target.target_rva, stub)

    vtable_patches = {
        vp.slot_rva: stub_vm for vp, stub_vm in zip(vtable_targets, vtable_stub_vms, strict=True)
    }
    return BridgePayload(ark_text_padded, ark_data_padded, len(stub_bytes), data_used_size, branches, vtable_patches)


def read_bridge_header(data: bytes) -> Optional[Tuple[int, int, int, int, bytes]]:
    if len(data) < ARK_STATIC_BRIDGE_V1_HEADER_SIZE:
        return None
    magic, version, size = struct.unpack_from("<3I", data)
    if magic != ARK_STATIC_BRIDGE_MAGIC:
        return None
    if version == 1 and ARK_STATIC_BRIDGE_V1_HEADER_SIZE <= size <= len(data):
        words = struct.unpack_from("<12I", data)
        return version, words[5], words[7], words[9], data[48:64]
    if (
        version == ARK_STATIC_BRIDGE_VERSION
        and size in (ARK_STATIC_BRIDGE_HEADER_SIZE, ARK_STATIC_BRIDGE_VTABLE_HEADER_SIZE)
        and size <= len(data)
    ):
        fields = ARK_STATIC_BRIDGE_HEADER.unpack_from(data)
        length = fields[-2]
        if 1 <= length <= 32 and any(fields[-1][:length]):
            return version, fields[7], fields[8], fields[9], fields[-1][:length]
    return None


def read_bridge_vtable_count(data: bytes) -> int:
    if len(data) < ARK_STATIC_BRIDGE_VTABLE_HEADER_SIZE:
        return 0
    magic, version, size = struct.unpack_from("<3I", data)
    if magic != ARK_STATIC_BRIDGE_MAGIC or version != ARK_STATIC_BRIDGE_VERSION:
        return 0
    if size != ARK_STATIC_BRIDGE_VTABLE_HEADER_SIZE:
        return 0
    _vtable_off, vtable_count = ARK_STATIC_BRIDGE_VTABLE_EXT.unpack_from(data, ARK_STATIC_BRIDGE_HEADER_SIZE)
    return vtable_count
