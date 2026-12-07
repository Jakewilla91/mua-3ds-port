# MUA Wii -> 3DS Port (skeleton)

A stub-first project layout for porting decompiled game logic from a Wii title
to Nintendo 3DS. It contains NO game code, assets, or binaries. Those come from
your rights holder (see docs/RIGHTS_CHECKLIST.md) and stay out of version control.

## Layout

| Path | Purpose |
|------|---------|
| `src/game/` | Decompiled / reconstructed game logic. Platform-independent. Only talks to `include/platform/*.h`. |
| `include/platform/` | The platform interface: graphics, input, audio, filesystem, system. |
| `src/platform/host/` | Headless PC backend. Lets the game logic boot and be tested with no 3DS. |
| `src/platform/common/` | Portable code shared by both backends: TEV combiner classifier, mesh helpers (`meshutil.c`: quad/fan/strip to triangles, split by vertex count). |
| `src/platform/n3ds/` | 3DS backend (libctru, citro3d, ndsp). Stubs with TODOs. |
| `tools/assetconv/` | Offline asset conversion. `wiitex.py` decodes Wii GX textures (all standard formats + TPL files) to RGBA8/PNG; run its tests with `python3 tools/assetconv/test_wiitex.py`. `etc1.py` encodes RGBA8 to 3DS ETC1/ETC1A4 (tests: `python3 tools/assetconv/test_etc1.py`). `dspadpcm.py` is a Wii/3DS DSP-ADPCM codec with resampler, WAV I/O and a mono `.dsp` reader/writer (tests: `python3 tools/assetconv/test_dspadpcm.py`); its header layout is from memory and unchecked against real files. `pica_tile.py` tiles uncompressed formats (RGBA8, RGB8, RGBA4, RGB565, LA8, L8, A8, LA4, L4, A4) into the 3DS layout (tests: `python3 tools/assetconv/test_pica_tile.py`; checked against the C runtime helper); RGBA8, the other nine uncompressed formats and ETC1 were all checked on screen in Azahar (not on real hardware). `assetconv.py` has the default Wii-to-3DS format policy (`choose_3ds_format`, `convert_for_3ds`). ETC1's 3DS layout was checked on Azahar, not on hardware: run `python3 tools/assetconv/etc1.py testpattern <dir>` and check the result renders upright. |
| Lockstep barrier (`include/platform/vi.h`, `include/net/lockstep.h`) | `VIWaitForRetrace()` blocks until every player's input for the next frame is known; host-sequenced, 2-4 players, state-hash desync check. Tested over a simulated network; not yet connected to sockets. Needs a deterministic game. See `docs/NETPLAY_DESIGN.md` section 13. |
| Remote players 2-4 (`include/platform/netpad.h`) | UDP controller packets (host/client roles) feeding `plat_input_poll_player()`; codec, config and runtime unit-tested over loopback; 3DS SOC backend `netio_n3ds.c` unrun. See `docs/NETPAD.md`. |
| GX lighting, fog, texture matrices, KONST, combiner registers (`docs/GFX_MAPPING.md`) | Per-vertex lighting + texture matrices in the vertex shader, depth-table fog, GX TEV lowered to PICA stages (`tevlower.c`, equivalence-tested on random programs). Shader and citro3d calls compile in CI, unrun; probe on bottom-screen page 3. |
| TEV multipass (`docs/GFX_MAPPING.md`) | Programs beyond one PICA pass (stages, live registers, textures) are split into a chain of passes through offscreen targets (`tevpass.c`, planner and executor tested against the GX evaluator; 3DS side compiled in CI, never run). Probe: bottom-screen page 4. |
| **REMINDER: test screen copy** | `plat_gfx_copy_screen_to_texture` (`docs/GFX_MAPPING.md`, Screen copy) is written and host-tested but has never run. When you can: build the CI `.3dsx`, run it in Azahar, press A four times to reach bottom-screen page 5, and check that the right 128x128 square is identical to the left one (4x4 cells, red cell top-left, bar lower right; same orientation, no shifted rows), that the small copy below it shows the left square's lower-right quarter (2x2 cells, no red cell, bar over its left three quarters), and that there is no red bar along the bottom. If it is upside down or from the wrong rows, flip `N3DS_PASS_FLIP_V` in `gfx_n3ds.c`; if nothing shows, suspect the `TextureCopy` flags/units. Remove this row once checked. |
| Audio (`include/platform/audio.h`) | Sounds, generation-checked voice handles, priority stealing, buses, pan/pitch, streaming via reader callback. Shared logic in `src/platform/common/audiocommon.c` (unit-tested); host backend in `audio_host.c` (tested); NDSP backend `audio_n3ds.c` is uncompiled and unverified, see `docs/AUDIO_MAPPING.md`. |
| `assets_in/` | Original assets. Git-ignored. Never commit. |
| `assets_out/` | Converted assets for 3DS. Git-ignored. |
| `docs/` | Plan, rights checklist, graphics mapping, audio mapping, build/CI. |

## Builds

Everything that runs on a plain Linux box: `scripts/check.sh` (Python tests, `-Werror` build, ctest, ASan/UBSan). 3DS compile check: `scripts/docker-3ds.sh`. CI workflow and known gaps: `docs/BUILD.md`.

Host (PC, milestone 1):

    cmake -S . -B build-host && cmake --build build-host && ./build-host/mua_host

3DS (needs devkitPro with devkitARM, libctru, citro3d; see Makefile):

    make            # produces .3dsx for testing
    # .cia packaging via makerom/bannertool once the .3dsx runs; see docs/PLAN.md

## Rules of the road

- `src/game/` must never include 3DS or Wii headers. Everything goes through `platform/`.
- Wii is big-endian, 3DS is little-endian. Convert data offline in `tools/assetconv`, not at runtime.
- Target New 3DS first (804 MHz, more RAM). Treat original 3DS as a later stretch goal.
