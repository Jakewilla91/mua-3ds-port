#!/usr/bin/env python3
"""ETC1 / ETC1A4 encoder and decoder for Nintendo 3DS (PICA200) textures.

Stage 2 of the texture pipeline: takes decoded RGBA8 (see wiitex.py) and
produces 3DS-ready texture data. Pure Python, no dependencies.

WHAT IS SOLID
  * The ETC1 block format itself (bit layout, the eight modifier tables,
    differential vs individual mode, flip bit, column-major pixel order) is the
    public Khronos/OpenGL ES specification. encode_block/decode_block follow it.

WHAT IS FROM MEMORY OF PUBLIC 3DS DOCUMENTATION AND NOT VERIFIED ON HARDWARE
  This was written without a 3DS, an emulator, or a reference encoder to compare
  against. Each item below is isolated in one place so it is a one-line fix if a
  test texture comes out wrong (use the `testpattern` command to find out):
    1. Byte order: each 64-bit block is stored little-endian on the 3DS, i.e. the
       standard big-endian block bytes reversed.            -> to_pica_block()
    2. Layout: 8x8-pixel tiles (2x2 blocks), tiles row-major, blocks inside a tile
       in Z-order (x bit is the low bit).                   -> _TILE_BLOCK_ORDER
    3. Vertical flip: NOT applied (PICA_FLIP_Y = False). I first assumed the PICA200
       stores images upside down. A test on Azahar with an uncompressed RGBA8 texture
       showed the image vertically flipped with that assumption, so rows are stored top
       first. That test was RGBA8, not ETC1: row order should not depend on the pixel
       format, but confirm with `testpattern` on ETC1 as well.  -> PICA_FLIP_Y
    4. ETC1A4: each block is 16 bytes, the 64-bit alpha word first (4 bits per
       pixel, pixel index x*4+y, little-endian), then the ETC1 color block.
                                                            -> alpha_word()

Quality: quality=0 uses the average color of each half-block; quality=1 (default)
also hill-climbs the quantized base colors, which never does worse than 0.
Error metric is plain squared RGB distance.

Command line:
    python3 etc1.py encode  <in.png> <out.bin> [--alpha auto|yes|no] [--quality 0|1]
    python3 etc1.py preview <in.png> <out.png> [--alpha auto|yes|no] [--quality 0|1]
    python3 etc1.py testpattern <out_dir>
"""
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from pngout import read_png, write_png  # noqa: E402
from wiitex import fit_for_3ds  # noqa: E402

# ---- the ETC1 modifier tables (Khronos spec) ----
MODIFIERS = ((2, 8), (5, 17), (9, 29), (13, 42), (18, 60), (24, 80), (33, 106), (47, 183))
# selector (msb<<1 | lsb) -> signed modifier: 0:+small 1:+big 2:-small 3:-big
SEL_MODS = tuple((a, b, -a, -b) for a, b in MODIFIERS)

_CLAMP = [min(255, max(0, v)) for v in range(-256, 768)]   # index with v + 256

# ---- unverified-on-hardware 3DS layout choices (see module docstring) ----
PICA_FLIP_Y = False
_TILE_BLOCK_ORDER = ((0, 0), (1, 0), (0, 1), (1, 1))        # (bx, by) inside an 8x8 tile


def to_pica_block(std_block: bytes) -> bytes:
    """Standard (big-endian) 8-byte ETC1 block -> 3DS (little-endian 64-bit) block."""
    return bytes(reversed(std_block))


def from_pica_block(pica_block: bytes) -> bytes:
    return bytes(reversed(pica_block))


def alpha_word(a4_by_xy) -> bytes:
    """16 four-bit alphas, indexed [x*4+y], -> 8 bytes for an ETC1A4 block."""
    v = 0
    for i, a in enumerate(a4_by_xy):
        v |= (a & 15) << (4 * i)
    return v.to_bytes(8, "little")


def parse_alpha_word(b: bytes):
    v = int.from_bytes(b, "little")
    return [(v >> (4 * i)) & 15 for i in range(16)]


# ---------------------------------------------------------------- decode
def _x4(v): return v * 17
def _x5(v): return (v << 3) | (v >> 2)


def _sign3(v): return v - 8 if v & 4 else v


