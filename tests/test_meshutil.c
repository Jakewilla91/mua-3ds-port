#include "platform/meshutil.h"
#include <math.h>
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

static void test_repack(void)
{
    /* A source layout deliberately unlike the canonical one: s16 pos, u8 color first,
     * normalized s16 uv, extra padding bytes. stride 16. */
    typedef struct { uint8_t c[4]; int16_t p[3]; int16_t uv[2]; uint8_t pad[2]; } Src;
    CHECK(sizeof(Src) == 16);
    CHECK(sizeof(PlatCanonVertex) == PLAT_CANON_VERTEX_BYTES);
    Src s[2] = {
        { { 255, 128, 0, 64 }, { 10, -20, 30 }, { 32767, -32767 }, { 0, 0 } },
        { { 0, 0, 0, 0 },      { 0, 0, 0 },     { 0, 0 },          { 0, 0 } },
    };
    PlatVertexLayout L; memset(&L, 0, sizeof L);
    L.stride = 16;
    L.attr[PLAT_ATTR_COLOR0]    = (PlatAttr){ true, PLAT_COMP_U8,  4, true,  0 };
    L.attr[PLAT_ATTR_POSITION]  = (PlatAttr){ true, PLAT_COMP_S16, 3, false, 4 };
    L.attr[PLAT_ATTR_TEXCOORD0] = (PlatAttr){ true, PLAT_COMP_S16, 2, true,  10 };
    PlatCanonVertex o[2];
    CHECK(plat_mesh_repack(s, 2, &L, o));
    CHECK(o[0].pos[0] == 10.0f && o[0].pos[1] == -20.0f && o[0].pos[2] == 30.0f);
    CHECK(o[0].uv[0] == 1.0f && o[0].uv[1] == -1.0f);    /* uv stays in the GX convention (no flip here) */
    CHECK(o[1].uv[0] == 0.0f && o[1].uv[1] == 0.0f);
    CHECK(o[0].color[0] == 255 && o[0].color[1] == 128 && o[0].color[2] == 0 && o[0].color[3] == 64);
    CHECK(o[1].color[3] == 0);

    { /* float position (2 comps), no uv, no color -> z 0, uv 0, white */
        float f[4] = { 1.5f, -2.5f, 3.0f, 4.0f };
        PlatVertexLayout F; memset(&F, 0, sizeof F);
        F.stride = 8;
        F.attr[PLAT_ATTR_POSITION] = (PlatAttr){ true, PLAT_COMP_F32, 2, false, 0 };
        PlatCanonVertex q[2];
        CHECK(plat_mesh_repack(f, 2, &F, q));
        CHECK(q[1].pos[0] == 3.0f && q[1].pos[1] == 4.0f && q[1].pos[2] == 0.0f);
        CHECK(q[0].uv[0] == 0.0f && q[0].uv[1] == 0.0f);
        CHECK(q[0].color[0] == 255 && q[0].color[1] == 255 && q[0].color[2] == 255 && q[0].color[3] == 255);
    }
    { /* uvs pass through unchanged (GX convention; the shader flips v after the texture matrix),
       * including out-of-range values; set 1 works the same; a one-component uv has v = 0 */
        const float f[5 * 2] = { 0.0f, 0.0f,  1.0f, 0.25f,  0.5f, 1.0f,  -0.5f, 1.5f,  2.0f, -1.0f };
        typedef struct { float p[2]; float uv[2]; float uvb[2]; } V;
        V vs[5];
        for (int i = 0; i < 5; i++) {
            vs[i].p[0] = vs[i].p[1] = 0.0f;
            vs[i].uv[0] = f[i * 2]; vs[i].uv[1] = f[i * 2 + 1];
            vs[i].uvb[0] = -f[i * 2]; vs[i].uvb[1] = f[i * 2 + 1] + 3.0f;
        }
        PlatVertexLayout F; memset(&F, 0, sizeof F);
        F.stride = sizeof(V);
        F.attr[PLAT_ATTR_POSITION]  = (PlatAttr){ true, PLAT_COMP_F32, 2, false, 0 };
        F.attr[PLAT_ATTR_TEXCOORD0] = (PlatAttr){ true, PLAT_COMP_F32, 2, false, 8 };
        PlatCanonVertex q[5];
        CHECK(plat_mesh_repack(vs, 5, &F, q));
        for (int i = 0; i < 5; i++) {
            CHECK(q[i].uv[0] == f[i * 2] && q[i].uv[1] == f[i * 2 + 1]);
            CHECK(q[i].uv1[0] == 0.0f && q[i].uv1[1] == 0.0f);      /* no set 1 -> (0, 0) */
        }
        F.attr[PLAT_ATTR_TEXCOORD1] = (PlatAttr){ true, PLAT_COMP_F32, 2, false, 16 };
        CHECK(plat_mesh_repack(vs, 5, &F, q));
        CHECK(q[3].uv1[0] == 0.5f && q[3].uv1[1] == 4.5f);
        F.attr[PLAT_ATTR_TEXCOORD0] = (PlatAttr){ true, PLAT_COMP_F32, 1, false, 8 };
        CHECK(plat_mesh_repack(vs, 5, &F, q));
        CHECK(q[1].uv[0] == 1.0f && q[1].uv[1] == 0.0f);
    }
    { /* normals: float, s8 (raw, any scale) and normalized s16 all become unit vectors in s8;
       * missing, zero and NaN normals become +z */
        typedef struct { float p[3]; float n[3]; } VF;
        typedef struct { float p[3]; int8_t n[3]; uint8_t pad; } VB;
        PlatVertexLayout F; memset(&F, 0, sizeof F);
        VF vf[4] = { { {0,0,0}, {0, 3, 4} }, { {0,0,0}, {0, 0, 0} }, { {0,0,0}, {NAN, 0, 0} }, { {0,0,0}, {-1, 0, 0} } };
        F.stride = sizeof(VF);
        F.attr[PLAT_ATTR_POSITION] = (PlatAttr){ true, PLAT_COMP_F32, 3, false, 0 };
        F.attr[PLAT_ATTR_NORMAL]   = (PlatAttr){ true, PLAT_COMP_F32, 3, false, 12 };
        PlatCanonVertex q[4];
        CHECK(plat_mesh_repack(vf, 4, &F, q));
        CHECK(q[0].normal[0] == 0 && q[0].normal[1] == 76 && q[0].normal[2] == 102 && q[0].normal[3] == 0);   /* .6, .8 * 127 */
        CHECK(q[1].normal[0] == 0 && q[1].normal[1] == 0 && q[1].normal[2] == 127);
        CHECK(q[2].normal[0] == 0 && q[2].normal[1] == 0 && q[2].normal[2] == 127);
        CHECK(q[3].normal[0] == -127 && q[3].normal[1] == 0 && q[3].normal[2] == 0);
        VB vb[2] = { { {0,0,0}, {0, 0, 64}, 0 }, { {0,0,0}, {-45, 45, 0}, 0 } };      /* GX-style 1/64 fixed point */
        VB* pvb = vb;
        PlatVertexLayout B; memset(&B, 0, sizeof B);
        B.stride = sizeof(VB);
        B.attr[PLAT_ATTR_POSITION] = (PlatAttr){ true, PLAT_COMP_F32, 3, false, 0 };
        B.attr[PLAT_ATTR_NORMAL]   = (PlatAttr){ true, PLAT_COMP_S8, 3, false, 12 };
        CHECK(plat_mesh_repack(pvb, 2, &B, q));
        CHECK(q[0].normal[2] == 127 && q[0].normal[0] == 0);
        CHECK(q[1].normal[0] == -90 && q[1].normal[1] == 90 && q[1].normal[2] == 0);
        /* no normal at all: +z */
        F.attr[PLAT_ATTR_NORMAL].present = false;
        CHECK(plat_mesh_repack(vf, 4, &F, q));
        CHECK(q[0].normal[2] == 127);
        /* a normal running past the stride is rejected */
        F.attr[PLAT_ATTR_NORMAL] = (PlatAttr){ true, PLAT_COMP_F32, 3, false, 20 };
        CHECK(!plat_mesh_repack(vf, 4, &F, q));
    }
    { /* float color: clamp, round, NaN -> 0; 3 components leave alpha opaque */
        float f[3 + 3] = { 0, 0, 0, 2.0f, -1.0f, 0.5f };
        PlatVertexLayout F; memset(&F, 0, sizeof F);
        F.stride = 24;
        F.attr[PLAT_ATTR_POSITION] = (PlatAttr){ true, PLAT_COMP_F32, 3, false, 0 };
        F.attr[PLAT_ATTR_COLOR0]   = (PlatAttr){ true, PLAT_COMP_F32, 3, false, 12 };
        uint8_t buf[24]; memcpy(buf, f, 24);
        PlatCanonVertex q[1];
        CHECK(plat_mesh_repack(buf, 1, &F, q));
        CHECK(q[0].color[0] == 255 && q[0].color[1] == 0 && q[0].color[2] == 128 && q[0].color[3] == 255);
        float nanv = 0.0f / (volatile float){ 0.0f };
        memcpy(buf + 12, &nanv, 4);
        CHECK(plat_mesh_repack(buf, 1, &F, q));
        CHECK(q[0].color[0] == 0);
    }
    { /* raw (non-normalized) u8 color is clamped to bytes as is */
        uint8_t b[16]; memset(b, 0, sizeof b);
        float z[3] = { 0, 0, 0 }; memcpy(b, z, 12);
        b[12] = 200; b[13] = 7; b[14] = 255; b[15] = 1;
        PlatVertexLayout F; memset(&F, 0, sizeof F);
        F.stride = 16;
        F.attr[PLAT_ATTR_POSITION] = (PlatAttr){ true, PLAT_COMP_F32, 3, false, 0 };
        F.attr[PLAT_ATTR_COLOR0]   = (PlatAttr){ true, PLAT_COMP_U8,  4, false, 12 };
        PlatCanonVertex q[1];
        CHECK(plat_mesh_repack(b, 1, &F, q));
        CHECK(q[0].color[0] == 200 && q[0].color[1] == 7 && q[0].color[2] == 255 && q[0].color[3] == 1);
    }
    { /* rejections, and dst untouched on failure */
        float f[3] = { 1, 2, 3 };
        PlatVertexLayout F; memset(&F, 0, sizeof F);
        F.stride = 12;
        PlatCanonVertex q[1]; memset(q, 0x5A, sizeof q);
        CHECK(!plat_mesh_repack(f, 1, &F, q));                              /* no position */
        F.attr[PLAT_ATTR_POSITION] = (PlatAttr){ true, PLAT_COMP_F32, 3, true, 0 };
        CHECK(!plat_mesh_repack(f, 1, &F, q));                              /* normalized position */
        F.attr[PLAT_ATTR_POSITION] = (PlatAttr){ true, PLAT_COMP_F32, 3, false, 4 };
        CHECK(!plat_mesh_repack(f, 1, &F, q));                              /* runs past the stride */
        F.attr[PLAT_ATTR_POSITION] = (PlatAttr){ true, PLAT_COMP_F32, 0, false, 0 };
        CHECK(!plat_mesh_repack(f, 1, &F, q));                              /* zero components */
        F.attr[PLAT_ATTR_POSITION] = (PlatAttr){ true, PLAT_COMP_F32, 3, false, 0 };
        F.attr[PLAT_ATTR_COLOR0]   = (PlatAttr){ true, PLAT_COMP_U8,  4, true, 10 };
        CHECK(!plat_mesh_repack(f, 1, &F, q));                              /* color past the stride */
        F.attr[PLAT_ATTR_COLOR0].present = false;
        CHECK(!plat_mesh_repack(NULL, 1, &F, q));
        CHECK(!plat_mesh_repack(f, 1, &F, NULL));
        F.stride = 0;
        CHECK(!plat_mesh_repack(f, 1, &F, q));
        CHECK(((uint8_t*)q)[0] == 0x5A);
        F.stride = 12;
        CHECK(plat_mesh_repack(f, 0, &F, q));                               /* zero vertices is fine */
    }
}

int main(void)
{
    test_repack();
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
