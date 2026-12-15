"""Offline static bridge for matching ELF64 AArch64 shared objects."""

from __future__ import annotations

import struct
from dataclasses import dataclass, replace

if __package__:
    from . import aot_bridge_emitter as emitter
else:
    import aot_bridge_emitter as emitter

ARM64_PAGE_SIZE = emitter.ARM64_PAGE_SIZE

ELF_HEADER = struct.Struct("<16sHHIQQQIHHHHHH")
PROGRAM_HEADER = struct.Struct("<II6Q")
SECTION_HEADER_SIZE = 64
NOTE_HEADER = struct.Struct("<III")
BRIDGE_NOTE = struct.Struct("<4Q")
PT_LOAD, PT_PHDR, PT_NOTE = 1, 6, 4
PF_X, PF_W, PF_R = 1, 2, 4
NT_GNU_BUILD_ID = 3
NT_ARK_BRIDGE = 0x41524B42


@dataclass(frozen=True)
class Segment:
    kind: int
    flags: int
    offset: int
    vaddr: int
    paddr: int
    filesz: int
    memsz: int
    align: int

    def pack(self) -> bytes:
        return PROGRAM_HEADER.pack(self.kind, self.flags, self.offset, self.vaddr, self.paddr,
                                   self.filesz, self.memsz, self.align)

    def covers(self, address: int, size: int) -> bool:
        return self.vaddr <= address and size <= self.vaddr + self.filesz - address


@dataclass(frozen=True)
class ElfImage:
    headers: list[Segment]
    loads: list[Segment]
    build_id: bytes
    bridge: tuple[int, int, int, int] | None
    shoff: int = 0
    shentsize: int = 0
    shnum: int = 0


def inspect_elf(data: bytes) -> ElfImage:
    if len(data) < ELF_HEADER.size:
        raise ValueError("Truncated ELF64 header")
    (
        ident, kind, machine, version, _, phoff, shoff, _,
        ehsize, phentsize, phnum, shentsize, shnum, _,
    ) = ELF_HEADER.unpack_from(data)
    if ident[:7] != b"\x7fELF\x02\x01\x01" or (kind, machine, version) != (3, 183, 1):
        raise ValueError("Static bridge requires little-endian ELF64 AArch64 ET_DYN")
    if (ehsize, phentsize) != (ELF_HEADER.size, PROGRAM_HEADER.size) or not 0 < phnum < 0xFFFF:
        raise ValueError("Invalid ELF program header dimensions")
    if phoff < ehsize or phoff + phentsize * phnum > len(data):
        raise ValueError("Truncated ELF program header table")
    sh_count = shnum
    if shoff != 0:
        if shentsize != SECTION_HEADER_SIZE or shoff < ehsize or shoff + shentsize > len(data):
            raise ValueError("Invalid or truncated ELF section header table")
        if sh_count == 0:
            sh_count = struct.unpack_from("<Q", data, shoff + 32)[0]
        if sh_count == 0 or shoff + sh_count * shentsize > len(data):
            raise ValueError("Truncated ELF section header table")
    elif sh_count != 0:
        raise ValueError("ELF declares section headers with zero e_shoff")
    headers = [Segment(*PROGRAM_HEADER.unpack_from(data, phoff + phentsize * i)) for i in range(phnum)]
    loads = [ph for ph in headers if ph.kind == PT_LOAD]
    if not loads or loads[0].offset != 0:
        raise ValueError("ELF has no header-bearing first PT_LOAD")
    previous_end = 0
    build_id = b""
    bridge = None
    for ph in loads:
        if (ph.align < ARM64_PAGE_SIZE or ph.align & (ph.align - 1) or
                (ph.offset - ph.vaddr) % ph.align or ph.memsz < ph.filesz or
                ph.vaddr < previous_end or ph.offset + ph.filesz > len(data) or
                ph.flags & (PF_W | PF_X) == (PF_W | PF_X)):
            raise ValueError("Invalid, overlapping or non-16KB-aligned ELF PT_LOAD")
        previous_end = ph.vaddr + ph.memsz
    for ph in headers:
        if ph.kind != PT_NOTE:
            continue
        cursor, end = ph.offset, ph.offset + ph.filesz
        if end > len(data):
            raise ValueError("Truncated ELF PT_NOTE")
        while cursor + NOTE_HEADER.size <= end:
            namesz, descsz, note_type = NOTE_HEADER.unpack_from(data, cursor)
            name_start = cursor + NOTE_HEADER.size
            desc_start = emitter.align_up(name_start + namesz, 4)
            cursor = emitter.align_up(desc_start + descsz, 4)
            if cursor > end:
                raise ValueError("Truncated ELF note payload")
            name = data[name_start : name_start + namesz]
            desc = data[desc_start : desc_start + descsz]
            if note_type == NT_GNU_BUILD_ID and name == b"GNU\0":
                if build_id and build_id != desc:
                    raise ValueError("Conflicting GNU build IDs")
                build_id = desc
            if note_type == NT_ARK_BRIDGE and name == b"ARK\0":
                if bridge is not None or descsz != BRIDGE_NOTE.size:
                    raise ValueError("Invalid or duplicate ARK bridge note")
                bridge = BRIDGE_NOTE.unpack(desc)
    return ElfImage(headers, loads, build_id, bridge, shoff, shentsize, sh_count)