def decode_block(b: bytes):
    """Standard 8-byte ETC1 block -> 16 (r,g,b) tuples, row-major (y*4+x)."""
    if len(b) != 8:
        raise ValueError("an ETC1 block is 8 bytes")
    diff, flip = (b[3] >> 1) & 1, b[3] & 1
    t1, t2 = b[3] >> 5, (b[3] >> 2) & 7
    if diff:
        r1, g1, b1 = b[0] >> 3, b[1] >> 3, b[2] >> 3
        r2 = (r1 + _sign3(b[0] & 7)) & 31      # out-of-range sums are invalid per spec; wrap
        g2 = (g1 + _sign3(b[1] & 7)) & 31
        b2 = (b1 + _sign3(b[2] & 7)) & 31
        c1 = (_x5(r1), _x5(g1), _x5(b1))
        c2 = (_x5(r2), _x5(g2), _x5(b2))
    else:
        c1 = (_x4(b[0] >> 4), _x4(b[1] >> 4), _x4(b[2] >> 4))
        c2 = (_x4(b[0] & 15), _x4(b[1] & 15), _x4(b[2] & 15))
    msb, lsb = (b[4] << 8) | b[5], (b[6] << 8) | b[7]
    out = [None] * 16
    for x in range(4):
        for y in range(4):
            i = x * 4 + y
            sel = (((msb >> i) & 1) << 1) | ((lsb >> i) & 1)
            second = (x >= 2) if flip == 0 else (y >= 2)
            base = c2 if second else c1
            m = SEL_MODS[t2 if second else t1][sel]
            out[y * 4 + x] = (_CLAMP[base[0] + m + 256], _CLAMP[base[1] + m + 256], _CLAMP[base[2] + m + 256])
    return out


# ---------------------------------------------------------------- encode
def _split(px, flip):
    s0, s1 = [], []
    for y in range(4):
        for x in range(4):
            r, g, b, w = px[y * 4 + x]
            second = (x >= 2) if flip == 0 else (y >= 2)
            (s1 if second else s0).append((r, g, b, x * 4 + y, w))
    return s0, s1


def _avg(sub):
    act = [p for p in sub if p[4]]
    if not act:
        return (0, 0, 0)
    n = len(act)
    return (sum(p[0] for p in act) / n, sum(p[1] for p in act) / n, sum(p[2] for p in act) / n)


def _sub_eval(sub, base):
    """Best (error, table, selectors-aligned-with-sub) for one half-block and base color."""
    act = [p for p in sub if p[4]]
    if not act:
        return (0, 0, [0] * len(sub))
    br, bg, bb = base
    best_err, best_t, best_sel = None, 0, None
    clamp = _CLAMP
    for t in range(8):
        cand = [(clamp[br + m + 256], clamp[bg + m + 256], clamp[bb + m + 256]) for m in SEL_MODS[t]]
        err, sels = 0, []
        for p in sub:
            if not p[4]:
                sels.append(0)
                continue
            pr, pg, pb = p[0], p[1], p[2]
            be, bs = 1 << 60, 0
            for s in range(4):
                c = cand[s]
                dr, dg, db = c[0] - pr, c[1] - pg, c[2] - pb
                e = dr * dr + dg * dg + db * db
                if e < be:
                    be, bs = e, s
            err += be
            sels.append(bs)
            if best_err is not None and err >= best_err:
                break
        else:
            if best_err is None or err < best_err:
                best_err, best_t, best_sel = err, t, sels
    return (best_err, best_t, best_sel)


def _fit(sub0, sub1, diff, refine):
    if diff:
        quant = lambda v: min(31, max(0, int(v * 31 / 255 + 0.5)))
        expand, hi = _x5, 31
    else:
        quant = lambda v: min(15, max(0, int(v / 17 + 0.5)))
        expand, hi = _x4, 15
    q = [[quant(v) for v in _avg(sub0)], [quant(v) for v in _avg(sub1)]]
    if diff:   # second base must be within -4..+3 of the first, per channel
        q[1] = [min(q[0][c] + 3, max(q[0][c] - 4, q[1][c])) for c in range(3)]
    subs = (sub0, sub1)
    caches = ({}, {})

    def ev(which, qs):
        key = tuple(qs)
        hit = caches[which].get(key)
        if hit is None:
            hit = caches[which][key] = _sub_eval(subs[which], tuple(expand(v) for v in qs))
        return hit

    err = [ev(0, q[0])[0], ev(1, q[1])[0]]
    if refine:
        for _ in range(4):
            improved = False
            for which in (0, 1):
                for c in range(3):
                    for d in (-1, 1):
                        nv = q[which][c] + d
                        if nv < 0 or nv > hi:
                            continue
                        if diff:
                            delta = (q[1][c] - nv) if which == 0 else (nv - q[0][c])
                            if delta < -4 or delta > 3:
                                continue
                        cand = list(q[which])
                        cand[c] = nv
                        ne = ev(which, cand)[0]
                        if ne < err[which]:
                            q[which], err[which], improved = cand, ne, True
            if not improved:
                break
    r0, r1 = ev(0, q[0]), ev(1, q[1])
    return err[0] + err[1], q[0], q[1], r0, r1


