/* Lighting / texture matrix / fog math. Expected values are worked out by hand from the
 * formulas in include/platform/gfxfx.h, not computed with the code under test. */
#include "platform/gfxfx.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
static int near_f(float a, float b, float tol) { return fabsf(a - b) <= tol; }
#define NEAR(a, b) do { float _a = (a), _b = (b); if (!near_f(_a, _b, 1e-4f)) { printf("FAIL %s:%d  %s = %g, expected %g\n", __FILE__, __LINE__, #a, _a, _b); fails++; } } while (0)

static PlatLightState base_state(void)
{
    PlatLightState s;
    memset(&s, 0, sizeof s);
    s.lighting = true;
    s.material_diffuse[0] = s.material_diffuse[1] = s.material_diffuse[2] = 1.0f; s.material_diffuse[3] = 0.75f;
    return s;
}

static void test_light_pack(void)
{
    PlatLightState s = base_state();
    PlatLightUniforms u;

    /* nothing enabled: all lights are finite, colorless, unit-length */
    plat_light_pack(&s, &u);
    for (int i = 0; i < PLAT_MAX_LIGHTS; i++) {
        float l2 = u.pos[i][0] * u.pos[i][0] + u.pos[i][1] * u.pos[i][1] + u.pos[i][2] * u.pos[i][2];
        CHECK(near_f(l2, 1.0f, 1e-6f));
        CHECK(u.color[i][0] == 0 && u.color[i][1] == 0 && u.color[i][2] == 0);
        CHECK(u.atten[i][0] == 1.0f);
    }
    CHECK(u.mode[2] == 1.0f && u.mode[0] == 0.0f && u.mode[1] == 1.0f);

    /* directional: normalized; zero direction replaced; w = 0 */
    s.light_count = 3;
    s.lights[0] = (PlatLight){ true, { 0, 3, 4 }, true, { 1, 0.5f, 0.25f }, { 0, 0, 0 } };
    s.lights[1] = (PlatLight){ true, { 0, 0, 0 }, true, { 1, 1, 1 }, { 0, 0, 0 } };
    s.lights[2] = (PlatLight){ false, { 1, 0, 0 }, true, { 1, 1, 1 }, { 0, 0, 0 } };   /* disabled */
    plat_light_pack(&s, &u);
    NEAR(u.pos[0][1], 0.6f); NEAR(u.pos[0][2], 0.8f); CHECK(u.pos[0][3] == 0.0f);
    NEAR(u.color[0][1], 0.5f);
    NEAR(u.pos[1][2], 1.0f);
    CHECK(u.color[2][0] == 0.0f && u.pos[2][0] == 0.0f);

    /* point light: zero attenuation -> 1; negative -> 1; NaN position -> off; extra lights past the count off */
    s.light_count = 20;                                 /* clamped to 8 */
    s.lights[3] = (PlatLight){ true, { 1, 2, 3 }, false, { 1, 1, 1 }, { 0, 0, 0 } };
    s.lights[4] = (PlatLight){ true, { 1, 2, 3 }, false, { 1, 1, 1 }, { 1, -1, 0 } };
    s.lights[5] = (PlatLight){ true, { NAN, 2, 3 }, false, { 1, 1, 1 }, { 1, 0, 0 } };
    s.lights[6] = (PlatLight){ true, { 1, 2, 3 }, false, { 1, 1, 1 }, { 0.5f, 0.25f, 0.125f } };
    plat_light_pack(&s, &u);
    CHECK(u.pos[3][3] == 1.0f && u.atten[3][0] == 1.0f && u.atten[3][1] == 0.0f);
    CHECK(u.atten[4][0] == 1.0f && u.atten[4][1] == 0.0f);
    CHECK(u.color[5][0] == 0.0f);
    NEAR(u.atten[6][0], 0.5f); NEAR(u.atten[6][2], 0.125f);
    s.light_count = -3;
    plat_light_pack(&s, &u);
    for (int i = 0; i < PLAT_MAX_LIGHTS; i++) CHECK(u.color[i][0] == 0.0f);

    s.material_from_vertex = true; s.lighting = false;
    plat_light_pack(&s, &u);
    CHECK(u.mode[0] == 1.0f && u.mode[1] == 0.0f && u.mode[2] == 0.0f);
}

