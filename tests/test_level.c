/* Per-level memory lifecycle: arena + tracked GPU resources + leak check, on the host backend. */
#include "level.h"
#include "platform/platform.h"
#include "platform/membudget.h"
#include "host_gfx.h"
#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static PlatMesh mesh_via(PlatMesh (*create)(const void*, int, const PlatVertexLayout*, const uint16_t*, int, PlatPrimitive))
{
    static const float v[9] = { 0, 0, 0, 1, 0, 0, 0, 1, 0 };
    PlatVertexLayout l;
    memset(&l, 0, sizeof l);
    l.stride = 12;
    l.attr[PLAT_ATTR_POSITION] = (PlatAttr){ true, PLAT_COMP_F32, 3, false, 0 };
    return create(v, 3, &l, NULL, 0, PLAT_PRIM_TRIANGLES);
}
static size_t cur_bytes(void)
{
    PlatMemStats s;
    plat_mem_get_stats(&s);
    size_t t = 0;
    for (int c = 0; c < PLAT_MEM_COUNT; c++) t += s.cat[c].cur;
    return t;
}
static void fresh(void) { host_gfx_reset(); plat_mem_reset(); }

static void test_basic(void)
{
    fresh();
    CHECK(!level_active() && level_id() == -1 && level_arena() == NULL);
    CHECK(level_texture_create(NULL, 8, 8, PLAT_TEX_RGBA8, NULL) == PLAT_TEXTURE_NONE);        /* no level: refused */
    CHECK(mesh_via(level_mesh_create) == PLAT_MESH_NONE);
    LevelReport r = level_end();
    CHECK(!r.ran && r.clean);                                                                    /* ending nothing is fine */
    CHECK(!level_begin(1, 0) && !level_active());                                                /* no arena, nothing left active */
    CHECK(level_begin(7, 4096));
    CHECK(level_active() && level_id() == 7 && level_arena() != NULL);
    CHECK(!level_begin(8, 4096) && level_id() == 7);                                             /* one at a time */
    int* a = PLAT_ARENA_ARRAY(level_arena(), int, 100);
    CHECK(a != NULL);
    r = level_end();
    CHECK(r.ran && r.id == 7 && r.clean && r.arena_cap == 4096 && r.arena_peak >= 400 && r.arena_allocs == 1 && r.arena_failed == 0);
    CHECK(!level_active() && level_arena() == NULL);
    CHECK(!level_end().ran);                                                                     /* second end: nothing */
}

static void test_arena_too_small_is_reported(void)
{
    fresh();
    CHECK(level_begin(1, 256));
    CHECK(PLAT_ARENA_ARRAY(level_arena(), char, 200) != NULL);
    CHECK(PLAT_ARENA_ARRAY(level_arena(), char, 200) == NULL);
    LevelReport r = level_end();
    CHECK(r.arena_failed == 1 && r.arena_failed_bytes == 200 && r.clean);          /* too small is not a leak, but it is visible */
}

static uint8_t g_px[16 * 8 * 4];

static void test_tracked_resources_are_freed(void)
{
    fresh();
    size_t base = cur_bytes();
    PlatGfxStats st;
    CHECK(level_begin(2, 1024));
    CHECK(level_texture_create(NULL, 8, 8, PLAT_TEX_RGBA8, NULL) == PLAT_TEXTURE_NONE);          /* the backend refuses NULL data: counted */
    PlatTexture a = level_texture_create(g_px, 8, 8, PLAT_TEX_RGBA8, NULL), b = level_texture_create(g_px, 16, 8, PLAT_TEX_RGBA8, NULL);
    PlatMesh m = mesh_via(level_mesh_create);
    CHECK(a && b && m);
    CHECK(cur_bytes() > base);
    CHECK(level_texture_destroy(b));                                                             /* early release */
    LevelReport r = level_end();
    CHECK(r.clean && r.leaked_bytes == 0);
    CHECK(r.textures_created == 2 && r.meshes_created == 1 && r.textures_freed_at_end == 1 && r.meshes_freed_at_end == 1);
    CHECK(r.refused == 1 && r.gpu_peak_linear > 0);
    CHECK(cur_bytes() == base);
    plat_gfx_get_stats(&st);
    CHECK(st.textures_live == 0 && st.meshes_live == 0);
    CHECK(plat_mem_balanced());
}

