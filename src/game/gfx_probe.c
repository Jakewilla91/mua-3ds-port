/* Probe page for the graphics features beyond plain textured triangles. The page is drawn with
 * a GX-style perspective projection, view looking down -z. What each cell should look like:
 *
 *  row 1  lighting, no fog
 *    left    white sphere, directional light swinging around it, a little ambient: the bright
 *            side moves, the dark side never goes black
 *    middle  sphere whose MATERIAL is the vertex color (hue ramp, top red / middle green /
 *            bottom blue), point light orbiting it: the lit spot moves, the hues stay
 *    right   same hue sphere with lighting OFF: flat vertex colors, no shading (control)
 *  row 2  four white spheres at 3, 6, 10 and 14 units, all drawn the same size on screen, lit
 *         by a fixed light from the upper front-right (front face clearly lit, shaded toward the
 *         left and bottom). NO fog: all four must look identical. If they do not, lighting or
 *         projection is at fault, not fog.
 *  row 3  the same four spheres with linear fog (start 4, end 16) toward blue-gray: the first
 *         identical to row 2, then increasingly blue-gray, the last nearly flat fog color
 *  row 4  textured quads (an 8-pixel checker, red top-left cell, pink vertex color)
 *    1  texture matrix: the picture scrolls sideways (wrapping)
 *    2  texture matrix: the picture rotates about its center
 *    3  KONST: the picture times an orange constant
 *    4  combiner registers: looks exactly like quad 1 without scrolling (texture x pink vertex
 *       color), reached through a register and the buffer
 */

#include "gfx_probe.h"
#include "platform/platform.h"
#include "platform/texutil.h"
#include <math.h>
#include <string.h>

typedef struct { float pos[3]; float nrm[3]; float uv[2]; uint8_t color[4]; } PVertex;

#define SPH_LAT 12
#define SPH_LON 20
#define SPH_VERTS ((SPH_LAT + 1) * (SPH_LON + 1))
#define SPH_IDX   (SPH_LAT * SPH_LON * 6)

static PlatMesh    g_sphere, g_sphere_hue, g_quad;
static PlatTexture g_checker;
static int         g_failed;
static PlatRenderState g_rs;

static PlatVertexLayout probe_layout(void)
{
    PlatVertexLayout l;
    memset(&l, 0, sizeof l);
    l.stride = sizeof(PVertex);
    l.attr[PLAT_ATTR_POSITION]  = (PlatAttr){ true, PLAT_COMP_F32, 3, false, 0 };
    l.attr[PLAT_ATTR_NORMAL]    = (PlatAttr){ true, PLAT_COMP_F32, 3, false, 12 };
    l.attr[PLAT_ATTR_TEXCOORD0] = (PlatAttr){ true, PLAT_COMP_F32, 2, false, 24 };
    l.attr[PLAT_ATTR_COLOR0]    = (PlatAttr){ true, PLAT_COMP_U8,  4, true,  32 };
    return l;
}

/* A UV sphere of radius 1: the normal is the position. hue: vertex color is a ramp from the
 * south to the north pole instead of white. Winding is counter-clockwise seen from outside. */
static void build_sphere(PVertex* v, uint16_t* idx, bool hue)
{
    const float pi = 3.14159265f;
    for (int a = 0; a <= SPH_LAT; a++) {
        float th = pi * (float)a / SPH_LAT;                 /* 0 = north pole */
        for (int b = 0; b <= SPH_LON; b++) {
            float ph = 2.0f * pi * (float)b / SPH_LON;
            PVertex* p = &v[a * (SPH_LON + 1) + b];
            p->pos[0] = sinf(th) * cosf(ph); p->pos[1] = cosf(th); p->pos[2] = sinf(th) * sinf(ph);
            memcpy(p->nrm, p->pos, sizeof p->nrm);
            p->uv[0] = (float)b / SPH_LON; p->uv[1] = (float)a / SPH_LAT;
            float t = (float)a / SPH_LAT;
            if (hue) {   /* north (t = 0) red -> south (t = 1) blue through green */
                p->color[0] = (uint8_t)(255.0f * fmaxf(0.0f, 1.0f - 2.0f * t));
                p->color[1] = (uint8_t)(255.0f * (1.0f - fabsf(2.0f * t - 1.0f)));
                p->color[2] = (uint8_t)(255.0f * fmaxf(0.0f, 2.0f * t - 1.0f));
            } else {
                p->color[0] = p->color[1] = p->color[2] = 255;
            }
            p->color[3] = 255;
        }
    }
    int n = 0;
    for (int a = 0; a < SPH_LAT; a++)
        for (int b = 0; b < SPH_LON; b++) {
            uint16_t i0 = (uint16_t)(a * (SPH_LON + 1) + b), i1 = (uint16_t)(i0 + 1);
            uint16_t i2 = (uint16_t)(i0 + SPH_LON + 1), i3 = (uint16_t)(i2 + 1);
            /* seen from outside at +x, theta grows downward and phi grows toward the screen's
             * left (+z), so (i0, i1, i2) and (i1, i3, i2) are counter-clockwise */
            idx[n++] = i0; idx[n++] = i1; idx[n++] = i2;
            idx[n++] = i1; idx[n++] = i3; idx[n++] = i2;
        }
}

