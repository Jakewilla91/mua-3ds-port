#include "game.h"
#include "platform/platform.h"
#include <string.h>

/* Placeholder. Decompiled/reconstructed game logic goes in this directory,
 * one subsystem per file (combat, ai, ui, save, ...), calling only plat_*.
 *
 * For now this exercises the graphics interface so both backends get a
 * smoke test: one textured, vertex-colored, alpha-blended triangle list. */

static float g_time;
static PlatMesh    g_mesh;
static PlatTexture g_tex;
static PlatRenderState g_state;
static PlatCombinerStage g_stage;
static PlatSound g_beep;
static float g_beep_timer;

typedef struct { float pos[3]; float uv[2]; uint8_t color[4]; } Vertex;

bool game_init(void)
{
    g_time = 0.0f;

    static const Vertex verts[3] = {
        /* red bottom-left, green bottom-right, blue top: shows orientation on screen */
        { { -0.5f, -0.5f, 0.0f }, { 0.0f, 0.0f }, { 255,   0,   0, 255 } },
        { {  0.5f, -0.5f, 0.0f }, { 1.0f, 0.0f }, {   0, 255,   0, 255 } },
        { {  0.0f,  0.5f, 0.0f }, { 0.5f, 1.0f }, {   0,   0, 255, 255 } },
    };
    static const uint16_t idx[3] = { 0, 1, 2 };

    PlatVertexLayout layout = { 0 };
    layout.stride = sizeof(Vertex);
    layout.attr[PLAT_ATTR_POSITION]  = (PlatAttr){ true, PLAT_COMP_F32, 3, false, 0 };
    layout.attr[PLAT_ATTR_TEXCOORD0] = (PlatAttr){ true, PLAT_COMP_F32, 2, false, 12 };
    layout.attr[PLAT_ATTR_COLOR0]    = (PlatAttr){ true, PLAT_COMP_U8,  4, true,  20 };

    g_mesh = plat_gfx_mesh_create(verts, 3, &layout, idx, 3, PLAT_PRIM_TRIANGLES);

    /* Opaque white. All bytes 0xFF, so it is identical in linear and tiled layouts. */
    static uint8_t pixels[8 * 8 * 4];
    memset(pixels, 0xFF, sizeof pixels);
    PlatSampler smp = { PLAT_WRAP_CLAMP, PLAT_WRAP_CLAMP, PLAT_FILTER_LINEAR, PLAT_FILTER_LINEAR, false };
    g_tex = plat_gfx_texture_create(pixels, 8, 8, PLAT_TEX_RGBA8, &smp);

    plat_log("game_init: mesh handle %u, texture handle %u", (unsigned)g_mesh, (unsigned)g_tex);

    plat_gfx_default_render_state(&g_state);
    /* Smoke test: rule out winding/depth-convention problems while bringing the 3DS
     * path up. TODO: restore culling and depth test once the 3DS depth convention is settled
     * (PICA clears depth to 0 and citro3d defaults to GREATER; GX-style LEQUAL needs care). */
    g_state.cull = PLAT_CULL_NONE;
    g_state.depth_test = false;
    g_state.depth_write = false;
    g_state.blend_enable = true;
    g_state.blend_src = PLAT_BF_SRC_ALPHA;
    g_state.blend_dst = PLAT_BF_INV_SRC_ALPHA;

    /* Classic GX "modulate": out = texture * raster, color and alpha. */
    PlatTevChannel mod = { PLAT_TEV_ZERO, PLAT_TEV_TEXTURE, PLAT_TEV_RASTER, PLAT_TEV_ZERO,
                           PLAT_TEV_ADD, PLAT_TEV_BIAS_0, PLAT_TEV_SCALE_1, true, 0 };
    g_stage.color = mod;
    g_stage.alpha = mod;
    g_stage.tex_unit = 0;
    g_stage.texcoord = 0;

    /* Audio smoke test: a 0.25 s, 440 Hz PCM16 beep, replayed once a second. */
    {
        static int16_t beep[8000];
        const int n = 8000;
        for (int i = 0; i < n; i++) {
            /* triangle wave, period 32000/440 ~ 72.7 samples */
            float ph = (float)i * 440.0f / 32000.0f;
            ph -= (float)(int)ph;
            float tri = ph < 0.5f ? ph * 4.0f - 1.0f : 3.0f - ph * 4.0f;
            beep[i] = (int16_t)(tri * 6000.0f);
        }
        PlatSoundDesc d = { 0 };
        d.format = PLAT_SND_PCM16_MONO;
        d.sample_rate = 32000;
        d.num_samples = n;
        g_beep = plat_audio_sound_create(beep, sizeof beep, &d);
        g_beep_timer = 0.0f;
    }

    int bad = -1;
    PlatCombinerResult cr = plat_gfx_set_combiner(&g_stage, 1, &bad);
    if (cr != PLAT_COMBINER_OK) {
        plat_log("game_init: set_combiner failed, result %d at stage %d", (int)cr, bad);
        return false;
    }

    if (g_mesh == PLAT_MESH_NONE || g_tex == PLAT_TEXTURE_NONE) {
        plat_log("game_init: mesh or texture creation failed");
        return false;
    }
    return true;
}

void game_update(float dt)
{
    PlatInput in;
    plat_input_poll(&in);
    g_time += dt;

    g_beep_timer -= dt;
    if (g_beep_timer <= 0.0f && g_beep != PLAT_SOUND_NONE) {
        PlatPlayParams pp;
        plat_audio_default_play_params(&pp);
        pp.volume = 0.5f;
        plat_audio_play(g_beep, &pp);
        g_beep_timer = 1.0f;
    }
}

void game_render(void)
{
    plat_gfx_begin_screen(SCREEN_TOP);
    plat_gfx_clear(0x202030FFu);
    static const float ident[16] = { 1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1 };
    plat_gfx_set_modelview(ident);
    plat_gfx_set_projection(ident);
    plat_gfx_set_render_state(&g_state);
    plat_gfx_bind_texture(0, g_tex, NULL);
    plat_gfx_draw(g_mesh);

    plat_gfx_begin_screen(SCREEN_BOTTOM);
    plat_gfx_clear(0x101018FFu);
}

void game_shutdown(void)
{
    plat_gfx_mesh_destroy(g_mesh);
    plat_gfx_texture_destroy(g_tex);
}
