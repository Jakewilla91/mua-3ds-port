#!/usr/bin/env python3
"""Tests for dspadpcm. Run:  python3 tools/assetconv/test_dspadpcm.py

What these do and do not prove:
  * Decode vectors are worked out by hand from the DSP-ADPCM formula in the module
    docstring. They pin the arithmetic, but share my reading of the format; they
    are not a comparison against real game audio or Nintendo's tools.
  * The encoder is checked for self-consistency (its reconstruction must equal what
    decode() returns) and for audio quality on synthetic signals.
  * Tests named ASSUMED_LAYOUT codify the .dsp header layout I recalled from memory.
"""
import contextlib
import io
import math
import os
import random
import struct
import sys
import tempfile
import unittest
import wave

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dspadpcm as D  # noqa: E402


def pack_frame(idx, exp, nibbles):
    """Build one 8-byte frame from 14 signed residuals."""
    assert len(nibbles) == 14
    n = [v & 15 for v in nibbles]
    return bytes([(idx << 4) | exp] + [(n[i] << 4) | n[i + 1] for i in range(0, 14, 2)])


def zero_coefs():
    return [0] * 16


def sine(freq, rate, n, amp=12000):
    return [int(amp * math.sin(2 * math.pi * freq * i / rate)) for i in range(n)]


def rms(v):
    return math.sqrt(sum(x * x for x in v) / len(v)) if v else 0.0


class DecodeVectors(unittest.TestCase):
    def test_zero_coefficients_give_scaled_residuals(self):
        nib = [1, 2, -1, -8, 7, 0, 3, -3, 5, -5, 4, -4, 6, -6]
        out = D.decode(pack_frame(0, 1, nib), zero_coefs(), 14)          # scale = 2
        self.assertEqual(out, [n * 2 for n in nib])

    def test_first_order_predictor_accumulates(self):
        coefs = zero_coefs()
        coefs[0] = 2048                                                   # c1 = 1.0
        nib = [1, 1, 1, -1, 2, 0, 0, 3, -3, 1, 1, 1, -2, 0]
        want, acc = [], 0
        for n in nib:
            acc += n
            want.append(acc)
        self.assertEqual(D.decode(pack_frame(0, 0, nib), coefs, 14), want)

    def test_second_order_predictor_makes_a_ramp(self):
        coefs = zero_coefs()
        coefs[0], coefs[1] = 4096, -2048                                  # y = 2*h1 - h2
        nib = [1] + [0] * 13
        self.assertEqual(D.decode(pack_frame(0, 0, nib), coefs, 14), list(range(1, 15)))

    def test_predictor_index_selects_the_right_pair(self):
        coefs = zero_coefs()
        coefs[6] = 2048                                                   # only predictor 3 is nonzero
        nib = [1] * 14
        self.assertEqual(D.decode(pack_frame(3, 0, nib), coefs, 14), list(range(1, 15)))
        self.assertEqual(D.decode(pack_frame(2, 0, nib), coefs, 14), [1] * 14)

    def test_output_is_clamped_to_16_bits(self):
        out = D.decode(pack_frame(0, 15, [7] + [0] * 13), zero_coefs(), 14)
        self.assertEqual(out[0], 32767)
        out = D.decode(pack_frame(0, 15, [-8] + [0] * 13), zero_coefs(), 14)
        self.assertEqual(out[0], -32768)

    def test_initial_history_is_used(self):
        coefs = zero_coefs()
        coefs[0] = 2048
        out = D.decode(pack_frame(0, 0, [0] * 14), coefs, 14, hist1=100)
        self.assertEqual(out, [100] * 14)

    def test_history_carries_across_frames(self):
        coefs = zero_coefs()
        coefs[0] = 2048
        data = pack_frame(0, 0, [1] * 14) + pack_frame(0, 0, [1] * 14)
        self.assertEqual(D.decode(data, coefs, 28), list(range(1, 29)))

    def test_partial_last_frame(self):
        coefs = zero_coefs()
        coefs[0] = 2048
        full = pack_frame(0, 0, [1] * 14) + pack_frame(0, 0, [1] * 14)
        self.assertEqual(D.decode(full, coefs, 20), list(range(1, 21)))
        trimmed = full[:8 + 1 + 3]                                        # header + 3 bytes = 6 samples
        self.assertEqual(D.decode(trimmed, coefs, 20), list(range(1, 21)))

    def test_errors(self):
        with self.assertRaises(ValueError):
            D.decode(pack_frame(8, 0, [0] * 14), zero_coefs(), 14)       # predictor index 8
        with self.assertRaises(ValueError):
            D.decode(b"\x00" * 5, zero_coefs(), 14)                       # truncated
        with self.assertRaises(ValueError):
            D.decode(b"\x00" * 8, [0] * 15, 14)                           # wrong coefficient count
        with self.assertRaises(ValueError):
            D.decode(b"\x00" * 8, [40000] + [0] * 15, 14)                 # does not fit s16