int gfx_probe_sphere_bad_triangles(void)
{
    static PVertex v[SPH_VERTS];
    static uint16_t idx[SPH_IDX];
    build_sphere(v, idx, false);
    int bad = 0;
    for (int t = 0; t + 2 < SPH_IDX; t += 3) {
        const float *a = v[idx[t]].pos, *b = v[idx[t + 1]].pos, *c = v[idx[t + 2]].pos;
        float e1[3] = { b[0]-a[0], b[1]-a[1], b[2]-a[2] }, e2[3] = { c[0]-a[0], c[1]-a[1], c[2]-a[2] };
        float n[3] = { e1[1]*e2[2]-e1[2]*e2[1], e1[2]*e2[0]-e1[0]*e2[2], e1[0]*e2[1]-e1[1]*e2[0] };
        float len2 = n[0]*n[0] + n[1]*n[1] + n[2]*n[2];
        if (len2 < 1e-12f) continue;                       /* degenerate triangle at a pole */
        float cen[3] = { a[0]+b[0]+c[0], a[1]+b[1]+c[1], a[2]+b[2]+c[2] };
        if (n[0]*cen[0] + n[1]*cen[1] + n[2]*cen[2] <= 0.0f) bad++;   /* normal must point outward */
    }
    return bad;
}

static PlatMesh make_sphere(bool hue)
{
    static PVertex v[SPH_VERTS];
    static uint16_t idx[SPH_IDX];
    build_sphere(v, idx, hue);
    PlatVertexLayout l = probe_layout();
    return plat_gfx_mesh_create(v, SPH_VERTS, &l, idx, SPH_IDX, PLAT_PRIM_TRIANGLES);
}

static PlatMesh make_quad(void)
{
    /* unit quad centered on the origin, facing +z, color (255, 160, 160): the pink vertex color */
    const PVertex q[4] = {
        { { -0.5f, -0.5f, 0 }, { 0, 0, 1 }, { 0, 1 }, { 255, 160, 160, 255 } },
        { {  0.5f, -0.5f, 0 }, { 0, 0, 1 }, { 1, 1 }, { 255, 160, 160, 255 } },
        { {  0.5f,  0.5f, 0 }, { 0, 0, 1 }, { 1, 0 }, { 255, 160, 160, 255 } },
        { { -0.5f,  0.5f, 0 }, { 0, 0, 1 }, { 0, 0 }, { 255, 160, 160, 255 } },
    };
    PlatVertexLayout l = probe_layout();
    return plat_gfx_mesh_create(q, 4, &l, NULL, 0, PLAT_PRIM_QUADS);
}

bool gfx_probe_init(void)
{
    g_sphere = make_sphere(false);
    g_sphere_hue = make_sphere(true);
    g_quad = make_quad();

    /* 32x32 checker with a colored corner so rotation and scrolling are visible */
    static uint8_t px[32 * 32 * 4];
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 32; x++) {
            uint8_t* p = &px[(y * 32 + x) * 4];
            bool on = ((x / 8) + (y / 8)) & 1;
            p[0] = on ? 240 : 40; p[1] = on ? 240 : 40; p[2] = on ? 240 : 80; p[3] = 255;
            if (x < 8 && y < 8) { p[0] = 255; p[1] = 40; p[2] = 40; }        /* red top-left cell */
        }
    /* texture data must be in the 3DS tiled layout (docs/BUILD.md): tile it first */
    static uint8_t tiled[32 * 32 * 4];
    PlatSampler repeat = { PLAT_WRAP_REPEAT, PLAT_WRAP_REPEAT, PLAT_FILTER_NEAREST, PLAT_FILTER_NEAREST, false };
    g_checker = plat_tex_tile_rgba8(px, 32, 32, tiled)
                    ? plat_gfx_texture_create(tiled, 32, 32, PLAT_TEX_RGBA8, &repeat) : PLAT_TEXTURE_NONE;

    g_failed = (g_sphere == PLAT_MESH_NONE) + (g_sphere_hue == PLAT_MESH_NONE) + (g_quad == PLAT_MESH_NONE) +
               (g_checker == PLAT_TEXTURE_NONE);
    plat_gfx_default_render_state(&g_rs);
    g_rs.blend_enable = false;
    return true;
}

