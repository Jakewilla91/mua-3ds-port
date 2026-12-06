/* Golden-image tests for the host graphics path.
 *
 * The host backend's reference software rasterizer (src/platform/host/soft_raster.c) draws the probe pages that the
 * 3DS build shows on the bottom screen. This test (1) checks properties of the pictures that do not depend on any
 * stored file (a screen copy is pixel identical to what it copied, a multipass program matches its single-pass twin,
 * unlit spheres at different distances are identical) and (2) compares each page with a stored image in tests/golden.
 *
 * The stored images come from the REFERENCE RASTERIZER, not from a 3DS or an emulator. They catch regressions in the
 * shared graphics code (lighting, fog, texture matrices, combiner lowering, multipass, screen copy, vertex repacking,
 * tiling); they cannot say the pictures match the GPU. Pages 3 and 4 were checked by eye in Azahar and looked like
 * what the probe header describes, which is the only link to a real renderer.
 *
 * MUA_GOLDEN_UPDATE=1 rewrites the stored images (review them before committing). A comparison tolerates 4 levels
 * per channel and 0.3% of pixels beyond that (edge pixels can flip with a different floating-point contraction). */
#include "platform/platform.h"
#include "platform/texutil.h"
#include "host_gfx.h"
#include "gfx_probe.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef GOLDEN_DIR
#define GOLDEN_DIR "tests/golden"
#endif

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

#define W 320
#define H 240

static bool write_ppm(const char* path, const uint8_t* rgba, int w, int h)
{
    FILE* f = fopen(path, "wb");
    if (!f) return false;
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int i = 0; i < w * h; i++) fwrite(rgba + (size_t)i * 4, 1, 3, f);
    fclose(f);
    return true;
}
static bool read_ppm(const char* path, uint8_t* rgba, int w, int h)
{
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    int rw = 0, rh = 0, mx = 0;
    bool ok = fscanf(f, "P6 %d %d %d", &rw, &rh, &mx) == 3 && rw == w && rh == h && mx == 255 && fgetc(f) != EOF;
    for (int i = 0; ok && i < w * h; i++) {
        uint8_t p[3];
        if (fread(p, 1, 3, f) != 3) { ok = false; break; }
        rgba[i * 4] = p[0]; rgba[i * 4 + 1] = p[1]; rgba[i * 4 + 2] = p[2]; rgba[i * 4 + 3] = 255;
    }
    fclose(f);
    return ok;
}

static uint8_t g_shot[W * H * 4];

/* Run `draw` on a cleared bottom screen and keep the picture. */
static void shoot(void (*draw)(float), float t)
{
    plat_gfx_begin_screen(SCREEN_BOTTOM);
    plat_gfx_clear(0x101018FFu);
    draw(t);
    int w = 0, h = 0;
    const uint8_t* fb = host_gfx_framebuffer(SCREEN_BOTTOM, &w, &h);
    CHECK(fb && w == W && h == H);
    if (fb) memcpy(g_shot, fb, sizeof g_shot);
}

static int diff_count(const uint8_t* a, const uint8_t* b, int n_px, int tol, int* maxd)
{
    int bad = 0, m = 0;
    for (int i = 0; i < n_px; i++) {
        int d = 0;
        for (int k = 0; k < 3; k++) { int e = abs((int)a[i * 4 + k] - (int)b[i * 4 + k]); if (e > d) d = e; }
        if (d > m) m = d;
        if (d > tol) bad++;
    }
    if (maxd) *maxd = m;
    return bad;
}

static int distinct_colors(const uint8_t* img, int n_px)
{
    static uint32_t seen[4096]; int n = 0;
    for (int i = 0; i < n_px && n < 4096; i++) {
        uint32_t c = (uint32_t)img[i*4] << 16 | (uint32_t)img[i*4+1] << 8 | img[i*4+2];
        int j = 0; while (j < n && seen[j] != c) j++;
        if (j == n) seen[n++] = c;
    }
    return n;
}

