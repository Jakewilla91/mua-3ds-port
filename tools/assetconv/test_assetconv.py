import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import assetconv as A    # noqa: E402
import pica_tile         # noqa: E402


def img(w, h, px):
    return bytes(px) * (w * h)


class Policy(unittest.TestCase):
    def test_every_wii_format_maps_to_something_known(self):
        valid = set(pica_tile.FORMATS) | {"ETC1", "ETC1A4"}
        for f in A.WII_FORMATS:
            for px in [(10, 20, 30, 255), (10, 20, 30, 100)]:
                self.assertIn(A.choose_3ds_format(f, img(8, 8, px)), valid, (f, px))

    def test_specific_choices(self):
        opaque, clear = img(8, 8, (9, 9, 9, 255)), img(8, 8, (9, 9, 9, 100))
        self.assertEqual(A.choose_3ds_format("I4", opaque), "L4")
        self.assertEqual(A.choose_3ds_format("I8", clear), "L8")
        self.assertEqual(A.choose_3ds_format("IA4", opaque), "LA4")
        self.assertEqual(A.choose_3ds_format("IA8", opaque), "LA8")
        self.assertEqual(A.choose_3ds_format("RGB565", clear), "RGB565")
        self.assertEqual(A.choose_3ds_format("RGB5A3", opaque), "RGB565")
        self.assertEqual(A.choose_3ds_format("RGB5A3", clear), "RGBA4")
        self.assertEqual(A.choose_3ds_format("C8", clear), "RGBA4")
        self.assertEqual(A.choose_3ds_format("CMPR", opaque), "ETC1")
        self.assertEqual(A.choose_3ds_format("CMPR", clear), "ETC1A4")
        self.assertEqual(A.choose_3ds_format("RGBA8", opaque), "ETC1")
        self.assertEqual(A.choose_3ds_format("RGBA8", clear), "ETC1A4")
        self.assertEqual(A.choose_3ds_format("RGBA8", clear, prefer_exact=True), "RGBA8")
        with self.assertRaises(ValueError):
            A.choose_3ds_format("RGBX", opaque)

    def test_convert_for_3ds_sizes(self):
        data, fmt, w, h = A.convert_for_3ds(img(16, 16, (200, 100, 50, 255)), 16, 16, "RGB565")
        self.assertEqual((fmt, w, h, len(data)), ("RGB565", 16, 16, 16 * 16 * 2))
        data, fmt, w, h = A.convert_for_3ds(img(16, 16, (200, 100, 50, 255)), 16, 16, "CMPR")
        self.assertEqual((fmt, w, h, len(data)), ("ETC1", 16, 16, 16 * 16 // 2))
        data, fmt, w, h = A.convert_for_3ds(img(16, 16, (200, 100, 50, 100)), 16, 16, "CMPR")
        self.assertEqual((fmt, w, h, len(data)), ("ETC1A4", 16, 16, 16 * 16))
        data, fmt, w, h = A.convert_for_3ds(img(10, 6, (1, 2, 3, 255)), 10, 6, "I8")
        self.assertEqual((fmt, w, h, len(data)), ("L8", 16, 8, 16 * 8))


if __name__ == "__main__":
    unittest.main()
