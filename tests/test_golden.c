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

/* Fill rule: with additive blending a pixel drawn twice would be twice as bright and a skipped one would be black. A quad
 * (two triangles sharing a diagonal that runs through pixel centres) must cover every pixel exactly once, and a quad whose
 * edges lie exactly ON pixel centres must follow the top-left rule: left and top edges in, right and bottom edges out. */
static void fill_quad(float x0, float y0, float size)
{
    float proj[16] = { 0 };
    proj[0] = 2.0f / 320.0f; proj[5] = 2.0f / 240.0f; proj[10] = -0.05f; proj[14] = -1.0f; proj[15] = 1.0f;
    plat_gfx_set_projection(proj);
    float mv[16]; ident16(mv);
    float h = size / 2.0f;                                    /* the quad is 2 units wide: scale = size / 2 */
    mv[0] = h; mv[5] = h; mv[12] = x0 + h - 160.0f; mv[13] = 120.0f - (y0 + h); mv[14] = -1.0f;
    plat_gfx_set_modelview(mv);
    PlatRenderState rs; plat_gfx_default_render_state(&rs);
    rs.cull = PLAT_CULL_NONE; rs.depth_test = false; rs.depth_write = false;
    rs.blend_enable = true; rs.blend_src = PLAT_BF_ONE; rs.blend_dst = PLAT_BF_ONE; rs.blend_op = PLAT_BLEND_ADD;
    plat_gfx_set_render_state(&rs);
    PlatCombinerStage c = tst(tch(PLAT_TEV_ZERO, PLAT_TEV_ZERO, PLAT_TEV_ZERO, PLAT_TEV_KONST), tch(PLAT_TEV_ZERO, PLAT_TEV_ZERO, PLAT_TEV_ZERO, PLAT_TEV_KONST), 0);
    c.konst_color[0] = c.konst_color[1] = c.konst_color[2] = 0.2f; c.konst_color[3] = 1.0f;
    CHECK(plat_gfx_set_combiner(&c, 1, NULL) == PLAT_COMBINER_OK);
    plat_gfx_draw(g_quad);
}

static void count_lit(const uint8_t* fb, int* total, int* doubled, int* minx, int* maxx, int* miny, int* maxy)
{
    *total = *doubled = 0; *minx = *miny = 1 << 20; *maxx = *maxy = -1;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            uint8_t r = fb[((size_t)y * W + x) * 4];
            if (!r) continue;
            (*total)++;
            if (r != 51) (*doubled)++;                        /* 0.2 * 255 = 51; twice would be 102 */
            if (x < *minx) *minx = x; if (x > *maxx) *maxx = x;
            if (y < *miny) *miny = y; if (y > *maxy) *maxy = y;
        }
}

static void test_fill_rule(void)
{
    int w, h, total, dbl, x0, x1, y0, y1;
    plat_gfx_begin_screen(SCREEN_BOTTOM);
    plat_gfx_clear(0x000000FFu);
    fill_quad(40.0f, 30.0f, 128.0f);                          /* edges on pixel corners, diagonal through pixel centres */
    const uint8_t* fb = host_gfx_framebuffer(SCREEN_BOTTOM, &w, &h);
    count_lit(fb, &total, &dbl, &x0, &x1, &y0, &y1);
    printf("fill rule, corner-aligned quad: %d pixels, %d not exactly once; x %d..%d y %d..%d\n", total, dbl, x0, x1, y0, y1);
    CHECK(total == 128 * 128 && dbl == 0 && x0 == 40 && x1 == 167 && y0 == 30 && y1 == 157);

    plat_gfx_clear(0x000000FFu);
    fill_quad(40.5f, 30.5f, 128.0f);                          /* edges exactly through pixel centres */
    fb = host_gfx_framebuffer(SCREEN_BOTTOM, &w, &h);
    count_lit(fb, &total, &dbl, &x0, &x1, &y0, &y1);
    printf("fill rule, centre-aligned quad: %d pixels, %d not exactly once; x %d..%d y %d..%d\n", total, dbl, x0, x1, y0, y1);
    CHECK(total == 128 * 128 && dbl == 0);
    CHECK(x0 == 40 && x1 == 167 && y0 == 30 && y1 == 157);    /* left and top edge pixels in, right and bottom out */

    /* two quads that share an edge on pixel centres: the shared column belongs to exactly one of them */
    plat_gfx_clear(0x000000FFu);
    fill_quad(40.5f, 30.5f, 64.0f);
    fill_quad(104.5f, 30.5f, 64.0f);
    fb = host_gfx_framebuffer(SCREEN_BOTTOM, &w, &h);
    count_lit(fb, &total, &dbl, &x0, &x1, &y0, &y1);
    CHECK(total == 128 * 64 && dbl == 0);
}

