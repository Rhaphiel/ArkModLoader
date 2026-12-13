"""iOS IPA display-name and AppIcon branding helpers (zero mandatory third-party deps)."""

from __future__ import annotations

import io
import plistlib
import re
import struct
import zlib
from pathlib import Path
from typing import Any, Dict, Iterable, List, Optional, Tuple

if __package__:
    from .android_branding import read_icon
else:
    from android_branding import read_icon

IOS_PRIMARY_ICON_PREFIX = "ArkAppIcon"
IOS_IPHONE_ICON_FILES = [f"{IOS_PRIMARY_ICON_PREFIX}60x60"]
IOS_IPAD_ICON_FILES = [
    f"{IOS_PRIMARY_ICON_PREFIX}60x60",
    f"{IOS_PRIMARY_ICON_PREFIX}76x76",
    f"{IOS_PRIMARY_ICON_PREFIX}83.5x83.5",
]
IOS_ICON_SPECS: Tuple[Tuple[str, int], ...] = (
    (f"{IOS_PRIMARY_ICON_PREFIX}60x60@2x.png", 120),
    (f"{IOS_PRIMARY_ICON_PREFIX}60x60@3x.png", 180),
    (f"{IOS_PRIMARY_ICON_PREFIX}76x76@2x~ipad.png", 152),
    (f"{IOS_PRIMARY_ICON_PREFIX}83.5x83.5@2x~ipad.png", 167),
)
IOS_LEGACY_ICON_TARGETS: Tuple[Tuple[str, int], ...] = (
    ("AppIcon60x60@2x.png", 120),
    ("AppIcon76x76@2x~ipad.png", 152),
)

_PNG_SIG = b"\x89PNG\r\n\x1a\n"
_STRINGS_KEY_RE = re.compile(
    r'^(\s*"?(CFBundleDisplayName|CFBundleName)"?\s*=\s*")((?:[^"\\]|\\.)*)("\s*;)',
    re.MULTILINE,
)


def _validate_label(label: str) -> str:
    cleaned = label.strip()
    if not cleaned:
        return ""
    if len(cleaned) > 128 or any(ord(ch) < 0x20 for ch in cleaned):
        raise ValueError("应用名称过长或包含非法控制字符。")
    return cleaned


def apply_ios_app_label(plist: Dict[str, Any], app_label: str) -> Tuple[bool, str]:
    """Rewrite CFBundleDisplayName and CFBundleName while preserving CFBundleExecutable."""
    cleaned = _validate_label(app_label)
    if not cleaned:
        return False, str(plist.get("CFBundleDisplayName") or plist.get("CFBundleName") or "")
    orig = str(plist.get("CFBundleDisplayName") or plist.get("CFBundleName") or "")
    changed = False
    if plist.get("CFBundleDisplayName") != cleaned:
        plist["CFBundleDisplayName"] = cleaned
        changed = True
    if plist.get("CFBundleName") != cleaned:
        plist["CFBundleName"] = cleaned
        changed = True
    return changed, orig


def _escape_strings_value(value: str) -> str:
    return value.replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n")


def patch_infoplist_strings(raw: bytes, app_label: str) -> Optional[bytes]:
    """Update CFBundleDisplayName/CFBundleName inside binary plist or text InfoPlist.strings."""
    cleaned = _validate_label(app_label)
    if not cleaned:
        return None
    if raw.startswith(b"bplist00") or raw.lstrip().startswith(b"<?xml"):
        try:
            doc = plistlib.loads(raw)
        except Exception:
            return None
        if not isinstance(doc, dict):
            return None
        changed = False
        for key in ("CFBundleDisplayName", "CFBundleName"):
            if key in doc and doc[key] != cleaned:
                doc[key] = cleaned
                changed = True
        return plistlib.dumps(doc, fmt=plistlib.FMT_BINARY) if changed else None

    encoding = "utf-8"
    if raw.startswith((b"\xff\xfe", b"\xfe\xff")):
        encoding = "utf-16"
    elif b"\x00" in raw[:64]:
        encoding = "utf-16-be" if raw[0:1] == b"\x00" else "utf-16-le"
    try:
        text = raw.decode(encoding)
    except UnicodeDecodeError:
        return None
    escaped = _escape_strings_value(cleaned)
    replaced, count = _STRINGS_KEY_RE.subn(lambda m: f"{m.group(1)}{escaped}{m.group(4)}", text)
    if count == 0 or replaced == text:
        return None
    return replaced.encode(encoding)