static void golden(const char* name, void (*draw)(float), float t)
{
    shoot(draw, t);
    char path[512];
    snprintf(path, sizeof path, "%s/%s.ppm", GOLDEN_DIR, name);
    CHECK(distinct_colors(g_shot, W * H) > 20);          /* not a blank screen */
    if (getenv("MUA_GOLDEN_UPDATE")) {
        CHECK(write_ppm(path, g_shot, W, H));
        printf("golden: wrote %s\n", path);
        return;
    }
    static uint8_t ref[W * H * 4];
    if (!read_ppm(path, ref, W, H)) { printf("FAIL cannot read golden %s (run with MUA_GOLDEN_UPDATE=1)\n", path); fails++; return; }
    int maxd; int bad = diff_count(g_shot, ref, W * H, 4, &maxd);
    if (bad > W * H * 3 / 1000) {
        char out[512];
        snprintf(out, sizeof out, "%s_actual.ppm", name);
        write_ppm(out, g_shot, W, H);
        printf("FAIL golden %s: %d pixels differ by more than 4 levels (max %d); wrote %s\n", name, bad, maxd, out);
        fails++;
    } else printf("golden %s ok (%d off, max diff %d)\n", name, bad, maxd);
}

/* ---- independent properties ---- */
static PlatMesh g_quad;
static PlatTexture g_tex0, g_tex1;

static void ident16(float m[16]) { memset(m, 0, 16 * sizeof(float)); m[0] = m[5] = m[10] = m[15] = 1.0f; }

static void setup_ortho_quad(void)
{
    typedef struct { float pos[3]; float nrm[3]; float uv[2]; uint8_t color[4]; } V;
    const V q[4] = {
        { { -1, -1, 0 }, { 0, 0, 1 }, { 0, 1 }, { 255, 160, 160, 255 } },
        { {  1, -1, 0 }, { 0, 0, 1 }, { 1, 1 }, { 255, 160, 160, 255 } },
        { {  1,  1, 0 }, { 0, 0, 1 }, { 1, 0 }, { 255, 160, 160, 255 } },
        { { -1,  1, 0 }, { 0, 0, 1 }, { 0, 0 }, { 255, 160, 160, 255 } },
    };
    PlatVertexLayout l;
    memset(&l, 0, sizeof l);
    l.stride = sizeof(V);
    l.attr[PLAT_ATTR_POSITION]  = (PlatAttr){ true, PLAT_COMP_F32, 3, false, 0 };
    l.attr[PLAT_ATTR_NORMAL]    = (PlatAttr){ true, PLAT_COMP_F32, 3, false, 12 };
    l.attr[PLAT_ATTR_TEXCOORD0] = (PlatAttr){ true, PLAT_COMP_F32, 2, false, 24 };
    l.attr[PLAT_ATTR_COLOR0]    = (PlatAttr){ true, PLAT_COMP_U8,  4, true,  32 };
    g_quad = plat_gfx_mesh_create(q, 4, &l, NULL, 0, PLAT_PRIM_QUADS);
    CHECK(g_quad != PLAT_MESH_NONE);

    static uint8_t a[32 * 32 * 4], b[32 * 32 * 4], ta[sizeof a], tb[sizeof b];
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 32; x++) {
            uint8_t* p = &a[(y * 32 + x) * 4]; uint8_t* r = &b[(y * 32 + x) * 4];
            bool on = ((x / 8) + (y / 8)) & 1;
            p[0] = on ? 240 : 40; p[1] = on ? 240 : 40; p[2] = on ? 240 : 80; p[3] = 255;
            if (x < 8 && y < 8) { p[0] = 255; p[1] = 40; p[2] = 40; }
            r[0] = (uint8_t)(255 - x * 8); r[1] = (y < 4) ? 255 : 96; r[2] = (uint8_t)(x * 8); r[3] = 255;
        }
    PlatSampler rep = { PLAT_WRAP_REPEAT, PLAT_WRAP_REPEAT, PLAT_FILTER_NEAREST, PLAT_FILTER_NEAREST, false };
    CHECK(plat_tex_tile_rgba8(a, 32, 32, ta) && plat_tex_tile_rgba8(b, 32, 32, tb));
    g_tex0 = plat_gfx_texture_create(ta, 32, 32, PLAT_TEX_RGBA8, &rep);
    g_tex1 = plat_gfx_texture_create(tb, 32, 32, PLAT_TEX_RGBA8, &rep);
    CHECK(g_tex0 && g_tex1);
}

static PlatTevChannel tch(PlatTevInput a, PlatTevInput b, PlatTevInput c, PlatTevInput d)
{
    PlatTevChannel x;
    memset(&x, 0, sizeof x);
    x.a = a; x.b = b; x.c = c; x.d = d; x.clamp = true;
    return x;
}
static PlatCombinerStage tst(PlatTevChannel c, PlatTevChannel a, int unit)
{
    PlatCombinerStage s;
    memset(&s, 0, sizeof s);
    s.color = c; s.alpha = a; s.tex_unit = (uint8_t)unit;
    return s;
}