static void test_leak_is_detected(void)
{
    fresh();
    CHECK(level_begin(3, 1024));
    PlatTexture rogue = plat_gfx_texture_create(g_px, 8, 8, PLAT_TEX_RGBA8, NULL);   /* behind the level's back, never destroyed */
    CHECK(rogue != PLAT_TEXTURE_NONE);
    LevelReport r = level_end();
    CHECK(!r.clean && r.leaked_bytes == plat_tex_bytes(PLAT_TEX_RGBA8, 8, 8));
    plat_gfx_texture_destroy(rogue);
    CHECK(plat_mem_balanced());
    /* a resource from BEFORE the level may be freed during it: that is below the baseline, not a leak */
    PlatTexture old = plat_gfx_texture_create(g_px, 8, 8, PLAT_TEX_RGBA8, NULL);
    CHECK(level_begin(4, 1024));
    plat_gfx_texture_destroy(old);
    r = level_end();
    CHECK(r.clean);
}

static void test_destroy_ownership(void)
{
    fresh();
    PlatTexture outside = plat_gfx_texture_create(g_px, 8, 8, PLAT_TEX_RGBA8, NULL);
    CHECK(level_begin(5, 1024));
    PlatTexture mine = level_texture_create(g_px, 8, 8, PLAT_TEX_RGBA8, NULL);
    CHECK(!level_texture_destroy(outside));                 /* not this level's: refused, still alive */
    PlatGfxStats st;
    plat_gfx_get_stats(&st);
    CHECK(st.textures_live == 2);
    CHECK(!level_texture_destroy(PLAT_TEXTURE_NONE));       /* NONE: nothing to do, not an error */
    CHECK(!level_mesh_destroy(PLAT_MESH_NONE) && !level_mesh_destroy(99));
    CHECK(level_texture_destroy(mine));
    CHECK(!level_texture_destroy(mine));                    /* twice: the second is not ours any more */
    LevelReport r = level_end();
    CHECK(r.bad_destroys == 3 && !r.clean);                 /* outside, mesh 99, second destroy of mine */
    plat_gfx_texture_destroy(outside);
    CHECK(plat_mem_balanced());
}

static void test_tracking_table_full_and_backend_failure(void)
{
    fresh();
    CHECK(level_begin(6, 1024));
    unsigned made = 0;
    for (int i = 0; i < LEVEL_MAX_TRACKED + 10; i++) made += level_texture_create(g_px, 8, 8, PLAT_TEX_RGBA8, NULL) != PLAT_TEXTURE_NONE;
    CHECK(made == LEVEL_MAX_TRACKED);                                                 /* the backend has 256 slots: the table is the limit */
    PlatGfxStats st;
    plat_gfx_get_stats(&st);
    CHECK(st.textures_live == LEVEL_MAX_TRACKED);                                     /* the refused ones were NOT created */
    host_gfx_fail_texture_in(1);
    CHECK(level_texture_destroy(1) && level_texture_create(g_px, 8, 8, PLAT_TEX_RGBA8, NULL) == PLAT_TEXTURE_NONE);   /* slot free, backend says no */
    LevelReport r = level_end();
    CHECK(r.clean && r.refused == 11 && r.textures_freed_at_end == LEVEL_MAX_TRACKED - 1);
    plat_gfx_get_stats(&st);
    CHECK(st.textures_live == 0 && plat_mem_balanced());
}

static void test_many_levels_no_growth(void)
{
    fresh();
    size_t base = cur_bytes();
    for (int lv = 0; lv < 100; lv++) {
        CHECK(level_begin(lv, 32 * 1024));
        for (int i = 0; i < 40; i++) CHECK(PLAT_ARENA_ARRAY(level_arena(), int, 64) != NULL);
        PlatTexture t = level_texture_create(g_px, 8, 8, PLAT_TEX_RGBA8, NULL);
        PlatMesh m = mesh_via(level_mesh_create);
        CHECK(t && m);
        if (lv % 3 == 0) CHECK(level_texture_destroy(t));          /* some freed early, some left to level_end */
        LevelReport r = level_end();
        CHECK(r.clean && r.arena_failed == 0 && r.arena_allocs == 40);
        CHECK(cur_bytes() == base);
    }
    PlatGfxStats st;
    plat_gfx_get_stats(&st);
    CHECK(st.textures_live == 0 && st.meshes_live == 0 && plat_mem_balanced());
}

int main(void)
{
    test_basic();
    test_arena_too_small_is_reported();
    test_tracked_resources_are_freed();
    test_leak_is_detected();
    test_destroy_ownership();
    test_tracking_table_full_and_backend_failure();
    test_many_levels_no_growth();
    if (fails) { printf("level: %d FAILED\n", fails); return 1; }
    printf("level: all passed\n");
    return 0;
}
