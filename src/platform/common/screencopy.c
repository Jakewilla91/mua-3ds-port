#include "platform/screencopy.h"

bool plat_screencopy_valid(int screen_w, int x, int y, int w, int h)
{
    if ((screen_w != 400 && screen_w != 320) || ((x | y | w | h) & 7)) return false;
    if (x < 0 || y < 0 || w < 8 || h < 8 || w > PLAT_SCREENCOPY_MAX || h > PLAT_SCREENCOPY_MAX) return false;
    return x + w <= screen_w && y + h <= 240;
}

void plat_screencopy_window(int screen_w, float lx, float ly_down, float* wx, float* wy)
{
    *wx = 240.0f - ly_down;
    *wy = (float)screen_w - lx;
}

void plat_screencopy_uv(int screen_w, int x, int y, int w, int h, float tx, float ty, float* u, float* v)
{
    float wx, wy;
    plat_screencopy_window(screen_w, (float)x + tx * (float)w, (float)y + (1.0f - ty) * (float)h, &wx, &wy);
    *u = wx / 256.0f;
    *v = wy / 512.0f;
}
