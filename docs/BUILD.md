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
| `n3ds-link` | `make` | **no** (`continue-on-error`) |

## Known gaps

- **Not run here.** The sandbox this was written in has no Docker daemon, no network and no
  devkitPro, so `compile_3ds.sh`, `docker-3ds.sh` and the workflow file have never executed.
  Only `check.sh` and the host build have been run. Treat the rest as unverified until the
  first CI run.
- **The Makefile cannot link yet.** It is a trimmed template without the pattern rules for
  `.3dsx`/`.smdh`/romfs. Copy the rules from the devkitPro `3ds-examples` template, then make
  the `n3ds-link` job blocking. The vertex shader (`.pica` to `.shbin`) is also still missing.
- **No emulator test.** Nothing launches the `.3dsx` in Azahar/Citra. Add a headless smoke run
  once a link succeeds.
- **No golden-image test** for the graphics path; the host backend is headless.