def _pack(flip, diff, q0, q1, r0, r1, sub0, sub1):
    if diff:
        d = [(q1[c] - q0[c]) & 7 for c in range(3)]
        head = bytes(((q0[c] << 3) | d[c]) for c in range(3))
    else:
        head = bytes(((q0[c] << 4) | q1[c]) for c in range(3))
    flags = (r0[1] << 5) | (r1[1] << 2) | (diff << 1) | flip
    msb = lsb = 0
    for sub, res in ((sub0, r0), (sub1, r1)):
        for p, s in zip(sub, res[2]):
            i = p[3]
            lsb |= (s & 1) << i
            msb |= (s >> 1) << i
    return head + bytes((flags,)) + struct.pack(">HH", msb, lsb)


def encode_block(px, quality=1):
    """Encode one 4x4 block.

    px: 16 tuples (r, g, b, w), row-major (y*4+x); w=0 marks a pixel to ignore
    (fully transparent), anything else counts. Returns (squared_error, 8 bytes in
    the standard big-endian ETC1 layout).
    """
    best = None
    for flip in (0, 1):
        sub0, sub1 = _split(px, flip)
        for diff in (0, 1):
            err, q0, q1, r0, r1 = _fit(sub0, sub1, diff, quality >= 1)
            if best is None or err < best[0]:
                best = (err, _pack(flip, diff, q0, q1, r0, r1, sub0, sub1))
        if best[0] == 0:
            break
    return best


# ---------------------------------------------------------------- whole textures
def _a4(a): return (a * 15 + 127) // 255


def _flip_rows(rgba, w, h):
    rows = [rgba[y * w * 4:(y + 1) * w * 4] for y in range(h)]
    return b"".join(reversed(rows))


