#ifndef PLATFORM_SCREENCOPY_H
#define PLATFORM_SCREENCOPY_H
/* Shared by the backends' plat_gfx_copy_screen_to_texture: the argument contract and the geometry that undoes the
 * framebuffer's 90 degree rotation. Pure functions, tested on the host (tests/test_screencopy.c). */
#include <stdbool.h>

#define PLAT_SCREENCOPY_MAX 256     /* largest rectangle side: the offscreen targets are 256 wide */

/* Landscape screen sizes: top 400x240, bottom 320x240. `screen_w` is that width (400 or 320). Rectangle origin is the
 * top-left, y down. True when x, y, w, h are all multiples of 8, w and h are 8..256 and the rectangle is inside. */
bool plat_screencopy_valid(int screen_w, int x, int y, int w, int h);

/* Landscape pixel position (lx right, ly_down down, continuous) -> window position in the rotated framebuffer
 * (240 wide, screen_w tall, window y up): wx = 240 - ly_down, wy = screen_w - lx. Same as the vertex shader's
 * clip rotation (x, y) -> (y, -x) followed by the viewport. */
void plat_screencopy_window(int screen_w, float lx, float ly_down, float* wx, float* wy);

/* Texture coordinates (u, v), v with window y growing, in a 256x512 offscreen target that holds the framebuffer in
 * its last screen_w rows, for the corner (tx, ty) of the rectangle (fractions across and UP, 0..1). */
void plat_screencopy_uv(int screen_w, int x, int y, int w, int h, float tx, float ty, float* u, float* v);

#endif
