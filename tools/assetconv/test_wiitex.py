#!/usr/bin/env python3
"""Tests for wiitex. Run:  python3 tools/assetconv/test_wiitex.py

Strategy: tiny reference *encoders* (test-only) produce GX-layout bytes from
known pixels, and the decoder must give the pixels back. Test images use only
values the format can represent exactly, so round trips must be bit-exact.
"""
import os
import struct
import sys
import unittest
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import wiitex as W  # noqa: E402
from pngout import encode_png  # noqa: E402

# ---- values each format can represent exactly ----
EXACT4 = [0, 17, 119, 255]            # multiples of 17
EXACT5 = [0, 132, 255]                # 5-bit exact
EXACT6 = [0, 130, 255]                # 6-bit exact
EXACT3 = [0, 146, 255]                # 3-bit alpha exact (0, 4, 7)


class Lcg:
    def __init__(self, seed=1): self.s = seed
    def pick(self, seq):
        self.s = (self.s * 1103515245 + 12345) & 0x7FFFFFFF
        return seq[(self.s >> 8) % len(seq)]


def make_image(w, h, gen):
    return [gen() for _ in range(w * h)]


def ceil(v, m): return (v + m - 1) // m * m


def tiled(img, w, h, bw, bh, tile_fn):
    """Reference tiler: pads with zeros past the edges, like real encoders do."""
    out = bytearray()
    zero = tuple(0 for _ in img[0]) if isinstance(img[0], tuple) else 0
    for ty in range(0, ceil(h, bh), bh):
        for tx in range(0, ceil(w, bw), bw):
            def px(i, tx=tx, ty=ty):
                x, y = tx + i % bw, ty + i // bw
                return img[y * w + x] if x < w and y < h else zero
            out += tile_fn(px)
    return bytes(out)


def flat(img): return b"".join(bytes(p) for p in img)


def q565(p):
    return ((p[0] >> 3) << 11) | ((p[1] >> 2) << 5) | (p[2] >> 3)