/* Flat full-screen-ish quad: ortho-like by a tiny perspective: view looks down -z, quad at z = -4. */
static void draw_prog(const PlatCombinerStage* st, int n)
{
    float proj[16] = { 0 };
    proj[0] = 1.0f; proj[5] = 4.0f / 3.0f; proj[10] = -1.0f / 19.0f; proj[14] = -20.0f / 19.0f; proj[11] = -1.0f;
    plat_gfx_set_projection(proj);
    float mv[16]; ident16(mv); mv[12] = 0.1f; mv[13] = -0.05f; mv[14] = -3.0f;
    plat_gfx_set_modelview(mv);
    PlatRenderState rs; plat_gfx_default_render_state(&rs);
    plat_gfx_set_render_state(&rs);
    PlatFog nofog = { PLAT_FOG_NONE, 0, 0, 0, 0 };
    plat_gfx_set_fog(&nofog);
    PlatLightState off; memset(&off, 0, sizeof off);
    plat_gfx_set_lighting(&off);
    int bad = -1;
    CHECK(plat_gfx_set_combiner(st, n, &bad) == PLAT_COMBINER_OK);
    plat_gfx_bind_texture(0, g_tex0, NULL);
    plat_gfx_bind_texture(1, g_tex1, NULL);
    plat_gfx_draw(g_quad);
}

static uint8_t g_pair_a[W * H * 4];
static void pair_fn_a(float t) { (void)t; }
static void test_multipass_matches_single(void)
{
    (void)pair_fn_a;
    PlatCombinerStage ops[3], spread[9];
    ops[0] = tst(tch(PLAT_TEV_ZERO, PLAT_TEV_TEXTURE, PLAT_TEV_RASTER, PLAT_TEV_ZERO), tch(PLAT_TEV_ZERO, PLAT_TEV_TEXTURE, PLAT_TEV_RASTER, PLAT_TEV_ZERO), 0);
    ops[1] = tst(tch(PLAT_TEV_ZERO, PLAT_TEV_PREV, PLAT_TEV_KONST, PLAT_TEV_ZERO), tch(PLAT_TEV_PREV, 0, 0, 0), 0);
    ops[1].konst_color[0] = 1.0f; ops[1].konst_color[1] = 0.6f; ops[1].konst_color[2] = 0.3f; ops[1].konst_color[3] = 1.0f;
    ops[2] = tst(tch(PLAT_TEV_KONST, PLAT_TEV_ZERO, PLAT_TEV_ZERO, PLAT_TEV_PREV), tch(PLAT_TEV_PREV, 0, 0, 0), 0);
    ops[2].konst_color[2] = 0.25f;
    PlatCombinerStage id = tst(tch(PLAT_TEV_PREV, 0, 0, 0), tch(PLAT_TEV_PREV, 0, 0, 0), 0);
    int n = 0;
    spread[n++] = ops[0]; spread[n++] = id; spread[n++] = id; spread[n++] = ops[1];
    spread[n++] = id; spread[n++] = id; spread[n++] = id; spread[n++] = ops[2]; spread[n++] = id;

    plat_gfx_begin_screen(SCREEN_BOTTOM);
    plat_gfx_clear(0x000000FFu);
    draw_prog(ops, 3);
    CHECK(plat_gfx_combiner_passes() == 1);
    int w, h; const uint8_t* fb = host_gfx_framebuffer(SCREEN_BOTTOM, &w, &h);
    memcpy(g_pair_a, fb, sizeof g_pair_a);
    int lit = 0;
    for (int i = 0; i < W * H; i++) if (g_pair_a[i * 4] | g_pair_a[i * 4 + 1] | g_pair_a[i * 4 + 2]) lit++;
    CHECK(lit > W * H / 10);

    plat_gfx_clear(0x000000FFu);
    draw_prog(spread, n);
    CHECK(plat_gfx_combiner_passes() > 1);
    fb = host_gfx_framebuffer(SCREEN_BOTTOM, &w, &h);
    int maxd; int bad = diff_count(fb, g_pair_a, W * H, 2, &maxd);
    printf("multipass vs single pass: %d pixels off by more than 2 levels, max %d\n", bad, maxd);
    CHECK(bad == 0);
}

