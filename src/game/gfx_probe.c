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
 *         left and bottom). NO fog: all four must look alike, with no distance fading. The ones near
 *         the screen edges are seen at a slight angle, so their shading shifts a little toward or away
 *         from the light; a difference in brightness that grows with distance is a lighting or
 *         projection fault, not fog.
 *  row 3  the same four spheres with linear fog (start 4, end 16) toward blue-gray: the first
 *         identical to row 2, then increasingly blue-gray, the last nearly flat fog color
 *  row 4  textured quads (an 8-pixel checker, red top-left cell, pink vertex color)
 *    1  texture matrix: the picture scrolls sideways (wrapping)
 *    2  texture matrix: the picture rotates about its center
 *    3  KONST: the picture times an orange constant
 *    4  combiner registers: looks exactly like quad 1 without scrolling (texture x pink vertex
 *       color), reached through a register and the buffer
 *
 * Multipass page (gfx_probe_render_multipass, press A three times). Every cell is one of a PAIR, left =
 * reference program that fits one pass, right = the same math spread over more stages / textures than one
 * pass can hold, which the planner splits into several passes (platform/tevpass.h). The two cells of a pair
 * must look the same (a pixel of rounding at most). Anything else is a multipass bug, and where it differs
 * says which part: shifted, flipped, striped or shaded wrongly.
 *  row 1  left pair: texture x raster, x orange, + blue, as 3 stages vs the same 3 spread over 9 stages
 *         right pair: a register holding the texture across 6 stages (3 stages vs 9)
 *  row 2  left pair: texture units 0,1 vs units 4,5 (renumbered onto hardware units, still one pass)
 *         right pair: four textures in one program (units 4..7, needs two passes) vs the folded 2-unit form
 *  row 3  textured, lit spheres (perspective, depth, overlap with nothing): reference, multipass, then both
 *         again with fog (fog applies to the last pass only)
 *
 * What the cells look like (so that two matching cells are not two matching blanks):
 *  row 1 left pair   the checker (red top-left cell) times the quad's pink vertex color, then times orange
 *                    (1, .6, .3), then lifted toward blue (+.25 blue): an orange-pink checker, blue-tinged
 *  row 1 right pair  the plain checker times pink, same as the register quad on page 3
 *  row 2 left pair   the checker times a red-to-blue ramp (red at the left edge, blue at the right, brighter
 *                    green in the top eighth) times pink: a checker shading from red to blue
 *  row 2 right pair  the same ramp and checker applied twice: darker, more saturated, higher contrast than the
 *                    left pair (squared)
 *  row 3             lit checker-textured spheres tinted orange (1, .8, .5), brightest toward the upper right;
 *                    the right two are pulled about a third of the way toward blue-gray by fog
 *
 * Screen copy page (gfx_probe_render_copy, press A four times). Left: the 32x32 checker texture stretched to 128x128
 * (4x4 cells of 32 screen pixels, red cell top-left), at the top-left corner of the screen, with a red-to-blue ramp bar (48x32, bright top strip) over
 * its lower right. Right, top: a copy of exactly that 128x128 square, drawn back at 1:1. It must be IDENTICAL to
 * the left square: same orientation (red cell top-left, bar lower right, not rotated or mirrored), same colors,
 * no shifted or doubled rows. Right, bottom: a 64x64 copy of the LOWER-RIGHT quarter of the left square (the
 * part of the screen at x 64..128, y 64..128): it shows that quarter: 2x2 cells of 32 pixels, no red
 * cell, the bar over its left three quarters (16 pixels down from the top, 16 above the bottom). A red bar along the bottom edge means a copy was refused.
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
static PlatTexture g_checker, g_gradient, g_copy_a, g_copy_b;
static int         g_copy_failures;   /* plat_gfx_copy_screen_to_texture calls that returned false on the copy page */
static int         g_rejected;      /* combiner programs the backend refused */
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

    {   /* second texture for the multipass page: a red -> blue ramp with a bright top row */
        static uint8_t gp[32 * 32 * 4], gt[32 * 32 * 4];
        for (int y = 0; y < 32; y++)
            for (int x = 0; x < 32; x++) {
                uint8_t* q = &gp[(y * 32 + x) * 4];
                q[0] = (uint8_t)(255 - x * 8); q[1] = (y < 4) ? 255 : 96; q[2] = (uint8_t)(x * 8); q[3] = 255;
            }
        g_gradient = plat_tex_tile_rgba8(gp, 32, 32, gt)
                         ? plat_gfx_texture_create(gt, 32, 32, PLAT_TEX_RGBA8, &repeat) : PLAT_TEXTURE_NONE;
    }

    {   /* destinations of the screen-copy page: 128x128 and 64x64, contents irrelevant until copied into */
        static uint8_t blank[128 * 128 * 4];
        PlatSampler clamp = { PLAT_WRAP_CLAMP, PLAT_WRAP_CLAMP, PLAT_FILTER_NEAREST, PLAT_FILTER_NEAREST, false };
        g_copy_a = plat_gfx_texture_create(blank, 128, 128, PLAT_TEX_RGBA8, &clamp);
        g_copy_b = plat_gfx_texture_create(blank, 64, 64, PLAT_TEX_RGBA8, &clamp);
    }

    g_failed = (g_copy_a == PLAT_TEXTURE_NONE) + (g_copy_b == PLAT_TEXTURE_NONE) + (g_sphere == PLAT_MESH_NONE) + (g_sphere_hue == PLAT_MESH_NONE) + (g_quad == PLAT_MESH_NONE) +
               (g_checker == PLAT_TEXTURE_NONE) + (g_gradient == PLAT_TEXTURE_NONE);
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
    plat_gfx_texture_destroy(g_gradient); g_gradient = PLAT_TEXTURE_NONE;
    plat_gfx_texture_destroy(g_copy_a);  g_copy_a = PLAT_TEXTURE_NONE;
    plat_gfx_texture_destroy(g_copy_b);  g_copy_b = PLAT_TEXTURE_NONE;
}