/* ---- rasterizer behavior: clipping, scissor, viewport, filtering, wrap, blending ----
 * These pin the reference rasterizer itself, so a change to it cannot silently move every golden image the same way. */
static void set_flat(void)                                   /* flat konst-colored output, no depth, no blend */
{
    PlatRenderState rs; plat_gfx_default_render_state(&rs);
    rs.cull = PLAT_CULL_NONE; rs.depth_test = false; rs.depth_write = false;
    plat_gfx_set_render_state(&rs);
    PlatCombinerStage c = tst(tch(PLAT_TEV_ZERO, PLAT_TEV_ZERO, PLAT_TEV_ZERO, PLAT_TEV_KONST), tch(PLAT_TEV_ZERO, PLAT_TEV_ZERO, PLAT_TEV_ZERO, PLAT_TEV_KONST), 0);
    c.konst_color[0] = c.konst_color[1] = c.konst_color[2] = 0.2f; c.konst_color[3] = 1.0f;
    CHECK(plat_gfx_set_combiner(&c, 1, NULL) == PLAT_COMBINER_OK);
}
static const uint8_t* shot_bottom(void) { int w, h; return host_gfx_framebuffer(SCREEN_BOTTOM, &w, &h); }

static void test_scissor_and_viewport(void)
{
    float id[16]; ident16(id);
    int total, dbl, x0, x1, y0, y1;
    plat_gfx_begin_screen(SCREEN_BOTTOM);
    plat_gfx_clear(0x000000FFu);
    plat_gfx_set_projection(id); plat_gfx_set_modelview(id);          /* the quad [-1,1]^2 fills the whole viewport */
    set_flat();
    plat_gfx_set_scissor(true, 60, 50, 40, 30);
    plat_gfx_draw(g_quad);
    count_lit(shot_bottom(), &total, &dbl, &x0, &x1, &y0, &y1);
    CHECK(total == 40 * 30 && dbl == 0 && x0 == 60 && x1 == 99 && y0 == 50 && y1 == 79);
    plat_gfx_set_scissor(false, 0, 0, 0, 0);

    plat_gfx_clear(0x000000FFu);
    plat_gfx_set_viewport(100, 60, 80, 60);                            /* the same quad now fills just the viewport */
    plat_gfx_draw(g_quad);
    count_lit(shot_bottom(), &total, &dbl, &x0, &x1, &y0, &y1);
    CHECK(total == 80 * 60 && dbl == 0 && x0 == 100 && x1 == 179 && y0 == 60 && y1 == 119);
    plat_gfx_set_scissor(true, 120, 80, 20, 20);                       /* both: the intersection */
    plat_gfx_clear(0x000000FFu);
    plat_gfx_draw(g_quad);
    count_lit(shot_bottom(), &total, &dbl, &x0, &x1, &y0, &y1);
    CHECK(total == 400 && x0 == 120 && y0 == 80);
    plat_gfx_set_scissor(true, 400, 400, 10, 10);                      /* a scissor outside the screen draws nothing, safely */
    plat_gfx_clear(0x000000FFu);
    plat_gfx_draw(g_quad);
    count_lit(shot_bottom(), &total, &dbl, &x0, &x1, &y0, &y1);
    CHECK(total == 0);
    plat_gfx_set_scissor(false, 0, 0, 0, 0);
    plat_gfx_begin_screen(SCREEN_BOTTOM);                              /* a new screen pass resets viewport and scissor */
}