static void test_light_eval(void)
{
    PlatLightState s = base_state();
    PlatLightUniforms u;
    const float P0[3] = { 0, 0, 0 }, Nz[3] = { 0, 0, 1 };
    const float vtx[4] = { 0.2f, 0.4f, 0.6f, 1.0f };
    float o[4];

    s.ambient[0] = 0.1f; s.ambient[1] = 0.1f; s.ambient[2] = 0.1f;
    s.light_count = 1;
    /* directional light straight on: lit = 0.1 + 0.5 = 0.6, material is the register (white, alpha 0.75) */
    s.lights[0] = (PlatLight){ true, { 0, 0, 5 }, true, { 0.5f, 0.5f, 0.5f }, { 0, 0, 0 } };
    plat_light_pack(&s, &u);
    plat_light_eval(&u, P0, Nz, vtx, o);
    NEAR(o[0], 0.6f); NEAR(o[1], 0.6f); NEAR(o[2], 0.6f); NEAR(o[3], 0.75f);

    /* at 60 degrees: N.L = 0.5 -> lit = 0.1 + 0.25 */
    const float N60[3] = { 0.8660254f, 0, 0.5f };
    plat_light_eval(&u, P0, N60, vtx, o);
    NEAR(o[0], 0.35f);

    /* facing away: only ambient */
    const float Nback[3] = { 0, 0, -1 };
    plat_light_eval(&u, P0, Nback, vtx, o);
    NEAR(o[0], 0.1f);

    /* overbright clamps before the material: lit = clamp(0.1 + 2) = 1 -> color = material */
    s.lights[0].color[0] = s.lights[0].color[1] = s.lights[0].color[2] = 2.0f;
    s.material_from_vertex = true;
    plat_light_pack(&s, &u);
    plat_light_eval(&u, P0, Nz, vtx, o);
    NEAR(o[0], 0.2f); NEAR(o[1], 0.4f); NEAR(o[2], 0.6f); NEAR(o[3], 1.0f);     /* vertex color is the material */

    /* point light 2 units away with atten (1, 0, 1): 1 / (1 + 0 + 4) = 0.2 */
    s.material_from_vertex = false;
    s.ambient[0] = s.ambient[1] = s.ambient[2] = 0;
    s.lights[0] = (PlatLight){ true, { 0, 0, 2 }, false, { 1, 1, 1 }, { 1, 0, 1 } };
    plat_light_pack(&s, &u);
    plat_light_eval(&u, P0, Nz, vtx, o);
    NEAR(o[0], 0.2f);
    /* linear term: atten (0, 1, 0) at distance 2 -> 0.5 */
    s.lights[0].atten[0] = 0; s.lights[0].atten[1] = 1; s.lights[0].atten[2] = 0;
    plat_light_pack(&s, &u);
    plat_light_eval(&u, P0, Nz, vtx, o);
    NEAR(o[0], 0.5f);
    /* the vertex is moved: position (0,0,1), light at (0,0,2) is 1 away -> 1.0 */
    const float P1[3] = { 0, 0, 1 };
    plat_light_eval(&u, P1, Nz, vtx, o);
    NEAR(o[0], 1.0f);

    /* two lights add: 0.25 + 0.25 */
    s.light_count = 2;
    s.lights[0] = (PlatLight){ true, { 0, 0, 1 }, true, { 0.25f, 0.25f, 0.25f }, { 0, 0, 0 } };
    s.lights[1] = (PlatLight){ true, { 0, 0, 1 }, true, { 0.25f, 0, 0 }, { 0, 0, 0 } };
    plat_light_pack(&s, &u);
    plat_light_eval(&u, P0, Nz, vtx, o);
    NEAR(o[0], 0.5f); NEAR(o[1], 0.25f);

    /* lighting off: the vertex color passes through untouched */
    s.lighting = false;
    plat_light_pack(&s, &u);
    plat_light_eval(&u, P0, Nz, vtx, o);
    NEAR(o[0], 0.2f); NEAR(o[1], 0.4f); NEAR(o[2], 0.6f); NEAR(o[3], 1.0f);
}

