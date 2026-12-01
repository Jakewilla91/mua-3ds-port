#!/usr/bin/env python3
"""Tile uncompressed pixels into the 3DS (PICA200) native texture layout.

Input is a linear top-down RGBA8 image (bytes R, G, B, A, row 0 = top). Output is what
plat_gfx_texture_create wants for the matching PLAT_TEX_* format.

Common layout (CONFIRMED on Azahar for RGBA8, same code path for the rest):
  * rows stored top first, 8x8-pixel tiles, tiles row-major;
  * inside a tile, pixel (x, y), x and y in 0..7, is at the Morton index with x as the
    low bit: x0 y0 x1 y1 x2 y2 (matches src/platform/common/texutil.c).

Per-pixel encodings. All ten were checked on screen in Azahar with the format probe
(src/game/game.c page 2, tools/assetconv/gen_format_probe.py): every cell matched what the
table below predicts, including A8/A4 sampling as black and the nibble order of L4/LA4/A4.
NOT yet checked on real 3DS hardware, and Azahar is an emulator (little-endian 16-bit
values are written low byte first):
  RGBA8   4 bytes: A, B, G, R
  RGB8    3 bytes: B, G, R
  RGBA4   16-bit:  R<<12 | G<<8 | B<<4 | A
  RGB565  16-bit:  R<<11 | G<<5 | B
  LA8     2 bytes: A, L            (L = luma of the RGB, Rec. 601)
  L8      1 byte:  L
  A8      1 byte:  A
  LA4     1 byte:  L<<4 | A
  L4      4 bits per pixel; two pixels per byte, the pixel with the lower Morton index in
          the LOW nibble
  A4      like L4, with alpha
Reduction to fewer bits rounds to nearest: (v * max + 127) // 255.

Use etc1.py for the compressed formats. To add a format to a game, also put it on the
on-screen probe (see src/game/game.c) before trusting it.
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import wiitex  # noqa: E402

# name -> bits per pixel
FORMATS = {
    "RGBA8": 32, "RGB8": 24, "RGBA4": 16, "RGB565": 16,
    "LA8": 16, "L8": 8, "A8": 8, "LA4": 8, "L4": 4, "A4": 4,
}


def morton8(x, y):
    """Z-order index inside an 8x8 tile, x as the low bit."""
    return (x & 1) | ((y & 1) << 1) | ((x & 2) << 1) | ((y & 2) << 2) | ((x & 4) << 2) | ((y & 4) << 3)


# Tile-local pixel (x, y) for each Morton index, built once.
_MORTON_XY = [None] * 64
for _y in range(8):
    for _x in range(8):
        _MORTON_XY[morton8(_x, _y)] = (_x, _y)


def texture_bytes(fmt, w, h):
    """Bytes of native data for a w x h image; ValueError for bad format or size."""
    if fmt not in FORMATS:
        raise ValueError("unknown format %r (known: %s)" % (fmt, ", ".join(FORMATS)))
    if w <= 0 or h <= 0 or w % 8 or h % 8 or w > 1024 or h > 1024:
        raise ValueError("size %dx%d: both must be multiples of 8, at most 1024" % (w, h))
    return w * h * FORMATS[fmt] // 8


def luma(r, g, b):
    return (299 * r + 587 * g + 114 * b + 500) // 1000


def _q(v, maxv):
    return (v * maxv + 127) // 255


def _pack(fmt, r, g, b, a):
    """Encoding of one pixel as bytes (whole bytes only; 4-bit formats handled apart)."""
    if fmt == "RGBA8":
        return bytes((a, b, g, r))
    if fmt == "RGB8":
        return bytes((b, g, r))
    if fmt == "RGBA4":
        v = (_q(r, 15) << 12) | (_q(g, 15) << 8) | (_q(b, 15) << 4) | _q(a, 15)
        return bytes((v & 255, v >> 8))
    if fmt == "RGB565":
        v = (_q(r, 31) << 11) | (_q(g, 63) << 5) | _q(b, 31)
        return bytes((v & 255, v >> 8))
    if fmt == "LA8":
        return bytes((a, luma(r, g, b)))
    if fmt == "L8":
        return bytes((luma(r, g, b),))
    if fmt == "A8":
        return bytes((a,))
    if fmt == "LA4":
        return bytes(((_q(luma(r, g, b), 15) << 4) | _q(a, 15),))
    raise ValueError(fmt)


def tile_pixels(rgba, w, h, fmt):
    """Linear top-down RGBA8 -> native data for fmt. Sizes: multiples of 8, at most 1024."""
    need = texture_bytes(fmt, w, h)
    if len(rgba) != w * h * 4:
        raise ValueError("expected %d bytes of RGBA, got %d" % (w * h * 4, len(rgba)))
    out = bytearray()
    nibble = fmt in ("L4", "A4")
    tiles_x = w // 8
    for ty in range(h // 8):
        for tx in range(tiles_x):
            tile = []
            for m in range(64):
                lx, ly = _MORTON_XY[m]
                i = ((ty * 8 + ly) * w + tx * 8 + lx) * 4
                tile.append(rgba[i:i + 4])
            if nibble:
                vals = []
                for p in tile:
                    v = luma(p[0], p[1], p[2]) if fmt == "L4" else p[3]
                    vals.append(_q(v, 15))
                for k in range(0, 64, 2):
                    out.append(vals[k] | (vals[k + 1] << 4))      # lower Morton index = low nibble
            else:
                for p in tile:
                    out += _pack(fmt, p[0], p[1], p[2], p[3])
    assert len(out) == need
    return bytes(out)


def convert_uncompressed(rgba, w, h, fmt, max_size=1024):
    """Resize to 3DS limits (power of two, at most max_size, at least 8), then tile.

    Returns (data, fmt, width, height).
    """
    rgba, nw, nh = wiitex.fit_for_3ds(rgba, w, h, max_size)
    if nw < 8 or nh < 8:                         # tiles are 8x8; pad up by resampling
        rgba = wiitex.resample_rgba(rgba, nw, nh, max(nw, 8), max(nh, 8))
        nw, nh = max(nw, 8), max(nh, 8)
    return tile_pixels(rgba, nw, nh, fmt), fmt, nw, nh


def main(argv):
    if len(argv) != 4 or argv[2] not in FORMATS:
        print("usage: pica_tile.py <in.png> <FORMAT> <out.bin>\n  formats: " + " ".join(FORMATS))
        return 2
    import pngout
    w, h, rgba = pngout.read_png(argv[1])
    data, fmt, nw, nh = convert_uncompressed(rgba, w, h, argv[2])
    with open(argv[3], "wb") as f:
        f.write(data)
    print("%s: %dx%d -> %s %dx%d, %d bytes" % (argv[1], w, h, fmt, nw, nh, len(data)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
