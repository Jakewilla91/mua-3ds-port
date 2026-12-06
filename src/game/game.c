#include "game.h"
#include "gfx_probe.h"
#include "platform/platform.h"
#include <string.h>
#include "platform/texutil.h"
#include "probe_textures.h"   /* generated: tools/assetconv/gen_probe.py */
#include "platform/netpad.h"
#include "audio_smoke.h"
#include "level.h"
#include "format_probe.h"     /* generated: tools/assetconv/gen_format_probe.py */

/* Placeholder. Decompiled/reconstructed game logic goes in this directory,
 * one subsystem per file (combat, ai, ui, save, ...), calling only plat_*.
 *
 * For now this exercises the graphics interface so both backends get a
 * smoke test: one textured, vertex-colored, alpha-blended triangle list. */

static float g_time;
static uint32_t g_remote_tint;   /* top-screen clear color tint: players 2..4 holding A (red, green, blue) */
static PlatMesh    g_mesh, g_mesh_far, g_mesh_back, g_mesh_quad, g_mesh_quad_etc1;
static PlatTexture g_tex_pos, g_tex_etc1;
static PlatTexture g_tex;
static PlatRenderState g_state;
static PlatCombinerStage g_stage;
/* Bottom-screen page 1: the uncompressed-format grid (A toggles pages). See
 * tools/assetconv/gen_format_probe.py for what each cell should look like. Row-major, 4 across:
 *   RGBA8 (control)  RGB8   RGBA4  RGB565
 *   LA8              L8     A8     LA4
 *   L4               A4                                                                  */
#define NUM_FMT_CELLS 10
static const struct { const char* name; PlatTexFormat fmt; const uint8_t* data; size_t bytes; } k_fmt_cells[NUM_FMT_CELLS] = {
    { "RGBA8",  PLAT_TEX_RGBA8,  format_probe_rgba8,  sizeof format_probe_rgba8  },
    { "RGB8",   PLAT_TEX_RGB8,   format_probe_rgb8,   sizeof format_probe_rgb8   },
    { "RGBA4",  PLAT_TEX_RGBA4,  format_probe_rgba4,  sizeof format_probe_rgba4  },
    { "RGB565", PLAT_TEX_RGB565, format_probe_rgb565, sizeof format_probe_rgb565 },
    { "LA8",    PLAT_TEX_LA8,    format_probe_la8,    sizeof format_probe_la8    },
    { "L8",     PLAT_TEX_L8,     format_probe_l8,     sizeof format_probe_l8     },
    { "A8",     PLAT_TEX_A8,     format_probe_a8,     sizeof format_probe_a8     },
    { "LA4",    PLAT_TEX_LA4,    format_probe_la4,    sizeof format_probe_la4    },
    { "L4",     PLAT_TEX_L4,     format_probe_l4,     sizeof format_probe_l4     },
    { "A4",     PLAT_TEX_A4,     format_probe_a4,     sizeof format_probe_a4     },
};
static PlatTexture g_fmt_tex[NUM_FMT_CELLS];
static PlatMesh    g_fmt_mesh[NUM_FMT_CELLS];
static PlatMesh    g_fmt_bg;
static int         g_failed_resources;
static int         g_page;      /* 0 = RGBA8 vs ETC1, 1 = format grid, 2 = lighting/fog/texmtx/KONST/registers, 3 = multipass pairs, 4 = screen copy */


typedef struct { float pos[3]; float uv[2]; uint8_t color[4]; } Vertex;

/* A quad covering a screen-pixel rectangle (x, y from the top-left, bottom screen is
 * 320 x 240), vertices bottom-left, bottom-right, top-right, top-left, uv in the GX
 * convention (v = 0 at the top). */
