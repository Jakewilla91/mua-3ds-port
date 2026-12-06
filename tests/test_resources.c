/* Resource failure tests: the graphics backend and game_init must survive any single
 * creation failing, exhaustion of the slot tables, and bad arguments, without leaking
 * or breaking later creations. Uses the host backend's fault injection. */
#include "game.h"
#include "platform/platform.h"
#include "platform/membudget.h"
#include "host_gfx.h"
#include "gfx_probe.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

typedef struct { float p[3]; float uv[2]; uint8_t c[4]; } V;

static PlatVertexLayout layout(void)
{
    PlatVertexLayout l = { 0 };
    l.stride = sizeof(V);
    l.attr[PLAT_ATTR_POSITION]  = (PlatAttr){ true, PLAT_COMP_F32, 3, false, 0 };
    l.attr[PLAT_ATTR_TEXCOORD0] = (PlatAttr){ true, PLAT_COMP_F32, 2, false, 12 };
    l.attr[PLAT_ATTR_COLOR0]    = (PlatAttr){ true, PLAT_COMP_U8,  4, true,  20 };
    return l;
}

static PlatMesh mk_mesh(void)
{
    static const V tri[3] = { {{0,0,0},{0,0},{255,255,255,255}}, {{1,0,0},{1,0},{255,255,255,255}}, {{0,1,0},{0,1},{255,255,255,255}} };
    static const uint16_t idx[3] = { 0, 1, 2 };
    PlatVertexLayout l = layout();
    return plat_gfx_mesh_create(tri, 3, &l, idx, 3, PLAT_PRIM_TRIANGLES);
}
static PlatTexture mk_tex(void)
{
    static uint8_t px[8 * 8 * 4];
    return plat_gfx_texture_create(px, 8, 8, PLAT_TEX_RGBA8, NULL);
}

static void test_injected_failure_is_clean(void)
{
    host_gfx_reset();
    PlatGfxStats st;
    host_gfx_fail_texture_in(2);
    PlatTexture a = mk_tex(), b = mk_tex(), c = mk_tex();
    CHECK(a != PLAT_TEXTURE_NONE); CHECK(b == PLAT_TEXTURE_NONE); CHECK(c != PLAT_TEXTURE_NONE);
    plat_gfx_get_stats(&st);
    CHECK(st.textures_live == 2); CHECK(st.failed_creates == 1);
    plat_gfx_texture_destroy(b);                       /* destroying NONE: no-op, not an error */
    plat_gfx_texture_destroy(a); plat_gfx_texture_destroy(c);
    plat_gfx_get_stats(&st);
    CHECK(st.textures_live == 0);

    host_gfx_fail_mesh_in(1);
    PlatMesh m = mk_mesh();
    CHECK(m == PLAT_MESH_NONE);
    plat_gfx_draw(m);                                  /* drawing NONE must not crash */
    plat_gfx_bind_texture(0, PLAT_TEXTURE_NONE, NULL);
    PlatMesh m2 = mk_mesh();                           /* recovered: the next one works */
    CHECK(m2 != PLAT_MESH_NONE);
    plat_gfx_mesh_destroy(m2);
    plat_gfx_get_stats(&st);
    CHECK(st.meshes_live == 0);
}

static void test_exhaustion_and_reuse(void)
{
    host_gfx_reset();
    PlatGfxStats st;
    plat_gfx_get_stats(&st);
    unsigned ts = st.texture_slots, ms = st.mesh_slots;
    PlatTexture t[1024]; PlatMesh m[2048];
    CHECK(ts <= 1024 && ms <= 2048);
    for (unsigned i = 0; i < ts; i++) { t[i] = mk_tex(); CHECK(t[i] != PLAT_TEXTURE_NONE); }
    CHECK(mk_tex() == PLAT_TEXTURE_NONE);              /* table full -> NONE, not a crash */
    for (unsigned i = 0; i < ms; i++) { m[i] = mk_mesh(); CHECK(m[i] != PLAT_MESH_NONE); }
    CHECK(mk_mesh() == PLAT_MESH_NONE);
    plat_gfx_texture_destroy(t[7]);                    /* free one slot -> creation works again */
    PlatTexture again = mk_tex();
    CHECK(again != PLAT_TEXTURE_NONE);
    for (unsigned i = 0; i < ts; i++) if (i != 7) plat_gfx_texture_destroy(t[i]);
    plat_gfx_texture_destroy(again);
    for (unsigned i = 0; i < ms; i++) plat_gfx_mesh_destroy(m[i]);
    plat_gfx_get_stats(&st);
    CHECK(st.textures_live == 0 && st.meshes_live == 0);
}

