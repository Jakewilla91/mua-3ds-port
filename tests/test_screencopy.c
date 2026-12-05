/* Screen copy: argument contract and the geometry that undoes the framebuffer rotation, plus the host backend's
 * validation (the same contract the 3DS backend enforces). */
#include "platform/platform.h"
#include "platform/screencopy.h"
#include "host_gfx.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
static bool near(float a, float b) { return fabsf(a - b) < 1e-4f; }

static void test_valid(void)
{
    CHECK(plat_screencopy_valid(400, 0, 0, 400 - 144, 240));      /* w > 256 */
    CHECK(!plat_screencopy_valid(400, 0, 0, 400, 240));
    CHECK(plat_screencopy_valid(400, 144, 0, 256, 240) == true);  /* right edge exactly */
    CHECK(!plat_screencopy_valid(400, 152, 0, 256, 8));           /* sticks out right */
    CHECK(plat_screencopy_valid(320, 64, 8, 256, 232));
    CHECK(!plat_screencopy_valid(320, 72, 8, 256, 8));            /* 72 + 256 > 320 */
    CHECK(!plat_screencopy_valid(400, 0, 232, 8, 16));            /* sticks out bottom */
    CHECK(!plat_screencopy_valid(400, 4, 0, 8, 8));               /* unaligned */
    CHECK(!plat_screencopy_valid(400, 0, 0, 12, 8));
    CHECK(!plat_screencopy_valid(400, 0, 0, 0, 8));
    CHECK(!plat_screencopy_valid(400, -8, 0, 8, 8));
    CHECK(!plat_screencopy_valid(400, 0, 0, 264, 8));             /* over the 256 limit */
    CHECK(!plat_screencopy_valid(123, 0, 0, 8, 8));               /* not a screen */
    CHECK(plat_screencopy_valid(400, 0, 0, 8, 8));
}

/* Landscape NDC (X, Y up) -> framebuffer NDC (Y, -X) (the vertex shader's rotation) -> window of a 240 x screen_w
 * viewport. Must equal plat_screencopy_window for the same point. */
static void test_rotation_matches_shader(void)
{
    for (int sw = 320; sw <= 400; sw += 80)
        for (int i = 0; i <= 16; i++)
            for (int j = 0; j <= 16; j++) {
                float X = -1.0f + 2.0f * (float)i / 16.0f, Y = -1.0f + 2.0f * (float)j / 16.0f;
                float fx = Y, fy = -X;
                float wx = (fx + 1.0f) * 0.5f * 240.0f, wy = (fy + 1.0f) * 0.5f * (float)sw;
                float lx = (X + 1.0f) * 0.5f * (float)sw, ly_down = (1.0f - Y) * 0.5f * 240.0f;
                float ax, ay;
                plat_screencopy_window(sw, lx, ly_down, &ax, &ay);
                CHECK(near(ax, wx) && near(ay, wy));
            }
}

static void test_uv_corners(void)
{
    float u, v;
    /* whole-width top-screen rectangle at the origin: top-left landscape corner = window (240, 400) */
    plat_screencopy_uv(400, 0, 0, 256, 240, 0, 1, &u, &v);          /* top-left of the rect */
    CHECK(near(u, 240.0f / 256.0f) && near(v, 400.0f / 512.0f));
    plat_screencopy_uv(400, 0, 0, 256, 240, 1, 0, &u, &v);          /* bottom-right: landscape (256, 240) */
    CHECK(near(u, 0.0f) && near(v, (400.0f - 256.0f) / 512.0f));
    /* 1:1 pixel scale: one rectangle pixel across = one texel down the v axis, one pixel down = one texel along u */
    float u0, v0, u1, v1, u2, v2;
    plat_screencopy_uv(320, 40, 16, 64, 32, 0, 1, &u0, &v0);
    plat_screencopy_uv(320, 40, 16, 64, 32, 1, 1, &u1, &v1);        /* 64 pixels right */
    plat_screencopy_uv(320, 40, 16, 64, 32, 0, 0, &u2, &v2);        /* 32 pixels down */
    CHECK(near(u1, u0) && near((v0 - v1) * 512.0f, 64.0f));
    CHECK(near(v2, v0));
    CHECK(near((u0 - u2) * 256.0f, 32.0f));                         /* down the rectangle = toward smaller u */
    /* every corner lands inside the framebuffer part of the target */
    for (int c = 0; c < 4; c++) {
        plat_screencopy_uv(400, 144, 8, 256, 232, (float)(c & 1), (float)(c >> 1), &u, &v);
        CHECK(u >= 0.0f && u <= 240.0f / 256.0f + 1e-6f && v >= 0.0f && v <= 400.0f / 512.0f + 1e-6f);
    }
}

static void test_host_backend(void)
{
    unsigned ok, bad;
    static unsigned char px[256 * 256 * 4];
    host_gfx_reset();
    PlatTexture t = plat_gfx_texture_create(px, 64, 32, PLAT_TEX_RGBA8, NULL);
    PlatTexture t16 = plat_gfx_texture_create(px, 64, 32, PLAT_TEX_RGB565, NULL);
    CHECK(t != PLAT_TEXTURE_NONE && t16 != PLAT_TEXTURE_NONE);

    CHECK(!plat_gfx_copy_screen_to_texture(t, 0, 0, 64, 32));       /* no screen begun */
    plat_gfx_begin_screen(SCREEN_TOP);
    CHECK(plat_gfx_copy_screen_to_texture(t, 0, 0, 64, 32));
    CHECK(plat_gfx_copy_screen_to_texture(t, 336, 208, 64, 32));    /* bottom-right corner of the top screen */
    CHECK(!plat_gfx_copy_screen_to_texture(t, 344, 208, 64, 32));
    plat_gfx_begin_screen(SCREEN_BOTTOM);
    CHECK(!plat_gfx_copy_screen_to_texture(t, 336, 208, 64, 32));   /* fits the top screen, not the bottom */
    CHECK(plat_gfx_copy_screen_to_texture(t, 256, 208, 64, 32));
    CHECK(!plat_gfx_copy_screen_to_texture(t, 0, 0, 64, 16));       /* size differs from the texture */
    CHECK(!plat_gfx_copy_screen_to_texture(t16, 0, 0, 64, 32));     /* not RGBA8 */
    CHECK(!plat_gfx_copy_screen_to_texture(PLAT_TEXTURE_NONE, 0, 0, 64, 32));
    CHECK(!plat_gfx_copy_screen_to_texture(999, 0, 0, 64, 32));
    plat_gfx_texture_destroy(t);
    CHECK(!plat_gfx_copy_screen_to_texture(t, 0, 0, 64, 32));       /* destroyed */
    plat_gfx_texture_destroy(t16);

    host_gfx_copy_stats(&ok, &bad);
    CHECK(ok == 3 && bad == 8);
}

int main(void)
{
    test_valid();
    test_rotation_matches_shader();
    test_uv_corners();
    test_host_backend();
    printf(fails ? "%d failure(s)\n" : "screencopy: all passed\n", fails);
    return fails != 0;
}