static void quad_px(Vertex out[4], float x, float y, float w, float h, float z, uint8_t gray)
{
    float x0 = x / 320.0f * 2.0f - 1.0f, x1 = (x + w) / 320.0f * 2.0f - 1.0f;
    float yt = 1.0f - y / 240.0f * 2.0f, yb = 1.0f - (y + h) / 240.0f * 2.0f;
    Vertex v[4] = {
        { { x0, yb, z }, { 0.0f, 1.0f }, { gray, gray, gray, 255 } },
        { { x1, yb, z }, { 1.0f, 1.0f }, { gray, gray, gray, 255 } },
        { { x1, yt, z }, { 1.0f, 0.0f }, { gray, gray, gray, 255 } },
        { { x0, yt, z }, { 0.0f, 0.0f }, { gray, gray, gray, 255 } },
    };
    memcpy(out, v, sizeof v);
}

/* ---- per-level memory demo -------------------------------------------------------------------------------------
 * Stand-in for a real level loader: every page change ends the current "level" and begins the next one. The level's
 * actors live in its arena and its texture is level-owned, so nothing is freed by hand; level_end() releases it all and
 * checks the memory counters (level.h). Real levels will do the same with their actors, scripts and assets. */
#define DEMO_ACTORS 64
#define DEMO_ARENA_BYTES (64u * 1024u)
typedef struct { float x, y, vx, vy; uint32_t id; } DemoActor;
static DemoActor*  g_actors;
static PlatTexture g_level_tex;
static int         g_level_leaks;

static void demo_level_begin(int id)
{
    if (!level_begin(id, DEMO_ARENA_BYTES)) { plat_log("game: level %d could not start", id); return; }
    g_actors = PLAT_ARENA_ARRAY(level_arena(), DemoActor, DEMO_ACTORS);
    for (int i = 0; g_actors && i < DEMO_ACTORS; i++) {
        g_actors[i].id = (uint32_t)i; g_actors[i].x = (float)i; g_actors[i].vx = 1.0f + (float)(i % 5);
    }
    static uint8_t px[16 * 16 * 4], tiled[16 * 16 * 4];
    for (int i = 0; i < 16 * 16; i++) { px[i * 4] = (uint8_t)(id * 40); px[i * 4 + 1] = (uint8_t)(i & 255); px[i * 4 + 2] = 128; px[i * 4 + 3] = 255; }
    if (plat_tex_tile_rgba8(px, 16, 16, tiled)) g_level_tex = level_texture_create(tiled, 16, 16, PLAT_TEX_RGBA8, NULL);
}

static void demo_level_end(void)
{
    g_actors = NULL; g_level_tex = PLAT_TEXTURE_NONE;
    LevelReport r = level_end();
    if (r.ran && !r.clean) g_level_leaks++;
}

