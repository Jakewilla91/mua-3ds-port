#!/usr/bin/env python3
"""Wii (GX) texture decoding.

Decodes the standard GX texture formats from their big-endian, tiled storage
into plain RGBA8 (row-major, 4 bytes per pixel). This is stage 1 of the
texture pipeline; stage 2 (encoding to ETC1/ETC1A4/RGBA4 and PICA200
swizzling) is separate and not implemented here.

Format layouts follow the publicly documented GX behavior (as implemented in
open-source tools such as Dolphin and libogc). The CMPR decoder may differ
from hardware by +/-1 in interpolated channels; that is invisible after the
lossy ETC1 re-encode.

Command line:
    python3 wiitex.py raw  <file> <fmt> <w> <h> <out.png> [--tlut FILE --tlut-fmt N --tlut-entries N]
    python3 wiitex.py tpl  <file.tpl> <out_dir>
    python3 wiitex.py info <file.tpl>

<fmt> is a number or a name (I4, I8, IA4, IA8, RGB565, RGB5A3, RGBA8, C4, C8, C14X2, CMPR).
"""
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from pngout import write_png  # noqa: E402

# ---- GX texture format ids ----
FMT_I4, FMT_I8, FMT_IA4, FMT_IA8 = 0, 1, 2, 3
FMT_RGB565, FMT_RGB5A3, FMT_RGBA8 = 4, 5, 6
FMT_C4, FMT_C8, FMT_C14X2 = 8, 9, 10
FMT_CMPR = 14

# ---- palette (TLUT) entry formats ----
TLUT_IA8, TLUT_RGB565, TLUT_RGB5A3 = 0, 1, 2

# fmt -> (name, tile width, tile height, bytes per tile)
FORMAT_INFO = {
    FMT_I4:     ("I4",     8, 8, 32),
    FMT_I8:     ("I8",     8, 4, 32),
    FMT_IA4:    ("IA4",    8, 4, 32),
    FMT_IA8:    ("IA8",    4, 4, 32),
    FMT_RGB565: ("RGB565", 4, 4, 32),
    FMT_RGB5A3: ("RGB5A3", 4, 4, 32),
    FMT_RGBA8:  ("RGBA8",  4, 4, 64),
    FMT_C4:     ("C4",     8, 8, 32),
    FMT_C8:     ("C8",     8, 4, 32),
    FMT_C14X2:  ("C14X2",  4, 4, 32),
    FMT_CMPR:   ("CMPR",   8, 8, 32),
}
FORMAT_BY_NAME = {v[0]: k for k, v in FORMAT_INFO.items()}
PALETTE_FORMATS = (FMT_C4, FMT_C8, FMT_C14X2)


def _ceil(v, m):
    return (v + m - 1) // m * m