int gfx_probe_failed_resources(void) { return g_failed; }
int gfx_probe_rejected_combiners(void) { return g_rejected; }
int gfx_probe_copy_failures(void) { return g_copy_failures; }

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
    if (r != PLAT_COMBINER_OK) { g_rejected++; plat_log("gfx_probe: combiner rejected (%d) at stage %d", (int)r, bad); }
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


/* ---------------------------------------------------------------------------------------------- multipass page */
#define PV PLAT_TEV_PREV

static PlatCombinerStage st(PlatTevChannel c, PlatTevChannel a, int unit)
{
    PlatCombinerStage s;
    memset(&s, 0, sizeof s);
    s.color = c; s.alpha = a; s.tex_unit = (uint8_t)unit;
    return s;
}

static PlatCombinerStage id_stage(void) { return st(ch(PV, Z, Z, Z), ch(PV, Z, Z, Z), 0); }   /* PREV = PREV */

static void set_konst(PlatCombinerStage* s, float r, float g, float b, float a)
{
    s->konst_color[0] = r; s->konst_color[1] = g; s->konst_color[2] = b; s->konst_color[3] = a;
}

/* The three real operations of the chain pair: texture x raster, x orange, + blue. */
static void chain_ops(PlatCombinerStage ops[3])
{
    ops[0] = st(ch(Z, T, R, Z), ch(Z, T, R, Z), 0);
    ops[1] = st(ch(Z, PV, K, Z), ch(PV, Z, Z, Z), 0);
    set_konst(&ops[1], 1.0f, 0.6f, 0.3f, 1.0f);
    ops[2] = st(ch(K, Z, Z, PV), ch(PV, Z, Z, Z), 0);
    set_konst(&ops[2], 0.0f, 0.0f, 0.25f, 0.0f);
}

/* Spread: ops[0], then gaps of identity stages between them, 9 stages in all. */
static int chain_spread(PlatCombinerStage out[9], const PlatCombinerStage ops[3])
{
    int n = 0;
    out[n++] = ops[0]; out[n++] = id_stage(); out[n++] = id_stage();
    out[n++] = ops[1]; out[n++] = id_stage(); out[n++] = id_stage(); out[n++] = id_stage();
    out[n++] = ops[2]; out[n++] = id_stage();
    return n;
}

static void draw_pair(PlatMesh mesh, float x, float y, float z, float scale,
                      const PlatCombinerStage* ref, int nref, const PlatCombinerStage* multi, int nmulti)
{
    combiner(ref, nref);
    draw_at(mesh, x, y, z, scale, 0.0f);
    combiner(multi, nmulti);
    draw_at(mesh, x + 1.6f, y, z, scale, 0.0f);
}