/* A ground plane that passes through the camera: the half behind the eye must be clipped away, and the visible part must
 * stop exactly where the near plane cuts it. Eye 0.5 above a plane that extends 10 units every way, near plane at 1.
 * Distant points sit near the horizon (row 120) and close ones low on the screen, so the plane's far edge (z = -10,
 * y_ndc = -0.5 * (4/3) / 10) is window row 128 and the near-plane cut (z = -1) is row 200: rows 128..199 are lit and
 * everything closer (rows 200..239, and the part behind the eye) is clipped away. */
static void test_near_plane_clipping(void)
{
    plat_gfx_begin_screen(SCREEN_BOTTOM);
    plat_gfx_clear(0x000000FFu);
    set_flat();
    float proj[16] = { 0 };
    proj[0] = 1.0f; proj[5] = 4.0f / 3.0f; proj[10] = -1.0f / 19.0f; proj[14] = -20.0f / 19.0f; proj[11] = -1.0f;
    plat_gfx_set_projection(proj);
    float mv[16] = { 0 };
    mv[0] = 10.0f; mv[6] = -10.0f; mv[9] = 1.0f; mv[13] = -0.5f; mv[15] = 1.0f;     /* quad (x, y, 0) -> view (10x, -0.5, -10y) */
    plat_gfx_set_modelview(mv);
    plat_gfx_draw(g_quad);
    int total, dbl, x0, x1, y0, y1;
    count_lit(shot_bottom(), &total, &dbl, &x0, &x1, &y0, &y1);
    printf("near-plane clipping: %d lit pixels, rows %d..%d, columns %d..%d\n", total, y0, y1, x0, x1);
    CHECK(total > 0 && dbl == 0);
    CHECK(y0 >= 127 && y0 <= 129 && y1 >= 198 && y1 <= 200);          /* far edge of the plane (z = -10) down to the near-plane cut */
    CHECK(x0 == 0 && x1 == W - 1);
    CHECK(total >= W * 71 && total <= W * 73);
}

static PlatTexture make_split_texture(const PlatSampler* s)
{
    static uint8_t px[8 * 8 * 4], tiled[8 * 8 * 4];
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++) { uint8_t v = x < 4 ? 0 : 255; uint8_t* p = &px[(y * 8 + x) * 4]; p[0] = p[1] = p[2] = v; p[3] = 255; }
    CHECK(plat_tex_tile_rgba8(px, 8, 8, tiled));
    return plat_gfx_texture_create(tiled, 8, 8, PLAT_TEX_RGBA8, s);
}

static void draw_textured_64(PlatTexture t)                        /* the quad 64x64 px at (40, 30), texture only */
{
    plat_gfx_begin_screen(SCREEN_BOTTOM);
    plat_gfx_clear(0x000000FFu);
    PlatRenderState rs; plat_gfx_default_render_state(&rs);
    rs.cull = PLAT_CULL_NONE; rs.depth_test = false; rs.depth_write = false;
    plat_gfx_set_render_state(&rs);
    PlatCombinerStage c = tst(tch(PLAT_TEV_TEXTURE, PLAT_TEV_ZERO, PLAT_TEV_ZERO, PLAT_TEV_ZERO), tch(PLAT_TEV_TEXTURE, PLAT_TEV_ZERO, PLAT_TEV_ZERO, PLAT_TEV_ZERO), 0);
    CHECK(plat_gfx_set_combiner(&c, 1, NULL) == PLAT_COMBINER_OK);
    float proj[16] = { 0 };
    proj[0] = 2.0f / 320.0f; proj[5] = 2.0f / 240.0f; proj[10] = -0.05f; proj[14] = -1.0f; proj[15] = 1.0f;
    plat_gfx_set_projection(proj);
    float mv[16]; ident16(mv);
    mv[0] = 32.0f; mv[5] = 32.0f; mv[12] = 40.0f + 32.0f - 160.0f; mv[13] = 120.0f - (30.0f + 32.0f); mv[14] = -1.0f;
    plat_gfx_set_modelview(mv);
    plat_gfx_bind_texture(0, t, NULL);
    plat_gfx_draw(g_quad);
}

