import os
import subprocess
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import netpad_send as N   # noqa: E402


class NetpadSend(unittest.TestCase):
    def test_vector_matches_c_test(self):
        vec = bytes([77, 85, 65, 80, 1, 2, 0x34, 0x12, 0x05, 0x08, 0, 0, 127, 0x81, 64, 0, 1, 0, 0x3F, 0x01, 0xEF, 0, 0, 0])
        got = N.pack(2, 0x1234, N.BUTTONS["A"] | N.BUTTONS["X"] | N.BUTTONS["RIGHT"], 1.0, -1.0, 64 / 127, 0.0, (319, 239))
        self.assertEqual(got, vec)

    def test_c_source_has_the_same_vector(self):
        with open(os.path.join(HERE, "..", "..", "tests", "test_netpad.c")) as f:
            text = f.read()
        self.assertIn("'M','U','A','P', 1, 2, 0x34, 0x12,  0x05, 0x08, 0x00, 0x00,", text)
        self.assertIn("127, 0x81, 64, 0,   1, 0, 0x3F, 0x01,  0xEF, 0x00, 0, 0 };", text)

    def test_sanitizing(self):
        p = N.pack(1, 1, 0xFFFFFFFF, float("nan"), 9.0, -9.0, float("inf"))
        self.assertEqual(p[8:12], bytes([0xFF, 0x0F, 0, 0]))
        self.assertEqual(list(p[12:16]), [0, 127, 129, 127])     # 129 = -127 as a byte
        with self.assertRaises(ValueError):
            N.pack(0, 0)
        with self.assertRaises(ValueError):
            N.pack(4, 0)
        with self.assertRaises(ValueError):
            N.pack(1, 0, touch=(320, 0))

    def test_button_names(self):
        self.assertEqual(N.parse_buttons("a, B"), 3)
        with self.assertRaises(ValueError):
            N.parse_buttons("Z")

    def test_cli_selftest(self):
        r = subprocess.run([sys.executable, "-I", os.path.join(HERE, "netpad_send.py"), "--selftest"],
                           capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)


if __name__ == "__main__":
    unittest.main()
