# Audio mapping: Wii (AX / DSP) to 3DS (NDSP)

Interface: `include/platform/audio.h`. Shared logic: `src/platform/common/audiocommon.c`.
Backends: `src/platform/host/audio_host.c` (PC, simulated clock) and
`src/platform/n3ds/audio_n3ds.c` (NDSP).

## Status

| Part | State |
|---|---|
| Voice pool, stealing, handle checks, loop resolution, pan/volume math, sound and chunk validation | Written and unit-tested (host, sanitizers, mutation-checked) |
| Host backend | Written and tested; enforces the 3DS limits (24 voices, chunk size) and reports misuse |
| 3DS backend | **Never compiled against real libctru, never run.** Only syntax-checked against a stub header written from memory, which proves self-consistency and nothing else |
| `.dsp` header layout, ADPCM loop conventions | From memory, not checked against real files |

## Concept mapping

| Wii | 3DS | Notes |
|---|---|---|
| AX voices (up to 64) | NDSP channels (24) | Priority stealing in the voice pool. The game will need a priority per sound class |
| DSP-ADPCM (GC-ADPCM) | `NDSP_FORMAT_MONO_ADPCM` | Same codec family: 8-byte frames, 14 samples, 16 coefficients |
| PCM16 mono/stereo | `NDSP_FORMAT_*_PCM16` | Stereo PCM is a single channel with a stereo format |
| Per-voice volume + pan (AX mixer) | `ndspChnSetMix` | Equal-power pan computed in `plat_audio_pan_gains` |
| Sample rate / pitch | `ndspChnSetRate` | rate * pitch |
| Streamed music | Ring of wave buffers refilled in `plat_audio_update` | 3 buffers of 16 KiB; reader callback supplies chunks |

## Unverified items (check these first on real hardware or against headers)

1. **Mix layout.** The backend assumes `mix[0]`/`mix[1]` are main-output left/right. Confirm in the libctru docs.
2. **`ndspAdpcmData.index`.** Assumed to take the whole header byte (predictor << 4 | scale). It may expect only the predictor index.
3. **ADPCM state across queued buffers.** Streams pass `adpcm_data = NULL` for continuation chunks and assume NDSP carries decoder state. If it does not, audio will click or garble at every chunk boundary. Fix: have the converter emit a per-chunk state table and set `reset_state` on every chunk.
4. **Loop body state.** A looped sound with an intro is queued as two buffers; the second uses `adpcm_loop`. Whether NDSP re-applies that state when it wraps back is unknown. Wrapping may need the loop to be a separate looping buffer starting at the loop point (what the code does), but verify there is no click.
5. **Memory.** Sample data and stream chunks are allocated with `linearAlloc` and flushed with `DSP_FlushDataCache`. Confirm this is the required pairing.
6. **DSP firmware.** Observed on Azahar (DSP emulation set to HLE, no `dspfirm.cdc` supplied): `ndspInit()` returned `D880A7FA` and audio stayed off. I believe that code means the firmware file was not found and that the file belongs at `sdmc:/3ds/dspfirm.cdc`, but neither is confirmed by a source. `plat_init` passes the result to `n3ds_audio_set_available()`; while audio is unavailable, play and stream calls return `PLAT_VOICE_NONE` and log once, and the game keeps running silent. The firmware has to be dumped from a console you own (the DSP1 homebrew tool does this); it is Nintendo's file and is not in this repo. With the firmware supplied, the test beep (play path, PCM16 mono) was confirmed audible in Azahar. Still unexercised on any system: ADPCM voices, looping, streaming, bus volumes and real hardware.
7. **Emulators.** Citra-family emulators differ in NDSP accuracy; do not trust ADPCM behavior there as proof.

## Converter side (not started)

`tools/assetconv/dspadpcm.py` can decode and encode DSP-ADPCM and resample. What is missing is
the container: how the game's sound banks store coefficients, loop points and per-block
state is unknown until real game files are available. `PlatSoundDesc` is shaped to receive
whatever those turn out to be.
