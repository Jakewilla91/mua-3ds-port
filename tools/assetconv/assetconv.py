#!/usr/bin/env python3
"""Offline asset converter outline: Wii (big-endian) -> 3DS (little-endian).

Usage:
    python3 -I tools/assetconv/assetconv.py <in_dir> <out_dir>

Nothing here knows the game's real formats yet. As you reverse each format,
add a handler to HANDLERS keyed by file extension, and keep it a pure
bytes -> bytes function so it can be unit tested.
"""
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import etc1  # noqa: E402


def swap_u32_array(data: bytes) -> bytes:
    """Byte-swap a buffer of 32-bit values (big-endian -> little-endian)."""
    n = len(data) // 4
    return struct.pack("<%dI" % n, *struct.unpack(">%dI" % n, data[: n * 4])) + data[n * 4:]


def swap_f32_array(data: bytes) -> bytes:
    n = len(data) // 4
    return struct.pack("<%df" % n, *struct.unpack(">%df" % n, data[: n * 4])) + data[n * 4:]


def convert_texture(data: bytes) -> bytes:
    # The pipeline pieces exist: wiitex.decode_texture / parse_tpl (GX -> RGBA8)
    # and convert_decoded_texture() below (RGBA8 -> 3DS data). What is missing is
    # this entry point: it receives the raw bytes of the game's texture container,
    # whose layout is unknown until we have the real files.
    raise NotImplementedError("texture container format not known yet; see convert_decoded_texture()")


def convert_decoded_texture(rgba: bytes, w: int, h: int, alpha: str = "auto", quality: int = 1):
    """Decoded RGBA8 -> (3DS texture data, 'ETC1' | 'ETC1A4', width, height).

    Resizes to power-of-two dimensions within 3DS limits first. See etc1.py for
    the layout assumptions that still need checking on hardware.
    """
    return etc1.encode_for_3ds(rgba, w, h, alpha=alpha, quality=quality)


def convert_model(data: bytes) -> bytes:
    # TODO: parse vertex/index data, swap endianness, requantize attributes
    # to the formats the 3DS vertex shader will read, split meshes to fit
    # command-buffer and vertex-buffer limits.
    raise NotImplementedError("model conversion not implemented")


# Map file extensions to handlers once formats are known.
HANDLERS = {
    # ".tex": convert_texture,
    # ".mdl": convert_model,
}


def main(argv):
    if len(argv) != 3:
        print(__doc__)
        return 2
    in_dir, out_dir = argv[1], argv[2]
    converted = skipped = 0
    for root, _dirs, files in os.walk(in_dir):
        for name in files:
            ext = os.path.splitext(name)[1].lower()
            handler = HANDLERS.get(ext)
            if handler is None:
                skipped += 1
                continue
            src = os.path.join(root, name)
            rel = os.path.relpath(src, in_dir)
            dst = os.path.join(out_dir, rel)
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            with open(src, "rb") as f:
                out = handler(f.read())
            with open(dst, "wb") as f:
                f.write(out)
            converted += 1
    print("converted %d files, skipped %d (no handler)" % (converted, skipped))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