def fmod_provider_bridge_plan(data: bytes) -> emitter.StaticBridgePlan:
    """The provider has its own Build ID and executable layout."""
    build_id = inspect_elf(data).build_id.hex()
    layouts = {
        "ef19d6307f18286567af4d01bf1c720cc9a80e3e": (0x38BD0, 0x46D7C, 0x4367C, 0x3291C, 0x3528C),
        "14df5a0accf2a324176d4e544ba3105cade5ce62": (0x33704, 0x3A780, 0x39270, 0x3DC28, 0x3C8A8),
        "315690e5e5a9d6834d35fe967a45264b8fca445d": (0x2D994, 0x35044, 0x37C4C, 0x35D5C, 0x44678),
    }
    rvas = layouts.get(build_id)
    if rvas is None:
        raise ValueError(f"Unsupported libfmodProvider.so Build ID {build_id}")
    entries = (
        ("loadBGM", "ff0304d1fd7b0aa9fc6f0ba9fa670ca9"),
        ("playBGM", "ffc301d1fd7b03a9f72300f9f65705a9"),
        ("unloadBGM", "ffc301d1fd7b02a9f91b00f9f85f04a9"),
        ("preloadSFXInternal", "ffc302d1fd7b07a9f85f08a9f65709a9"),
        ("loadAndScheduleSfxOnMainBGM", "ff8303d1fd7b08a9fc6f09a9fa670aa9"),
    )
    return emitter.StaticBridgePlan("android-fmod-provider", build_id, [
        emitter.StaticInlineSpec(name, rva, bytes.fromhex(prefix))
        for (name, prefix), rva in zip(entries, rvas, strict=True)
    ])