def texture_data_size(fmt, w, h):
    """Bytes of level-0 data for a w x h texture in format fmt."""
    _, bw, bh, tb = FORMAT_INFO[fmt]
    return (_ceil(w, bw) // bw) * (_ceil(h, bh) // bh) * tb


# ---- channel expansion ----
def _e3(v): return (v << 5) | (v << 2) | (v >> 1)
def _e4(v): return v * 17
def _e5(v): return (v << 3) | (v >> 2)
def _e6(v): return (v << 2) | (v >> 4)


def _rgb565(v):
    return (_e5((v >> 11) & 31), _e6((v >> 5) & 63), _e5(v & 31), 255)


def _rgb5a3(v):
    if v & 0x8000:
        return (_e5((v >> 10) & 31), _e5((v >> 5) & 31), _e5(v & 31), 255)
    return (_e4((v >> 8) & 15), _e4((v >> 4) & 15), _e4(v & 15), _e3((v >> 12) & 7))


def _be16(tile, i):
    return (tile[i] << 8) | tile[i + 1]


# ---- per-tile pixel producers: tile bytes -> list of (r,g,b,a), row-major ----
def _tile_i4(t):
    out = []
    for i in range(64):
        b = t[i >> 1]
        v = _e4((b >> 4) if (i & 1) == 0 else (b & 15))
        out.append((v, v, v, v))
    return out


def _tile_i8(t):
    return [(t[i], t[i], t[i], t[i]) for i in range(32)]


def _tile_ia4(t):
    out = []
    for i in range(32):
        a, v = _e4(t[i] >> 4), _e4(t[i] & 15)
        out.append((v, v, v, a))
    return out


def _tile_ia8(t):
    return [(t[2 * i + 1],) * 3 + (t[2 * i],) for i in range(16)]


def _tile_rgb565(t):
    return [_rgb565(_be16(t, 2 * i)) for i in range(16)]


def _tile_rgb5a3(t):
    return [_rgb5a3(_be16(t, 2 * i)) for i in range(16)]


def _tile_rgba8(t):
    # first 32 bytes: (A,R) pairs; next 32: (G,B) pairs
    return [(t[2 * i + 1], t[32 + 2 * i], t[32 + 2 * i + 1], t[2 * i]) for i in range(16)]


def _cmpr_block(b):
    c0, c1 = _be16(b, 0), _be16(b, 2)
    p0, p1 = _rgb565(c0), _rgb565(c1)
    if c0 > c1:
        p2 = tuple((2 * p0[k] + p1[k]) // 3 for k in range(3)) + (255,)
        p3 = tuple((p0[k] + 2 * p1[k]) // 3 for k in range(3)) + (255,)
    else:
        p2 = tuple((p0[k] + p1[k]) // 2 for k in range(3)) + (255,)
        p3 = (0, 0, 0, 0)
    pal = (p0, p1, p2, p3)
    out = []
    for row in range(4):
        bits = b[4 + row]
        for col in range(4):
            out.append(pal[(bits >> (6 - 2 * col)) & 3])
    return out


def _tile_cmpr(t):
    out = [None] * 64
    for sb in range(4):                      # sub-blocks in 2x2 row-major order
        px = _cmpr_block(t[sb * 8:sb * 8 + 8])
        bx, by = (sb & 1) * 4, (sb >> 1) * 4
        for y in range(4):
            for x in range(4):
                out[(by + y) * 8 + bx + x] = px[y * 4 + x]
    return out


_DIRECT_TILE_FN = {
    FMT_I4: _tile_i4, FMT_I8: _tile_i8, FMT_IA4: _tile_ia4, FMT_IA8: _tile_ia8,
    FMT_RGB565: _tile_rgb565, FMT_RGB5A3: _tile_rgb5a3, FMT_RGBA8: _tile_rgba8,
    FMT_CMPR: _tile_cmpr,
}


# ---- palettes ----
def decode_palette(data, tlut_fmt, entries=None):
    """TLUT bytes -> list of (r,g,b,a). entries defaults to everything in data."""
    n = len(data) // 2 if entries is None else entries
    if len(data) < n * 2:
        raise ValueError("palette data truncated: need %d bytes, have %d" % (n * 2, len(data)))
    out = []
    for i in range(n):
        v = _be16(data, 2 * i)
        if tlut_fmt == TLUT_IA8:
            out.append((v & 255,) * 3 + (v >> 8,))
        elif tlut_fmt == TLUT_RGB565:
            out.append(_rgb565(v))
        elif tlut_fmt == TLUT_RGB5A3:
            out.append(_rgb5a3(v))
        else:
            raise ValueError("unknown TLUT format %r" % tlut_fmt)
    return out


def _indices_c4(t):   return [(t[i >> 1] >> 4) if (i & 1) == 0 else (t[i >> 1] & 15) for i in range(64)]
def _indices_c8(t):   return list(t[:32])
def _indices_c14(t):  return [_be16(t, 2 * i) & 0x3FFF for i in range(16)]


_INDEX_FN = {FMT_C4: _indices_c4, FMT_C8: _indices_c8, FMT_C14X2: _indices_c14}


# ---- main decode ----
def decode_texture(data, fmt, w, h, palette=None):
    """Decode level-0 GX texture data to RGBA8 bytes (w*h*4).

    palette: list of (r,g,b,a) from decode_palette(), required for C4/C8/C14X2.
    Raises ValueError for unknown formats, missing palettes or truncated data.
    """
    if fmt not in FORMAT_INFO:
        raise ValueError("unsupported GX texture format %r" % fmt)
    if w <= 0 or h <= 0:
        raise ValueError("bad size %dx%d" % (w, h))
    name, bw, bh, tile_bytes = FORMAT_INFO[fmt]

    if fmt in PALETTE_FORMATS:
        if palette is None:
            raise ValueError("%s texture needs a palette" % name)
        idx_fn = _INDEX_FN[fmt]
        clear = (0, 0, 0, 0)

        def tile_fn(t):
            return [palette[i] if i < len(palette) else clear for i in idx_fn(t)]
    else:
        tile_fn = _DIRECT_TILE_FN[fmt]

    need = texture_data_size(fmt, w, h)
    if len(data) < need:
        raise ValueError("%s %dx%d needs %d bytes, got %d" % (name, w, h, need, len(data)))

    out = bytearray(w * h * 4)
    off = 0
    for ty in range(0, _ceil(h, bh), bh):
        for tx in range(0, _ceil(w, bw), bw):
            px = tile_fn(data[off:off + tile_bytes])
            off += tile_bytes
            for y in range(min(bh, h - ty)):
                row = (ty + y) * w + tx
                for x in range(min(bw, w - tx)):
                    o = (row + x) * 4
                    out[o:o + 4] = bytes(px[y * bw + x])
    return bytes(out)


# ---- 3DS-oriented helpers ----
def next_pow2(v):
    p = 8                                   # PICA200 minimum texture dimension
    while p < v:
        p <<= 1
    return p


def resample_rgba(rgba, w, h, nw, nh):
    """Area-average (box) resample. Works for up- and down-scaling."""
    if (w, h) == (nw, nh):
        return rgba
    out = bytearray(nw * nh * 4)
    for y in range(nh):
        y0 = y * h // nh
        y1 = max(y0 + 1, (y + 1) * h // nh)
        for x in range(nw):
            x0 = x * w // nw
            x1 = max(x0 + 1, (x + 1) * w // nw)
            acc = [0, 0, 0, 0]
            wsum = 0
            for sy in range(y0, y1):
                base = sy * w
                for sx in range(x0, x1):
                    o = (base + sx) * 4
                    a = rgba[o + 3]
                    # weight color by alpha so transparent texels don't bleed black
                    acc[0] += rgba[o] * a; acc[1] += rgba[o + 1] * a; acc[2] += rgba[o + 2] * a
                    acc[3] += a
                    wsum += 1
            o = (y * nw + x) * 4
            if acc[3]:
                out[o] = acc[0] // acc[3]; out[o + 1] = acc[1] // acc[3]; out[o + 2] = acc[2] // acc[3]
            out[o + 3] = acc[3] // wsum
    return bytes(out)


def fit_for_3ds(rgba, w, h, max_size=1024):
    """Return (rgba, w, h) resized to power-of-two dimensions within the 3DS limits."""
    nw = min(next_pow2(w), max_size)
    nh = min(next_pow2(h), max_size)
    return resample_rgba(rgba, w, h, nw, nh), nw, nh


# ---- TPL container (Nintendo SDK texture palette) ----
TPL_MAGIC = 0x0020AF30


class TplImage:
    def __init__(self, width, height, fmt, data, palette, tlut_fmt):
        self.width, self.height, self.fmt = width, height, fmt
        self.data, self.palette, self.tlut_fmt = data, palette, tlut_fmt

    def decode(self):
        return decode_texture(self.data, self.fmt, self.width, self.height, self.palette)


def parse_tpl(blob):
    """Parse a TPL file into TplImage objects (level 0 only; mip levels are ignored)."""
    if len(blob) < 12:
        raise ValueError("file too small for a TPL header")
    magic, count, table = struct.unpack_from(">III", blob, 0)
    if magic != TPL_MAGIC:
        raise ValueError("not a TPL file (magic %08X)" % magic)
    images = []
    for i in range(count):
        img_off, pal_off = struct.unpack_from(">II", blob, table + 8 * i)
        height, width, fmt, data_off = struct.unpack_from(">HHII", blob, img_off)
        if fmt not in FORMAT_INFO:
            raise ValueError("image %d: unsupported format %d" % (i, fmt))
        data = blob[data_off:data_off + texture_data_size(fmt, width, height)]
        palette, tlut_fmt = None, None
        if pal_off:
            n_entries, _unp, _pad, tlut_fmt, pal_data = struct.unpack_from(">HBBII", blob, pal_off)
            palette = decode_palette(blob[pal_data:pal_data + n_entries * 2], tlut_fmt, n_entries)
        images.append(TplImage(width, height, fmt, data, palette, tlut_fmt))
    return images


# ---- CLI ----
def _parse_fmt(s):
    if s.upper() in FORMAT_BY_NAME:
        return FORMAT_BY_NAME[s.upper()]
    return int(s, 0)


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 2
    cmd = argv[1]
    try:
        if cmd == "raw" and len(argv) >= 7:
            path, fmt, w, h, out = argv[2], _parse_fmt(argv[3]), int(argv[4]), int(argv[5]), argv[6]
            opts = {}
            rest = argv[7:]
            while rest:
                opts[rest[0]] = rest[1]
                rest = rest[2:]
            palette = None
            if "--tlut" in opts:
                with open(opts["--tlut"], "rb") as f:
                    tl = f.read()
                entries = int(opts["--tlut-entries"], 0) if "--tlut-entries" in opts else None
                palette = decode_palette(tl, int(opts.get("--tlut-fmt", "2"), 0), entries)
            with open(path, "rb") as f:
                data = f.read()
            write_png(out, w, h, decode_texture(data, fmt, w, h, palette))
            print("wrote %s (%dx%d %s)" % (out, w, h, FORMAT_INFO[fmt][0]))
            return 0
        if cmd == "tpl" and len(argv) == 4:
            with open(argv[2], "rb") as f:
                imgs = parse_tpl(f.read())
            os.makedirs(argv[3], exist_ok=True)
            base = os.path.splitext(os.path.basename(argv[2]))[0]
            for i, im in enumerate(imgs):
                out = os.path.join(argv[3], "%s_%d.png" % (base, i))
                write_png(out, im.width, im.height, im.decode())
                print("wrote %s (%dx%d %s)" % (out, im.width, im.height, FORMAT_INFO[im.fmt][0]))
            return 0
        if cmd == "info" and len(argv) == 3:
            with open(argv[2], "rb") as f:
                for i, im in enumerate(parse_tpl(f.read())):
                    print("%d: %dx%d %s%s" % (i, im.width, im.height, FORMAT_INFO[im.fmt][0],
                                              " (palette)" if im.palette else ""))
            return 0
    except (ValueError, OSError, struct.error) as e:
        print("error: %s" % e, file=sys.stderr)
        return 1
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
