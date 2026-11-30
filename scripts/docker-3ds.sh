#!/usr/bin/env bash
# Run the 3DS compile-only check inside the official devkitPro image.
# Requires Docker and network access to pull the image the first time.
set -euo pipefail
cd "$(dirname "$0")/.."
exec docker run --rm -v "$PWD":/work -w /work devkitpro/devkitarm:latest \
  bash scripts/compile_3ds.sh build-3ds-check