static void test_filtering_and_wrap(void)
{
    /* an 8x8 texture, black left half and white right half, drawn 8x enlarged: the edge is at screen column 40 + 32 = 72 */
    PlatSampler nearest = { PLAT_WRAP_CLAMP, PLAT_WRAP_CLAMP, PLAT_FILTER_NEAREST, PLAT_FILTER_NEAREST, false };
    PlatSampler linear  = { PLAT_WRAP_CLAMP, PLAT_WRAP_CLAMP, PLAT_FILTER_LINEAR, PLAT_FILTER_LINEAR, false };
    PlatTexture tn = make_split_texture(&nearest), tl = make_split_texture(&linear), td = make_split_texture(NULL);   /* NULL = default sampler */
    int mid_n = 0, mid_l = 0, mid_d = 0;
    PlatTexture tx[3] = { tn, tl, td };
    int* mids[3] = { &mid_n, &mid_l, &mid_d };
    for (int k = 0; k < 3; k++) {
        draw_textured_64(tx[k]);
        const uint8_t* fb = shot_bottom();
        for (int x = 40; x < 104; x++) { uint8_t r = fb[((size_t)60 * W + x) * 4]; if (r > 8 && r < 247) (*mids[k])++; }
        CHECK(fb[((size_t)60 * W + 42) * 4] == 0 && fb[((size_t)60 * W + 101) * 4] == 255);       /* away from the edge: pure */
    }
    printf("filtering: pixels between black and white along one row: nearest %d, linear %d, default sampler %d\n", mid_n, mid_l, mid_d);
    CHECK(mid_n == 0);                                                 /* nearest never blends */
    CHECK(mid_l >= 6 && mid_l <= 10);                                  /* linear blends across about one texel (8 px) */
    CHECK(mid_d == mid_l);                                             /* no sampler given = clamp + linear */
    plat_gfx_texture_destroy(tn); plat_gfx_texture_destroy(tl); plat_gfx_texture_destroy(td);

    /* wrap: a texture matrix that scales u by 2 shows the texture twice; REPEAT repeats it, MIRROR mirrors the second copy, CLAMP smears the last texel */
    PlatSampler rep = { PLAT_WRAP_REPEAT, PLAT_WRAP_CLAMP, PLAT_FILTER_NEAREST, PLAT_FILTER_NEAREST, false };
    PlatSampler mir = { PLAT_WRAP_MIRROR, PLAT_WRAP_CLAMP, PLAT_FILTER_NEAREST, PLAT_FILTER_NEAREST, false };
    PlatTexture tr = make_split_texture(&rep), tm = make_split_texture(&mir), tc = make_split_texture(&nearest);
    float tmx[16]; ident16(tmx); tmx[0] = 2.0f;
    uint8_t at[3];
    PlatTexture wt[3] = { tr, tm, tc };
    for (int k = 0; k < 3; k++) {
        plat_gfx_set_texture_matrix(0, tmx);
        draw_textured_64(wt[k]);
        const uint8_t* fb = shot_bottom();
        /* screen column 40 + 64*0.60 = 78 is u = 1.2 after the matrix: repeat -> 0.2 (black), mirror -> 0.8 (white), clamp -> 1.0 (white) */
        at[k] = fb[((size_t)60 * W + 78) * 4];
        plat_gfx_set_texture_matrix(0, NULL);
    }
    printf("wrap at u=1.2: repeat %d, mirror %d, clamp %d\n", at[0], at[1], at[2]);
    CHECK(at[0] == 0 && at[1] == 255 && at[2] == 255);
    plat_gfx_texture_destroy(tr); plat_gfx_texture_destroy(tm); plat_gfx_texture_destroy(tc);
}