void gfx_probe_shutdown(void)
{
    plat_gfx_mesh_destroy(g_sphere);     g_sphere = PLAT_MESH_NONE;
    plat_gfx_mesh_destroy(g_sphere_hue); g_sphere_hue = PLAT_MESH_NONE;
    plat_gfx_mesh_destroy(g_quad);       g_quad = PLAT_MESH_NONE;
    plat_gfx_texture_destroy(g_checker); g_checker = PLAT_TEXTURE_NONE;
}

int gfx_probe_failed_resources(void) { return g_failed; }

/* ---- helpers ---- */
#define T PLAT_TEV_TEXTURE
#define R PLAT_TEV_RASTER
#define Z PLAT_TEV_ZERO
#define O PLAT_TEV_ONE
#define K PLAT_TEV_KONST

static PlatTevChannel ch(PlatTevInput a, PlatTevInput b, PlatTevInput c, PlatTevInput d)
{
    PlatTevChannel x;
    memset(&x, 0, sizeof x);
    x.a = a; x.b = b; x.c = c; x.d = d;
    x.op = PLAT_TEV_ADD; x.bias = PLAT_TEV_BIAS_0; x.scale = PLAT_TEV_SCALE_1; x.clamp = true;
    return x;
}

static void combiner(const PlatCombinerStage* s, int n)
{
    int bad = -1;
    PlatCombinerResult r = plat_gfx_set_combiner(s, n, &bad);
    if (r != PLAT_COMBINER_OK) plat_log("gfx_probe: combiner rejected (%d) at stage %d", (int)r, bad);
}

static void mv(float m[16], float x, float y, float z, float scale, float rot_y)
{
    float c = cosf(rot_y) * scale, s = sinf(rot_y) * scale;
    float t[16] = { c, 0, -s, 0,   0, scale, 0, 0,   s, 0, c, 0,   x, y, z, 1 };
    memcpy(m, t, sizeof t);
}

static void draw_at(PlatMesh mesh, float x, float y, float z, float scale, float rot_y)
{
    float m[16];
    mv(m, x, y, z, scale, rot_y);
    plat_gfx_set_modelview(m);
    plat_gfx_draw(mesh);
}

