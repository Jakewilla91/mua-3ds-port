#!/usr/bin/env bash
# Compile-only check of every 3DS-side source file with devkitARM.
# Catches API/signature errors in the n3ds backends without needing the shader
# build, romfs or linking. Needs DEVKITARM and DEVKITPRO (the devkitpro/devkitarm
# Docker image sets both). Exits non-zero on the first failing file.
set -euo pipefail
cd "$(dirname "$0")/.."

: "${DEVKITPRO:?DEVKITPRO not set (use the devkitpro/devkitarm image or install devkitPro)}"
: "${DEVKITARM:=$DEVKITPRO/devkitARM}"
CC="$DEVKITARM/bin/arm-none-eabi-gcc"
[ -x "$CC" ] || { echo "no compiler at $CC" >&2; exit 2; }

OUT="${1:-build-3ds-check}"
mkdir -p "$OUT"

# Generated shader headers (same steps as the Makefile) so shader_n3ds.c can include them.
for pica in shaders/*.v.pica; do
  name="$(basename "$pica" .v.pica)"
  "$DEVKITPRO/tools/bin/picasso" -o "$OUT/$name.shbin" "$pica"
  "$DEVKITPRO/tools/bin/bin2s" -a 4 -H "$OUT/${name}_shbin.h" "$OUT/$name.shbin" > "$OUT/$name.shbin.s"
  echo "ok    $pica (assembled)"
done

ARCH="-march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft"
FLAGS="-std=gnu11 -Wall -Wextra -O2 -mword-relocations -ffunction-sections $ARCH -D__3DS__ \
  -Iinclude -I$OUT -Isrc/platform/n3ds -I$DEVKITPRO/libctru/include -I$DEVKITPRO/portlibs/3ds/include"

fail=0
for f in src/main.c src/game/*.c src/net/*.c src/platform/common/*.c src/platform/n3ds/*.c; do
  o="$OUT/$(echo "$f" | tr '/' '_').o"
  if $CC $FLAGS -c "$f" -o "$o"; then echo "ok    $f"; else echo "FAIL  $f"; fail=1; fi
done
exit $fail
