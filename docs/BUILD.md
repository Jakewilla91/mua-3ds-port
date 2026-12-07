# Build and test

## One command (Linux/macOS, no devkitPro needed)

    scripts/check.sh

Runs, in order: the Python converter test suites, a host build with `-Werror`, ctest, then the
same build under ASan + UBSan (`-fno-sanitize-recover`, so any finding fails). It exits
non-zero on the first failure. If devkitARM is installed it also runs the 3DS compile check;
use `--no-3ds` to skip it.

Gate sanity check (done once by hand): an injected logic bug in `audiocommon.c` made it exit 8,
an injected compiler warning made it exit 2, and the clean tree exits 0.

## 3DS compile check

    scripts/docker-3ds.sh          # needs Docker + network for the first image pull
    # or, with devkitPro installed:  scripts/compile_3ds.sh

Compiles every file in `src/main.c`, `src/game`, `src/platform/common` and `src/platform/n3ds`
with `arm-none-eabi-gcc` against the real libctru/citro3d headers. No link, no shader build, no
romfs. This is the first real test of `audio_n3ds.c`, `gfx_n3ds.c` and `platform_n3ds.c`, which
so far have only been syntax-checked against stub headers written from memory. Expect compile
errors on the first run; they are the point.

## CI (`.github/workflows/ci.yml`)

| Job | Runs | Blocks merge? |
|---|---|---|
| `host` | `scripts/check.sh --no-3ds` | yes |
| `n3ds-compile` | `scripts/compile_3ds.sh` in `devkitpro/devkitarm` | yes |
| `n3ds-link` | `make`: picasso shader, link, `.smdh`, `.3dsx` (uploaded as artifact `mua3ds-3dsx`) | yes |

All three pass as of the last push. That shows the 3DS code compiles and links against the
real libctru/citro3d and that `shaders/vshader.v.pica` assembles. It does **not** show that
anything runs.

## Shader build

`shaders/*.v.pica` -> `picasso` -> `.shbin` -> `bin2s` -> assembly + `<name>_shbin.h`, linked
in and loaded by `src/platform/n3ds/shader_n3ds.c`. Add a shader by dropping in another
`.v.pica`; the Makefile picks it up.

## Known gaps

- **Status record (the other docs point here).** CI compiles and links the whole 3DS build (`n3ds-compile`,
  `n3ds-link`); the host build runs all tests under sanitizers. Nothing has run on real hardware.
  - *Seen working in Azahar (reported by the project owner):* startup, clear colors on both screens, the test
    triangle (shader, mesh path, combiner, texture bind), vertex colors, the depth/cull probe, the texture-format
    grid, and audio (PCM beep, ADPCM, looping and streamed sounds, heard by ear, with `dspfirm.cdc` on the SD card).
  - *Compiled in CI, never run anywhere:* per-vertex lighting, texture matrices, fog table, the lowered combiner
    (registers, buffer, KONST constants, alpha operands), the 5-attribute vertex format and its shader, the resource
    failure paths in `plat_init`, the SOC sockets. Probe: bottom-screen page 3 (press A twice); multipass: page 4 (press A three times).
    *Seen working in Azahar (reported by the project owner; hardware untested):* `plat_gfx_copy_screen_to_texture` (three queued steps, see `docs/GFX_MAPPING.md`), probe bottom-screen page 5 (press A four times; the expected look is in the header of `src/game/gfx_probe.c`). The first run found two bugs, since fixed: copies shared one vertex buffer, and the page left its combiner set.
  - *Seen working in Azahar, second round (reported by the project owner):* probe page 3 after the sphere winding fix
    (lit spheres, fog, checker quads), and probe page 4: every single-pass / multipass pair matched. Page 4 had no
    description of its absolute look at first; the expected look is written in the header of `src/game/gfx_probe.c`
    and the project owner then confirmed page 4 looks as described.
  - *Still unverified even in Azahar:* the projection rotation with a real perspective matrix, viewport/scissor
    rotation, tiled layouts beyond the probe formats, and everything on real hardware (Azahar's NDSP and GPU are not
    proof for a console).
