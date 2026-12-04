/* Resource failure tests: the graphics backend and game_init must survive any single
 * creation failing, exhaustion of the slot tables, and bad arguments, without leaking
 * or breaking later creations. Uses the host backend's fault injection. */
#include "game.h"
#include "platform/platform.h"
#include "host_gfx.h"
#include "gfx_probe.h"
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

static void test_probe_sphere_winding(void)
{
    CHECK(gfx_probe_sphere_bad_triangles() == 0);   /* back-face culling must keep the outside */
}

int main(void)
{
    test_probe_sphere_winding();
    test_injected_failure_is_clean();
    test_exhaustion_and_reuse();
    test_bad_arguments();
    test_game_init_survives_each_failure();
    test_game_init_exhausted_tables();
    printf(fails ? "%d failure(s)\n" : "resources: all passed\n", fails);
    return fails != 0;
}