class Encoder(unittest.TestCase):
    def check_consistent(self, pcm, **kw):
        coefs, data, recon = D.encode(pcm, **kw)
        self.assertEqual(len(data), 8 * D.frames_for(len(pcm)))
        self.assertEqual(len(recon), len(pcm))
        self.assertEqual(D.decode(data, coefs, len(pcm)), recon)
        self.assertTrue(all(-32768 <= v <= 32767 for v in recon))
        return coefs, data, recon

    def test_decode_matches_encoder_reconstruction(self):
        rng = random.Random(4)
        signals = {
            "sine": sine(440, 32000, 3000),
            "two tones": [a + b for a, b in zip(sine(300, 32000, 2000), sine(2100, 32000, 2000, 5000))],
            "noise": [rng.randrange(-8000, 8000) for _ in range(2000)],
            "square": [32000 if (i // 40) % 2 else -32000 for i in range(1500)],
            "full-scale noise": [rng.randrange(-32768, 32768) for _ in range(1000)],
            "silence": [0] * 500,
            "ramp": list(range(-3000, 3000, 3)),
        }
        for name, pcm in signals.items():
            with self.subTest(name):
                self.check_consistent(pcm)
        with self.subTest("thorough"):
            self.check_consistent(signals["two tones"], thorough=True)

    def test_odd_lengths(self):
        for n in (1, 2, 13, 14, 15, 27, 28, 29, 100):
            with self.subTest(n):
                self.check_consistent(sine(500, 16000, n))

    def test_empty_input(self):
        coefs, data, recon = D.encode([])
        self.assertEqual((data, recon), (b"", []))

    def test_silence_stays_silent(self):
        _c, _d, recon = self.check_consistent([0] * 200)
        self.assertEqual(recon, [0] * 200)

    def test_tonal_quality(self):
        pcm = sine(440, 32000, 6400)
        _c, _d, recon = self.check_consistent(pcm)
        self.assertGreater(D.snr_db(pcm, recon), 40.0)

    def test_noise_quality_is_reasonable(self):
        rng = random.Random(8)
        pcm = [rng.randrange(-8000, 8000) for _ in range(4000)]
        _c, _d, recon = self.check_consistent(pcm)
        self.assertGreater(D.snr_db(pcm, recon), 15.0)

    def test_thorough_is_not_much_worse(self):
        pcm = [a + b for a, b in zip(sine(300, 32000, 4000), sine(2100, 32000, 4000, 5000))]
        fast = D.snr_db(pcm, D.encode(pcm)[2])
        slow = D.snr_db(pcm, D.encode(pcm, thorough=True)[2])
        self.assertGreater(slow, fast - 1.0)

    def test_coefficient_fit_finds_the_sine_predictor(self):
        rate, freq = 32000, 440
        coefs = D.fit_coefs(sine(freq, rate, 4000))
        want = (2 * math.cos(2 * math.pi * freq / rate), -1.0)
        pairs = [(coefs[i] / 2048.0, coefs[i + 1] / 2048.0) for i in range(0, 16, 2)]
        self.assertTrue(any(abs(a - want[0]) < 0.05 and abs(b - want[1]) < 0.05 for a, b in pairs), pairs)

    def test_fit_on_silence_is_all_zero(self):
        self.assertEqual(D.fit_coefs([0] * 100), [0] * 16)

    def test_supplied_coefficients_are_used(self):
        coefs = zero_coefs()
        coefs[0] = 2048
        pcm = sine(200, 16000, 140)
        out_coefs, data, recon = D.encode(pcm, coefs=coefs)
        self.assertEqual(out_coefs, coefs)                                # not replaced by a fitted table
        self.assertEqual(D.decode(data, coefs, 140), recon)
        self.assertGreater(D.snr_db(pcm, recon), 25.0)                    # and the table actually works

    def test_bad_supplied_coefficients(self):
        with self.assertRaises(ValueError):
            D.encode([0] * 10, coefs=[0] * 3)


class Container(unittest.TestCase):
    def make(self, n=100, rate=22050, loop=None):
        pcm = sine(440, rate, n)
        coefs, data, recon = D.encode(pcm)
        return pcm, coefs, data, recon, D.build_dsp(rate, n, coefs, data, loop=loop, recon=recon)

    def test_nibble_math(self):
        self.assertEqual(D.nibbles_for(28), 32)
        self.assertEqual(D.nibbles_for(30), 36)
        self.assertEqual(D.nibbles_for(14), 16)
        self.assertEqual(D.nibbles_for(1), 3)
        self.assertEqual(D.nibble_address(0), 2)
        self.assertEqual(D.nibble_address(13), 15)
        self.assertEqual(D.nibble_address(14), 18)

    def test_roundtrip(self):
        _pcm, coefs, _data, recon, blob = self.make()
        rate, back = D.dsp_to_pcm(blob)
        self.assertEqual(rate, 22050)
        self.assertEqual(back, recon)
        d = D.parse_dsp(blob)
        self.assertEqual((d["num_samples"], d["coefs"], d["loop"]), (100, coefs, None))

    def test_data_is_trimmed_to_the_nibble_count(self):
        for n in (28, 30, 100, 101):
            _pcm, _c, _d, _r, blob = self.make(n)
            self.assertEqual(len(blob), D.DSP_HEADER_SIZE + (D.nibbles_for(n) + 1) // 2)

    def test_header_layout_ASSUMED_LAYOUT(self):
        _pcm, coefs, data, _recon, blob = self.make(100, 22050)
        self.assertEqual(struct.unpack_from(">III", blob, 0), (100, D.nibbles_for(100), 22050))
        self.assertEqual(struct.unpack_from(">HH", blob, 0x0C), (0, 0))          # no loop, ADPCM
        self.assertEqual(struct.unpack_from(">III", blob, 0x10), (2, D.nibbles_for(100) - 1, 2))
        self.assertEqual(list(struct.unpack_from(">16h", blob, 0x1C)), coefs)
        self.assertEqual(struct.unpack_from(">H", blob, 0x3E)[0], data[0])       # initial predictor/scale
        self.assertEqual(len(blob[:D.DSP_HEADER_SIZE]), 0x60)

    def test_loop_roundtrip(self):
        _pcm, _c, data, recon, blob = self.make(100, loop=(28, 99))
        d = D.parse_dsp(blob)
        self.assertEqual(d["loop"], (28, 99))
        flag = struct.unpack_from(">H", blob, 0x0C)[0]
        self.assertEqual(flag, 1)
        lps, lh1, lh2 = struct.unpack_from(">Hhh", blob, 0x44)
        self.assertEqual(lps, data[2 * 8])
        self.assertEqual((lh1, lh2), (recon[27], recon[26]))

    def test_loop_at_start_has_zero_history(self):
        _pcm, _c, _d, _r, blob = self.make(100, loop=(0, 99))
        _lps, lh1, lh2 = struct.unpack_from(">Hhh", blob, 0x44)
        self.assertEqual((lh1, lh2), (0, 0))

    def test_loop_validation(self):
        pcm = sine(440, 22050, 100)
        coefs, data, recon = D.encode(pcm)
        with self.assertRaises(ValueError):
            D.build_dsp(22050, 100, coefs, data, loop=(10, 99), recon=recon)     # not frame aligned
        with self.assertRaises(ValueError):
            D.build_dsp(22050, 100, coefs, data, loop=(14, 100), recon=recon)    # end beyond data
        with self.assertRaises(ValueError):
            D.build_dsp(22050, 100, coefs, data, loop=(42, 14), recon=recon)     # start after end
        with self.assertRaises(ValueError):
            D.build_dsp(22050, 100, coefs, data, loop=(14, 99))                  # no recon supplied

    def test_parse_errors(self):
        with self.assertRaises(ValueError):
            D.parse_dsp(b"short")
        _pcm, _c, _d, _r, blob = self.make()
        bad = bytearray(blob)
        struct.pack_into(">I", bad, 4, 7)                                         # wrong nibble count
        with self.assertRaises(ValueError):
            D.parse_dsp(bytes(bad))
        bad = bytearray(blob)
        struct.pack_into(">H", bad, 0x0E, 1)                                      # not ADPCM
        with self.assertRaises(ValueError):
            D.parse_dsp(bytes(bad))


class Resampler(unittest.TestCase):
    def test_same_rate_is_a_copy(self):
        src = [1, 2, 3]
        out = D.resample(src, 8000, 8000)
        self.assertEqual(out, src)
        self.assertIsNot(out, src)

    def test_length(self):
        self.assertEqual(len(D.resample([0] * 1000, 44100, 22050)), 500)
        self.assertEqual(len(D.resample([0] * 1000, 22050, 44100)), 2000)
        self.assertEqual(len(D.resample([0] * 1000, 32000, 22050)), round(1000 * 22050 / 32000))

    def test_dc_is_preserved(self):
        for a, b in ((44100, 22050), (22050, 44100), (32000, 24000)):
            out = D.resample([1000] * 400, a, b)
            self.assertTrue(all(abs(v - 1000) <= 1 for v in out), (a, b))

    def test_downsampled_sine_matches_a_direct_sine(self):
        out = D.resample(sine(1000, 44100, 4410), 44100, 22050)
        want = sine(1000, 22050, 2205)
        err = [abs(a - b) for a, b in zip(out[20:-20], want[20:-20])]
        self.assertLess(max(err), 250)                                            # of a 12000 amplitude

    def test_upsampled_sine_matches_a_direct_sine(self):
        out = D.resample(sine(1000, 22050, 2205), 22050, 44100)
        want = sine(1000, 44100, 4410)
        err = [abs(a - b) for a, b in zip(out[40:-40], want[40:-40])]
        self.assertLess(max(err), 250)

    def test_tone_above_new_nyquist_is_removed(self):
        out = D.resample(sine(15000, 44100, 4410), 44100, 22050)                  # 15 kHz > 11 kHz
        self.assertLess(rms(out[20:-20]), 0.1 * rms(sine(15000, 44100, 4410)))

    def test_invalid_rates(self):
        with self.assertRaises(ValueError):
            D.resample([0, 0], 0, 8000)
        with self.assertRaises(ValueError):
            D.resample([0, 0], 8000, -1)


class Wav(unittest.TestCase):
    def test_roundtrip_mono_and_stereo(self):
        for chans in ([[1, -2, 3, 32767, -32768]], [[1, 2, 3], [-1, -2, -3]]):
            buf = io.BytesIO()
            D.write_wav(buf, 11025, chans)
            buf.seek(0)
            rate, back = D.read_wav(buf)
            self.assertEqual((rate, back), (11025, chans))

    def test_rejects_non_16_bit(self):
        buf = io.BytesIO()
        with wave.open(buf, "wb") as w:
            w.setnchannels(1)
            w.setsampwidth(1)
            w.setframerate(8000)
            w.writeframes(b"\x80" * 10)
        buf.seek(0)
        with self.assertRaises(ValueError):
            D.read_wav(buf)

    def test_unequal_channels_rejected(self):
        with self.assertRaises(ValueError):
            D.write_wav(io.BytesIO(), 8000, [[1, 2], [3]])


class CommandLine(unittest.TestCase):
    def run_cli(self, *args):
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            code = D._main(["dspadpcm.py"] + list(args))
        return code, out.getvalue(), err.getvalue()

    def test_wav_to_dsp_and_back(self):
        with tempfile.TemporaryDirectory() as tmp:
            wav, prefix, back = (os.path.join(tmp, n) for n in ("in.wav", "snd", "back.wav"))
            pcm = sine(440, 32000, 6400)
            D.write_wav(wav, 32000, [pcm])
            code, out, _ = self.run_cli("wav2dsp", wav, prefix, "--rate", "16000")
            self.assertEqual(code, 0, out)
            code, out, _ = self.run_cli("info", prefix + ".dsp")
            self.assertEqual(code, 0)
            self.assertIn("3200 samples, 16000 Hz", out)
            code, _, _ = self.run_cli("dsp2wav", prefix + ".dsp", back)
            self.assertEqual(code, 0)
            rate, chans = D.read_wav(back)
            self.assertEqual((rate, len(chans[0])), (16000, 3200))
            ref = D.resample(pcm, 32000, 16000)
            self.assertGreater(D.snr_db(ref[50:-50], chans[0][50:-50]), 30.0)

    def test_stereo_writes_one_file_per_channel(self):
        with tempfile.TemporaryDirectory() as tmp:
            wav, prefix = os.path.join(tmp, "in.wav"), os.path.join(tmp, "st")
            D.write_wav(wav, 8000, [sine(300, 8000, 280), sine(500, 8000, 280)])
            self.assertEqual(self.run_cli("wav2dsp", wav, prefix)[0], 0)
            self.assertTrue(os.path.exists(prefix + "_0.dsp") and os.path.exists(prefix + "_1.dsp"))

    def test_thorough_flag(self):
        with tempfile.TemporaryDirectory() as tmp:
            wav, prefix = os.path.join(tmp, "in.wav"), os.path.join(tmp, "th")
            D.write_wav(wav, 8000, [sine(300, 8000, 280)])
            self.assertEqual(self.run_cli("wav2dsp", wav, prefix, "--thorough")[0], 0)
            self.assertTrue(os.path.exists(prefix + ".dsp"))

    def test_loop_options(self):
        with tempfile.TemporaryDirectory() as tmp:
            wav, prefix = os.path.join(tmp, "in.wav"), os.path.join(tmp, "lp")
            D.write_wav(wav, 8000, [sine(300, 8000, 280)])
            self.assertEqual(self.run_cli("wav2dsp", wav, prefix, "--loop-start", "28", "--loop-end", "279")[0], 0)
            with open(prefix + ".dsp", "rb") as f:
                self.assertEqual(D.parse_dsp(f.read())["loop"], (28, 279))

    def test_errors_exit_nonzero(self):
        with tempfile.TemporaryDirectory() as tmp:
            wav = os.path.join(tmp, "in.wav")
            D.write_wav(wav, 8000, [sine(300, 8000, 100)])
            self.assertEqual(self.run_cli("wav2dsp", os.path.join(tmp, "missing.wav"), "x")[0], 1)
            self.assertEqual(self.run_cli("wav2dsp", wav, os.path.join(tmp, "x"), "--bogus", "1")[0], 1)
            self.assertEqual(self.run_cli("wav2dsp", wav, os.path.join(tmp, "x"), "--loop-start", "14")[0], 1)
            self.assertEqual(self.run_cli("wav2dsp", wav, os.path.join(tmp, "x"),
                                          "--loop-start", "5", "--loop-end", "90")[0], 1)   # unaligned
            junk = os.path.join(tmp, "junk.dsp")
            with open(junk, "wb") as f:
                f.write(b"nope")
            self.assertEqual(self.run_cli("info", junk)[0], 1)


if __name__ == "__main__":
    unittest.main(verbosity=1)