bool game_init(void)
{
    g_time = 0.0f;

    /* Depth/cull probe, expected look with culling and depth test ON (GX conventions:
     * counter-clockwise is front, depth 0 = near):
     *   1. RGB triangle, near (z = -0.5), drawn first.           -> visible, on top
     *   2. big yellow triangle, far (z = -0.25), drawn second.   -> visible only around
     *      the RGB one; if it covers the RGB triangle, the depth test is not working
     *   3. small magenta triangle, clockwise = back-facing.      -> NOT visible; if it
     *      shows, culling is off or the winding is flipped (and then the RGB one may vanish) */
    static const Vertex near_tri[3] = {
        { { -0.5f, -0.5f, -0.5f }, { 0.0f, 0.0f }, { 255,   0,   0, 255 } },
        { {  0.5f, -0.5f, -0.5f }, { 1.0f, 0.0f }, {   0, 255,   0, 255 } },
        { {  0.0f,  0.5f, -0.5f }, { 0.5f, 1.0f }, {   0,   0, 255, 255 } },
    };
    static const Vertex far_tri[3] = {
        { { -0.9f, -0.8f, -0.25f }, { 0.0f, 0.0f }, { 255, 255,   0, 255 } },
        { {  0.9f, -0.8f, -0.25f }, { 1.0f, 0.0f }, { 255, 255,   0, 255 } },
        { {  0.0f,  0.9f, -0.25f }, { 0.5f, 1.0f }, { 255, 255,   0, 255 } },
    };
    static const Vertex back_tri[3] = {            /* bottom-left, top, bottom-right = clockwise */
        { {  0.60f, 0.60f, -0.9f }, { 0.0f, 0.0f }, { 255,   0, 255, 255 } },
        { {  0.75f, 0.90f, -0.9f }, { 0.5f, 1.0f }, { 255,   0, 255, 255 } },
        { {  0.90f, 0.60f, -0.9f }, { 1.0f, 0.0f }, { 255,   0, 255, 255 } },
    };
    static const uint16_t idx[3] = { 0, 1, 2 };

    PlatVertexLayout layout = { 0 };
    layout.stride = sizeof(Vertex);
    layout.attr[PLAT_ATTR_POSITION]  = (PlatAttr){ true, PLAT_COMP_F32, 3, false, 0 };
    layout.attr[PLAT_ATTR_TEXCOORD0] = (PlatAttr){ true, PLAT_COMP_F32, 2, false, 12 };
    layout.attr[PLAT_ATTR_COLOR0]    = (PlatAttr){ true, PLAT_COMP_U8,  4, true,  20 };

    g_mesh      = plat_gfx_mesh_create(near_tri, 3, &layout, idx, 3, PLAT_PRIM_TRIANGLES);
    g_mesh_far  = plat_gfx_mesh_create(far_tri,  3, &layout, idx, 3, PLAT_PRIM_TRIANGLES);
    g_mesh_back = plat_gfx_mesh_create(back_tri, 3, &layout, idx, 3, PLAT_PRIM_TRIANGLES);

    /* Opaque white. All bytes 0xFF, so it is identical in linear and tiled layouts. */
    static uint8_t pixels[8 * 8 * 4];
    memset(pixels, 0xFF, sizeof pixels);
    PlatSampler smp = { PLAT_WRAP_CLAMP, PLAT_WRAP_CLAMP, PLAT_FILTER_LINEAR, PLAT_FILTER_LINEAR, false };
    g_tex = plat_gfx_texture_create(pixels, 8, 8, PLAT_TEX_RGBA8, &smp);

    /* Texture layout probe (bottom screen): the same 64x64 image twice. LEFT is plain RGBA8
     * tiled at runtime by plat_tex_tile_rgba8; RIGHT is ETC1 encoded offline by
     * tools/assetconv/etc1.py. Both come from tools/assetconv/gen_probe.py (see it for
     * what is in the image). The two squares should look the same, the right one slightly
     * blocky. Expected in each square:
     *   corners:  top-left black with a fine blue checker, top-right red, bottom-left green,
     *             bottom-right yellow, smooth gradients between
     *   centre:   a 16x16 patch of small black and white triangles, a white triangle in the
     *             upper-right half of every little 4x4 cell
     * Right square wrong, left right: ETC1 byte order, block order or flip is off:
     *   triangles point another way (lower-left white, etc.)  -> pixel order inside blocks
     *   blocks in the wrong places / scrambled                -> block or tile order
     *   upside down                                           -> vertical flip
     *   noise or wrong colors                                 -> block byte order or modes */
    {
        static uint8_t tiled[64 * 64 * 4];
        PlatSampler nearest = { PLAT_WRAP_CLAMP, PLAT_WRAP_CLAMP, PLAT_FILTER_NEAREST, PLAT_FILTER_NEAREST, false };
        if (plat_tex_tile_rgba8(probe_rgba_64, PROBE_SIZE, PROBE_SIZE, tiled))
            g_tex_pos = plat_gfx_texture_create(tiled, PROBE_SIZE, PROBE_SIZE, PLAT_TEX_RGBA8, &nearest);
        g_tex_etc1 = plat_gfx_texture_create(probe_etc1_64, PROBE_SIZE, PROBE_SIZE, PLAT_TEX_ETC1, &nearest);

        /* Two 144 x 144 px squares on the 320 x 240 bottom screen: half-extents 0.45 x 0.6,
         * centred at x = -0.5 and x = +0.5. */
        /* UVs are in the GX convention (v = 0 at the top), listed bottom-left, bottom-right,
         * top-right, top-left. The 3DS backend flips v, so the picture is upright. */
        static const Vertex qa[4] = {
            { { -0.95f, -0.6f, -0.5f }, { 0.0f, 1.0f }, { 255, 255, 255, 255 } },   /* bottom-left  */
            { { -0.05f, -0.6f, -0.5f }, { 1.0f, 1.0f }, { 255, 255, 255, 255 } },   /* bottom-right */
            { { -0.05f,  0.6f, -0.5f }, { 1.0f, 0.0f }, { 255, 255, 255, 255 } },   /* top-right    */
            { { -0.95f,  0.6f, -0.5f }, { 0.0f, 0.0f }, { 255, 255, 255, 255 } },   /* top-left     */
        };
        static const Vertex qb[4] = {
            { {  0.05f, -0.6f, -0.5f }, { 0.0f, 1.0f }, { 255, 255, 255, 255 } },
            { {  0.95f, -0.6f, -0.5f }, { 1.0f, 1.0f }, { 255, 255, 255, 255 } },
            { {  0.95f,  0.6f, -0.5f }, { 1.0f, 0.0f }, { 255, 255, 255, 255 } },
            { {  0.05f,  0.6f, -0.5f }, { 0.0f, 0.0f }, { 255, 255, 255, 255 } },
        };
        g_mesh_quad      = plat_gfx_mesh_create(qa, 4, &layout, NULL, 0, PLAT_PRIM_QUADS);
        g_mesh_quad_etc1 = plat_gfx_mesh_create(qb, 4, &layout, NULL, 0, PLAT_PRIM_QUADS);
    }

    /* Format grid: 4 x 3 cells of 64 px (32 px textures at 2x, nearest), 12 px apart, on a
     * mid-gray panel so alpha shows. A failed format is logged and its cell stays empty. */
    {
        PlatSampler nearest = { PLAT_WRAP_CLAMP, PLAT_WRAP_CLAMP, PLAT_FILTER_NEAREST, PLAT_FILTER_NEAREST, false };
        Vertex q[4];
        quad_px(q, 6.0f, 4.0f, 308.0f, 232.0f, -0.4f, 128);       /* farther than the cells */
        g_fmt_bg = plat_gfx_mesh_create(q, 4, &layout, NULL, 0, PLAT_PRIM_QUADS);
        for (int i = 0; i < NUM_FMT_CELLS; i++) {
            g_fmt_tex[i] = plat_gfx_texture_create(k_fmt_cells[i].data, FORMAT_PROBE_SIZE, FORMAT_PROBE_SIZE,
                                                   k_fmt_cells[i].fmt, &nearest);
            quad_px(q, 14.0f + (float)(i % 4) * 76.0f, 12.0f + (float)(i / 4) * 76.0f, 64.0f, 64.0f, -0.5f, 255);
            g_fmt_mesh[i] = plat_gfx_mesh_create(q, 4, &layout, NULL, 0, PLAT_PRIM_QUADS);
            plat_log("format probe: %-6s texture %u mesh %u (%u bytes)", k_fmt_cells[i].name,
                     (unsigned)g_fmt_tex[i], (unsigned)g_fmt_mesh[i], (unsigned)k_fmt_cells[i].bytes);
        }
    }

    plat_log("game_init: mesh handles %u %u %u, texture handle %u",
             (unsigned)g_mesh, (unsigned)g_mesh_far, (unsigned)g_mesh_back, (unsigned)g_tex);

    plat_gfx_default_render_state(&g_state);
    /* Defaults: back-face culling, depth test LEQUAL with depth write (GX semantics). */
    g_state.blend_enable = true;
    g_state.blend_src = PLAT_BF_SRC_ALPHA;
    g_state.blend_dst = PLAT_BF_INV_SRC_ALPHA;

    /* Classic GX "modulate": out = texture * raster, color and alpha. */
    PlatTevChannel mod = { PLAT_TEV_ZERO, PLAT_TEV_TEXTURE, PLAT_TEV_RASTER, PLAT_TEV_ZERO,
                           PLAT_TEV_ADD, PLAT_TEV_BIAS_0, PLAT_TEV_SCALE_1, true, 0, 0 };
    g_stage.color = mod;
    g_stage.alpha = mod;
    g_stage.tex_unit = 0;
    g_stage.texcoord = 0;

    {   /* Remote controllers (players 2..4) over UDP; off unless the netpad config file exists. */
        PlatNetpadConfig nc;
        if (plat_netpad_load_config(&nc)) plat_netpad_start(&nc);
    }

    if (!audio_smoke_init()) plat_log("game_init: audio smoke test sounds failed to create (continuing)");

    int bad = -1;
    PlatCombinerResult cr = plat_gfx_set_combiner(&g_stage, 1, &bad);
    if (cr != PLAT_COMBINER_OK) {
        plat_log("game_init: set_combiner failed, result %d at stage %d", (int)cr, bad);
        game_shutdown();                 /* free what was created; the caller reports and exits */
        return false;
    }

    /* A resource that failed to create is a NONE handle: bind/draw skip it, destroy ignores it.
     * So the probe keeps running with whatever did get created (the missing pieces are
     * simply not drawn) and the failure is shown, not fatal. */
    PlatMesh    meshes[]   = { g_mesh, g_mesh_far, g_mesh_back, g_mesh_quad, g_mesh_quad_etc1, g_fmt_bg };
    PlatTexture textures[] = { g_tex, g_tex_pos, g_tex_etc1 };
    gfx_probe_init();                    /* persistent resources first: a level starts from a memory baseline */
    demo_level_begin(0);
    g_failed_resources = gfx_probe_failed_resources() + (level_active() ? 0 : 1) + (g_level_tex == PLAT_TEXTURE_NONE ? 1 : 0);
    for (size_t i = 0; i < sizeof meshes / sizeof *meshes; i++)     if (meshes[i] == PLAT_MESH_NONE) g_failed_resources++;
    for (size_t i = 0; i < sizeof textures / sizeof *textures; i++) if (textures[i] == PLAT_TEXTURE_NONE) g_failed_resources++;
    for (int i = 0; i < NUM_FMT_CELLS; i++)
        if (g_fmt_mesh[i] == PLAT_MESH_NONE || g_fmt_tex[i] == PLAT_TEXTURE_NONE) g_failed_resources++;
    if (g_failed_resources) {
        PlatGfxStats st;
        plat_gfx_get_stats(&st);
        plat_log("game_init: %d resource(s) failed to create, running degraded "
                 "(textures %u/%u, meshes %u/%u, linear free %u, vram free %u)",
                 g_failed_resources, st.textures_live, st.texture_slots, st.meshes_live, st.mesh_slots,
                 (unsigned)st.linear_free, (unsigned)st.vram_free);
    }
    return true;
}

