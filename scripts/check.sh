#!/usr/bin/env bash
# One command for everything that can run on a plain Linux box:
#   Python converter tests, host build (-Werror), ctest, ASan/UBSan build + ctest.
# If devkitARM is available, also compiles the 3DS sources (scripts/compile_3ds.sh).
# Usage: scripts/check.sh [--no-3ds]
set -euo pipefail
cd "$(dirname "$0")/.."
root=$PWD
tmp="$(mktemp -d)"; trap 'rm -rf "$tmp"' EXIT

step() { printf '\n== %s ==\n' "$*"; }

step "Python converter tests"
for t in tools/assetconv/test_*.py tools/netpad/test_*.py; do
  printf '%s: ' "$t"; python3 -I "$t" 2>&1 | tail -1
done

step "Host build (-Werror) + ctest"
cmake -S . -B "$tmp/host" -DCMAKE_C_FLAGS="-Werror" >/dev/null
cmake --build "$tmp/host" -j >/dev/null
ctest --test-dir "$tmp/host" --output-on-failure
"$tmp/host/mua_host" | tail -4

step "ASan + UBSan build + ctest"
cmake -S . -B "$tmp/san" -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_C_FLAGS="-Werror -fsanitize=address,undefined,float-cast-overflow -fno-sanitize-recover=all -fno-omit-frame-pointer" >/dev/null
cmake --build "$tmp/san" -j >/dev/null
ctest --test-dir "$tmp/san" --output-on-failure

if [ "${1:-}" != "--no-3ds" ]; then
  if [ -n "${DEVKITPRO:-}" ] && [ -x "${DEVKITARM:-${DEVKITPRO}/devkitARM}/bin/arm-none-eabi-gcc" ]; then
    step "3DS compile-only"
    scripts/compile_3ds.sh "$tmp/3ds"
  else
    step "3DS compile-only: SKIPPED (no devkitARM here; run scripts/docker-3ds.sh)"
  fi
fi
echo; echo "all checks passed"