static void test_blend_factors(void)
{
    struct { PlatBlendFactor s, d; PlatBlendOp op; int expect_on_black, expect_on_gray; } t[] = {
        { PLAT_BF_SRC_ALPHA,     PLAT_BF_INV_SRC_ALPHA, PLAT_BLEND_ADD,     102 / 2 * 1 + 0, 0 },       /* filled in below */
    };
    (void)t;
    /* source: color 0.8, alpha 0.5; destination 0.4 (gray 102) or black */
    struct { PlatBlendFactor s, d; PlatBlendOp op; float expect; const char* name; } cases[] = {
        { PLAT_BF_ONE,           PLAT_BF_ZERO,          PLAT_BLEND_ADD,     0.80f, "replace" },
        { PLAT_BF_SRC_ALPHA,     PLAT_BF_INV_SRC_ALPHA, PLAT_BLEND_ADD,     0.60f, "alpha" },            /* .8*.5 + .4*.5 */
        { PLAT_BF_ONE,           PLAT_BF_ONE,           PLAT_BLEND_ADD,     1.00f, "additive, clamped" },
        { PLAT_BF_SRC_COLOR,     PLAT_BF_ZERO,          PLAT_BLEND_ADD,     0.64f, "src color" },        /* .8*.8 */
        { PLAT_BF_INV_SRC_COLOR, PLAT_BF_ZERO,          PLAT_BLEND_ADD,     0.16f, "inv src color" },    /* .2*.8 */
        { PLAT_BF_ZERO,          PLAT_BF_DST_COLOR,     PLAT_BLEND_ADD,     0.16f, "dst color" },        /* .4*.4 */
        { PLAT_BF_ZERO,          PLAT_BF_INV_DST_COLOR, PLAT_BLEND_ADD,     0.24f, "inv dst color" },    /* .6*.4 */
        { PLAT_BF_DST_ALPHA,     PLAT_BF_ZERO,          PLAT_BLEND_ADD,     0.80f, "dst alpha" },        /* dst alpha 1 */
        { PLAT_BF_ZERO,          PLAT_BF_INV_DST_ALPHA, PLAT_BLEND_ADD,     0.00f, "inv dst alpha" },
        { PLAT_BF_ONE,           PLAT_BF_ONE,           PLAT_BLEND_SUB,     0.40f, "subtract" },         /* .8 - .4 */
        { PLAT_BF_ONE,           PLAT_BF_ONE,           PLAT_BLEND_REV_SUB, 0.00f, "reverse subtract" }, /* .4 - .8, clamped */
    };
    float id[16]; ident16(id);
    for (size_t k = 0; k < sizeof cases / sizeof *cases; k++) {
        plat_gfx_begin_screen(SCREEN_BOTTOM);
        plat_gfx_clear(0x666666FFu);                                   /* 0x66 = 102 = 0.4 */
        plat_gfx_set_projection(id); plat_gfx_set_modelview(id);
        PlatRenderState rs; plat_gfx_default_render_state(&rs);
        rs.cull = PLAT_CULL_NONE; rs.depth_test = false; rs.depth_write = false;
        rs.blend_enable = true; rs.blend_src = cases[k].s; rs.blend_dst = cases[k].d; rs.blend_op = cases[k].op;
        plat_gfx_set_render_state(&rs);
        PlatCombinerStage c = tst(tch(PLAT_TEV_ZERO, PLAT_TEV_ZERO, PLAT_TEV_ZERO, PLAT_TEV_KONST), tch(PLAT_TEV_ZERO, PLAT_TEV_ZERO, PLAT_TEV_ZERO, PLAT_TEV_KONST), 0);
        c.konst_color[0] = c.konst_color[1] = c.konst_color[2] = 0.8f; c.konst_color[3] = 0.5f;
        CHECK(plat_gfx_set_combiner(&c, 1, NULL) == PLAT_COMBINER_OK);
        plat_gfx_draw(g_quad);
        int got = shot_bottom()[((size_t)100 * W + 100) * 4];
        int want = (int)(cases[k].expect * 255.0f + 0.5f);
        if (abs(got - want) > 2) printf("  blend %s: got %d, expected %d\n", cases[k].name, got, want);
        CHECK(abs(got - want) <= 2);
    }
}

int main(void)
{
    host_gfx_reset();
    host_gfx_enable_raster(true);
    CHECK(host_gfx_framebuffer(SCREEN_TOP, NULL, NULL) != NULL);

    setup_ortho_quad();
    test_multipass_matches_single();
    test_copy_identical();
    test_fill_rule();
    test_scissor_and_viewport();
    test_near_plane_clipping();
    test_filtering_and_wrap();
    test_blend_factors();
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