void gfx_probe_render(float t)
{
    /* GX perspective, near 1, far 20, 50 degree vertical field of view, 4:3 */
    const float n = 1.0f, f = 20.0f, ty = 0.46630766f;
    float proj[16] = { 0 };
    proj[0] = 1.0f / (ty * (320.0f / 240.0f)); proj[5] = 1.0f / ty;
    proj[10] = -n / (f - n); proj[14] = -f * n / (f - n); proj[11] = -1.0f;
    plat_gfx_set_projection(proj);
    plat_gfx_set_render_state(&g_rs);

    PlatFog nofog = { PLAT_FOG_NONE, 0, 0, 0, 0 };
    plat_gfx_set_fog(&nofog);

    /* ---- row 1: lighting ---- */
    PlatCombinerStage raster_only;
    memset(&raster_only, 0, sizeof raster_only);
    raster_only.color = ch(R, Z, Z, Z);
    raster_only.alpha = ch(R, Z, Z, Z);
    combiner(&raster_only, 1);
    plat_gfx_bind_texture(0, PLAT_TEXTURE_NONE, NULL);

    PlatLightState ls;
    memset(&ls, 0, sizeof ls);
    ls.lighting = true;
    ls.material_diffuse[0] = ls.material_diffuse[1] = ls.material_diffuse[2] = ls.material_diffuse[3] = 1.0f;
    ls.ambient[0] = ls.ambient[1] = ls.ambient[2] = 0.15f;
    ls.light_count = 1;

    const float row1_y = 2.0f, r1 = 0.7f;
    ls.lights[0] = (PlatLight){ true, { 2.0f * sinf(t), 0.5f, 2.0f * cosf(t) }, true, { 1, 1, 1 }, { 0, 0, 0 } };
    plat_gfx_set_lighting(&ls);
    draw_at(g_sphere, -2.4f, row1_y, -6.0f, r1, 0.0f);

    ls.material_from_vertex = true;
    ls.lights[0] = (PlatLight){ true, { 2.2f * sinf(t * 1.3f), 1.5f, -6.0f + 2.2f * cosf(t * 1.3f) }, false,
                                { 1, 1, 1 }, { 1.0f, 0.0f, 0.04f } };
    plat_gfx_set_lighting(&ls);
    draw_at(g_sphere_hue, 0.0f, row1_y, -6.0f, r1, 0.0f);

    PlatLightState off;
    memset(&off, 0, sizeof off);
    plat_gfx_set_lighting(&off);
    draw_at(g_sphere_hue, 2.4f, row1_y, -6.0f, r1, 0.0f);

    /* ---- rows 2 and 3: the same four spheres without and with fog. Each is scaled with its
     * distance so all four cover the same area of the screen; only fog can tell them apart. ---- */
    ls.material_from_vertex = false;
    ls.lights[0] = (PlatLight){ true, { 0.6f, 0.5f, 1.0f }, true, { 1, 1, 1 }, { 0, 0, 0 } };
    plat_gfx_set_lighting(&ls);
    const float fx[4] = { -2.4f, -0.8f, 0.8f, 2.4f }, fz[4] = { -3.0f, -6.0f, -10.0f, -14.0f };
    PlatFog fog = { PLAT_FOG_LINEAR, 4.0f, 16.0f, 0.0f, 0x405070FFu };
    for (int row = 0; row < 2; row++) {
        plat_gfx_set_fog(row ? &fog : &nofog);
        float y = row ? -0.7f : 0.6f;
        for (int i = 0; i < 4; i++) {
            float k = -fz[i] / 6.0f;                       /* same screen size and position at every distance */
            draw_at(g_sphere, fx[i] * k, y * k, fz[i], 0.45f * k, 0.0f);
        }
    }
    plat_gfx_set_fog(&nofog);
    plat_gfx_set_lighting(&off);

    /* ---- row 4: textured quads ---- */
    plat_gfx_bind_texture(0, g_checker, NULL);
    PlatCombinerStage mod;
    memset(&mod, 0, sizeof mod);
    mod.color = ch(Z, T, R, Z);
    mod.alpha = ch(Z, T, R, Z);
    combiner(&mod, 1);

    float tm[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 0, 0, 1 };
    tm[12] = fmodf(t * 0.25f, 1.0f);                                  /* scroll in u */
    plat_gfx_set_texture_matrix(0, tm);
    draw_at(g_quad, -2.4f, -2.15f, -6.0f, 1.0f, 0.0f);

    {   /* rotate about the center: translate(.5,.5) * rotate * translate(-.5,-.5) */
        float c = cosf(t), s = sinf(t);
        float r[16] = { c, s, 0, 0,  -s, c, 0, 0,  0, 0, 1, 0,
                        0.5f - 0.5f * c + 0.5f * s, 0.5f - 0.5f * s - 0.5f * c, 0, 1 };
        plat_gfx_set_texture_matrix(0, r);
        draw_at(g_quad, -0.8f, -2.15f, -6.0f, 1.0f, 0.0f);
    }
    plat_gfx_set_texture_matrix(0, NULL);

    {   /* KONST: texture * orange constant, alpha from the constant */
        PlatCombinerStage k;
        memset(&k, 0, sizeof k);
        k.color = ch(Z, T, K, Z);
        k.alpha = ch(Z, T, K, Z);
        k.konst_color[0] = 1.0f; k.konst_color[1] = 0.5f; k.konst_color[2] = 0.1f; k.konst_color[3] = 1.0f;
        combiner(&k, 1);
        draw_at(g_quad, 0.8f, -2.15f, -6.0f, 1.0f, 0.0f);
    }

    {   /* registers: stage 0 texture -> REG0, stage 1 raster -> PREV, stage 2 PREV * REG0 */
        PlatCombinerStage s[3];
        memset(s, 0, sizeof s);
        s[0].color = ch(T, Z, Z, Z); s[0].alpha = ch(T, Z, Z, Z);
        s[0].color.out_reg = 1;      s[0].alpha.out_reg = 1;
        s[1].color = ch(R, Z, Z, Z); s[1].alpha = ch(R, Z, Z, Z);
        s[2].color = ch(Z, PLAT_TEV_REG0, PLAT_TEV_PREV, Z);
        s[2].alpha = ch(Z, PLAT_TEV_REG0, PLAT_TEV_PREV, Z);
        combiner(s, 3);
        draw_at(g_quad, 2.4f, -2.15f, -6.0f, 1.0f, 0.0f);
    }
    combiner(&mod, 1);
}