static void test_texcoords(void)
{
    PlatTexUniforms u;
    memset(&u, 0, sizeof u);
    for (int unit = 0; unit < PICA_TEXMTX_UNITS; unit++) {
        plat_texmtx_row(NULL, 0, u.row[2 * unit]);
        plat_texmtx_row(NULL, 1, u.row[2 * unit + 1]);
    }
    float o[2];
    const float uv0[2] = { 0.25f, 0.25f }, uv1[2] = { 0.5f, 1.0f };
    plat_texcoord_eval(&u, 0, uv0, uv1, o);
    NEAR(o[0], 0.25f); NEAR(o[1], 0.75f);                       /* identity: u, 1 - v */

    /* scale 2 in u, translate (0.25, 0.5) (column-major: m[0] = 2, m[5] = 1, m[12] = .25, m[13] = .5) */
    float m[16] = { 2, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0.25f, 0.5f, 0, 1 };
    plat_texmtx_row(m, 0, u.row[2]);
    plat_texmtx_row(m, 1, u.row[3]);
    NEAR(u.row[2][0], 2.0f); NEAR(u.row[2][3], 0.25f); NEAR(u.row[3][1], 1.0f); NEAR(u.row[3][3], 0.5f);
    plat_texcoord_eval(&u, 1, uv0, uv1, o);                      /* x = 2*.25+.25 = .75, y = .25+.5 = .75, flip -> .25 */
    NEAR(o[0], 0.75f); NEAR(o[1], 0.25f);

    /* UV set select */
    u.uvsel[1] = 1.0f;
    plat_texcoord_eval(&u, 1, uv0, uv1, o);                      /* x = 2*.5+.25 = 1.25, y = 1+.5 = 1.5, flip -> -.5 */
    NEAR(o[0], 1.25f); NEAR(o[1], -0.5f);
    plat_texcoord_eval(&u, 0, uv0, uv1, o);                      /* unit 0 still set 0 */
    NEAR(o[0], 0.25f);

    /* a rotation of 90 degrees about the center is an ordinary matrix: (u, v) -> (1 - v, u) */
    float r[16] = { 0, 1, 0, 0,  -1, 0, 0, 0,  0, 0, 1, 0,  1, 0, 0, 1 };
    plat_texmtx_row(r, 0, u.row[0]);
    plat_texmtx_row(r, 1, u.row[1]);
    plat_texcoord_eval(&u, 0, uv0, uv1, o);                      /* (1 - .25, .25) -> flip -> (.75, .75) */
    NEAR(o[0], 0.75f); NEAR(o[1], 0.75f);
}

/* GX perspective: z_ndc = -1 at the near plane, 0 at the far plane, w = -ze */
static void gx_persp(float m[16], float n, float f)
{
    memset(m, 0, 16 * sizeof(float));
    m[0] = 1; m[5] = 1;
    m[10] = -n / (f - n);
    m[14] = -f * n / (f - n);
    m[11] = -1;
}
static void gx_ortho(float m[16], float n, float f)
{
    memset(m, 0, 16 * sizeof(float));
    m[0] = 1; m[5] = 1;
    m[10] = -1.0f / (f - n);
    m[14] = -f / (f - n);
    m[15] = 1;
}
static float depth_of(const float m[16], float dist)
{
    float ze = -dist;
    return 1.0f + (m[10] * ze + m[14]) / (m[11] * ze + m[15]);
}

