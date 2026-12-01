#!/usr/bin/env python3
"""Tests for etc1 and the PNG reader. Run:  python3 tools/assetconv/test_etc1.py

Three kinds of check, and what each does and does not prove:
  * Hand-built blocks whose expected pixels were worked out by hand from the
    Khronos ETC1 rules. These pin the bit layout, but they share my reading of
    the spec: they are not an independent reference implementation.
  * Consistency checks: the error the encoder reports must equal the error
    measured by decoding what it wrote, over many random blocks.
  * Tests labeled ASSUMED LAYOUT codify the 3DS byte order / tiling / flip
    choices described in etc1.py. They guard against accidental change; they
    cannot tell you the assumption matches real hardware.
"""
import os
import random
import struct
import sys
import unittest
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import etc1 as E  # noqa: E402
import pngout as P  # noqa: E402


def sq_err(px, decoded):
    """Squared RGB error between encoder input (r,g,b,w) and decoded (r,g,b), active pixels only."""
    return sum((p[0] - d[0]) ** 2 + (p[1] - d[1]) ** 2 + (p[2] - d[2]) ** 2
               for p, d in zip(px, decoded) if p[3])


def rand_block(rng, kind):
    if kind == 0:     # noise
        return [(rng.randrange(256), rng.randrange(256), rng.randrange(256), 1) for _ in range(16)]
    if kind == 1:     # smooth gradient with a little noise
        r0, g0, b0 = rng.randrange(256), rng.randrange(256), rng.randrange(256)
        dr, dg, db = rng.randrange(-20, 21), rng.randrange(-20, 21), rng.randrange(-20, 21)
        clamp = lambda v: max(0, min(255, v))
        return [(clamp(r0 + dr * (i % 4) + rng.randrange(-3, 4)), clamp(g0 + dg * (i // 4) + rng.randrange(-3, 4)),
                 clamp(b0 + db * (i % 4) + rng.randrange(-3, 4)), 1) for i in range(16)]
    base = (rng.randrange(256), rng.randrange(256), rng.randrange(256))   # two flat halves
    other = (rng.randrange(256), rng.randrange(256), rng.randrange(256))
    return [((base if (i % 4) < 2 else other) + (1,)) for i in range(16)]


class HandBuiltBlocks(unittest.TestCase):
    def test_individual_mode(self):
        # base1 = (15,0,0)->(255,0,0), base2 = (0,0,15)->(0,0,255), table 0 (+-2, +-8), flip 0
        blk = bytes((0xF0, 0x00, 0x0F, 0x00, 0, 0, 0, 0))             # all selectors 0 -> +2
        px = E.decode_block(blk)
        for y in range(4):
            for x in range(4):
                want = (255, 2, 2) if x < 2 else (2, 2, 255)
                self.assertEqual(px[y * 4 + x], want, (x, y))
        blk = bytes((0xF0, 0x00, 0x0F, 0x00, 0xFF, 0xFF, 0xFF, 0xFF))  # selector 3 -> -8
        px = E.decode_block(blk)
        self.assertEqual(px[0], (247, 0, 0))
        self.assertEqual(px[3], (0, 0, 247))

    def test_differential_mode_and_tables(self):
        # base1 = (31,0,16)->(255,0,132), deltas (-4,+3,0) -> base2 = (27,3,16)->(222,24,132)
        # table1 = 5 for half 1, table2 = 9 for half 2, diff=1, flip=0, selectors 0 (+small)
        b0, b1, b2 = (31 << 3) | (-4 & 7), (0 << 3) | 3, (16 << 3) | 0
        flags = (1 << 5) | (2 << 2) | 2
        px = E.decode_block(bytes((b0, b1, b2, flags, 0, 0, 0, 0)))
        self.assertEqual(px[0], (255, 5, 137))      # half 1: +5, red clamps at 255
        self.assertEqual(px[3], (231, 33, 141))     # half 2: +9

    def test_flip_bit_splits_top_bottom(self):
        b0, b1, b2 = (31 << 3) | (-4 & 7), 3, 16 << 3
        flags = (1 << 5) | (2 << 2) | 2 | 1         # flip = 1
        px = E.decode_block(bytes((b0, b1, b2, flags, 0, 0, 0, 0)))
        self.assertEqual(px[0 * 4 + 3], (255, 5, 137))   # top row uses half 1 even at x = 3
        self.assertEqual(px[1 * 4 + 3], (255, 5, 137))
        self.assertEqual(px[2 * 4 + 0], (231, 33, 141))  # bottom rows use half 2 even at x = 0
        self.assertEqual(px[3 * 4 + 0], (231, 33, 141))

    def test_selector_bit_position_is_column_major(self):
        # all-136 gray, table 0; only pixel (x=1, y=2) has selector 2 (-small). Bit index = x*4 + y = 6.
        blk = bytes((0x88, 0x88, 0x88, 0x00, 0x00, 0x40, 0x00, 0x00))
        px = E.decode_block(blk)
        for i, p in enumerate(px):
            self.assertEqual(p, (134,) * 3 if i == 2 * 4 + 1 else (138,) * 3, i)

    def test_wrong_size(self):
        with self.assertRaises(ValueError):
            E.decode_block(b"\x00" * 7)


class Encoder(unittest.TestCase):
    def test_black_and_white_are_exact(self):
        for c in ((0, 0, 0), (255, 255, 255)):
            for q in (0, 1):
                err, blk = E.encode_block([c + (1,)] * 16, q)
                self.assertEqual(err, 0)
                self.assertEqual(E.decode_block(blk), [c] * 16)

    def test_flat_colors_are_close(self):
        for c in ((255, 0, 0), (0, 255, 0), (0, 0, 255), (132, 132, 132), (200, 40, 40)):
            _err, blk = E.encode_block([c + (1,)] * 16, 1)
            for p in E.decode_block(blk):
                self.assertTrue(all(abs(p[k] - c[k]) <= 4 for k in range(3)), (c, p))

    def test_reported_error_matches_decoded_error(self):
        rng = random.Random(1234)
        for n in range(150):
            px = rand_block(rng, n % 3)
            for q in (0, 1):
                err, blk = E.encode_block(px, q)
                self.assertEqual(err, sq_err(px, E.decode_block(blk)), (n, q))

    def test_refinement_never_hurts(self):
        rng = random.Random(99)
        for n in range(120):
            px = rand_block(rng, n % 3)
            self.assertLessEqual(E.encode_block(px, 1)[0], E.encode_block(px, 0)[0], n)

    def test_differential_deltas_stay_in_range(self):
        rng = random.Random(7)
        seen_diff = 0
        for n in range(150):
            _err, blk = E.encode_block(rand_block(rng, n % 3), 1)
            if (blk[3] >> 1) & 1:
                seen_diff += 1
                for c in range(3):
                    base = blk[c] >> 3
                    d = E._sign3(blk[c] & 7)
                    self.assertTrue(0 <= base + d <= 31, (n, c, base, d))
        self.assertGreater(seen_diff, 10, "test never exercised differential mode")

    def test_ignored_pixels_do_not_pull_the_color(self):
        px = [((0, 0, 0, 0) if i % 4 < 2 else (200, 40, 40, 1)) for i in range(16)]
        _err, blk = E.encode_block(px, 1)
        dec = E.decode_block(blk)
        for i in range(16):
            if px[i][3]:
                self.assertTrue(all(abs(dec[i][k] - px[i][k]) <= 8 for k in range(3)), (i, dec[i]))


class PicaLayout(unittest.TestCase):
    def test_block_byte_order_ASSUMED_LAYOUT(self):
        self.assertEqual(E.to_pica_block(b"01234567"), b"76543210")
        self.assertEqual(E.from_pica_block(E.to_pica_block(b"abcdefgh")), b"abcdefgh")

    def test_alpha_word_ASSUMED_LAYOUT(self):
        a = [0] * 16
        a[6] = 9                                   # pixel x=1, y=2 -> nibble 6 -> byte 3, low nibble
        w = E.alpha_word(a)
        self.assertEqual(len(w), 8)
        self.assertEqual(w[3], 0x09)
        self.assertEqual(E.parse_alpha_word(w), a)

    def test_row_order_and_tile_order_ASSUMED_LAYOUT(self):
        # 16x16: top half white, bottom half black. Rows are stored top first (no flip;
        # the flip was disproved on Azahar with an RGBA8 texture, not yet with ETC1), so
        # the first two tiles (blocks 0..7) come from the top of the picture (white).
        img = bytes((255, 255, 255, 255)) * (16 * 8) + bytes((0, 0, 0, 255)) * (16 * 8)
        data = E.encode_pica(img, 16, 16)
        self.assertEqual(len(data), 16 * 16 // 2)
        for blk in range(16):
            px = E.decode_block(E.from_pica_block(data[blk * 8:blk * 8 + 8]))
            want = 255 if blk < 8 else 0
            self.assertTrue(all(abs(p[0] - want) <= 2 for p in px), blk)

    def test_block_order_inside_tile_ASSUMED_LAYOUT(self):
        # One 8x8 tile. Original quadrants: TL red, TR green, BL blue, BR white.
        cols = {(0, 0): (255, 0, 0), (1, 0): (0, 255, 0), (0, 1): (0, 0, 255), (1, 1): (255, 255, 255)}
        img = b"".join(bytes(cols[(x // 4, y // 4)] + (255,)) for y in range(8) for x in range(8))
        data = E.encode_pica(img, 8, 8)
        # No vertical flip: in-tile Z-order (0,0),(1,0),(0,1),(1,1) reads TL, TR, BL, BR.
        want = [cols[(0, 0)], cols[(1, 0)], cols[(0, 1)], cols[(1, 1)]]
        for blk in range(4):
            px = E.decode_block(E.from_pica_block(data[blk * 8:blk * 8 + 8]))
            for p in px:
                self.assertTrue(all(abs(p[k] - want[blk][k]) <= 4 for k in range(3)), (blk, p))

    def test_roundtrip_geometry(self):
        rng = random.Random(5)
        w, h = 24, 16
        img = bytearray()
        for y in range(h):
            for x in range(w):
                img += bytes((x * 10, y * 15, (x + y) * 6, 255))
        data = E.encode_pica(bytes(img), w, h)
        back = E.decode_pica(data, w, h)
        self.assertEqual(len(back), w * h * 4)
        self.assertGreater(E.psnr(bytes(img), back, w, h), 30.0)
        del rng

    def test_etc1a4_alpha_roundtrip_exact(self):
        w = h = 16
        img = bytearray()
        for y in range(h):
            for x in range(w):
                img += bytes((90, 140, 200, ((x + y * 3) % 16) * 17))
        data = E.encode_pica(bytes(img), w, h, alpha=True)
        self.assertEqual(len(data), w * h)
        back = E.decode_pica(data, w, h, alpha=True)
        self.assertEqual(back[3::4], bytes(img)[3::4])

    def test_etc1a4_transparent_texels_stay_out_of_the_color(self):
        w = h = 8
        img = bytearray()
        for y in range(h):
            for x in range(w):
                img += bytes((0, 0, 0, 0)) if x < 4 else bytes((200, 40, 40, 255))
        back = E.decode_pica(E.encode_pica(bytes(img), w, h, alpha=True), w, h, alpha=True)
        for y in range(h):
            for x in range(4, w):
                o = (y * w + x) * 4
                self.assertEqual(back[o + 3], 255)
                self.assertTrue(all(abs(back[o + k] - img[o + k]) <= 8 for k in range(3)))
            self.assertEqual(back[(y * w) * 4 + 3], 0)

    def test_size_errors(self):
        with self.assertRaises(ValueError):
            E.encode_pica(bytes(12 * 8 * 4), 12, 8)
        with self.assertRaises(ValueError):
            E.encode_pica(bytes(10), 8, 8)
        with self.assertRaises(ValueError):
            E.decode_pica(b"\x00" * 8, 8, 8)


class Pipeline(unittest.TestCase):
    def test_encode_for_3ds_resizes_and_picks_format(self):
        w, h = 100, 60
        opaque = bytes((10, 20, 30, 255)) * (w * h)
        data, fmt, nw, nh = E.encode_for_3ds(opaque, w, h, quality=0)
        self.assertEqual((fmt, nw, nh), ("ETC1", 128, 64))
        self.assertEqual(len(data), 128 * 64 // 2)
        see_through = bytes((10, 20, 30, 100)) * (w * h)
        data, fmt, nw, nh = E.encode_for_3ds(see_through, w, h, quality=0)
        self.assertEqual((fmt, len(data)), ("ETC1A4", 128 * 64))
        data, fmt, _, _ = E.encode_for_3ds(see_through, w, h, alpha="no", quality=0)
        self.assertEqual(fmt, "ETC1")

    def test_has_alpha(self):
        self.assertFalse(E.has_alpha(bytes((1, 2, 3, 255)) * 4))
        self.assertFalse(E.has_alpha(bytes((1, 2, 3, 250)) * 4))     # rounds to opaque at 4 bits
        self.assertTrue(E.has_alpha(bytes((1, 2, 3, 200)) * 4))

    def test_test_pattern_survives(self):
        w, h, img = E.make_test_pattern()
        back = E.decode_pica(E.encode_pica(img, w, h), w, h)
        self.assertGreater(E.psnr(img, back, w, h), 35.0)

    def test_psnr_identical_is_infinite(self):
        img = bytes((5, 6, 7, 255)) * 16
        self.assertEqual(E.psnr(img, img, 4, 4), float("inf"))


def png_with_filter(w, h, rgba_rows, ftype, bpp):
    """Independent forward PNG filter, straight from the PNG spec, for decoder tests."""
    raw = bytearray()
    prev = bytes(w * bpp)
    for row in rgba_rows:
        out = bytearray()
        for i in range(len(row)):
            a = row[i - bpp] if i >= bpp else 0
            b = prev[i]
            c = prev[i - bpp] if i >= bpp else 0
            if ftype == 0: pred = 0
            elif ftype == 1: pred = a
            elif ftype == 2: pred = b
            elif ftype == 3: pred = (a + b) // 2
            else:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pred = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
            out.append((row[i] - pred) & 255)
        raw.append(ftype)
        raw += out
        prev = row

    def chunk(tag, payload):
        body = tag + payload
        return struct.pack(">I", len(payload)) + body + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)
    ctype = 6 if bpp == 4 else 2
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, ctype, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(bytes(raw))) + chunk(b"IEND", b""))


class PngReader(unittest.TestCase):
    def test_roundtrip_with_own_writer(self):
        rng = random.Random(3)
        rgba = bytes(rng.randrange(256) for _ in range(9 * 6 * 4))
        self.assertEqual(P.decode_png(P.encode_png(9, 6, rgba)), (9, 6, rgba))

    def test_all_filter_types_rgba_and_rgb(self):
        rng = random.Random(11)
        w, h = 7, 5
        for bpp in (4, 3):
            rows = [bytes(rng.randrange(256) for _ in range(w * bpp)) for _ in range(h)]
            for ft in range(5):
                gw, gh, got = P.decode_png(png_with_filter(w, h, rows, ft, bpp))
                self.assertEqual((gw, gh), (w, h))
                if bpp == 4:
                    want = b"".join(rows)
                else:
                    want = b"".join(r[i:i + 3] + b"\xff" for r in rows for i in range(0, len(r), 3))
                self.assertEqual(got, want, (bpp, ft))

    def test_rejects_unsupported(self):
        with self.assertRaises(ValueError):
            P.decode_png(b"not a png at all")
        pal = P.encode_png(2, 2, bytes(16))
        pal = pal.replace(struct.pack(">IIBBBBB", 2, 2, 8, 6, 0, 0, 0), struct.pack(">IIBBBBB", 2, 2, 8, 3, 0, 0, 0))
        with self.assertRaises(ValueError):
            P.decode_png(pal)


if __name__ == "__main__":
    unittest.main(verbosity=1)
