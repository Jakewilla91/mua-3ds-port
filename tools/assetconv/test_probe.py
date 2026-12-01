import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import etc1 as E          # noqa: E402
import gen_probe as G     # noqa: E402


class Probe(unittest.TestCase):
    def test_committed_header_is_up_to_date(self):
        with open(G.DEFAULT_OUT) as f:
            self.assertEqual(f.read(), G.render_header(),
                             "run: python3 tools/assetconv/gen_probe.py")

    def test_image_features(self):
        img = G.make_probe_rgba()
        def px(x, y): return tuple(img[(y * 64 + x) * 4:(y * 64 + x) * 4 + 4])
        self.assertEqual(px(63, 0)[:3], (252, 0, 0))            # top-right: red end
        self.assertEqual(px(0, 63)[:3], (0, 252, 0))            # bottom-left: green end
        self.assertEqual(px(63, 63)[:3], (252, 252, 0))
        self.assertEqual(px(0, 0)[:3], (0, 0, 0))               # checker starts on black
        self.assertEqual(px(2, 0)[:3], (0, 0, 255))
        # triangle patch: upper-right of each 4x4 block is white
        self.assertEqual(px(27, 24)[:3], (255, 255, 255))       # x%4=3 > y%4=0
        self.assertEqual(px(24, 27)[:3], (0, 0, 0))             # x%4=0 < y%4=3
        self.assertEqual(px(25, 25)[:3], (0, 0, 0))             # equal -> black
        self.assertTrue(all(img[i] == 255 for i in range(3, len(img), 4)))

    def test_etc1_decodes_back_to_the_image(self):
        img = G.make_probe_rgba()
        enc = G.make_probe_etc1(img)
        self.assertEqual(len(enc), 2048)
        back = E.decode_pica(enc, 64, 64)
        self.assertGreater(E.psnr(img, back, 64, 64), 28.0)

    def test_triangle_patch_survives_compression(self):
        """Self-consistency only: encoder and decoder agree on pixel order inside a block.
        It cannot say whether the 3DS agrees; that is what the screen is for."""
        img = G.make_probe_rgba()
        back = E.decode_pica(G.make_probe_etc1(img), 64, 64)
        bad = 0
        for y in range(24, 40):
            for x in range(24, 40):
                want_white = (x % 4) > (y % 4)
                v = back[(y * 64 + x) * 4]
                if (want_white and v < 200) or (not want_white and v > 55):
                    bad += 1
        self.assertEqual(bad, 0)


if __name__ == "__main__":
    unittest.main()