def apply_ios_app_icon(plist: Dict[str, Any]) -> bool:
    """Point iOS primary icon metadata to loose ArkAppIcon PNGs and detach Assets.car lookup."""
    changed = False
    for legacy_key in ("CFBundleIconName", "CFBundleIconFile"):
        if legacy_key in plist:
            del plist[legacy_key]
            changed = True

    def _set_primary(dict_key: str, icon_files: List[str]) -> None:
        nonlocal changed
        existing = plist.get(dict_key)
        icons: Dict[str, Any] = dict(existing) if isinstance(existing, dict) else {}
        primary = {
            "CFBundleIconFiles": list(icon_files),
            "UIPrerenderedIcon": True,
        }
        if icons.get("CFBundlePrimaryIcon") != primary or plist.get(dict_key) != {**icons, "CFBundlePrimaryIcon": primary}:
            icons["CFBundlePrimaryIcon"] = primary
            plist[dict_key] = icons
            changed = True

    _set_primary("CFBundleIcons", IOS_IPHONE_ICON_FILES)
    _set_primary("CFBundleIcons~ipad", IOS_IPAD_ICON_FILES)

    top_files = [name for name, _ in IOS_ICON_SPECS]
    if plist.get("CFBundleIconFiles") != top_files:
        plist["CFBundleIconFiles"] = top_files
        changed = True
    if plist.get("UIPrerenderedIcon") is not True:
        plist["UIPrerenderedIcon"] = True
        changed = True
    return changed


def _png_chunk(tag: bytes, payload: bytes) -> bytes:
    return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", zlib.crc32(tag + payload) & 0xFFFFFFFF)


def _encode_rgb_png(width: int, height: int, rgb: bytes) -> bytes:
    stride = width * 3
    rows = bytearray((stride + 1) * height)
    for y in range(height):
        src_off = y * stride
        dst_off = y * (stride + 1)
        rows[dst_off] = 0
        rows[dst_off + 1 : dst_off + 1 + stride] = rgb[src_off : src_off + stride]
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    return (
        _PNG_SIG
        + _png_chunk(b"IHDR", ihdr)
        + _png_chunk(b"IDAT", zlib.compress(bytes(rows), level=6))
        + _png_chunk(b"IEND", b"")
    )


def _paeth(a: int, b: int, c: int) -> int:
    p = a + b - c
    pa = abs(p - a)
    pb = abs(p - b)
    pc = abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    if pb <= pc:
        return b
    return c