void gfx_probe_render_multipass(float t)
{
    (void)t;
    const float n = 1.0f, f = 20.0f, ty = 0.46630766f;
    float proj[16] = { 0 };
    proj[0] = 1.0f / (ty * (320.0f / 240.0f)); proj[5] = 1.0f / ty;
    proj[10] = -n / (f - n); proj[14] = -f * n / (f - n); proj[11] = -1.0f;
    plat_gfx_set_projection(proj);
    plat_gfx_set_render_state(&g_rs);
    PlatFog nofog = { PLAT_FOG_NONE, 0, 0, 0, 0 };
    plat_gfx_set_fog(&nofog);
    PlatLightState off;
    memset(&off, 0, sizeof off);
    plat_gfx_set_lighting(&off);

    plat_gfx_bind_texture(0, g_checker, NULL);
    plat_gfx_bind_texture(1, g_gradient, NULL);
    plat_gfx_bind_texture(4, g_checker, NULL);
    plat_gfx_bind_texture(5, g_gradient, NULL);
    plat_gfx_bind_texture(6, g_checker, NULL);
    plat_gfx_bind_texture(7, g_gradient, NULL);

    const float qs = 0.9f, row1 = 2.0f, row2 = 0.1f, row3 = -2.0f;
    const float xl = -2.9f, xr = 0.3f;        /* left pair at xl, xl + 1.6; right pair at xr, xr + 1.6 */

    /* ---- row 1 ---- */
    PlatCombinerStage ops[3], spread[9];
    chain_ops(ops);
    int ns = chain_spread(spread, ops);
    draw_pair(g_quad, xl, row1, -6.0f, qs, ops, 3, spread, ns);

    {   /* a register carries the texture across six stages */
        PlatCombinerStage ref[3], multi[9];
        ref[0] = st(ch(T, Z, Z, Z), ch(T, Z, Z, Z), 0);
        ref[0].color.out_reg = 1; ref[0].alpha.out_reg = 1;
        ref[1] = st(ch(R, Z, Z, Z), ch(R, Z, Z, Z), 0);
        ref[2] = st(ch(Z, PLAT_TEV_REG0, PV, Z), ch(Z, PLAT_TEV_REG0, PV, Z), 0);
        int m = 0;
        multi[m++] = ref[0]; multi[m++] = ref[1];
        for (int i = 0; i < 6; i++) multi[m++] = id_stage();
        multi[m++] = ref[2];
        draw_pair(g_quad, xr, row1, -6.0f, qs, ref, 3, multi, m);
    }

    /* ---- row 2 ---- */
    {   /* the same program on units 0,1 and on units 4,5 */
        PlatCombinerStage a[3], b[3];
        a[0] = st(ch(T, Z, Z, Z), ch(T, Z, Z, Z), 0);
        a[1] = st(ch(Z, PV, T, Z), ch(Z, PV, T, Z), 1);
        a[2] = st(ch(Z, PV, R, Z), ch(Z, PV, R, Z), 0);
        memcpy(b, a, sizeof b);
        b[0].tex_unit = 4; b[1].tex_unit = 5;
        draw_pair(g_quad, xl, row2, -6.0f, qs, a, 3, b, 3);
    }
    {   /* four textures: ((c * g) * c) * g on units 4..7, against (c * g)^2 on units 0, 1 */
        PlatCombinerStage a[3], b[4];
        a[0] = st(ch(T, Z, Z, Z), ch(T, Z, Z, Z), 0);
        a[1] = st(ch(Z, PV, T, Z), ch(Z, PV, T, Z), 1);
        a[2] = st(ch(Z, PV, PV, Z), ch(Z, PV, PV, Z), 0);
        b[0] = st(ch(T, Z, Z, Z), ch(T, Z, Z, Z), 4);
        b[1] = st(ch(Z, PV, T, Z), ch(Z, PV, T, Z), 5);
        b[2] = st(ch(Z, PV, T, Z), ch(Z, PV, T, Z), 6);
        b[3] = st(ch(Z, PV, T, Z), ch(Z, PV, T, Z), 7);
        draw_pair(g_quad, xr, row2, -6.0f, qs, a, 3, b, 4);
    }

    /* ---- row 3: spheres ---- */
    {
        PlatLightState ls;
        memset(&ls, 0, sizeof ls);
        ls.lighting = true;
        ls.material_diffuse[0] = ls.material_diffuse[1] = ls.material_diffuse[2] = ls.material_diffuse[3] = 1.0f;
        ls.ambient[0] = ls.ambient[1] = ls.ambient[2] = 0.2f;
        ls.light_count = 1;
        ls.lights[0] = (PlatLight){ true, { 0.6f, 0.5f, 1.0f }, true, { 1, 1, 1 }, { 0, 0, 0 } };
        plat_gfx_set_lighting(&ls);

        PlatCombinerStage ref[2], multi[8];
        ref[0] = st(ch(Z, T, R, Z), ch(Z, T, R, Z), 0);
        ref[1] = st(ch(Z, PV, K, Z), ch(PV, Z, Z, Z), 0);
        set_konst(&ref[1], 1.0f, 0.8f, 0.5f, 1.0f);
        int m = 0;
        multi[m++] = ref[0];
        for (int i = 0; i < 5; i++) multi[m++] = id_stage();
        multi[m++] = ref[1];
        multi[m++] = id_stage();
        PlatFog fog = { PLAT_FOG_LINEAR, 4.0f, 10.0f, 0.0f, 0x405070FFu };
        draw_pair(g_sphere, -2.3f, row3, -6.0f, 0.7f, ref, 2, multi, m);
        plat_gfx_set_fog(&fog);
        draw_pair(g_sphere, 0.9f, row3, -6.0f, 0.7f, ref, 2, multi, m);
        plat_gfx_set_fog(&nofog);
    }

    /* leave the state the other pages expect */
    plat_gfx_set_lighting(&off);
    for (int u = 1; u < 8; u++) plat_gfx_bind_texture(u, PLAT_TEXTURE_NONE, NULL);
    plat_gfx_bind_texture(0, g_checker, NULL);
    PlatCombinerStage mod = st(ch(Z, T, R, Z), ch(Z, T, R, Z), 0);
    combiner(&mod, 1);
}

