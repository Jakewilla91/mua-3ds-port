#!/usr/bin/env python3
"""Nintendo DSP-ADPCM codec, resampler and mono .dsp container. Pure Python.

DSP-ADPCM is the 4-bit format the Wii (and GameCube) audio DSP plays, and the 3DS
audio DSP plays the same codec (libctru's NDSP takes the coefficient table and
history per channel). Typical use in this port: decode a Wii sound to PCM,
optionally resample it to save memory, re-encode it.

CODEC (from the publicly documented GC/Wii DSP-ADPCM behavior, as in vgmstream)
  * A frame is 8 bytes = 14 samples: a header byte (high nibble = predictor
    index 0..7, low nibble = scale exponent 0..15), then 7 bytes of signed
    4-bit residuals, high nibble first.
  * 8 predictors, each a pair of s16 coefficients (c1, c2) with 11 fractional bits.
  * sample = clamp16( ((residual * 2^exp) << 11  +  1024  +  c1*h1 + c2*h2) >> 11 )
    where h1/h2 are the previous two output samples.

NOT VERIFIED AGAINST REAL FILES OR HARDWARE
  There were no game files, 3DS or reference encoder available, so tests check the
  codec against hand-computed vectors and against itself. Two things are from
  memory and worth checking against a real .dsp when you have one:
    * the 0x60-byte mono .dsp header layout (build_dsp / parse_dsp)
    * the nibble-address conventions for sample counts and loop points
  The encoder is my own (per-frame least-squares predictor fit, k-means down to 8
  predictors, closed-loop scale choice), not Nintendo's; output is valid DSP-ADPCM
  but will not be bit-identical to theirs.

Speed (measured in the dev container, 32 kHz mono): encoding takes about 0.08 s per
second of audio (about 0.3 s with --thorough, ~2 dB better SNR), resampling about
0.1 s per second. A long soundtrack still takes minutes; this is an offline step.

Command line:
    python3 dspadpcm.py wav2dsp <in.wav> <out_prefix> [--rate N] [--thorough]
                                [--loop-start S --loop-end E]
    python3 dspadpcm.py dsp2wav <in.dsp> <out.wav>
    python3 dspadpcm.py info    <in.dsp>
  Multi-channel WAVs write <out_prefix>_0.dsp, <out_prefix>_1.dsp, ...
  Loop points are in samples (after any resampling); the start must be a
  multiple of 14.
"""
import math
import struct
import sys
import wave

FRAME_SAMPLES = 14
FRAME_BYTES = 8


def _clamp16(v):
    return -32768 if v < -32768 else (32767 if v > 32767 else v)


def frames_for(num_samples):
    return (num_samples + FRAME_SAMPLES - 1) // FRAME_SAMPLES


def nibbles_for(num_samples):
    """Nibble count of the ADPCM data: 16 per full frame, header + samples for a partial one."""
    full, rem = divmod(num_samples, FRAME_SAMPLES)
    return full * 16 + (rem + 2 if rem else 0)