def _decode_png_rgb_pure(raw: bytes) -> Optional[Tuple[int, int, bytes]]:
    """Decode non-interlaced 8-bit PNG into opaque RGB bytes (compositing alpha over black)."""
    if not raw.startswith(_PNG_SIG):
        return None
    pos = 8
    width = height = bit_depth = color_type = interlace = 0
    palette: bytes = b""
    trns: bytes = b""
    idat = bytearray()
    while pos + 8 <= len(raw):
        length, ctype = struct.unpack_from(">I4s", raw, pos)
        pos += 8
        if pos + length + 4 > len(raw):
            return None
        data = raw[pos : pos + length]
        pos += length + 4
        if ctype == b"IHDR" and length == 13:
            width, height, bit_depth, color_type, comp, flt, interlace = struct.unpack(">IIBBBBB", data)
            if comp != 0 or flt != 0:
                return None
        elif ctype == b"PLTE":
            palette = data
        elif ctype == b"tRNS":
            trns = data
        elif ctype == b"IDAT":
            idat.extend(data)
        elif ctype == b"IEND":
            break

    if bit_depth != 8 or interlace != 0 or width <= 0 or height <= 0:
        return None
    channels = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}.get(color_type)
    if channels is None:
        return None
    if color_type == 3 and not palette:
        return None

    try:
        decomp = zlib.decompress(bytes(idat))
    except zlib.error:
        return None

    bpp = channels
    stride = width * bpp
    if len(decomp) < height * (stride + 1):
        return None

    prev = bytearray(stride)
    out = bytearray(width * height * 3)
    out_pos = 0
    in_pos = 0
    for _ in range(height):
        ftype = decomp[in_pos]
        in_pos += 1
        row = bytearray(decomp[in_pos : in_pos + stride])
        in_pos += stride
        if ftype == 1:
            for i in range(bpp, stride):
                row[i] = (row[i] + row[i - bpp]) & 0xFF
        elif ftype == 2:
            for i in range(stride):
                row[i] = (row[i] + prev[i]) & 0xFF
        elif ftype == 3:
            for i in range(stride):
                left = row[i - bpp] if i >= bpp else 0
                row[i] = (row[i] + ((left + prev[i]) >> 1)) & 0xFF
        elif ftype == 4:
            for i in range(stride):
                left = row[i - bpp] if i >= bpp else 0
                up = prev[i]
                up_left = prev[i - bpp] if i >= bpp else 0
                row[i] = (row[i] + _paeth(left, up, up_left)) & 0xFF
        elif ftype != 0:
            return None
        prev = row

        if color_type == 2:
            out[out_pos : out_pos + stride] = row
            out_pos += stride
        elif color_type == 6:
            for i in range(0, stride, 4):
                a = row[i + 3]
                if a == 255:
                    out[out_pos] = row[i]
                    out[out_pos + 1] = row[i + 1]
                    out[out_pos + 2] = row[i + 2]
                elif a > 0:
                    out[out_pos] = (row[i] * a + 127) // 255
                    out[out_pos + 1] = (row[i + 1] * a + 127) // 255
                    out[out_pos + 2] = (row[i + 2] * a + 127) // 255
                out_pos += 3
        elif color_type == 0:
            for g in row:
                out[out_pos] = g
                out[out_pos + 1] = g
                out[out_pos + 2] = g
                out_pos += 3
        elif color_type == 4:
            for i in range(0, stride, 2):
                g = (row[i] * row[i + 1] + 127) // 255
                out[out_pos] = g
                out[out_pos + 1] = g
                out[out_pos + 2] = g
                out_pos += 3
        elif color_type == 3:
            pal_count = len(palette) // 3
            for idx in row:
                if idx >= pal_count:
                    return None
                p = idx * 3
                a = trns[idx] if idx < len(trns) else 255
                out[out_pos] = (palette[p] * a + 127) // 255
                out[out_pos + 1] = (palette[p + 1] * a + 127) // 255
                out[out_pos + 2] = (palette[p + 2] * a + 127) // 255
                out_pos += 3

    return width, height, bytes(out)