int game_level_leaks(void) { return g_level_leaks; }

void game_next_page(void)
{
    g_page = (g_page + 1) % 5;   /* bottom screen: pages 0..4 */
    demo_level_end();            /* a new page is a new "level" */
    demo_level_begin(g_page);
}

int game_failed_resources(void) { return g_failed_resources; }

void game_update(float dt)
{
    VIWaitForRetrace();                         /* lockstep barrier; a no-op unless a lockstep session is installed */
    PlatInput in;
    plat_input_poll_player(0, &in);             /* once per frame: the 3DS clears "down" on every scan */
    plat_netpad_update(&in, plat_time_ms());    /* host: receive; client: send this pad */
    g_time += dt;

    g_remote_tint = 0;
    for (int pl = 1; pl < PLAT_MAX_PLAYERS; pl++) {
        PlatInput rin;
        if (plat_input_poll_player(pl, &rin) && (rin.held & BTN_A)) g_remote_tint |= 0x60u << (32 - 8 * pl);
    }

    if (in.down & BTN_A) game_next_page();
    for (int i = 0; g_actors && i < DEMO_ACTORS; i++) g_actors[i].x += g_actors[i].vx * dt;

    audio_smoke_update(dt);
}

void game_render(void)
{
    plat_gfx_begin_screen(SCREEN_TOP);
    plat_gfx_clear((g_failed_resources ? 0x402030FFu : 0x202030FFu) + g_remote_tint);   /* reddish when degraded */
    static const float ident[16] = { 1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1 };
    plat_gfx_set_modelview(ident);
    plat_gfx_set_projection(ident);
    plat_gfx_set_render_state(&g_state);
    plat_gfx_bind_texture(0, g_tex, NULL);
    plat_gfx_draw(g_mesh);        /* near RGB triangle first */
    plat_gfx_draw(g_mesh_far);    /* then the far yellow one: hidden where the RGB one is, if depth works */
    plat_gfx_draw(g_mesh_back);   /* back-facing: should not appear */

    plat_gfx_begin_screen(SCREEN_BOTTOM);
    plat_gfx_clear(0x101018FFu);
    plat_gfx_set_render_state(&g_state);
    if (g_page == 4) {
        gfx_probe_render_copy(g_time);
    } else if (g_page == 3) {
        gfx_probe_render_multipass(g_time);
    } else if (g_page == 2) {
        gfx_probe_render(g_time);
    } else if (g_page == 0) {
        plat_gfx_bind_texture(0, g_tex_pos, NULL);     /* left: uncompressed */
        plat_gfx_draw(g_mesh_quad);
        plat_gfx_bind_texture(0, g_tex_etc1, NULL);    /* right: ETC1 */
        plat_gfx_draw(g_mesh_quad_etc1);
    } else {
        plat_gfx_bind_texture(0, g_tex, NULL);         /* gray panel (white texture * gray vertex color) */
        plat_gfx_draw(g_fmt_bg);
        for (int i = 0; i < NUM_FMT_CELLS; i++) {
            if (g_fmt_tex[i] == PLAT_TEXTURE_NONE || g_fmt_mesh[i] == PLAT_MESH_NONE) continue;
            plat_gfx_bind_texture(0, g_fmt_tex[i], NULL);
            plat_gfx_draw(g_fmt_mesh[i]);
        }
    }
}

