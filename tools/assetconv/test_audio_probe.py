import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dspadpcm as D          # noqa: E402
import gen_audio_probe as G   # noqa: E402


class AudioProbe(unittest.TestCase):
    def test_committed_header_is_up_to_date(self):
        with open(G.DEFAULT_OUT) as f:
            self.assertEqual(f.read(), G.render_header(), "run: python3 tools/assetconv/gen_audio_probe.py")

    def test_loop_sound_decodes_close_to_source(self):
        pcm = G.loop_sound_pcm()
        e = G.encode_sound(pcm, G.INTRO_SAMPLES)
        out = D.decode(e["data"], e["coefs"], len(pcm))
        self.assertEqual(out, e["recon"])
        self.assertGreater(D.snr_db(pcm, out), 30)

    def test_loop_state_continues_the_decode(self):
        """Decoding from the loop start with the stored state equals the continuous decode."""
        pcm = G.loop_sound_pcm()
        e = G.encode_sound(pcm, G.INTRO_SAMPLES)
        ps, h1, h2 = e["loop"]
        frame = G.INTRO_SAMPLES // D.FRAME_SAMPLES
        self.assertEqual(ps, e["data"][frame * D.FRAME_BYTES])
        tail = D.decode(e["data"][frame * D.FRAME_BYTES:], e["coefs"], G.LOOP_SAMPLES, h1, h2)
        self.assertEqual(tail, e["recon"][G.INTRO_SAMPLES:])
        self.assertEqual(G.INTRO_SAMPLES % D.FRAME_SAMPLES, 0)
        self.assertEqual(G.LOOP_SAMPLES % D.FRAME_SAMPLES, 0)

    def test_loop_wraps_seamlessly(self):
        """Decoding the loop again from the end-of-loop history reproduces the first pass."""
        pcm = G.loop_sound_pcm()
        e = G.encode_sound(pcm, G.INTRO_SAMPLES)
        end = len(pcm)
        frame = G.INTRO_SAMPLES // D.FRAME_SAMPLES
        again = D.decode(e["data"][frame * D.FRAME_BYTES:], e["coefs"], G.LOOP_SAMPLES,
                         e["recon"][end - 1], e["recon"][end - 2])
        first = e["recon"][G.INTRO_SAMPLES:]
        self.assertGreater(D.snr_db(first, again), 30)
        self.assertLess(abs(again[0] - first[-1]), 2500)       # no jump at the wrap

    def test_stream_wrap_is_seamless(self):
        e = G.encode_stream()
        ps, h1, h2 = e["wrap"]
        self.assertEqual(ps, e["data"][0])
        self.assertEqual(e["start"], e["wrap"])
        second = D.decode(e["data"], e["coefs"], G.STREAM_SAMPLES, h1, h2)
        first = e["recon"]
        self.assertGreater(D.snr_db(first, second), 40)
        self.assertLess(abs(second[0] - first[-1]), 2500)
        self.assertEqual(G.STREAM_SAMPLES * G.STREAM_HZ % G.RATE, 0)
        self.assertEqual(G.LOOP_SAMPLES * G.LOOP_HZ % G.RATE, 0)
        self.assertEqual(G.STREAM_SAMPLES % D.FRAME_SAMPLES, 0)

    def test_stream_length_is_whole_frames(self):
        e = G.encode_stream()
        self.assertEqual(len(e["data"]), G.STREAM_SAMPLES // D.FRAME_SAMPLES * D.FRAME_BYTES)


if __name__ == "__main__":
    unittest.main()