def _resize_rgb_pure(src_w: int, src_h: int, rgb: bytes, dst_size: int) -> bytes:
    """Resize RGB buffer to a square dst_size x dst_size using area-box or bilinear sampling."""
    if src_w == dst_size and src_h == dst_size:
        return rgb
    out = bytearray(dst_size * dst_size * 3)
    src_stride = src_w * 3

    if src_w >= dst_size and src_h >= dst_size:
        # Box-average downsampling for anti-aliased app icons without Pillow.
        x_ranges = [
            (int(x * src_w / dst_size), max(int(x * src_w / dst_size) + 1, int((x + 1) * src_w / dst_size)))
            for x in range(dst_size)
        ]
        y_ranges = [
            (int(y * src_h / dst_size), max(int(y * src_h / dst_size) + 1, int((y + 1) * src_h / dst_size)))
            for y in range(dst_size)
        ]
        pos = 0
        for y0, y1 in y_ranges:
            for x0, x1 in x_ranges:
                r = g = b = 0
                count = (y1 - y0) * (x1 - x0)
                for sy in range(y0, y1):
                    row_off = sy * src_stride
                    for sx in range(x0, x1):
                        off = row_off + sx * 3
                        r += rgb[off]
                        g += rgb[off + 1]
                        b += rgb[off + 2]
                out[pos] = r // count
                out[pos + 1] = g // count
                out[pos + 2] = b // count
                pos += 3
        return bytes(out)

    # Bilinear resampling when upscaling small icons.
    pos = 0
    for y in range(dst_size):
        fy = (y + 0.5) * src_h / dst_size - 0.5
        y0 = max(0, min(src_h - 1, int(fy)))
        y1 = min(src_h - 1, y0 + 1)
        wy = max(0.0, fy - y0)
        wy0 = 1.0 - wy
        r0_off = y0 * src_stride
        r1_off = y1 * src_stride
        for x in range(dst_size):
            fx = (x + 0.5) * src_w / dst_size - 0.5
            x0 = max(0, min(src_w - 1, int(fx)))
            x1 = min(src_w - 1, x0 + 1)
            wx = max(0.0, fx - x0)
            wx0 = 1.0 - wx
            o00 = r0_off + x0 * 3
            o01 = r0_off + x1 * 3
            o10 = r1_off + x0 * 3
            o11 = r1_off + x1 * 3
            for c in range(3):
                val = (
                    (rgb[o00 + c] * wx0 + rgb[o01 + c] * wx) * wy0
                    + (rgb[o10 + c] * wx0 + rgb[o11 + c] * wx) * wy
                )
                out[pos + c] = max(0, min(255, int(val + 0.5)))
            pos += 3
    return bytes(out)


def render_ios_icon_variants(raw_png: bytes, sizes: Iterable[int]) -> Dict[int, bytes]:
    """Render opaque RGB PNG variants at each requested square pixel size."""
    unique_sizes = sorted(set(sizes))
    try:
        from PIL import Image  # type: ignore[import-not-found]
    except ImportError:
        Image = None

    if Image is not None:
        with Image.open(io.BytesIO(raw_png)) as src:
            rgba = src.convert("RGBA")
            bg = Image.new("RGBA", rgba.size, (0, 0, 0, 255))
            opaque = Image.alpha_composite(bg, rgba).convert("RGB")
            resampler = getattr(getattr(Image, "Resampling", Image), "LANCZOS")
            rendered: Dict[int, bytes] = {}
            for size in unique_sizes:
                resized = opaque if opaque.size == (size, size) else opaque.resize((size, size), resampler)
                buf = io.BytesIO()
                resized.save(buf, format="PNG", optimize=True)
                rendered[size] = buf.getvalue()
            return rendered

    decoded = _decode_png_rgb_pure(raw_png)
    if decoded is None:
        return {size: raw_png for size in unique_sizes}
    src_w, src_h, rgb = decoded
    return {
        size: _encode_rgb_png(size, size, _resize_rgb_pure(src_w, src_h, rgb, size))
        for size in unique_sizes
    }


def build_ios_icon_files(icon_path: Path, existing_root_names: Iterable[str] = ()) -> Dict[str, bytes]:
    """Validate an input PNG and build the bundle-root iOS AppIcon PNG entries."""
    raw = read_icon(icon_path)
    existing = set(existing_root_names)
    needed_sizes = [size for _, size in IOS_ICON_SPECS]
    for legacy_name, legacy_size in IOS_LEGACY_ICON_TARGETS:
        if legacy_name in existing:
            needed_sizes.append(legacy_size)
    rendered = render_ios_icon_variants(raw, needed_sizes)

    outputs: Dict[str, bytes] = {
        filename: rendered[size] for filename, size in IOS_ICON_SPECS
    }
    for legacy_name, legacy_size in IOS_LEGACY_ICON_TARGETS:
        if legacy_name in existing:
            outputs[legacy_name] = rendered[legacy_size]
    return outputs