- **Not implemented in `gfx_n3ds.c`:** stereo, mipmaps, line/point
  primitives. Combiner programs that do not fit one pass are run as several passes (`docs/GFX_MAPPING.md`, Multipass; never
  run on a GPU). Still rejected with an error: multiply-subtract, two unrelated constants in one stage, and programs that
  need two independent earlier results in one pass.
- **Save files** (`include/platform/savefile.h`, shared by both backends, unit-tested on the host incl. ASan/UBSan): slot names are
  1-32 characters of `A-Za-z0-9_-` (anything else is refused, so a slot can never leave the save directory); a save is a
  16-byte header (magic, version, length, CRC-32) plus the payload; writes go to `<file>.tmp`, are read back and verified, then swapped in with
  the old file kept as `<file>.bak` until the swap is done (the SD card's `rename` does not replace a file), and a read falls back to the `.bak` when the main
  file is missing or corrupt. A file without a valid container is **not** a save: a damaged magic header is reported as corrupt (never reinterpreted as an old raw save), so the `.bak` is used. Raw (pre-format) files are accepted only for slots that opt in (`plat_save_slot_allows_raw`, currently only the hand-edited `netpad` config), or through the explicit one-shot `plat_savefile_import_raw(path, expected_size)`, which refuses a wrong size or a damaged container, keeps the original as `<file>.legacy`, and writes the container. Residual risk: a container that is both truncated and has its magic destroyed looks raw; strict slots still refuse it, and raw-allowed slots must validate what they parse. A save larger than the caller's buffer is
  refused, never truncated. Not done: real save-data archive integration for `.cia` builds, and nothing has run on the SD card (the
  swap sequence is tested with a rename that refuses to replace, which is the documented SD behavior, not a measurement).
- **Hostile-network tests:** `tests/impair.h` is the shared impairment model (independent and burst loss, duplication, jitter, deliberate
  reordering, corruption, truncation, scheduled outages; a switched-off feature draws no random numbers, so older tests keep their sequences).
  It drives `tests/simlink.c` (session and lockstep: recovery from bursts, reordering, 1.5-2 s outages one-way and two-way, a permanent outage
  ending in `LS_FAILED` within bounded time) and `tests/netio_sim.c` (an in-memory `plat_netio_*` with virtual time, for netpad:
  `tests/test_netpad_lossy.c`). Results and measurements: `docs/NETPAD.md`. **Finding:** the session datagrams have no checksum or MAC, so
  a corrupted datagram can be accepted; in the lockstep tests every corrupting run ended in a DETECTED desync (the state-hash check stops
  the game, nothing diverges silently), and truncation alone is always caught. A per-datagram CRC-32 would stop this at the cost of a
  wire-format change (not done; the owner has not decided, see `docs/NETPAD.md`, "Open option"). Nothing here has run on a real network.
- **Deterministic replay** (`include/net/replay.h`, `tests/test_replay.c`, the last four tests of `tests/test_lockstep.c`): a replay is the agreed input of every player for every frame plus the state hashes the session compared, in a small CRC-protected file (every truncation and every single-bit flip is refused, a header that lies about its frame count cannot make the loader allocate, and inputs no real pad produces are refused). Playback uses the same input conversion as the live game, so `down` (newly pressed buttons) is identical. What the tests establish, with the toy game: every machine records the same stream; running the game again from the recording with no network reproduces every frame's state; the recording and the states are IDENTICAL under a clean link, heavy loss with jitter, burst loss with reordering and duplicates, and long delays (the network changes when a frame runs, never what it computes); the same seed gives a byte-identical recording and identical traffic, so a failing seed can always be re-run; and `replay_first_divergence` pins a re-run whose state drifted to the first hashed frame at or after the drift. This proves the lockstep layer and the replay tooling, NOT that Marvel: Ultimate Alliance is deterministic: that needs the decompiled main loop (the decision gate in `docs/NETPLAY_DESIGN.md`). When it exists, record a session, replay it twice in separate processes and compare hashes with these functions. Nothing records replays from a real session yet (no game code calls `replay_add`).
- **Memory budget** (`include/platform/membudget.h`, shared, unit-tested): every texture, mesh, sound and stream-buffer allocation (linear heap)
  and every render target (VRAM) is booked by category with current / peak / allocation count / refusals. An optional per-pool budget
  (`plat_mem_set_budget`) makes an allocation fail like a full heap, so the failure paths are testable on the host; `plat_mem_balanced()` after teardown
  is a leak check (the probe's setup/teardown is tested with it). `plat_mem_log_report` prints it at the end of `plat_init` and at shutdown (the 3DS
  version adds the system's real free linear/VRAM). Sizes are what was asked for, not allocator overhead or page rounding; render targets are counted as
  pixels x 8 (RGBA8 + 24-bit depth/stencil; x 6 for the 16-bit-depth fallback). Not booked: the C heap, command buffers, DSP/GSP/romfs system
  allocations. Not measured on a console: how much the booked numbers differ from the real linear/VRAM use.
- **Arena allocator for per-level memory** (`include/platform/arena.h`, shared, unit-tested): one block per level, bump allocation, freed all at once by `plat_arena_reset` (level change) or back to a mark by `plat_arena_rewind` (a nested scope). Allocation never aborts: a full block returns NULL and counts `failed` / `failed_bytes` (how much too small it was); a size that would overflow is a failure, not a wrap. Freed bytes are overwritten with 0xDD, and poisoned in an AddressSanitizer build, so a use after reset crashes on the host. Marks from before a reset, or above the top, are refused; marks are otherwise stack discipline (rewinding below a live mark makes it dangling, the caller's job). It uses the C heap (or a caller buffer), so it is NOT booked in the membudget pools, which only cover linear heap and VRAM; textures, meshes and sounds stay in those. Not used by any game code yet (there is no level loader to hook it to): it is the allocator for the decompiled game's level data once that exists. The size of the level block on the 3DS is not decided; use `plat_arena_format_report` / `peak` to measure a real level before choosing one.
- **Level lifecycle** (`src/game/level.h`, `tests/test_level.c`): `level_begin(id, arena_bytes)` creates the level's arena and takes a baseline of the memory counters; the level allocates its data from `level_arena()` and creates textures and meshes with `level_texture_create` / `level_mesh_create`, which track them; `level_end()` destroys what is still alive, frees the arena, logs one line (arena use and peak, GPU pool peaks, what was freed at the end) and returns a `LevelReport`. `clean` is false if the counters are above the baseline afterwards (something created with `plat_gfx_*` directly was never destroyed; `leaked_bytes` says how much) or the level destroyed a handle it does not own. A resource that existed before the level may be freed during it without being a leak. An arena that was too small is not a leak but shows in `arena_failed` / `arena_failed_bytes`. One level at a time; start a level AFTER the persistent resources exist, or they count as leaks (game.c does this). The probe in `game.c` stands in for a level loader: each page change (`game_next_page`, what A does) ends one demo level and starts the next, with 64 actors in the arena and one level-owned texture; `test_resources` runs 200 changes and checks nothing grows or leaks (`game_level_leaks()`). The 64 KB demo arena size is a placeholder: real level sizes must come from measured peaks. Not tracked: C-heap memory outside the arena, audio sounds (they are booked, so a leak shows in the counters, but `level_*` has no sound wrapper yet).
- **Per-screen call order**: `begin_screen`, optional `clear`, then everything else. A clear after a draw/viewport call is ignored (see the comment above `activate_target`).
- **Texture data contract**: `plat_gfx_texture_create` wants native 3DS layout: 8x8 tiles in Z-order, rows stored top first, RGBA8 bytes in A,B,G,R order. Use `plat_tex_tile_rgba8` (platform/texutil.h) for RGBA8 or the ETC1 encoder for compressed data. On Azahar the tile order and byte order were right and the first "stored upside down" guess was wrong, now fixed in both. ETC1 itself has not been looked at on screen yet (`etc1.py testpattern`). **UV convention:** the platform interface uses GX texture coordinates (v = 0 at the TOP of an image). The 3DS samples with v = 0 at the bottom, so `plat_mesh_repack` flips v (v' = 1 - v) when it builds the canonical vertex; a texture matrix would see the flipped v. Verified on Azahar for uncompressed RGBA8 and ETC1 (tile order, byte order, row order, in-block pixel order); real hardware is untested.
- **Format probe** (bottom screen, press A to switch pages): a grid of the ten uncompressed formats from one test image, `tools/assetconv/gen_format_probe.py` documents what each cell should look like. All ten cells were checked in Azahar and matched, so the byte layouts in `pica_tile.py` are confirmed on that emulator; real hardware is still untested.
- **Alpha-only formats (A8, A4) sample as black**, RGB = 0 (seen on Azahar, not on hardware). They can only be used where the texture's color should be black or comes from elsewhere. A Wii intensity texture used as a mask over a WHITE or tinted surface needs LA8/LA4 (luminance 255 plus alpha), not A8/A4; `assetconv.choose_3ds_format` does not decide this per texture yet.
- **No `.cia` packaging**, no `.t3x` textures, no geometry shader.
- **Golden images come from a reference rasterizer, not from the GPU.** `tests/test_golden.c` draws the three probe pages with the host backend's software rasterizer (`src/platform/host/soft_raster.c`, off unless a test calls `host_gfx_enable_raster(true)`) and compares them with `tests/golden/*.ppm` (4 levels per channel, 0.3% of pixels beyond that). It also pins the rasterizer without stored files: a quad covers every pixel exactly once (top-left fill rule, checked with additive blending), edges on pixel centres follow the rule, near-plane clipping stops where the geometry says, scissor and viewport bound the output, nearest/linear/default-sampler and repeat/mirror/clamp behave, and every blend factor gives the expected value; and it checks, that a multipass program matches its single-pass twin and that a screen copy redrawn 1:1 is pixel identical. That catches regressions in the shared graphics code (lighting, fog, texture matrices, combiner lowering, multipass, screen copy, vertex repacking, tiling). It cannot tell whether the GPU agrees: pages 3 and 4 looked as described in Azahar, which is the only link. Not modelled: formats other than RGBA8 (they draw magenta), lines and points, mipmaps, stereo, the PICA's exact rounding and fog table. After an intended rendering change, run `MUA_GOLDEN_UPDATE=1 build/test_golden`, look at the new images, then commit them.
- **Measured coverage (gcov, all host tests, 2026-12-06): 98.2% of lines (3,614 of 3,679) in `src/`.** Measured by building with `--coverage -O0` in a separate directory, running `ctest`, and merging `gcov -j -b` output per source file; there is no CI job for it and the number is a snapshot, not a gate. Branch coverage is lower (typically 75-92%, and 57% in `netio_host.c`, 14% in `platform_host.c`): line coverage says a line ran, not that its outcomes were checked. Not covered, and why: `platform_host.c` (28%: console glue such as logging, time, input and save wiring, exercised only by the `mua_host` executable); `vi.c` lines 17-19 (the lockstep frame barrier polling the pad itself, which needs a lockstep session without a sample hook); the failure path of `plat_gfx_set_combiner` in `game_init` (no way to make that combiner fail); the refusal bar in `gfx_probe_render_copy`; enum `default:` branches that no valid input reaches; and some lines of the `host_gfx_report` / `host_audio_report` printing. The first measurement (96.4%) found real gaps that are now tested: rasterizer clipping, scissor, viewport, filtering, wrap and blend factors; `lockstep_input_from_plat` (clamping, NaN, touch); the pending-handshake eviction under a HELLO flood; the save-file rename-failure rollback; the memory report for bad releases. It also found a real rasterizer bug (shared edges and quad diagonals drawn twice), fixed with a top-left fill rule.
