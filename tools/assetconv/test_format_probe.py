import os
import re
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gen_format_probe as G   # noqa: E402
import pica_tile as P          # noqa: E402
from test_pica_tile import untile   # noqa: E402


def px(img, x, y):
    i = (y * G.SIZE + x) * 4
    return tuple(img[i:i + 4])


class FormatProbe(unittest.TestCase):
    def test_committed_header_is_up_to_date(self):
        with open(G.DEFAULT_OUT) as f:
            self.assertEqual(f.read(), G.render_header(), "run: python3 tools/assetconv/gen_format_probe.py")

    def test_image_features(self):
        img = G.make_image()
        self.assertEqual(px(img, 0, 0), (255, 0, 0, 255))        # red stripe, opaque top half
        self.assertEqual(px(img, 8, 0), (0, 255, 0, 255))
        self.assertEqual(px(img, 16, 0), (0, 0, 255, 255))
        self.assertEqual(px(img, 24, 0), (255, 255, 255, 255))
        self.assertEqual(px(img, 3, 16)[3], 0)                   # alpha ramp starts at 0 ...
        self.assertEqual(px(img, 3, 27)[3], (11 * 255) // 15)
        self.assertEqual(px(img, 3, 27)[:3], (255, 0, 0))        # ... colors unchanged below
        # pair strips: even x white/opaque, odd x black/alpha 64, in both halves
        for y in (12, 15, 28, 31):
            self.assertEqual(px(img, 0, y), (255, 255, 255, 255))
            self.assertEqual(px(img, 1, y), (0, 0, 0, 64))
            self.assertEqual(px(img, 30, y), (255, 255, 255, 255))
            self.assertEqual(px(img, 31, y), (0, 0, 0, 64))

    def test_header_has_every_format_with_the_right_size(self):
        text = open(G.DEFAULT_OUT).read()
        sizes = {m.group(1): int(m.group(2)) for m in re.finditer(r"format_probe_(\w+)\[(\d+)\]", text)}
        self.assertEqual(sorted(sizes), sorted(f.lower() for f in G.ORDER))
        for f in G.ORDER:
            self.assertEqual(sizes[f.lower()], P.texture_bytes(f, G.SIZE, G.SIZE), f)

    def test_pair_strip_survives_in_the_four_bit_formats(self):
        """Self-consistency (our packer and our inverse agree), not a hardware fact."""
        img = G.make_image()
        l4 = untile(P.tile_pixels(img, G.SIZE, G.SIZE, "L4"), G.SIZE, G.SIZE, "L4")
        a4 = untile(P.tile_pixels(img, G.SIZE, G.SIZE, "A4"), G.SIZE, G.SIZE, "A4")
        la4 = untile(P.tile_pixels(img, G.SIZE, G.SIZE, "LA4"), G.SIZE, G.SIZE, "LA4")
        for y in (12, 28):
            for x in range(0, G.SIZE, 2):
                self.assertEqual(l4[y * G.SIZE + x], (15,))
                self.assertEqual(l4[y * G.SIZE + x + 1], (0,))
                self.assertEqual(a4[y * G.SIZE + x], (15,))
                self.assertEqual(a4[y * G.SIZE + x + 1], (4,))       # (64*15+127)//255
                self.assertEqual(la4[y * G.SIZE + x], (15, 15))
                self.assertEqual(la4[y * G.SIZE + x + 1], (0, 4))


if __name__ == "__main__":
    unittest.main()
