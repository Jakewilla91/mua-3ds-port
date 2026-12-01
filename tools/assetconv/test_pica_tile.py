import os
import random
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import pica_tile as P    # noqa: E402
import gen_probe as G    # noqa: E402

ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))


def solid(w, h, rgba):
    return bytes(rgba) * (w * h)


def one_pixel_tile(x, y, rgba):
    """8x8 black-transparent image with a single pixel set."""
    img = bytearray(8 * 8 * 4)
    i = (y * 8 + x) * 4
    img[i:i + 4] = bytes(rgba)
    return bytes(img)


class Layout(unittest.TestCase):
    def test_morton_table(self):
        seen = sorted(P.morton8(x, y) for y in range(8) for x in range(8))
        self.assertEqual(seen, list(range(64)))
        self.assertEqual([P.morton8(1, 0), P.morton8(0, 1), P.morton8(2, 0), P.morton8(0, 2)], [1, 2, 4, 8])
        self.assertEqual((P.morton8(4, 0), P.morton8(0, 4), P.morton8(7, 7)), (16, 32, 63))

    def test_sizes(self):
        self.assertEqual(P.texture_bytes("RGBA8", 64, 64), 16384)
        self.assertEqual(P.texture_bytes("RGB8", 8, 8), 192)
        self.assertEqual(P.texture_bytes("L4", 64, 8), 256)
        for bad in [(12, 8), (8, 12), (0, 8), (2048, 8)]:
            with self.assertRaises(ValueError):
                P.texture_bytes("RGBA8", *bad)
        with self.assertRaises(ValueError):
            P.texture_bytes("ETC1", 8, 8)

    def test_pixel_encodings(self):
        # Bytes for one pixel (R,G,B,A) = (200, 100, 50, 150). Hand-computed from the table in
        # pica_tile.py; these pin the table (UNVERIFIED against hardware except RGBA8).
        px = (200, 100, 50, 150)
        img = one_pixel_tile(0, 0, px)          # tile pixel 0 = Morton index 0
        want = {
            "RGBA8": bytes((150, 50, 100, 200)),
            "RGB8": bytes((50, 100, 200)),
            # RGBA4: R=(200*15+127)//255=12, G=6, B=3, A=9 -> 0xC639 -> bytes 39 C6
            "RGBA4": bytes((0x39, 0xC6)),
            # RGB565: R=(200*31+127)//255=24, G=(100*63+127)//255=25, B=6 -> 24<<11|25<<5|6 = 0xC326
            "RGB565": bytes((0x26, 0xC3)),
            # luma = (299*200+587*100+114*50+500)//1000 = 124
            "LA8": bytes((150, 124)),
            "L8": bytes((124,)),
            "A8": bytes((150,)),
            # LA4: L=(124*15+127)//255=1987//255=7 (124/255*15 = 7.29), A=9 -> 0x79
            "LA4": bytes((0x79,)),
        }
        self.assertEqual(P.luma(200, 100, 50), 124)
        for fmt, b in want.items():
            data = P.tile_pixels(img, 8, 8, fmt)
            self.assertEqual(data[:len(b)], b, fmt)
            self.assertEqual(len(data), 8 * 8 * P.FORMATS[fmt] // 8, fmt)

    def test_four_bit_nibble_order(self):
        # Morton index 0 is pixel (0,0), index 1 is (1,0): the lower index goes in the LOW nibble.
        img = bytearray(8 * 8 * 4)
        img[(0 * 8 + 0) * 4 + 3] = 255            # (0,0) alpha 255 -> nibble 15
        img[(0 * 8 + 1) * 4 + 3] = 85             # (1,0) alpha 85  -> nibble 5
        data = P.tile_pixels(bytes(img), 8, 8, "A4")
        self.assertEqual(data[0], 0x5F)
        self.assertEqual(len(data), 32)
        lum = bytearray(8 * 8 * 4)
        for i in (0, 4):                           # (0,0) white, (1,0) black
            lum[i:i + 3] = b"\xff\xff\xff" if i == 0 else b"\x00\x00\x00"
        self.assertEqual(P.tile_pixels(bytes(lum), 8, 8, "L4")[0], 0x0F)

    def test_tiles_are_row_major_top_first(self):
        # 16x16: tile (0,0) red, (1,0) green, (0,1) blue, (1,1) white
        cols = {(0, 0): (255, 0, 0), (1, 0): (0, 255, 0), (0, 1): (0, 0, 255), (1, 1): (255, 255, 255)}
        img = b"".join(bytes(cols[(x // 8, y // 8)] + (255,)) for y in range(16) for x in range(16))
        d = P.tile_pixels(img, 16, 16, "RGBA8")
        for t, key in enumerate([(0, 0), (1, 0), (0, 1), (1, 1)]):
            r, g, b = cols[key]
            self.assertEqual(d[t * 256:t * 256 + 4], bytes((255, b, g, r)), key)


def untile(data, w, h, fmt):
    """Independent inverse for the test: native data -> list of per-pixel tuples of the
    quantized channel values (R,G,B,A for color formats, (L,A) / (L,) / (A,) for the rest)."""
    bpp = P.FORMATS[fmt]
    tiles_x = w // 8
    out = [None] * (w * h)
    for idx in range(w * h):
        tile, m = divmod(idx, 64)
        # de-interleave the Morton index independently of P.morton8
        lx = (m & 1) | ((m >> 1) & 2) | ((m >> 2) & 4)
        ly = ((m >> 1) & 1) | ((m >> 2) & 2) | ((m >> 3) & 4)
        x = (tile % tiles_x) * 8 + lx
        y = (tile // tiles_x) * 8 + ly
        if bpp == 4:
            byte = data[idx // 2]
            v = (byte >> 4) if idx & 1 else (byte & 15)
            val = (v,)
        else:
            n = bpp // 8
            b = data[idx * n:idx * n + n]
            if fmt == "RGBA8": val = (b[3], b[2], b[1], b[0])
            elif fmt == "RGB8": val = (b[2], b[1], b[0], 255)
            elif fmt == "RGBA4":
                v = b[0] | (b[1] << 8); val = (v >> 12, (v >> 8) & 15, (v >> 4) & 15, v & 15)
            elif fmt == "RGB565":
                v = b[0] | (b[1] << 8); val = (v >> 11, (v >> 5) & 63, v & 31)
            elif fmt == "LA8": val = (b[1], b[0])
            elif fmt in ("L8", "A8"): val = (b[0],)
            else: val = (b[0] >> 4, b[0] & 15)                         # LA4
        out[y * w + x] = val
    return out


class RoundTrip(unittest.TestCase):
    def test_every_pixel_lands_where_the_inverse_says(self):
        rng = random.Random(11)
        for (w, h) in [(8, 8), (16, 24), (64, 32)]:
            img = bytes(rng.randrange(256) for _ in range(w * h * 4))
            for fmt in P.FORMATS:
                data = P.tile_pixels(img, w, h, fmt)
                got = untile(data, w, h, fmt)
                for i in range(w * h):
                    r, g, b, a = img[i * 4:i * 4 + 4]
                    lum = P.luma(r, g, b)
                    want = {
                        "RGBA8": (r, g, b, a), "RGB8": (r, g, b, 255),
                        "RGBA4": tuple(P._q(v, 15) for v in (r, g, b, a)),
                        "RGB565": (P._q(r, 31), P._q(g, 63), P._q(b, 31)),
                        "LA8": (lum, a), "L8": (lum,), "A8": (a,),
                        "LA4": (P._q(lum, 15), P._q(a, 15)),
                        "L4": (P._q(lum, 15),), "A4": (P._q(a, 15),),
                    }[fmt]
                    self.assertEqual(got[i], want, (fmt, w, h, i))


class Resize(unittest.TestCase):
    def test_convert_pads_and_resizes(self):
        data, fmt, w, h = P.convert_uncompressed(solid(5, 3, (10, 20, 30, 255)), 5, 3, "RGBA8")
        self.assertEqual((fmt, w, h), ("RGBA8", 8, 8))          # 5x3 -> 8x4 -> padded to 8x8
        self.assertEqual(len(data), 8 * 8 * 4)
        data, fmt, w, h = P.convert_uncompressed(solid(2, 2, (1, 2, 3, 255)), 2, 2, "L8")
        self.assertEqual((w, h, len(data)), (8, 8, 64))
        data, fmt, w, h = P.convert_uncompressed(solid(2000, 8, (1, 2, 3, 255)), 2000, 8, "A8")
        self.assertEqual((w, h), (1024, 8))


@unittest.skipUnless(shutil.which("gcc") or shutil.which("cc"), "no C compiler")
class AgainstTheCHelper(unittest.TestCase):
    """The converter and the runtime helper must produce identical RGBA8 bytes."""

    def test_rgba8_matches_plat_tex_tile_rgba8(self):
        cc = shutil.which("gcc") or shutil.which("cc")
        rng = random.Random(3)
        cases = [(G.SIZE, G.SIZE, G.make_probe_rgba())]
        for (w, h) in [(8, 8), (24, 16), (32, 64)]:
            cases.append((w, h, bytes(rng.randrange(256) for _ in range(w * h * 4))))
        with tempfile.TemporaryDirectory() as d:
            src = os.path.join(d, "tile.c")
            exe = os.path.join(d, "tile")
            with open(src, "w") as f:
                f.write(r'''
#include "platform/texutil.h"
#include <stdio.h>
#include <stdlib.h>
int main(int argc, char** argv) {
    int w = atoi(argv[1]), h = atoi(argv[2]);
    size_t n = (size_t)w * h * 4;
    uint8_t* in = malloc(n); uint8_t* out = malloc(n);
    if (fread(in, 1, n, stdin) != n) return 2;
    if (!plat_tex_tile_rgba8(in, w, h, out)) return 3;
    fwrite(out, 1, n, stdout);
    return 0;
}
''')
            subprocess.run([cc, "-std=c11", "-I" + os.path.join(ROOT, "include"), src,
                            os.path.join(ROOT, "src", "platform", "common", "texutil.c"), "-o", exe],
                           check=True)
            for (w, h, img) in cases:
                res = subprocess.run([exe, str(w), str(h)], input=img, capture_output=True, check=True)
                self.assertEqual(res.stdout, P.tile_pixels(img, w, h, "RGBA8"), (w, h))


if __name__ == "__main__":
    unittest.main()