class RoundTrip(unittest.TestCase):
    SIZES = [(16, 16), (13, 9), (8, 8), (1, 1), (5, 17)]

    def check(self, fmt, gen, tile_fn, expect_fn=lambda p: p, palette=None):
        name, bw, bh, _ = W.FORMAT_INFO[fmt]
        for (w, h) in self.SIZES:
            img = make_image(w, h, gen)
            data = tiled(img, w, h, bw, bh, tile_fn)
            self.assertEqual(len(data), W.texture_data_size(fmt, w, h), "%s size calc" % name)
            got = W.decode_texture(data, fmt, w, h, palette)
            want = flat([expect_fn(p) for p in img])
            self.assertEqual(got, want, "%s %dx%d" % (name, w, h))

    def test_i4(self):
        r = Lcg(1)
        def tile(px):
            v = [px(i) for i in range(64)]
            return bytes(((v[2 * i] // 17) << 4) | (v[2 * i + 1] // 17) for i in range(32))
        self.check(W.FMT_I4, lambda: r.pick(EXACT4), tile, lambda v: (v, v, v, v))

    def test_i8(self):
        r = Lcg(2)
        tile = lambda px: bytes(px(i) for i in range(32))
        self.check(W.FMT_I8, lambda: r.pick(range(256)), tile, lambda v: (v, v, v, v))

    def test_ia4(self):
        r = Lcg(3)
        def tile(px):
            out = bytearray()
            for i in range(32):
                a, v = px(i)
                out.append(((a // 17) << 4) | (v // 17))
            return bytes(out)
        self.check(W.FMT_IA4, lambda: (r.pick(EXACT4), r.pick(EXACT4)), tile,
                   lambda p: (p[1], p[1], p[1], p[0]))

    def test_ia8(self):
        r = Lcg(4)
        def tile(px):
            out = bytearray()
            for i in range(16):
                a, v = px(i)
                out += bytes((a, v))
            return bytes(out)
        self.check(W.FMT_IA8, lambda: (r.pick(range(256)), r.pick(range(256))), tile,
                   lambda p: (p[1], p[1], p[1], p[0]))

    def test_rgb565(self):
        r = Lcg(5)
        def tile(px):
            return b"".join(struct.pack(">H", q565(px(i))) for i in range(16))
        self.check(W.FMT_RGB565, lambda: (r.pick(EXACT5), r.pick(EXACT6), r.pick(EXACT5), 255),
                   tile)

    def test_rgb5a3(self):
        r = Lcg(6)
        def enc(p):
            if p[3] == 255:
                return 0x8000 | ((p[0] >> 3) << 10) | ((p[1] >> 3) << 5) | (p[2] >> 3)
            return ((p[3] >> 5) << 12) | ((p[0] >> 4) << 8) | ((p[1] >> 4) << 4) | (p[2] >> 4)
        def gen():
            if r.pick([0, 1]):   # opaque: 5-bit colors
                return (r.pick(EXACT5), r.pick(EXACT5), r.pick(EXACT5), 255)
            # translucent: 4-bit colors, 3-bit alpha that is not 255
            return (r.pick(EXACT4), r.pick(EXACT4), r.pick(EXACT4), r.pick([0, 146]))
        tile = lambda px: b"".join(struct.pack(">H", enc(px(i))) for i in range(16))
        self.check(W.FMT_RGB5A3, gen, tile)

    def test_rgba8(self):
        r = Lcg(7)
        def tile(px):
            p = [px(i) for i in range(16)]
            ar = b"".join(bytes((c[3], c[0])) for c in p)
            gb = b"".join(bytes((c[1], c[2])) for c in p)
            return ar + gb
        self.check(W.FMT_RGBA8, lambda: tuple(r.pick(range(256)) for _ in range(4)), tile)

    def test_c4_rgb5a3_palette(self):
        r = Lcg(8)
        pal_rgba = [(r.pick(EXACT5), r.pick(EXACT5), r.pick(EXACT5), 255) for _ in range(16)]
        pal_bytes = b"".join(struct.pack(">H", 0x8000 | ((c[0] >> 3) << 10) | ((c[1] >> 3) << 5) | (c[2] >> 3))
                             for c in pal_rgba)
        palette = W.decode_palette(pal_bytes, W.TLUT_RGB5A3, 16)
        self.assertEqual(palette, pal_rgba)
        def tile(px):
            v = [px(i) for i in range(64)]
            return bytes((v[2 * i] << 4) | v[2 * i + 1] for i in range(32))
        self.check(W.FMT_C4, lambda: r.pick(range(16)), tile, lambda i: pal_rgba[i], palette)

    def test_c8_ia8_palette(self):
        r = Lcg(9)
        pal_ia = [(r.pick(range(256)), r.pick(range(256))) for _ in range(256)]
        pal_bytes = b"".join(bytes(p) for p in pal_ia)
        palette = W.decode_palette(pal_bytes, W.TLUT_IA8, 256)
        tile = lambda px: bytes(px(i) for i in range(32))
        self.check(W.FMT_C8, lambda: r.pick(range(256)), tile,
                   lambda i: (pal_ia[i][1],) * 3 + (pal_ia[i][0],), palette)

    def test_c14x2_rgb565_palette(self):
        r = Lcg(10)
        pal_rgba = [(r.pick(EXACT5), r.pick(EXACT6), r.pick(EXACT5), 255) for _ in range(300)]
        pal_bytes = b"".join(struct.pack(">H", q565(c)) for c in pal_rgba)
        palette = W.decode_palette(pal_bytes, W.TLUT_RGB565, 300)
        tile = lambda px: b"".join(struct.pack(">H", px(i)) for i in range(16))
        self.check(W.FMT_C14X2, lambda: r.pick(range(300)), tile, lambda i: pal_rgba[i], palette)

    def test_palette_index_out_of_range_is_clear(self):
        palette = [(1, 2, 3, 255)]
        data = bytes([0x01] * 32)                    # indices 0 and 1, but only 1 entry
        out = W.decode_texture(data, W.FMT_C4, 2, 1, palette)
        self.assertEqual(out, bytes((1, 2, 3, 255, 0, 0, 0, 0)))


class Cmpr(unittest.TestCase):
    def block(self, c0, c1, rows):
        return struct.pack(">HH4B", c0, c1, *rows)

    def test_known_tile(self):
        sb0 = self.block(0xF800, 0x001F, [0b00011011, 0, 0, 0])         # 4-color mode
        sb1 = self.block(0x0000, 0xFFFF, [0b11100100, 0, 0, 0xFF])      # 3-color + transparent
        sb2 = self.block(0x07E0, 0x0000, [0, 0, 0, 0])                  # solid green
        sb3 = self.block(0xFFFF, 0x0000, [0, 0, 0, 0])                  # solid white
        out = W.decode_texture(sb0 + sb1 + sb2 + sb3, W.FMT_CMPR, 8, 8)
        px = lambda x, y: tuple(out[(y * 8 + x) * 4:(y * 8 + x) * 4 + 4])
        # sub-block 0, row 0: indices 0,1,2,3
        self.assertEqual(px(0, 0), (255, 0, 0, 255))
        self.assertEqual(px(1, 0), (0, 0, 255, 255))
        self.assertEqual(px(2, 0), (170, 0, 85, 255))
        self.assertEqual(px(3, 0), (85, 0, 170, 255))
        # sub-block 1 (right of it), row 0: indices 3,2,1,0 in 3-color mode
        self.assertEqual(px(4, 0), (0, 0, 0, 0))
        self.assertEqual(px(5, 0), (127, 127, 127, 255))
        self.assertEqual(px(6, 0), (255, 255, 255, 255))
        self.assertEqual(px(7, 0), (0, 0, 0, 255))
        # sub-block 1, row 3: all index 3 -> transparent
        self.assertEqual(px(4, 3), (0, 0, 0, 0))
        # sub-block order is row-major 2x2: block 2 is bottom-left, 3 bottom-right
        self.assertEqual(px(0, 4), (0, 255, 0, 255))
        self.assertEqual(px(7, 7), (255, 255, 255, 255))

    def test_cropping(self):
        tile = self.block(0xF800, 0x0000, [0] * 4) * 4
        out = W.decode_texture(tile, W.FMT_CMPR, 5, 3)
        self.assertEqual(len(out), 5 * 3 * 4)
        self.assertEqual(out[:4], bytes((255, 0, 0, 255)))


class Errors(unittest.TestCase):
    def test_truncated(self):
        with self.assertRaises(ValueError):
            W.decode_texture(b"\x00" * 10, W.FMT_RGB565, 8, 8)

    def test_unknown_format(self):
        with self.assertRaises(ValueError):
            W.decode_texture(b"", 99, 4, 4)

    def test_missing_palette(self):
        with self.assertRaises(ValueError):
            W.decode_texture(b"\x00" * 32, W.FMT_C4, 8, 8)

    def test_bad_size(self):
        with self.assertRaises(ValueError):
            W.decode_texture(b"", W.FMT_I8, 0, 4)

    def test_bad_tpl(self):
        with self.assertRaises(ValueError):
            W.parse_tpl(b"\x00" * 64)
        with self.assertRaises(ValueError):
            W.parse_tpl(b"abc")


class Tpl(unittest.TestCase):
    def build(self):
        # image 0: RGB565 4x4, image 1: C8 8x4 with a 4-entry IA8 palette
        d0 = b"".join(struct.pack(">H", (0x1F << 11) if i % 2 == 0 else 0x001F) for i in range(16))
        d1 = bytes(range(4)) * 8
        pal = b"".join(bytes(p) for p in [(255, 0), (200, 100), (100, 200), (0, 255)])  # (A, I) pairs
        table_off = 12
        hdr0 = table_off + 16
        hdr1 = hdr0 + 36
        palhdr = hdr1 + 36
        data0 = palhdr + 12
        data1 = data0 + len(d0)
        paldata = data1 + len(d1)
        blob = struct.pack(">III", W.TPL_MAGIC, 2, table_off)
        blob += struct.pack(">IIII", hdr0, 0, hdr1, palhdr)
        blob += struct.pack(">HHIIIIIIfBBBB", 4, 4, W.FMT_RGB565, data0, 0, 0, 1, 1, 0.0, 0, 0, 0, 0)
        blob += struct.pack(">HHIIIIIIfBBBB", 4, 8, W.FMT_C8, data1, 0, 0, 1, 1, 0.0, 0, 0, 0, 0)
        blob += struct.pack(">HBBII", 4, 0, 0, W.TLUT_IA8, paldata)
        blob += d0 + d1 + pal
        return blob

    def test_parse_and_decode(self):
        imgs = W.parse_tpl(self.build())
        self.assertEqual(len(imgs), 2)
        a, b = imgs
        self.assertEqual((a.width, a.height, a.fmt), (4, 4, W.FMT_RGB565))
        self.assertEqual(tuple(a.decode()[0:4]), (255, 0, 0, 255))
        self.assertEqual(tuple(a.decode()[4:8]), (0, 0, 255, 255))
        self.assertEqual((b.width, b.height, b.fmt), (8, 4, W.FMT_C8))
        self.assertEqual(len(b.palette), 4)
        out = b.decode()
        self.assertEqual(tuple(out[0:4]), (0, 0, 0, 255))        # index 0 -> A=255, I=0
        self.assertEqual(tuple(out[4:8]), (100, 100, 100, 200))  # index 1 -> A=200, I=100


class Helpers(unittest.TestCase):
    def test_next_pow2(self):
        self.assertEqual([W.next_pow2(v) for v in (1, 8, 9, 100, 512, 513)], [8, 8, 16, 128, 512, 1024])

    def test_fit_for_3ds(self):
        w, h = 100, 60
        rgba = bytes((10, 20, 30, 255)) * (w * h)
        out, nw, nh = W.fit_for_3ds(rgba, w, h)
        self.assertEqual((nw, nh), (128, 64))
        self.assertEqual(len(out), nw * nh * 4)
        self.assertEqual(out[:4], bytes((10, 20, 30, 255)))
        self.assertEqual(out[-4:], bytes((10, 20, 30, 255)))

    def test_max_size_clamp(self):
        rgba = bytes((1, 2, 3, 255)) * (2048 * 8)
        out, nw, nh = W.fit_for_3ds(rgba, 2048, 8, max_size=1024)
        self.assertEqual((nw, nh), (1024, 8))

    def test_alpha_weighted_downscale(self):
        # left texel: transparent black, right texel: opaque white -> result should stay white
        rgba = bytes((0, 0, 0, 0)) + bytes((255, 255, 255, 255))
        out = W.resample_rgba(rgba, 2, 1, 1, 1)
        self.assertEqual(tuple(out), (255, 255, 255, 127))

    def test_png_roundtrip(self):
        rgba = bytes((i * 7) & 255 for i in range(4 * 3 * 4))
        png = encode_png(4, 3, rgba)
        self.assertTrue(png.startswith(b"\x89PNG\r\n\x1a\n"))
        # pull IDAT back out and compare scanlines
        pos, idat = 8, b""
        while pos < len(png):
            n, tag = struct.unpack(">I4s", png[pos:pos + 8])
            if tag == b"IDAT":
                idat += png[pos + 8:pos + 8 + n]
            pos += 12 + n
        raw = zlib.decompress(idat)
        rows = [raw[i * 17 + 1:(i + 1) * 17] for i in range(3)]
        self.assertEqual(b"".join(rows), rgba)


if __name__ == "__main__":
    unittest.main(verbosity=1)
