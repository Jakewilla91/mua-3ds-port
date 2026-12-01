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

- **Never run.** No emulator or hardware test yet. Download the `mua3ds-3dsx` artifact from a
  CI run and try it in Azahar. Seen working in Azahar: startup, clear colors on both screens, the
  test triangle (shader, mesh path, combiner, texture bind), and the vertex color attribute. The
  projection rotation was fixed after the first run (see `shader_n3ds.c`). Still unverified:
  re-check the rotation with a real perspective matrix, the viewport/scissor rotation, depth
  convention, tiled texture layouts, and everything on real hardware.
- **Drawing is implemented but unrun**: meshes (repacked to one canonical vertex format by `plat_mesh_repack`, unit-tested on the host), textures, clear, viewport and scissor. Still TODO in `gfx_n3ds.c`: stereo, lighting, fog, KONST combiner colors, texture matrices, render-to-texture, mipmaps, line/point primitives.
- **Per-screen call order**: `begin_screen`, optional `clear`, then everything else. A clear after a draw/viewport call is ignored (see the comment above `activate_target`).
- **Texture data contract**: `plat_gfx_texture_create` wants native 3DS layout: 8x8 tiles in Z-order, rows stored top first, RGBA8 bytes in A,B,G,R order. Use `plat_tex_tile_rgba8` (platform/texutil.h) for RGBA8 or the ETC1 encoder for compressed data. On Azahar the tile order and byte order were right and the first "stored upside down" guess was wrong, now fixed in both. ETC1 itself has not been looked at on screen yet (`etc1.py testpattern`). **UV convention:** the platform interface uses GX texture coordinates (v = 0 at the TOP of an image). The 3DS samples with v = 0 at the bottom, so `plat_mesh_repack` flips v (v' = 1 - v) when it builds the canonical vertex; a texture matrix would see the flipped v. Verified on Azahar for uncompressed RGBA8 and ETC1 (tile order, byte order, row order, in-block pixel order); real hardware is untested.
- **Format probe** (bottom screen, press A to switch pages): a grid of the ten uncompressed formats from one test image, `tools/assetconv/gen_format_probe.py` documents what each cell should look like. All ten cells were checked in Azahar and matched, so the byte layouts in `pica_tile.py` are confirmed on that emulator; real hardware is still untested.
- **Alpha-only formats (A8, A4) sample as black**, RGB = 0 (seen on Azahar, not on hardware). They can only be used where the texture's color should be black or comes from elsewhere. A Wii intensity texture used as a mask over a WHITE or tinted surface needs LA8/LA4 (luminance 255 plus alpha), not A8/A4; `assetconv.choose_3ds_format` does not decide this per texture yet.
- **No `.cia` packaging**, no `.t3x` textures, no geometry shader.
- **No golden-image test** for the graphics path; the host backend is headless.