static void test_fog(void)
{
    PlatFog lin = { PLAT_FOG_LINEAR, 10, 30, 0, 0 };
    NEAR(plat_fog_keep(&lin, 0), 1.0f);
    NEAR(plat_fog_keep(&lin, 10), 1.0f);
    NEAR(plat_fog_keep(&lin, 20), 0.5f);
    NEAR(plat_fog_keep(&lin, 30), 0.0f);
    NEAR(plat_fog_keep(&lin, 99), 0.0f);
    PlatFog flat = { PLAT_FOG_LINEAR, 10, 10, 0, 0 };
    NEAR(plat_fog_keep(&flat, 9), 1.0f); NEAR(plat_fog_keep(&flat, 10), 0.0f);
    PlatFog ex = { PLAT_FOG_EXP, 0, 0, 0.1f, 0 };
    NEAR(plat_fog_keep(&ex, 10), expf(-1.0f));
    PlatFog ex2 = { PLAT_FOG_EXP2, 0, 0, 0.1f, 0 };
    NEAR(plat_fog_keep(&ex2, 20), expf(-4.0f));
    PlatFog none = { PLAT_FOG_NONE, 0, 0, 0, 0 };
    NEAR(plat_fog_keep(&none, 1000), 1.0f);

    /* depth <-> distance, perspective and orthographic */
    float p[16], o[16];
    gx_persp(p, 1.0f, 100.0f);
    gx_ortho(o, 1.0f, 100.0f);
    NEAR(depth_of(p, 1.0f), 0.0f); NEAR(depth_of(p, 100.0f), 1.0f);
    NEAR(depth_of(o, 1.0f), 0.0f); NEAR(depth_of(o, 100.0f), 1.0f);
    const float dists[] = { 1.0f, 2.0f, 10.0f, 50.0f, 100.0f };
    for (int i = 0; i < 5; i++) {
        float zp = plat_fog_depth_to_distance(p, depth_of(p, dists[i]));
        float zo = plat_fog_depth_to_distance(o, depth_of(o, dists[i]));
        if (!near_f(zp, dists[i], dists[i] * 1e-3f)) { printf("FAIL persp round trip %g -> %g\n", dists[i], zp); fails++; }
        if (!near_f(zo, dists[i], dists[i] * 1e-3f)) { printf("FAIL ortho round trip %g -> %g\n", dists[i], zo); fails++; }
    }
    /* perspective depth is nonlinear: half the depth range is close to the camera */
    CHECK(plat_fog_depth_to_distance(p, 0.5f) < 3.0f);
    CHECK(near_f(plat_fog_depth_to_distance(o, 0.5f), 50.5f, 0.01f));
    /* a degenerate matrix gives "no distance" instead of garbage */
    float z[16]; memset(z, 0, sizeof z);
    CHECK(plat_fog_depth_to_distance(z, 0.5f) < 0.0f);

    /* the table: linear fog 10..30 on an orthographic 1..100 view */
    float v[PLAT_FOG_LUT_SIZE], d[PLAT_FOG_LUT_SIZE];
    plat_fog_build_lut(&lin, o, v, d);
    NEAR(v[0], 1.0f);                                            /* depth 0 = distance 1: no fog */
    for (int i = 1; i < PLAT_FOG_LUT_SIZE; i++) CHECK(v[i] <= v[i - 1] + 1e-6f);   /* never gets clearer with distance */
    CHECK(v[PLAT_FOG_LUT_SIZE - 1] == 0.0f);                     /* distance ~99: fully fogged */
    float acc = v[0];
    for (int i = 0; i < PLAT_FOG_LUT_SIZE; i++) { acc += d[i]; if (i + 1 < PLAT_FOG_LUT_SIZE) NEAR(acc, v[i + 1]); }
    /* depth 0.2 -> distance 1 + 0.2 * 99 = 20.8 -> keep = 1 - (20.8 - 10) / 20 = 0.46; entry 25 is depth 25/128 */
    int i25 = 25;
    float dist25 = 1.0f + (25.0f / 128.0f) * 99.0f;
    NEAR(v[i25], 1.0f - (dist25 - 10.0f) / 20.0f);

    /* perspective with exp fog: still monotonic, finite, in range */
    PlatFog e = { PLAT_FOG_EXP2, 0, 0, 0.05f, 0 };
    plat_fog_build_lut(&e, p, v, d);
    for (int i = 0; i < PLAT_FOG_LUT_SIZE; i++) {
        CHECK(isfinite(v[i]) && isfinite(d[i]) && v[i] >= 0.0f && v[i] <= 1.0f);
        if (i) CHECK(v[i] <= v[i - 1] + 1e-6f);
    }
    /* degenerate projection: table is all 1 (no fog), not NaN */
    plat_fog_build_lut(&lin, z, v, d);
    for (int i = 0; i < PLAT_FOG_LUT_SIZE; i++) CHECK(v[i] == 1.0f && d[i] == 0.0f);
}

int main(void)
{
    test_light_pack();
    test_light_eval();
    test_texcoords();
    test_fog();
    printf(fails ? "%d failure(s)\n" : "gfxfx: all passed\n", fails);
    return fails != 0;
}
