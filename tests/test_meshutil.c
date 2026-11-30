#include "platform/meshutil.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

static int same(const uint16_t* a, const uint16_t* b, int n) { return memcmp(a, b, (size_t)n * sizeof *a) == 0; }

static uint32_t rng_state = 12345;
static uint32_t rnd(void) { rng_state = rng_state * 1664525u + 1013904223u; return rng_state >> 8; }

static void test_triangulate(void)
{
    uint16_t out[64];
    int n;

    { /* triangles pass through; a trailing partial triangle is dropped */
        const uint16_t in[7] = { 5, 6, 7, 8, 9, 10, 99 };
        n = plat_mesh_triangulate(PLAT_PRIM_TRIANGLES, in, 7, out, 64);
        CHECK(n == 6); CHECK(same(out, in, 6));
    }
    { /* strip: winding alternates, so odd triangles swap their first two */
        const uint16_t in[5] = { 0, 1, 2, 3, 4 };
        const uint16_t want[9] = { 0,1,2,  2,1,3,  2,3,4 };
        n = plat_mesh_triangulate(PLAT_PRIM_TRIANGLE_STRIP, in, 5, out, 64);
        CHECK(n == 9); CHECK(same(out, want, 9));
    }
    { /* strip with a degenerate restart: degenerates dropped, parity kept */
        const uint16_t in[6] = { 0, 1, 2, 2, 3, 4 };
        const uint16_t want[6] = { 0,1,2,  3,2,4 };
        n = plat_mesh_triangulate(PLAT_PRIM_TRIANGLE_STRIP, in, 6, out, 64);
        CHECK(n == 6); CHECK(same(out, want, 6));
    }
    { /* fan */
        const uint16_t in[5] = { 9, 1, 2, 3, 4 };
        const uint16_t want[9] = { 9,1,2,  9,2,3,  9,3,4 };
        n = plat_mesh_triangulate(PLAT_PRIM_TRIANGLE_FAN, in, 5, out, 64);
        CHECK(n == 9); CHECK(same(out, want, 9));
    }
    { /* quads */
        const uint16_t in[8] = { 0,1,2,3, 4,5,6,7 };
        const uint16_t want[12] = { 0,1,2, 0,2,3, 4,5,6, 4,6,7 };
        n = plat_mesh_triangulate(PLAT_PRIM_QUADS, in, 8, out, 64);
        CHECK(n == 12); CHECK(same(out, want, 12));
        n = plat_mesh_triangulate(PLAT_PRIM_QUADS, in, 6, out, 64);   /* one whole quad + 2 spare */
        CHECK(n == 6);
    }
    { /* non-indexed (NULL) uses 0..count-1 */
        const uint16_t want[6] = { 0,1,2, 0,2,3 };
        n = plat_mesh_triangulate(PLAT_PRIM_QUADS, NULL, 4, out, 64);
        CHECK(n == 6); CHECK(same(out, want, 6));
    }
    { /* too short is valid and empty */
        const uint16_t in[2] = { 0, 1 };
        CHECK(plat_mesh_triangulate(PLAT_PRIM_TRIANGLE_STRIP, in, 2, out, 64) == 0);
        CHECK(plat_mesh_triangulate(PLAT_PRIM_TRIANGLE_FAN, in, 2, out, 64) == 0);
        CHECK(plat_mesh_triangulate(PLAT_PRIM_QUADS, in, 2, out, 64) == 0);
    }
    { /* errors */
        const uint16_t in[4] = { 0, 1, 2, 3 };
        CHECK(plat_mesh_triangulate(PLAT_PRIM_LINES, in, 4, out, 64) == -1);
        CHECK(plat_mesh_triangulate(PLAT_PRIM_POINTS, in, 4, out, 64) == -1);
        CHECK(plat_mesh_triangulate(PLAT_PRIM_QUADS, in, 4, out, 5) == -1);        /* capacity too small */
        CHECK(plat_mesh_triangulate(PLAT_PRIM_QUADS, in, -1, out, 64) == -1);
        CHECK(plat_mesh_triangulate(PLAT_PRIM_QUADS, in, 4, NULL, 64) == -1);
        CHECK(plat_mesh_triangulate(PLAT_PRIM_QUADS, NULL, 70000, out, 64) == -1); /* NULL indices limited to u16 */
        CHECK(plat_mesh_max_triangle_indices(PLAT_PRIM_LINES, 4) == -1);
    }
    { /* the advertised bound is never smaller than what is written */
        static uint16_t in[200], big[1200];
        for (int i = 0; i < 200; i++) in[i] = (uint16_t)(rnd() % 40);
        PlatPrimitive prims[] = { PLAT_PRIM_TRIANGLES, PLAT_PRIM_TRIANGLE_STRIP, PLAT_PRIM_TRIANGLE_FAN, PLAT_PRIM_QUADS };
        for (int p = 0; p < 4; p++)
            for (int cnt = 0; cnt <= 200; cnt += 7) {
                int bound = plat_mesh_max_triangle_indices(prims[p], cnt);
                int w = plat_mesh_triangulate(prims[p], in, cnt, big, bound);
                CHECK(w >= 0 && w <= bound && w % 3 == 0);
            }
    }
}