def nibble_address(sample):
    """Nibble address of a sample position (each frame's first two nibbles are its header byte)."""
    return (sample // FRAME_SAMPLES) * 16 + 2 + sample % FRAME_SAMPLES


def _check_coefs(coefs):
    if len(coefs) != 16:
        raise ValueError("need 16 coefficients (8 predictor pairs), got %d" % len(coefs))
    for c in coefs:
        if not -32768 <= c <= 32767:
            raise ValueError("coefficient %d does not fit in s16" % c)


# ---------------------------------------------------------------- decode
def decode(data, coefs, num_samples, hist1=0, hist2=0):
    """DSP-ADPCM bytes -> list of num_samples signed 16-bit ints."""
    _check_coefs(coefs)
    out = []
    nframes = frames_for(num_samples)
    for f in range(nframes):
        base = f * FRAME_BYTES
        n_in_frame = min(FRAME_SAMPLES, num_samples - f * FRAME_SAMPLES)
        need = 1 + (n_in_frame + 1) // 2
        if base + need > len(data):
            raise ValueError("ADPCM data truncated in frame %d" % f)
        header = data[base]
        idx, exp = header >> 4, header & 15
        if idx > 7:
            raise ValueError("frame %d: predictor index %d out of range (0..7)" % (f, idx))
        c1, c2 = coefs[2 * idx], coefs[2 * idx + 1]
        scale = 1 << exp
        for i in range(n_in_frame):
            byte = data[base + 1 + i // 2]
            nib = (byte >> 4) if i % 2 == 0 else (byte & 15)
            if nib >= 8:
                nib -= 16
            y = _clamp16((((nib * scale) << 11) + 1024 + c1 * hist1 + c2 * hist2) >> 11)
            out.append(y)
            hist2, hist1 = hist1, y
    return out


# ---------------------------------------------------------------- encode
def _frame_vector(window):
    """Least-squares order-2 predictor (a1, a2) for 14 samples given 2 samples of history.

    window = [x(-2), x(-1), x(0) .. x(13)]. Returns None for (near-)silent frames.
    """
    r11 = r12 = r22 = q1 = q2 = 0.0
    for i in range(2, 16):
        x0, x1, x2 = window[i], window[i - 1], window[i - 2]
        r11 += x1 * x1
        r12 += x1 * x2
        r22 += x2 * x2
        q1 += x0 * x1
        q2 += x0 * x2
    if r11 + r22 < 4.0:
        return None
    r11 += 1.0
    r22 += 1.0
    det = r11 * r22 - r12 * r12
    a1 = (q1 * r22 - q2 * r12) / det
    a2 = (r11 * q2 - r12 * q1) / det
    return (max(-2.0, min(2.0, a1)), max(-1.0, min(1.0, a2)))


def _kmeans(vecs, k=8, iters=15):
    if not vecs:
        return [(0.0, 0.0)] * k
    if len(vecs) > 4000:
        step = len(vecs) / 4000.0
        vecs = [vecs[int(i * step)] for i in range(4000)]
    vs = sorted(vecs)
    n = len(vs)
    centers = [vs[min(n - 1, (2 * i + 1) * n // (2 * k))] for i in range(k)]
    for _ in range(iters):
        sums = [[0.0, 0.0, 0] for _ in range(k)]
        for v in vs:
            best, bj = None, 0
            for j in range(k):
                d = (v[0] - centers[j][0]) ** 2 + (v[1] - centers[j][1]) ** 2
                if best is None or d < best:
                    best, bj = d, j
            s = sums[bj]
            s[0] += v[0]
            s[1] += v[1]
            s[2] += 1
        new = [(s[0] / s[2], s[1] / s[2]) if s[2] else centers[j] for j, s in enumerate(sums)]
        if new == centers:
            break
        centers = new
    return centers


def fit_coefs(pcm):
    """Choose 8 predictor pairs for a whole signal. Returns 16 s16 coefficients."""
    padded = [0, 0] + list(pcm)
    vecs = []
    for f in range(frames_for(len(pcm))):
        window = padded[f * FRAME_SAMPLES:f * FRAME_SAMPLES + 16]
        window += [0] * (16 - len(window))
        v = _frame_vector(window)
        if v is not None:
            vecs.append(v)
    out = []
    for a1, a2 in _kmeans(vecs):
        out.append(max(-32768, min(32767, int(round(a1 * 2048)))))
        out.append(max(-32768, min(32767, int(round(a2 * 2048)))))
    return out


def _closed_loop(x, c1, c2, h1, h2, exp):
    """Encode samples x with one predictor/exponent, tracking the decoder's own state.

    Returns (squared error, nibbles, reconstructed samples, h1, h2).
    """
    scale = 1 << exp
    nibs, ys, err = [], [], 0
    for s in x:
        p = (1024 + c1 * h1 + c2 * h2) >> 11
        n = (2 * (s - p) + scale) // (2 * scale)        # round to nearest
        n = -8 if n < -8 else (7 if n > 7 else n)
        y = _clamp16(p + n * scale)
        err += (s - y) * (s - y)
        nibs.append(n & 15)
        ys.append(y)
        h2, h1 = h1, y
    return err, nibs, ys, h1, h2


def _min_exp(x, c1, c2, h1, h2):
    """(open-loop squared residual, smallest exponent whose range covers the residuals)."""
    lo = hi = sse = 0
    a, b = h1, h2
    for s in x:
        r = s - ((1024 + c1 * a + c2 * b) >> 11)
        sse += r * r
        lo, hi = min(lo, r), max(hi, r)
        b, a = a, s
    for e in range(16):
        if -8 * (1 << e) <= lo and hi <= 7 * (1 << e):
            return sse, e
    return sse, 15


def encode(pcm, coefs=None, hist1=0, hist2=0, thorough=False):
    """16-bit mono samples -> (coefs, ADPCM bytes, reconstructed samples).

    The reconstruction is exactly what decode() returns for the output (the
    encoder tracks the decoder's state sample by sample). thorough=True tries
    all 8 predictors and neighboring exponents per frame instead of the best 2.
    """
    if coefs is None:
        coefs = fit_coefs(pcm)
    _check_coefs(coefs)
    data = bytearray()
    recon = []
    for f in range(frames_for(len(pcm))):
        x = list(pcm[f * FRAME_SAMPLES:(f + 1) * FRAME_SAMPLES])   # last frame may be short
        scored = []
        for p in range(8):
            sse, e = _min_exp(x, coefs[2 * p], coefs[2 * p + 1], hist1, hist2)
            scored.append((sse, p, e))
        scored.sort()
        cands = set()
        for _sse, p, e in (scored if thorough else scored[:2]):
            for ee in ((max(0, e - 1), e, min(15, e + 1)) if thorough else (e,)):
                cands.add((p, ee))
        best = None
        for p, e in sorted(cands):
            res = _closed_loop(x, coefs[2 * p], coefs[2 * p + 1], hist1, hist2, e)
            if best is None or res[0] < best[0]:
                best = (res[0], p, e, res[1], res[2], res[3], res[4])
        _err, p, e, nibs, ys, hist1, hist2 = best
        data.append((p << 4) | e)
        nibs = nibs + [0] * (FRAME_SAMPLES - len(nibs))
        for i in range(0, FRAME_SAMPLES, 2):
            data.append((nibs[i] << 4) | nibs[i + 1])
        recon.extend(ys)
    return coefs, bytes(data), recon


# ---------------------------------------------------------------- resampling
def resample(pcm, src_rate, dst_rate, taps=6):
    """Windowed-sinc (Lanczos) resampler for 16-bit samples. Low-passes when downsampling.

    Beyond either end of the clip the edge sample is repeated, so a sound that
    starts or ends away from zero does not get a fade or ringing at the edges.
    """
    if src_rate <= 0 or dst_rate <= 0:
        raise ValueError("sample rates must be positive")
    if src_rate == dst_rate:
        return list(pcm)
    n = len(pcm)
    if n == 0:
        return []
    ratio = dst_rate / float(src_rate)
    out_len = int(round(n * ratio))
    cutoff = min(1.0, ratio)
    half = int(math.ceil(taps / cutoff))
    out = []
    for j in range(out_len):
        t = j / ratio
        i0 = int(math.floor(t))
        acc = wsum = 0.0
        for i in range(i0 - half + 1, i0 + half + 1):
            x = (t - i) * cutoff
            if x == 0.0:
                w = 1.0
            elif abs(x) >= taps:
                continue
            else:
                px = math.pi * x
                w = (math.sin(px) / px) * (math.sin(px / taps) / (px / taps))
            wsum += w
            acc += w * pcm[0 if i < 0 else (n - 1 if i >= n else i)]   # replicate edge samples
        out.append(_clamp16(int(round(acc / wsum))) if wsum else 0)
    return out


# ---------------------------------------------------------------- WAV
def read_wav(src):
    """16-bit PCM WAV (path or file object) -> (sample_rate, [channel0 samples, channel1 samples, ...])."""
    with wave.open(src, "rb") as w:
        if w.getsampwidth() != 2:
            raise ValueError("only 16-bit PCM WAV is supported (got %d-bit)" % (8 * w.getsampwidth()))
        ch, rate, n = w.getnchannels(), w.getframerate(), w.getnframes()
        raw = w.readframes(n)
    vals = struct.unpack("<%dh" % (len(raw) // 2), raw)
    return rate, [list(vals[c::ch]) for c in range(ch)]


def write_wav(dst, rate, channels):
    """[channel samples...] -> 16-bit PCM WAV (path or file object)."""
    n = len(channels[0])
    if any(len(c) != n for c in channels):
        raise ValueError("channels must have equal length")
    inter = [channels[c][i] for i in range(n) for c in range(len(channels))]
    with wave.open(dst, "wb") as w:
        w.setnchannels(len(channels))
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(struct.pack("<%dh" % len(inter), *inter))


# ---------------------------------------------------------------- .dsp container (mono)
DSP_HEADER_SIZE = 0x60


def build_dsp(sample_rate, num_samples, coefs, data, loop=None, hist1=0, hist2=0, recon=None):
    """Mono .dsp file bytes. loop = (start_sample, end_sample_inclusive) or None.

    A loop start must sit on a frame boundary (multiple of 14). recon (the encoder's
    reconstruction) supplies the history at the loop point; it is required with loop.
    """
    _check_coefs(coefs)
    nibbles = nibbles_for(num_samples)
    if loop is None:
        loop_flag, start, end = 0, 2, nibbles - 1
        lps = lh1 = lh2 = 0
    else:
        ls, le = loop
        if ls % FRAME_SAMPLES:
            raise ValueError("loop start %d must be a multiple of %d samples" % (ls, FRAME_SAMPLES))
        if not 0 <= ls < le < num_samples:
            raise ValueError("loop points must satisfy 0 <= start < end < %d" % num_samples)
        if recon is None:
            raise ValueError("loop needs the reconstructed samples to compute loop history")
        loop_flag, start, end = 1, nibble_address(ls), nibble_address(le)
        lps = data[(ls // FRAME_SAMPLES) * FRAME_BYTES]
        lh1 = recon[ls - 1] if ls >= 1 else 0
        lh2 = recon[ls - 2] if ls >= 2 else 0
    hdr = bytearray(DSP_HEADER_SIZE)
    struct.pack_into(">III", hdr, 0x00, num_samples, nibbles, sample_rate)
    struct.pack_into(">HH", hdr, 0x0C, loop_flag, 0)                  # format 0 = ADPCM
    struct.pack_into(">III", hdr, 0x10, start, end, 2)                # loop start, loop end, current
    struct.pack_into(">16h", hdr, 0x1C, *coefs)
    struct.pack_into(">HH", hdr, 0x3C, 0, data[0] if data else 0)    # gain, initial predictor/scale
    struct.pack_into(">hh", hdr, 0x40, hist1, hist2)
    struct.pack_into(">Hhh", hdr, 0x44, lps, lh1, lh2)
    return bytes(hdr) + data[:(nibbles + 1) // 2]


def parse_dsp(blob):
    """Mono .dsp bytes -> dict(sample_rate, num_samples, coefs, data, loop, hist1, hist2)."""
    if len(blob) < DSP_HEADER_SIZE:
        raise ValueError("file too small for a .dsp header")
    n, nib, rate = struct.unpack_from(">III", blob, 0x00)
    loop_flag, fmt = struct.unpack_from(">HH", blob, 0x0C)
    start, end, _cur = struct.unpack_from(">III", blob, 0x10)
    if fmt != 0:
        raise ValueError("unsupported .dsp format %d (only ADPCM = 0)" % fmt)
    if nib != nibbles_for(n):
        raise ValueError("nibble count %d does not match %d samples (expected %d)" % (nib, n, nibbles_for(n)))
    coefs = list(struct.unpack_from(">16h", blob, 0x1C))
    h1, h2 = struct.unpack_from(">hh", blob, 0x40)
    loop = None
    if loop_flag:
        def to_sample(addr):
            frame, within = divmod(addr, 16)
            if within < 2:
                raise ValueError("loop address %d points at a frame header" % addr)
            return frame * FRAME_SAMPLES + within - 2
        loop = (to_sample(start), to_sample(end))
    return {"sample_rate": rate, "num_samples": n, "coefs": coefs,
            "data": blob[DSP_HEADER_SIZE:DSP_HEADER_SIZE + (nib + 1) // 2],
            "loop": loop, "hist1": h1, "hist2": h2}


def pcm_to_dsp(pcm, sample_rate, loop=None, thorough=False):
    """Convenience: mono samples -> complete .dsp file bytes."""
    coefs, data, recon = encode(pcm, thorough=thorough)
    return build_dsp(sample_rate, len(pcm), coefs, data, loop=loop, recon=recon)


def dsp_to_pcm(blob):
    d = parse_dsp(blob)
    return d["sample_rate"], decode(d["data"], d["coefs"], d["num_samples"], d["hist1"], d["hist2"])


def snr_db(ref, test):
    se = sum((a - b) ** 2 for a, b in zip(ref, test))
    sig = sum(a * a for a in ref)
    if se == 0:
        return float("inf")
    if sig == 0:
        return float("-inf")
    return 10 * math.log10(sig / se)


# ---------------------------------------------------------------- CLI
def _main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 2
    cmd = argv[1]
    try:
        if cmd == "wav2dsp" and len(argv) >= 4:
            opts, rest, thorough = {}, argv[4:], False
            while rest:
                if rest[0] == "--thorough":
                    thorough, rest = True, rest[1:]
                    continue
                if rest[0] not in ("--rate", "--loop-start", "--loop-end") or len(rest) < 2:
                    raise ValueError("bad option %r" % rest[0])
                opts[rest[0]] = int(rest[1])
                rest = rest[2:]
            if ("--loop-start" in opts) != ("--loop-end" in opts):
                raise ValueError("give both --loop-start and --loop-end")
            rate, chans = read_wav(argv[2])
            dst_rate = opts.get("--rate", rate)
            loop = (opts["--loop-start"], opts["--loop-end"]) if "--loop-start" in opts else None
            for c, pcm in enumerate(chans):
                pcm = resample(pcm, rate, dst_rate)
                name = argv[3] + (".dsp" if len(chans) == 1 else "_%d.dsp" % c)
                with open(name, "wb") as f:
                    f.write(pcm_to_dsp(pcm, dst_rate, loop, thorough))
                print("wrote %s (%d samples at %d Hz)" % (name, len(pcm), dst_rate))
            return 0
        if cmd == "dsp2wav" and len(argv) == 4:
            with open(argv[2], "rb") as f:
                rate, pcm = dsp_to_pcm(f.read())
            write_wav(argv[3], rate, [pcm])
            print("wrote %s (%d samples at %d Hz)" % (argv[3], len(pcm), rate))
            return 0
        if cmd == "info" and len(argv) == 3:
            with open(argv[2], "rb") as f:
                d = parse_dsp(f.read())
            print("%d samples, %d Hz, %.2f s, loop=%s" % (d["num_samples"], d["sample_rate"],
                  d["num_samples"] / float(d["sample_rate"]), d["loop"]))
            print("coefs:", d["coefs"])
            return 0
    except (ValueError, OSError, wave.Error, struct.error) as e:
        print("error: %s" % e, file=sys.stderr)
        return 1
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(_main(sys.argv))