def inject_static_bridge_into_elf(data: bytes, plan: emitter.StaticBridgePlan) -> bytes:
    image = inspect_elf(data)
    if image.bridge is not None:
        raise ValueError("ELF already contains an ARK static bridge")
    # Android's dlpi_addr and its profiles both use the load bias as the RVA origin.
    file_positions: dict[int, int] = {}

    def read_word(rva: int, label: str, expected: bytes | None = None) -> int:
        length = max(4, len(expected or b""))
        segment = next((ph for ph in image.loads if ph.flags & PF_X and ph.covers(rva, length)), None)
        if segment is None or rva & 3:
            raise ValueError(f"Bridge target {label} at 0x{rva:x} is outside file-backed ELF code")
        offset = segment.offset + rva - segment.vaddr
        if expected and data[offset : offset + len(expected)] != expected:
            raise ValueError(f"Bridge prologue mismatch at 0x{rva:x} ({label})")
        file_positions[rva] = offset
        return struct.unpack_from("<I", data, offset)[0]

    text_offset = emitter.align_up(len(data))
    text_vaddr = emitter.align_up(max(ph.vaddr + ph.memsz for ph in image.loads))
    payload = emitter.emit_bridge(plan, read_word, 0, text_vaddr, image.build_id, emitter.ARK_STATIC_BRIDGE_ELF)
    data_offset = text_offset + len(payload.text)
    data_vaddr = text_vaddr + len(payload.text)
    note_offset = data_offset + len(payload.data)
    note_vaddr = data_vaddr + len(payload.data)
    note = NOTE_HEADER.pack(4, BRIDGE_NOTE.size, NT_ARK_BRIDGE) + b"ARK\0" + BRIDGE_NOTE.pack(
        text_vaddr, len(payload.text), data_vaddr, payload.data_used,
    )
    phoff = emitter.align_up(note_offset + len(note), 8)
    phaddr = data_vaddr + phoff - data_offset
    original = [ph for ph in image.headers if ph.kind != PT_PHDR]
    phnum = len(original) + 4  # PT_PHDR, two PT_LOAD entries and PT_NOTE
    phsize = phnum * PROGRAM_HEADER.size
    if phnum >= 0xFFFF:
        raise ValueError("ELF program header count exceeds the supported limit")
    data_size = phoff + phsize - data_offset
    sh_table = data[image.shoff : image.shoff + image.shnum * image.shentsize] if image.shoff else b""
    new_shoff = 0

    def segment(kind, flags, offset, address, size, alignment):
        return Segment(kind, flags, offset, address, address, size, size, alignment)

    phdr = segment(PT_PHDR, PF_R, phoff, phaddr, phsize, 8)
    text = segment(PT_LOAD, PF_R | PF_X, text_offset, text_vaddr, len(payload.text), ARM64_PAGE_SIZE)
    writable = segment(PT_LOAD, PF_R | PF_W, data_offset, data_vaddr, data_size, ARM64_PAGE_SIZE)
    note_header = segment(PT_NOTE, PF_R, note_offset, note_vaddr, len(note), 4)
    headers = [phdr, *original, text, writable, note_header]
    out = bytearray(data)
    out.extend(bytes(text_offset - len(out)))
    out.extend(payload.text)
    out.extend(payload.data)
    out.extend(note)
    out.extend(bytes(phoff - len(out)))
    out.extend(b"".join(ph.pack() for ph in headers))
    # Relocate the section header table after all appended PT_LOAD segments and
    # relocated program headers so ELF loaders that require file-backed segments
    # to precede e_shoff (such as Intel Houdini on x86_64 Android emulators)
    # accept the instrumented library cleanly.
    if sh_table:
        new_shoff = emitter.align_up(len(out), 8)
        out.extend(bytes(new_shoff - len(out)))
        out.extend(sh_table)
        struct.pack_into("<Q", out, 40, new_shoff)
    struct.pack_into("<Q", out, 32, phoff)
    struct.pack_into("<H", out, 56, phnum)
    for rva, branch in payload.branches.items():
        struct.pack_into("<I", out, file_positions[rva], branch)
    result = bytes(out)
    checked = inspect_elf(result)
    if checked != replace(image, headers=headers, loads=[*image.loads, text, writable],
                          bridge=(text_vaddr, len(payload.text), data_vaddr, payload.data_used),
                          shoff=new_shoff):
        raise RuntimeError("Static bridge ELF headers failed validation")
    if new_shoff and (any(ph.offset + ph.filesz > new_shoff for ph in checked.loads) or phoff + phsize > new_shoff):
        raise RuntimeError("Static bridge segment extends past relocated ELF section headers")
    if emitter.read_bridge_header(payload.data) is None or not writable.covers(phaddr, phsize):
        raise RuntimeError("Static bridge data layout failed validation")
    return result