/* ---- page 4: screen copy ---- */

/* Draw the unit quad as a rectangle of the 320x240 landscape bottom screen: x, y_down = top-left corner in pixels. */
static void rect_px(float x, float y_down, float w, float h)
{
    float m[16] = { w, 0, 0, 0,   0, h, 0, 0,   0, 0, 1, 0,   x + w * 0.5f, 240.0f - y_down - h * 0.5f, -0.5f, 1 };
    plat_gfx_set_modelview(m);
    plat_gfx_draw(g_quad);
}

void gfx_probe_render_copy(float t)
{
    (void)t;
    const float proj[16] = { 2.0f / 320.0f, 0, 0, 0,   0, 2.0f / 240.0f, 0, 0,   0, 0, 1, 0,   -1, -1, 0, 1 };
    plat_gfx_set_projection(proj);
    PlatRenderState rs;
    plat_gfx_default_render_state(&rs);
    rs.depth_test = false; rs.depth_write = false; rs.cull = PLAT_CULL_NONE;
    plat_gfx_set_render_state(&rs);
    PlatFog nofog = { PLAT_FOG_NONE, 0, 0, 0, 0 };
    plat_gfx_set_fog(&nofog);
    PlatLightState off;
    memset(&off, 0, sizeof off);
    plat_gfx_set_lighting(&off);

    PlatCombinerStage rep = st(ch(T, Z, Z, Z), ch(T, Z, Z, Z), 0);     /* texture only: no tint, so copies compare exactly */
    combiner(&rep, 1);

    /* the scene: a 128x128 checker at the top-left corner with a ramp bar on top of it, lower right of its middle */
    plat_gfx_bind_texture(0, g_checker, NULL);
    rect_px(0, 0, 128, 128);
    plat_gfx_bind_texture(0, g_gradient, NULL);
    rect_px(64, 80, 48, 32);

    /* the copies */
    bool ok_a = plat_gfx_copy_screen_to_texture(g_copy_a, 0, 0, 128, 128);
    bool ok_b = plat_gfx_copy_screen_to_texture(g_copy_b, 64, 64, 64, 64);
    g_copy_failures += !ok_a + !ok_b;

    /* shown on the right: A at (176, 8), B at (176, 152) */
    if (ok_a) { plat_gfx_bind_texture(0, g_copy_a, NULL); rect_px(176, 8, 128, 128); }
    if (ok_b) { plat_gfx_bind_texture(0, g_copy_b, NULL); rect_px(176, 152, 64, 64); }
    if (!ok_a || !ok_b) {                                              /* red bar along the bottom: a copy was refused */
        PlatCombinerStage red = st(ch(K, Z, Z, Z), ch(K, Z, Z, Z), 0);
        red.konst_color[0] = 1; red.konst_color[3] = 1;
        combiner(&red, 1);
        rect_px(0, 232, 320, 8);
    }
    /* The combiner is global state and the other pages (and the top screen) never set one: put back texture * vertex color,
     * or they inherit this page's texture-only program and draw white. */
    PlatCombinerStage mod;
    memset(&mod, 0, sizeof mod);
    mod.color = ch(Z, T, R, Z);
    mod.alpha = ch(Z, T, R, Z);
    combiner(&mod, 1);
}