void game_shutdown(void)
{
    demo_level_end();
    gfx_probe_shutdown();
    audio_smoke_shutdown();
    plat_gfx_mesh_destroy(g_mesh);
    plat_gfx_mesh_destroy(g_mesh_far);
    plat_gfx_mesh_destroy(g_mesh_back);
    plat_gfx_mesh_destroy(g_mesh_quad);
    plat_gfx_mesh_destroy(g_mesh_quad_etc1);
    plat_gfx_texture_destroy(g_tex_pos);
    plat_gfx_texture_destroy(g_tex_etc1);
    plat_gfx_texture_destroy(g_tex);
    plat_gfx_mesh_destroy(g_fmt_bg);
    for (int i = 0; i < NUM_FMT_CELLS; i++) {
        plat_gfx_mesh_destroy(g_fmt_mesh[i]);
        plat_gfx_texture_destroy(g_fmt_tex[i]);
        g_fmt_mesh[i] = PLAT_MESH_NONE;
        g_fmt_tex[i]  = PLAT_TEXTURE_NONE;
    }
    g_mesh = g_mesh_far = g_mesh_back = g_mesh_quad = g_mesh_quad_etc1 = g_fmt_bg = PLAT_MESH_NONE;
    g_tex = g_tex_pos = g_tex_etc1 = PLAT_TEXTURE_NONE;
}
