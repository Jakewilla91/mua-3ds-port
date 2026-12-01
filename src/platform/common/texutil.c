#include "platform/texutil.h"

int plat_tex_morton8(int x, int y)
{
    return (x & 1) | ((y & 1) << 1) | ((x & 2) << 1) | ((y & 2) << 2) | ((x & 4) << 2) | ((y & 4) << 3);
}

size_t plat_tex_rgba8_bytes(int w, int h)
{
    if (w <= 0 || h <= 0 || w > 1024 || h > 1024 || (w % 8) || (h % 8)) return 0;
    return (size_t)w * (size_t)h * 4u;
}

bool plat_tex_tile_rgba8(const uint8_t* rgba, int w, int h, uint8_t* dst)
{
    if (!rgba || !dst || !plat_tex_rgba8_bytes(w, h)) return false;
    int tiles_x = w / 8;
    for (int y = 0; y < h; y++) {
        int row = y;                               /* top row first (see texutil.h) */
        for (int x = 0; x < w; x++) {
            int tile = (row / 8) * tiles_x + (x / 8);
            int idx  = tile * 64 + plat_tex_morton8(x % 8, row % 8);
            const uint8_t* s = rgba + ((size_t)y * w + x) * 4;
            uint8_t* d = dst + (size_t)idx * 4;
            d[0] = s[3];                           /* A */
            d[1] = s[2];                           /* B */
            d[2] = s[1];                           /* G */
            d[3] = s[0];                           /* R */
        }
    }
    return true;
}