def encode_pica(rgba, w, h, alpha=False, quality=1):
    """RGBA8 (w*h*4 bytes, row-major, top row first) -> 3DS ETC1 / ETC1A4 data.

    w and h must be multiples of 8 (the 3DS tile size; see wiitex.fit_for_3ds).
    Output is w*h/2 bytes for ETC1 and w*h bytes for ETC1A4.
    """
    if w % 8 or h % 8 or w <= 0 or h <= 0:
        raise ValueError("size %dx%d must be a positive multiple of 8" % (w, h))
    if len(rgba) != w * h * 4:
        raise ValueError("rgba length does not match %dx%d" % (w, h))
    src = _flip_rows(rgba, w, h) if PICA_FLIP_Y else rgba
    out = bytearray()
    for ty in range(h // 8):
        for tx in range(w // 8):
            for bx_off, by_off in _TILE_BLOCK_ORDER:
                x0, y0 = (tx * 2 + bx_off) * 4, (ty * 2 + by_off) * 4
                px, a4 = [], [0] * 16
                for y in range(4):
                    for x in range(4):
                        o = ((y0 + y) * w + x0 + x) * 4
                        r, g, b, a = src[o], src[o + 1], src[o + 2], src[o + 3]
                        if alpha:
                            a4[x * 4 + y] = _a4(a)
                            px.append((r, g, b, 1 if a4[x * 4 + y] else 0))
                        else:
                            px.append((r, g, b, 1))
                _err, blk = encode_block(px, quality)
                if alpha:
                    out += alpha_word(a4)
                out += to_pica_block(blk)
    return bytes(out)


def decode_pica(data, w, h, alpha=False):
    """Inverse of encode_pica: 3DS ETC1 / ETC1A4 data -> RGBA8 (top row first)."""
    if w % 8 or h % 8 or w <= 0 or h <= 0:
        raise ValueError("size %dx%d must be a positive multiple of 8" % (w, h))
    bsize = 16 if alpha else 8
    if len(data) < (w // 4) * (h // 4) * bsize:
        raise ValueError("ETC1 data truncated: need %d bytes, got %d" % ((w // 4) * (h // 4) * bsize, len(data)))
    img = bytearray(w * h * 4)
    off = 0
    for ty in range(h // 8):
        for tx in range(w // 8):
            for bx_off, by_off in _TILE_BLOCK_ORDER:
                a4 = [15] * 16
                if alpha:
                    a4 = parse_alpha_word(data[off:off + 8])
                    off += 8
                pixels = decode_block(from_pica_block(data[off:off + 8]))
                off += 8
                x0, y0 = (tx * 2 + bx_off) * 4, (ty * 2 + by_off) * 4
                for y in range(4):
                    for x in range(4):
                        o = ((y0 + y) * w + x0 + x) * 4
                        r, g, b = pixels[y * 4 + x]
                        img[o:o + 4] = bytes((r, g, b, a4[x * 4 + y] * 17))
    return _flip_rows(bytes(img), w, h) if PICA_FLIP_Y else bytes(img)


def has_alpha(rgba):
    """True if any pixel would not survive as fully opaque after 4-bit alpha."""
    return any(_a4(a) != 15 for a in rgba[3::4])


def encode_for_3ds(rgba, w, h, alpha="auto", quality=1, max_size=1024):
    """Full stage-2 step: resize to 3DS limits, pick ETC1 or ETC1A4, encode.

    Returns (data, format_name, width, height). alpha: "auto", "yes" or "no".
    Note: GX I4/I8/IA4 decode with alpha = intensity (that is what GX does), so
    "auto" will pick ETC1A4 for them; pass alpha="no" if the game uses them as
    color-only textures.
    """
    rgba, nw, nh = fit_for_3ds(rgba, w, h, max_size)
    use_alpha = has_alpha(rgba) if alpha == "auto" else (alpha == "yes")
    data = encode_pica(rgba, nw, nh, alpha=use_alpha, quality=quality)
    return data, ("ETC1A4" if use_alpha else "ETC1"), nw, nh


def psnr(ref, test, w, h):
    """PSNR (dB) over RGB of pixels that are not fully transparent in ref."""
    se = n = 0
    for i in range(0, w * h * 4, 4):
        if ref[i + 3] == 0:
            continue
        for c in range(3):
            d = ref[i + c] - test[i + c]
            se += d * d
        n += 3
    if n == 0 or se == 0:
        return float("inf")
    import math
    return 10 * math.log10(255.0 * 255.0 * n / se)


# ---------------------------------------------------------------- test pattern
def make_test_pattern():
    """32x32 RGBA with an orientation you can read at a glance on a 3DS/emulator.

    Top-left quadrant red, top-right green, bottom-left blue, bottom-right white,
    plus a black 4x4 marker in the very top-left corner. The colors are flat, so
    they survive ETC1 to within a couple of levels per channel (ETC1 has no zero
    modifier, so only pure black and white are stored exactly). A correct
    pipeline renders this upright with each color in its own quadrant.
    """
    w = h = 32
    quad = {(0, 0): (255, 0, 0), (1, 0): (0, 255, 0), (0, 1): (0, 0, 255), (1, 1): (255, 255, 255)}
    out = bytearray()
    for y in range(h):
        for x in range(w):
            r, g, b = (0, 0, 0) if (x < 4 and y < 4) else quad[(x // 16, y // 16)]
            out += bytes((r, g, b, 255))
    return w, h, bytes(out)


# ---------------------------------------------------------------- CLI
def _opts(args):
    o = {"--alpha": "auto", "--quality": "1"}
    while args:
        if args[0] not in o or len(args) < 2:
            raise ValueError("bad option %r" % args[0])
        o[args[0]] = args[1]
        args = args[2:]
    if o["--alpha"] not in ("auto", "yes", "no") or o["--quality"] not in ("0", "1"):
        raise ValueError("--alpha must be auto|yes|no and --quality 0|1")
    return o["--alpha"], int(o["--quality"])


def main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 2
    cmd = argv[1]
    try:
        if cmd in ("encode", "preview") and len(argv) >= 4:
            alpha, quality = _opts(argv[4:])
            w, h, rgba = read_png(argv[2])
            data, fmt, nw, nh = encode_for_3ds(rgba, w, h, alpha, quality)
            if cmd == "encode":
                with open(argv[3], "wb") as f:
                    f.write(data)
                print("wrote %s: %s %dx%d, %d bytes" % (argv[3], fmt, nw, nh, len(data)))
            else:
                back = decode_pica(data, nw, nh, fmt == "ETC1A4")
                ref, _, _ = fit_for_3ds(rgba, w, h)
                write_png(argv[3], nw, nh, back)
                print("wrote %s: %s %dx%d, PSNR %.2f dB" % (argv[3], fmt, nw, nh, psnr(ref, back, nw, nh)))
            return 0
        if cmd == "testpattern":
            os.makedirs(argv[2], exist_ok=True)
            w, h, rgba = make_test_pattern()
            write_png(os.path.join(argv[2], "pattern.png"), w, h, rgba)
            with open(os.path.join(argv[2], "pattern_etc1.bin"), "wb") as f:
                f.write(encode_pica(rgba, w, h))
            print("wrote pattern.png and pattern_etc1.bin (ETC1 %dx%d) to %s" % (w, h, argv[2]))
            return 0
    except (ValueError, OSError) as e:
        print("error: %s" % e, file=sys.stderr)
        return 1
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
