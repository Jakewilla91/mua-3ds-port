#ifndef PLATFORM_TEXUTIL_H
#define PLATFORM_TEXUTIL_H

/* Texture layout helpers shared by every backend (src/platform/common/texutil.c).
 *
 * plat_gfx_texture_create wants data in the 3DS's native layout. These helpers turn an
 * ordinary top-down image into that layout, so game code and tools do not each have to
 * get it right.
 *
 * Layout for RGBA8. Checked on Azahar with the position-encoding image in game.c: the
 * tile/Morton order and the A,B,G,R byte order came out right. The first guess, that the
 * image is stored upside down, was WRONG (it appeared flipped), so rows are now stored top
 * first. The host tests prove the helper does what this comment says; only the on-screen
 * test says the comment is right, and only on one emulator.
 *   - rows are stored top first: the first row of data is the TOP row of the image
 *   - 8x8 pixel tiles, tiles in row-major order (top tile row first)
 *   - inside a tile, pixel (x, y) with x, y in 0..7 sits at the Morton (Z-order)
 *     index with x as the lowest bit:  x0 y0 x1 y1 x2 y2
 *   - each pixel is 4 bytes in memory order A, B, G, R
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Morton index of (x, y), both 0..7: x0 y0 x1 y1 x2 y2 from the low bit up. */
int plat_tex_morton8(int x, int y);

/* Bytes of native RGBA8 data for a w x h image (w and h multiples of 8). 0 if not. */
size_t plat_tex_rgba8_bytes(int w, int h);

/* Convert a linear top-down RGBA image (bytes R,G,B,A per pixel, row 0 = top) to the
 * native layout above. Hardware UV convention that goes with it (seen on Azahar): with
 * uv (0,0) at the bottom-left of a quad, the image appears upright. The platform interface
 * itself uses GX coordinates (v = 0 at the top); plat_mesh_repack flips v for the 3DS. w and h must be multiples of 8 (and at most 1024).
 * dst needs plat_tex_rgba8_bytes(w, h) bytes and must not overlap src.
 * Returns false (dst untouched) on bad sizes or NULL pointers. */
bool plat_tex_tile_rgba8(const uint8_t* rgba, int w, int h, uint8_t* dst);

#endif