static void test_bad_arguments(void)
{
    host_gfx_reset();
    static uint8_t px[64 * 64 * 4];
    CHECK(plat_gfx_texture_create(px, 100, 64, PLAT_TEX_RGBA8, NULL) == PLAT_TEXTURE_NONE);   /* not pow2 */
    CHECK(plat_gfx_texture_create(px, 2048, 64, PLAT_TEX_RGBA8, NULL) == PLAT_TEXTURE_NONE);  /* too big  */
    CHECK(plat_gfx_texture_create(px, 4, 4, PLAT_TEX_RGBA8, NULL) == PLAT_TEXTURE_NONE);      /* < 8      */
    CHECK(plat_gfx_texture_create(NULL, 8, 8, PLAT_TEX_RGBA8, NULL) == PLAT_TEXTURE_NONE);
    PlatVertexLayout l = layout();
    CHECK(plat_gfx_mesh_create(NULL, 3, &l, NULL, 0, PLAT_PRIM_TRIANGLES) == PLAT_MESH_NONE);
    PlatGfxStats st;
    plat_gfx_get_stats(&st);
    CHECK(st.textures_live == 0 && st.meshes_live == 0);   /* rejected creations leave nothing behind */
    plat_gfx_texture_destroy(9999);                        /* junk handles are ignored */
    plat_gfx_mesh_destroy(9999);
}

/* Backend caps, invalid fog arguments and the diagnostics report (which must cope with every counter being non-zero). */
static void test_caps_fog_validation_and_report(void)
{
    host_gfx_reset();
    PlatGfxCaps caps;
    plat_gfx_get_caps(&caps);
    CHECK(caps.max_combiner_stages > 0 && caps.max_texture_units > 0 && caps.max_texture_size >= 8 && caps.texture_pow2_only);
    plat_gfx_set_stereo(0.5f);                                           /* host: accepted and ignored */
    PlatFog bad[] = {
        { PLAT_FOG_LINEAR, 10.0f, 5.0f, 0.0f, 0 },                       /* end before start */
        { PLAT_FOG_EXP,    0.0f, 0.0f, -1.0f, 0 },                       /* negative density */
        { PLAT_FOG_EXP2,   0.0f, 0.0f, NAN, 0 },
        { PLAT_FOG_LINEAR, INFINITY, 1.0f, 0.0f, 0 },
    };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) plat_gfx_set_fog(&bad[i]);
    PlatFog ok = { PLAT_FOG_LINEAR, 1.0f, 10.0f, 0.0f, 0x808080FFu };
    plat_gfx_set_fog(&ok);
    plat_gfx_set_fog(NULL);
    PlatTexture t = plat_gfx_texture_create(NULL, 8, 8, PLAT_TEX_RGBA8, NULL);        /* refused */
    CHECK(t == PLAT_TEXTURE_NONE);
    plat_gfx_texture_destroy(9999);
    host_gfx_report();                                                   /* prints; the point is that it does not crash */
}

/* Every page change ends one demo level and begins the next: 200 changes leave no growth, no leak, no live level at the end. */
static void test_level_changes_do_not_leak(void)
{
    host_gfx_reset();
    CHECK(game_init());
    PlatGfxStats st0, st;
    plat_gfx_get_stats(&st0);
    for (int i = 0; i < 200; i++) { game_next_page(); game_update(0.016f); game_render(); }
    plat_gfx_get_stats(&st);
    CHECK(st.textures_live == st0.textures_live && st.meshes_live == st0.meshes_live);
    CHECK(game_level_leaks() == 0);
    game_shutdown();
    plat_gfx_get_stats(&st);
    CHECK(st.textures_live == 0 && st.meshes_live == 0);
    CHECK(game_level_leaks() == 0);
}

/* Fail every creation in game_init in turn (n-th texture, n-th mesh): it must not crash, must
 * report the count, must keep running frames, and shutdown must leave nothing live. */
static void test_game_init_survives_each_failure(void)
{
    for (int kind = 0; kind < 2; kind++) {
        for (unsigned n = 1; n <= 24; n++) {
            host_gfx_reset();
            if (kind == 0) host_gfx_fail_texture_in(n); else host_gfx_fail_mesh_in(n);
            bool ok = game_init();
            CHECK(ok);
            int failed = game_failed_resources();
            for (int f = 0; f < 3; f++) { game_update(0.016f); game_render(); }
            game_shutdown();
            PlatGfxStats st;
            plat_gfx_get_stats(&st);
            CHECK(st.textures_live == 0 && st.meshes_live == 0);
            CHECK(game_level_leaks() == 0);
            /* n beyond the number of creations game_init makes: nothing was injected */
            if (st.failed_creates == 0) CHECK(failed == 0);
            else CHECK(failed >= 1);
            game_shutdown();                               /* a second shutdown is harmless */
        }
    }
}

static void test_game_init_exhausted_tables(void)
{
    host_gfx_reset();
    PlatGfxStats st;
    plat_gfx_get_stats(&st);
    static PlatTexture t[1024]; static PlatMesh m[2048];
    for (unsigned i = 0; i < st.texture_slots; i++) t[i] = mk_tex();
    for (unsigned i = 0; i < st.mesh_slots; i++) m[i] = mk_mesh();
    CHECK(game_init());                                    /* every game resource fails */
    CHECK(game_failed_resources() > 0);
    game_update(0.016f); game_render();
    game_shutdown();
    for (unsigned i = 0; i < st.texture_slots; i++) plat_gfx_texture_destroy(t[i]);
    for (unsigned i = 0; i < st.mesh_slots; i++) plat_gfx_mesh_destroy(m[i]);
    plat_gfx_get_stats(&st);
    CHECK(st.textures_live == 0 && st.meshes_live == 0);
    CHECK(game_init());                                    /* and with room again, all of it is created */
    CHECK(game_failed_resources() == 0);
    game_shutdown();
}