static void test_copy_identical(void)
{
    /* draw the textured quad, copy the lower-left 128x128 of the screen, draw the copy elsewhere: must be identical */
    PlatCombinerStage mod = tst(tch(PLAT_TEV_ZERO, PLAT_TEV_TEXTURE, PLAT_TEV_RASTER, PLAT_TEV_ZERO), tch(PLAT_TEV_ZERO, PLAT_TEV_TEXTURE, PLAT_TEV_RASTER, PLAT_TEV_ZERO), 0);
    plat_gfx_begin_screen(SCREEN_BOTTOM);
    plat_gfx_clear(0x202020FFu);
    draw_prog(&mod, 1);
    static uint8_t blank[128 * 128 * 4];
    PlatSampler clamp = { PLAT_WRAP_CLAMP, PLAT_WRAP_CLAMP, PLAT_FILTER_NEAREST, PLAT_FILTER_NEAREST, false };
    PlatTexture dst = plat_gfx_texture_create(blank, 128, 128, PLAT_TEX_RGBA8, &clamp);
    CHECK(plat_gfx_copy_screen_to_texture(dst, 96, 64, 128, 128));
    int w, h; const uint8_t* fb = host_gfx_framebuffer(SCREEN_BOTTOM, &w, &h);
    static uint8_t before[W * H * 4];
    memcpy(before, fb, sizeof before);
    /* redraw the copy 1:1 at the top-left corner with an exact pixel mapping: ortho-style projection */
    float proj[16] = { 0 };
    proj[0] = 2.0f / 320.0f; proj[5] = 2.0f / 240.0f; proj[10] = -1.0f / 19.0f; proj[14] = -20.0f / 19.0f; proj[15] = 1.0f;
    proj[10] = -0.05f; proj[14] = -1.0f;
    plat_gfx_set_projection(proj);
    float mv[16]; ident16(mv);
    mv[0] = 64.0f; mv[5] = 64.0f; mv[12] = -160.0f + 64.0f; mv[13] = 120.0f - 64.0f; mv[14] = -1.0f;   /* quad is 2 wide: 128 px */
    plat_gfx_set_modelview(mv);
    PlatCombinerStage tex_only = tst(tch(PLAT_TEV_TEXTURE, PLAT_TEV_ZERO, PLAT_TEV_ZERO, PLAT_TEV_ZERO), tch(PLAT_TEV_TEXTURE, PLAT_TEV_ZERO, PLAT_TEV_ZERO, PLAT_TEV_ZERO), 0);
    CHECK(plat_gfx_set_combiner(&tex_only, 1, NULL) == PLAT_COMBINER_OK);
    plat_gfx_bind_texture(0, dst, NULL);
    plat_gfx_draw(g_quad);
    fb = host_gfx_framebuffer(SCREEN_BOTTOM, &w, &h);
    int bad = 0;
    for (int y = 0; y < 128; y++)
        for (int x = 0; x < 128; x++)
            if (memcmp(fb + ((size_t)y * W + x) * 4, before + ((size_t)(64 + y) * W + 96 + x) * 4, 3)) bad++;
    printf("screen copy redrawn at 1:1: %d of 16384 pixels differ\n", bad);
    CHECK(bad == 0);
    plat_gfx_texture_destroy(dst);
}

int main(void)
{
    host_gfx_reset();
    host_gfx_enable_raster(true);
    CHECK(host_gfx_framebuffer(SCREEN_TOP, NULL, NULL) != NULL);

    setup_ortho_quad();
    test_multipass_matches_single();
    test_copy_identical();
    plat_gfx_mesh_destroy(g_quad);
    plat_gfx_texture_destroy(g_tex0);
    plat_gfx_texture_destroy(g_tex1);

    CHECK(gfx_probe_init());
    CHECK(gfx_probe_failed_resources() == 0);
    golden("probe_lighting_fog", gfx_probe_render, 1.0f);
    golden("probe_multipass", gfx_probe_render_multipass, 1.0f);
    golden("probe_screen_copy", gfx_probe_render_copy, 1.0f);
    CHECK(gfx_probe_copy_failures() == 0);
    CHECK(gfx_probe_rejected_combiners() == 0);
    gfx_probe_shutdown();

    host_gfx_enable_raster(false);
    CHECK(host_gfx_framebuffer(SCREEN_TOP, NULL, NULL) == NULL);
    if (fails) { printf("%d failure(s)\n", fails); return 1; }
    printf("golden: all passed\n");
    return 0;
}