static void test_split(int ntri, int nverts, int maxv)
{
    int ni = ntri * 3;
    uint16_t* tris = malloc((size_t)ni * 2);
    uint16_t* loc  = malloc((size_t)ni * 2);
    uint16_t* vmap = malloc((size_t)ni * 2);
    PlatMeshChunk* ch = malloc(sizeof(PlatMeshChunk) * (size_t)ntri);
    for (int i = 0; i < ni; i++) tris[i] = (uint16_t)(rnd() % (uint32_t)nverts);

    int nc = plat_mesh_split(tris, ni, maxv, loc, vmap, ch, ntri);
    CHECK(nc >= 1);

    int total_idx = 0, expect_first = 0;
    for (int c = 0; c < nc && nc > 0; c++) {
        CHECK(ch[c].first_index == expect_first);
        CHECK(ch[c].index_count > 0 && ch[c].index_count % 3 == 0);
        CHECK(ch[c].vertex_count >= 1 && ch[c].vertex_count <= maxv);
        for (int i = 0; i < ch[c].index_count; i++) {
            int gi = ch[c].first_index + i;
            CHECK(loc[gi] < ch[c].vertex_count);
            CHECK(vmap[ch[c].first_vertex + loc[gi]] == tris[gi]);    /* maps back to the original vertex */
        }
        for (int a = 0; a < ch[c].vertex_count; a++)                   /* map entries are unique per chunk */
            for (int b = a + 1; b < ch[c].vertex_count; b++)
                CHECK(vmap[ch[c].first_vertex + a] != vmap[ch[c].first_vertex + b]);
        total_idx += ch[c].index_count;
        expect_first += ch[c].index_count;
    }
    CHECK(total_idx == ni);
    free(tris); free(loc); free(vmap); free(ch);
}

static void test_split_edges(void)
{
    uint16_t tris[6] = { 0, 1, 2, 2, 1, 3 }, loc[6], vmap[6];
    PlatMeshChunk ch[4];

    CHECK(plat_mesh_split(tris, 6, 100, loc, vmap, ch, 4) == 1);          /* fits in one chunk */
    CHECK(ch[0].vertex_count == 4 && ch[0].index_count == 6);
    CHECK(plat_mesh_split(tris, 6, 3, loc, vmap, ch, 4) == 2);            /* second tri needs a fresh chunk */
    CHECK(plat_mesh_split(tris, 6, 3, loc, vmap, ch, 1) == -1);           /* not enough chunk descriptors */
    CHECK(plat_mesh_split(tris, 6, 2, loc, vmap, ch, 4) == -1);           /* limit below a triangle */
    CHECK(plat_mesh_split(tris, 5, 10, loc, vmap, ch, 4) == -1);          /* not a multiple of 3 */
    CHECK(plat_mesh_split(tris, 0, 10, loc, vmap, ch, 4) == 0);           /* empty is fine */
    CHECK(plat_mesh_split(NULL, 6, 10, loc, vmap, ch, 4) == -1);

    { /* a triangle repeating a vertex counts it once */
        uint16_t deg[3] = { 7, 7, 8 }, l[3], v[3];
        PlatMeshChunk c[1];
        CHECK(plat_mesh_split(deg, 3, 3, l, v, c, 1) == 1);
        CHECK(c[0].vertex_count == 2);
    }
}

int main(void)
{
    test_triangulate();
    test_split(200, 300, 20);
    test_split(500, 60, 3);
    test_split(300, 40, 64);
    test_split(1, 10, 3);
    test_split_edges();

    if (failures) { printf("%d failure(s)\n", failures); return 1; }
    printf("meshutil: all checks passed\n");
    return 0;
}