static PlatCombinerStage chain_stage(void)
{
    PlatCombinerStage st;
    memset(&st, 0, sizeof st);
    PlatTevChannel c = { PLAT_TEV_ZERO, PLAT_TEV_TEXTURE, PLAT_TEV_PREV, PLAT_TEV_ZERO };
    c.op = PLAT_TEV_ADD; c.bias = PLAT_TEV_BIAS_0; c.scale = PLAT_TEV_SCALE_1; c.clamp = true;
    st.color = c; st.alpha = c;
    return st;
}

static void test_multipass_backend(void)
{
    host_gfx_reset();
    PlatCombinerStage st[9];
    for (int i = 0; i < 9; i++) st[i] = chain_stage();
    int bad = -1;
    CHECK(plat_gfx_combiner_passes() == 0);
    CHECK(plat_gfx_set_combiner(st, 9, &bad) == PLAT_COMBINER_OK);     /* 9 stages: two passes */
    CHECK(plat_gfx_combiner_passes() == 2);
    PlatMesh m = mk_mesh();
    unsigned multi, failed, errors;
    plat_gfx_draw(m); plat_gfx_draw(m);
    host_gfx_pass_stats(&multi, &failed, &errors);
    CHECK(multi == 2 && failed == 0 && errors == 0);

    host_gfx_fail_pass_in(1);                                          /* the offscreen target is not available */
    plat_gfx_draw(m);
    host_gfx_pass_stats(&multi, &failed, &errors);
    CHECK(multi == 3 && failed == 1 && errors == 0);
    plat_gfx_draw(m);                                                  /* and the next draw is fine again */
    host_gfx_pass_stats(&multi, &failed, &errors);
    CHECK(failed == 1 && errors == 0);

    CHECK(plat_gfx_set_combiner(st, 3, &bad) == PLAT_COMBINER_OK && plat_gfx_combiner_passes() == 1);
    plat_gfx_draw(m);
    host_gfx_pass_stats(&multi, &failed, &errors);
    CHECK(multi == 4);                                                 /* single pass draws are not counted again */

    st[0].color.out_reg = 9;                                           /* a rejected program keeps the old one */
    CHECK(plat_gfx_set_combiner(st, 9, &bad) == PLAT_COMBINER_UNSUPPORTED_STAGE && bad == 0);
    CHECK(plat_gfx_combiner_passes() == 1);
    plat_gfx_mesh_destroy(m);
}

static void test_multipass_probe_page(void)
{
    host_gfx_reset();
    CHECK(gfx_probe_init());
    gfx_probe_render_multipass(0.0f);
    gfx_probe_render_multipass(1.0f);
    unsigned multi, failed, errors;
    host_gfx_pass_stats(&multi, &failed, &errors);
    CHECK(gfx_probe_rejected_combiners() == 0);            /* every program of the page is accepted */
    printf("multipass probe page: multipass draws=%u failed=%u sequencing errors=%u\n", multi, failed, errors);
    CHECK(multi == 2 * 5 && failed == 0 && errors == 0);   /* 5 multipass cells per render: chain, register, 4 textures, 2 spheres */
    CHECK(gfx_probe_failed_resources() == 0);
    gfx_probe_shutdown();
    CHECK(plat_mem_balanced());                                        /* and every byte is given back: no leak */
}

static void test_copy_probe_page(void)
{
    host_gfx_reset();
    plat_mem_reset();
    CHECK(gfx_probe_init());
    CHECK(!plat_mem_balanced());                                       /* the probe's textures and meshes are booked */
    plat_gfx_begin_screen(SCREEN_BOTTOM);
    gfx_probe_render_copy(0.0f);
    gfx_probe_render_copy(1.0f);
    unsigned ok, bad;
    host_gfx_copy_stats(&ok, &bad);
    CHECK(ok == 4 && bad == 0);
    CHECK(gfx_probe_copy_failures() == 0 && gfx_probe_rejected_combiners() == 0);
    CHECK(gfx_probe_failed_resources() == 0);
    gfx_probe_shutdown();
}

static void test_probe_sphere_winding(void)
{
    CHECK(gfx_probe_sphere_bad_triangles() == 0);   /* back-face culling must keep the outside */
}

int main(void)
{
    test_probe_sphere_winding();
    test_multipass_backend();
    test_multipass_probe_page();
    test_copy_probe_page();
    test_injected_failure_is_clean();
    test_exhaustion_and_reuse();
    test_bad_arguments();
    test_caps_fog_validation_and_report();
    test_level_changes_do_not_leak();
    test_game_init_survives_each_failure();
    test_game_init_exhausted_tables();
    printf(fails ? "%d failure(s)\n" : "resources: all passed\n", fails);
    return fails != 0;
}
