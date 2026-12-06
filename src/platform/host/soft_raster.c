#include "soft_raster.h"
#include "platform/gfxfx.h"
#include "platform/tevlower.h"
#include "platform/texutil.h"
#include "platform/meshutil.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define SR_MAX_TEX 256
#define SR_MAX_MESH 512
#define SR_UNITS 8
#define SR_NV (4 + SR_UNITS * 2)          /* varyings: color rgba + a (u, v) per game unit */

typedef struct { uint8_t* px; int w, h; PlatTexFormat fmt; PlatSampler samp; bool ok; } Tex;
typedef struct { PlatCanonVertex* v; int nv; uint16_t* idx; int ni; } Mesh;
typedef struct { uint8_t* col; float* depth; int w, h; } Target;

static struct {
    bool on;
    Target tgt[2];
    int cur;                                  /* 0 top, 1 bottom */
    Tex tex[SR_MAX_TEX];
    Mesh mesh[SR_MAX_MESH];
    int vp[4]; bool sc_on; int sc[4];
    PlatRenderState rs; bool rs_set;
    PlatFog fog;
    PlatLightUniforms lu;
    float mv[16], proj[16];
    float tm[3][16]; bool tm_set[3];
    PassPlan plan; bool plan_set;
    uint8_t unit_set[SR_UNITS];               /* UV set sampled by each game unit */
    PlatTexture bound[SR_UNITS]; PlatSampler bound_s[SR_UNITS]; bool bound_has_s[SR_UNITS];
    float fog_lut[PLAT_FOG_LUT_SIZE], fog_diff[PLAT_FOG_LUT_SIZE]; bool fog_dirty;
    unsigned drawn;
} S;

bool sr_active(void) { return S.on; }

static void free_all(void)
{
    for (int i = 0; i < SR_MAX_TEX; i++) { free(S.tex[i].px); S.tex[i].px = NULL; }
    for (int i = 0; i < SR_MAX_MESH; i++) { free(S.mesh[i].v); free(S.mesh[i].idx); memset(&S.mesh[i], 0, sizeof S.mesh[i]); }
}
static void ident(float m[16]) { memset(m, 0, 16 * sizeof(float)); m[0] = m[5] = m[10] = m[15] = 1.0f; }

void sr_reset(void)
{
    free_all();
    bool on = S.on; Target t0 = S.tgt[0], t1 = S.tgt[1];
    memset(&S, 0, sizeof S);
    S.on = on; S.tgt[0] = t0; S.tgt[1] = t1;
    ident(S.mv); ident(S.proj);
    plat_gfx_default_render_state(&S.rs);
    PlatLightState off; memset(&off, 0, sizeof off); plat_light_pack(&off, &S.lu);
    S.fog_dirty = true;
}

static void free_targets(void)
{
    for (int i = 0; i < 2; i++) { free(S.tgt[i].col); free(S.tgt[i].depth); memset(&S.tgt[i], 0, sizeof S.tgt[i]); }
}
void sr_enable(bool on)
{
    if (!on) { free_all(); free_targets(); memset(&S, 0, sizeof S); return; }
    if (S.on) return;
    S.on = true;
    for (int i = 0; i < 2; i++) {
        Target* t = &S.tgt[i];
        t->w = i ? 320 : 400; t->h = 240;
        t->col = (uint8_t*)calloc((size_t)t->w * t->h, 4);
        t->depth = (float*)malloc((size_t)t->w * t->h * sizeof(float));
        for (int k = 0; k < t->w * t->h; k++) t->depth[k] = 1.0f;
    }
    sr_reset();
}

const uint8_t* sr_framebuffer(PlatScreen s, int* w, int* h)
{
    if (!S.on) return NULL;
    const Target* t = &S.tgt[s == SCREEN_TOP ? 0 : 1];
    if (w) *w = t->w;
    if (h) *h = t->h;
    return t->col;
}
unsigned sr_pixels_drawn(void) { return S.drawn; }

/* ------------------------------------------------------------------ resources */
void sr_tex_create(PlatTexture h, const void* tiled, int w, int hp, PlatTexFormat fmt, const PlatSampler* s)
{
    if (!S.on || h == 0 || h > SR_MAX_TEX) return;
    Tex* t = &S.tex[h - 1];
    free(t->px);
    memset(t, 0, sizeof *t);
    t->w = w; t->h = hp; t->fmt = fmt;
    if (s) t->samp = *s;
    else { t->samp.wrap_s = t->samp.wrap_t = PLAT_WRAP_CLAMP; t->samp.min_filter = t->samp.mag_filter = PLAT_FILTER_LINEAR; }
    t->px = (uint8_t*)malloc((size_t)w * hp * 4);
    if (!t->px) return;
    if (fmt != PLAT_TEX_RGBA8) { t->ok = false; for (int i = 0; i < w * hp; i++) { t->px[i*4] = 255; t->px[i*4+1] = 0; t->px[i*4+2] = 255; t->px[i*4+3] = 255; } return; }
    t->ok = true;
    const uint8_t* src = (const uint8_t*)tiled;
    int tiles_x = w / 8;
    for (int y = 0; y < hp; y++)
        for (int x = 0; x < w; x++) {
            int tile = (y / 8) * tiles_x + (x / 8);
            const uint8_t* p = src + ((size_t)tile * 64 + (size_t)plat_tex_morton8(x & 7, y & 7)) * 4;   /* A, B, G, R */
            uint8_t* d = t->px + ((size_t)y * w + x) * 4;
            d[0] = p[3]; d[1] = p[2]; d[2] = p[1]; d[3] = p[0];
        }
}
void sr_tex_destroy(PlatTexture h)
{
    if (!S.on || h == 0 || h > SR_MAX_TEX) return;
    free(S.tex[h - 1].px);
    memset(&S.tex[h - 1], 0, sizeof S.tex[h - 1]);
}
void sr_mesh_create(PlatMesh h, const void* canon, int nv, const uint16_t* tris, int ni)
{
    if (!S.on || h == 0 || h > SR_MAX_MESH) return;
    Mesh* m = &S.mesh[h - 1];
    free(m->v); free(m->idx);
    memset(m, 0, sizeof *m);
    m->v = (PlatCanonVertex*)malloc((size_t)nv * sizeof *m->v);
    m->idx = (uint16_t*)malloc((size_t)(ni ? ni : 1) * sizeof *m->idx);
    if (!m->v || !m->idx) { free(m->v); free(m->idx); memset(m, 0, sizeof *m); return; }
    memcpy(m->v, canon, (size_t)nv * sizeof *m->v);
    memcpy(m->idx, tris, (size_t)ni * sizeof *m->idx);
    m->nv = nv; m->ni = ni;
}
void sr_mesh_destroy(PlatMesh h)
{
    if (!S.on || h == 0 || h > SR_MAX_MESH) return;
    free(S.mesh[h - 1].v); free(S.mesh[h - 1].idx);
    memset(&S.mesh[h - 1], 0, sizeof S.mesh[h - 1]);
}

/* ------------------------------------------------------------------ state */
void sr_begin_screen(PlatScreen s)
{
    if (!S.on) return;
    S.cur = (s == SCREEN_TOP) ? 0 : 1;
    S.vp[0] = 0; S.vp[1] = 0; S.vp[2] = S.tgt[S.cur].w; S.vp[3] = S.tgt[S.cur].h;
    S.sc_on = false;
}
void sr_clear(uint32_t rgba)
{
    if (!S.on) return;
    Target* t = &S.tgt[S.cur];
    uint8_t c[4] = { (uint8_t)(rgba >> 24), (uint8_t)(rgba >> 16), (uint8_t)(rgba >> 8), (uint8_t)rgba };
    for (int i = 0; i < t->w * t->h; i++) { memcpy(t->col + (size_t)i * 4, c, 4); t->depth[i] = 1.0f; }
}
void sr_set_viewport(int x, int y, int w, int h) { if (S.on) { S.vp[0] = x; S.vp[1] = y; S.vp[2] = w; S.vp[3] = h; } }
void sr_set_scissor(bool e, int x, int y, int w, int h) { if (S.on) { S.sc_on = e; S.sc[0] = x; S.sc[1] = y; S.sc[2] = w; S.sc[3] = h; } }
void sr_set_render_state(const PlatRenderState* rs) { if (S.on && rs) S.rs = *rs; }
void sr_set_fog(const PlatFog* fog)
{
    if (!S.on) return;
    if (fog) S.fog = *fog; else memset(&S.fog, 0, sizeof S.fog);
    S.fog_dirty = true;
}
void sr_set_lighting(const PlatLightState* ls) { if (S.on && ls) plat_light_pack(ls, &S.lu); }
void sr_set_modelview(const float m[16]) { if (S.on) memcpy(S.mv, m, sizeof S.mv); }
void sr_set_projection(const float m[16]) { if (S.on) { memcpy(S.proj, m, sizeof S.proj); S.fog_dirty = true; } }
void sr_set_texture_matrix(int unit, const float* m)
{
    if (!S.on || unit < 0 || unit >= PICA_TEXMTX_UNITS) return;
    if (m) { memcpy(S.tm[unit], m, sizeof S.tm[unit]); S.tm_set[unit] = true; } else S.tm_set[unit] = false;
}
static bool uses_tex(const PlatTevChannel* c)
{ return c->a == PLAT_TEV_TEXTURE || c->b == PLAT_TEV_TEXTURE || c->c == PLAT_TEV_TEXTURE || c->d == PLAT_TEV_TEXTURE; }
void sr_set_combiner(const PlatCombinerStage* st, int count, const PassPlan* plan)
{
    if (!S.on || !plan) return;
    S.plan = *plan; S.plan_set = true;
    for (int u = 0; u < SR_UNITS; u++) S.unit_set[u] = 0;
    /* a game unit samples the UV set of the last stage that reads it */
    for (int i = 0; i < count; i++)
        if ((uses_tex(&st[i].color) || uses_tex(&st[i].alpha)) && st[i].tex_unit < SR_UNITS) S.unit_set[st[i].tex_unit] = st[i].texcoord ? 1 : 0;
}
void sr_bind_texture(int unit, PlatTexture t, const PlatSampler* s)
{
    if (!S.on || unit < 0 || unit >= SR_UNITS) return;
    S.bound[unit] = t;
    S.bound_has_s[unit] = s != NULL;
    if (s) S.bound_s[unit] = *s;
}

/* ------------------------------------------------------------------ sampling */
static int wrap_i(int i, int n, PlatWrap m)
{
    switch (m) {
    case PLAT_WRAP_REPEAT: i %= n; return i < 0 ? i + n : i;
    case PLAT_WRAP_MIRROR: { int p = 2 * n; i %= p; if (i < 0) i += p; return i < n ? i : p - 1 - i; }
    default: return i < 0 ? 0 : (i >= n ? n - 1 : i);
    }
}
static void texel(const Tex* t, int x, int y, const PlatSampler* s, float o[4])
{
    x = wrap_i(x, t->w, s->wrap_s); y = wrap_i(y, t->h, s->wrap_t);
    const uint8_t* p = t->px + ((size_t)y * t->w + x) * 4;
    for (int k = 0; k < 4; k++) o[k] = (float)p[k] / 255.0f;
}
/* (u, v) are hardware coordinates: v = 0 is the BOTTOM row of the image (the vertex stage flipped GX's v) */
static void sample(int unit, float u, float v, float o[4])
{
    PlatTexture h = S.bound[unit];
    if (h == 0 || h > SR_MAX_TEX || !S.tex[h - 1].px) { o[0] = o[1] = o[2] = o[3] = 0.0f; return; }
    const Tex* t = &S.tex[h - 1];
    const PlatSampler* s = S.bound_has_s[unit] ? &S.bound_s[unit] : &t->samp;
    float fx = u * (float)t->w, fy = (1.0f - v) * (float)t->h;
    if (s->mag_filter == PLAT_FILTER_NEAREST) { texel(t, (int)floorf(fx), (int)floorf(fy), s, o); return; }
    fx -= 0.5f; fy -= 0.5f;
    int x0 = (int)floorf(fx), y0 = (int)floorf(fy);
    float ax = fx - (float)x0, ay = fy - (float)y0, a[4], b[4], c[4], d[4];
    texel(t, x0, y0, s, a); texel(t, x0 + 1, y0, s, b); texel(t, x0, y0 + 1, s, c); texel(t, x0 + 1, y0 + 1, s, d);
    for (int k = 0; k < 4; k++) o[k] = (a[k] * (1 - ax) + b[k] * ax) * (1 - ay) + (c[k] * (1 - ax) + d[k] * ax) * ay;
}

/* ------------------------------------------------------------------ pipeline */
typedef struct { float clip[4]; float var[SR_NV]; } Vtx;

static bool cmp(PlatCompare f, float a, float b)
{
    switch (f) {
    case PLAT_CMP_NEVER: return false;   case PLAT_CMP_LESS: return a < b;    case PLAT_CMP_EQUAL: return a == b;
    case PLAT_CMP_LEQUAL: return a <= b; case PLAT_CMP_GREATER: return a > b;  case PLAT_CMP_NOTEQUAL: return a != b;
    case PLAT_CMP_GEQUAL: return a >= b; default: return true;
    }
}
static float clamp01(float x) { return x < 0 ? 0 : (x > 1 ? 1 : x); }
static void xform(const float m[16], const float v[4], float o[4])
{
    for (int r = 0; r < 4; r++) o[r] = m[r] * v[0] + m[4 + r] * v[1] + m[8 + r] * v[2] + m[12 + r] * v[3];
}

static void shade_vertex(const PlatCanonVertex* c, Vtx* o)
{
    float p4[4] = { c->pos[0], c->pos[1], c->pos[2], 1.0f }, eye[4];
    xform(S.mv, p4, eye);
    xform(S.proj, eye, o->clip);
    float n[3] = { (float)c->normal[0] / 127.0f, (float)c->normal[1] / 127.0f, (float)c->normal[2] / 127.0f }, ne[3];
    for (int r = 0; r < 3; r++) ne[r] = S.mv[r] * n[0] + S.mv[4 + r] * n[1] + S.mv[8 + r] * n[2];
    float l = sqrtf(ne[0] * ne[0] + ne[1] * ne[1] + ne[2] * ne[2]);
    if (l > 0) for (int r = 0; r < 3; r++) ne[r] /= l;
    float vc[4] = { c->color[0] / 255.0f, c->color[1] / 255.0f, c->color[2] / 255.0f, c->color[3] / 255.0f };
    plat_light_eval(&S.lu, eye, ne, vc, o->var);
    PlatTexUniforms tu;
    memset(&tu, 0, sizeof tu);
    for (int u = 0; u < PICA_TEXMTX_UNITS; u++) {
        plat_texmtx_row(S.tm_set[u] ? S.tm[u] : NULL, 0, tu.row[2 * u]);
        plat_texmtx_row(S.tm_set[u] ? S.tm[u] : NULL, 1, tu.row[2 * u + 1]);
    }
    for (int u = 0; u < SR_UNITS; u++) {
        float* uv = &o->var[4 + 2 * u];
        if (u < PICA_TEXMTX_UNITS) { tu.uvsel[u] = (float)S.unit_set[u]; plat_texcoord_eval(&tu, u, c->uv, c->uv1, uv); }
        else { const float* s = S.unit_set[u] ? c->uv1 : c->uv; uv[0] = s[0]; uv[1] = 1.0f - s[1]; }
    }
}

static void lerp_v(const Vtx* a, const Vtx* b, float t, Vtx* o)
{
    for (int k = 0; k < 4; k++) o->clip[k] = a->clip[k] + (b->clip[k] - a->clip[k]) * t;
    for (int k = 0; k < SR_NV; k++) o->var[k] = a->var[k] + (b->var[k] - a->var[k]) * t;
}
/* keep the part with dist >= 0, dist = z + w (near) or -z (far) */
static int clip_plane(const Vtx* in, int n, Vtx* out, int far_plane)
{
    int m = 0;
    for (int i = 0; i < n; i++) {
        const Vtx* a = &in[i]; const Vtx* b = &in[(i + 1) % n];
        float da = far_plane ? -a->clip[2] : a->clip[2] + a->clip[3];
        float db = far_plane ? -b->clip[2] : b->clip[2] + b->clip[3];
        if (da >= 0) out[m++] = *a;
        if ((da >= 0) != (db >= 0)) { lerp_v(a, b, da / (da - db), &out[m]); m++; }
    }
    return m;
}

static void fog_prepare(void)
{
    if (!S.fog_dirty) return;
    S.fog_dirty = false;
    if (S.fog.type == PLAT_FOG_NONE) return;
    plat_fog_build_lut(&S.fog, S.proj, S.fog_lut, S.fog_diff);
}

typedef struct { float x, y, z, iw; float var[SR_NV]; } Win;

static float edge(const Win* a, const Win* b, float px, float py) { return (px - a->x) * (b->y - a->y) - (py - a->y) * (b->x - a->x); }

static void frag(Target* t, int x, int y, float depth, const float* var)
{
    size_t i = (size_t)y * t->w + x;
    const PlatRenderState* rs = &S.rs;
    if (rs->depth_test && !cmp(rs->depth_func, depth, t->depth[i])) return;
    float tex[TEV_GAME_UNITS][4], raster[4], out[4];
    for (int u = 0; u < SR_UNITS; u++) sample(u, var[4 + 2 * u], var[5 + 2 * u], tex[u]);
    for (int k = 0; k < 4; k++) raster[k] = clamp01(var[k]);
    plat_pass_eval(&S.plan, tex, raster, out);
    for (int k = 0; k < 4; k++) out[k] = clamp01(out[k]);
    if (rs->alpha_test && !cmp(rs->alpha_func, floorf(out[3] * 255.0f + 0.5f), (float)rs->alpha_ref)) return;
    if (S.fog.type != PLAT_FOG_NONE) {
        float f = depth * PLAT_FOG_LUT_SIZE; int li = (int)f;
        li = li < 0 ? 0 : (li >= PLAT_FOG_LUT_SIZE ? PLAT_FOG_LUT_SIZE - 1 : li);
        float keep = clamp01(S.fog_lut[li] + S.fog_diff[li] * (f - (float)li));
        float fc[3] = { (float)((S.fog.rgba >> 24) & 255) / 255.0f, (float)((S.fog.rgba >> 16) & 255) / 255.0f,
                        (float)((S.fog.rgba >> 8) & 255) / 255.0f };
        for (int k = 0; k < 3; k++) out[k] = out[k] * keep + fc[k] * (1.0f - keep);
    }
    uint8_t* d = t->col + i * 4;
    if (rs->blend_enable) {
        float dst[4], sf[4], df[4], res[4];
        for (int k = 0; k < 4; k++) dst[k] = (float)d[k] / 255.0f;
        for (int pass = 0; pass < 2; pass++) {
            PlatBlendFactor bf = pass ? rs->blend_dst : rs->blend_src;
            float* o = pass ? df : sf;
            for (int k = 0; k < 4; k++) {
                float v;
                switch (bf) {
                case PLAT_BF_ZERO: v = 0; break;                     case PLAT_BF_ONE: v = 1; break;
                case PLAT_BF_SRC_COLOR: v = out[k]; break;           case PLAT_BF_INV_SRC_COLOR: v = 1 - out[k]; break;
                case PLAT_BF_DST_COLOR: v = dst[k]; break;           case PLAT_BF_INV_DST_COLOR: v = 1 - dst[k]; break;
                case PLAT_BF_SRC_ALPHA: v = out[3]; break;           case PLAT_BF_INV_SRC_ALPHA: v = 1 - out[3]; break;
                case PLAT_BF_DST_ALPHA: v = dst[3]; break;           default: v = 1 - dst[3]; break;
                }
                o[k] = v;
            }
        }
        for (int k = 0; k < 4; k++) {
            float s = out[k] * sf[k], q = dst[k] * df[k];
            res[k] = clamp01(rs->blend_op == PLAT_BLEND_ADD ? s + q : (rs->blend_op == PLAT_BLEND_SUB ? s - q : q - s));
        }
        memcpy(out, res, sizeof out);
    }
    bool wm[4] = { rs->write_r, rs->write_g, rs->write_b, rs->write_a };
    for (int k = 0; k < 4; k++) if (wm[k]) d[k] = (uint8_t)(out[k] * 255.0f + 0.5f);
    if (rs->depth_write) t->depth[i] = depth;      /* independent of the test, like the render-state flags are */
    S.drawn++;
}

static void raster_tri(Target* t, const Win* a, const Win* b, const Win* c)
{
    /* edge() is positive for a triangle that is counter-clockwise with y UP; the window here has y down (the y flip in
     * to_window mirrors the picture, and the edge formula's own sign convention flips it back), so positive = front. */
    float area = edge(a, b, c->x, c->y);
    if (area == 0.0f || !isfinite(area)) return;
    bool ccw = area > 0.0f;
    if (S.rs.cull == PLAT_CULL_BACK && !ccw) return;
    if (S.rs.cull == PLAT_CULL_FRONT && ccw) return;
    int x0 = S.vp[0], y0 = S.vp[1], x1 = S.vp[0] + S.vp[2], y1 = S.vp[1] + S.vp[3];
    if (S.sc_on) {
        if (S.sc[0] > x0) x0 = S.sc[0];
        if (S.sc[1] > y0) y0 = S.sc[1];
        if (S.sc[0] + S.sc[2] < x1) x1 = S.sc[0] + S.sc[2];
        if (S.sc[1] + S.sc[3] < y1) y1 = S.sc[1] + S.sc[3];
    }
    x0 = x0 < 0 ? 0 : x0; y0 = y0 < 0 ? 0 : y0; x1 = x1 > t->w ? t->w : x1; y1 = y1 > t->h ? t->h : y1;
    float minx = fminf(a->x, fminf(b->x, c->x)), maxx = fmaxf(a->x, fmaxf(b->x, c->x));
    float miny = fminf(a->y, fminf(b->y, c->y)), maxy = fmaxf(a->y, fmaxf(b->y, c->y));
    int bx0 = (int)floorf(minx), bx1 = (int)ceilf(maxx), by0 = (int)floorf(miny), by1 = (int)ceilf(maxy);
    bx0 = bx0 < x0 ? x0 : bx0; by0 = by0 < y0 ? y0 : by0; bx1 = bx1 > x1 ? x1 : bx1; by1 = by1 > y1 ? y1 : by1;
    float inv = 1.0f / area;
    /* Fill rule: a pixel centre exactly on an edge belongs to the triangle only if that edge is a top or left edge, so two
     * triangles sharing an edge never both draw the pixel (double blending) and never both skip it (a crack). With the
     * orientation normalised so the inside is positive and y pointing down, an edge from P to Q is "left" when it runs
     * down (dy > 0) and "top" when it is horizontal and runs left (dx < 0). */
    const float sg = area > 0.0f ? 1.0f : -1.0f;
    const Win* ev[3][2] = { { b, c }, { c, a }, { a, b } };
    bool owns[3];
    for (int k = 0; k < 3; k++) {
        float dx = (ev[k][1]->x - ev[k][0]->x) * sg, dy = (ev[k][1]->y - ev[k][0]->y) * sg;
        owns[k] = dy > 0.0f || (dy == 0.0f && dx < 0.0f);
    }
    for (int y = by0; y < by1; y++)
        for (int x = bx0; x < bx1; x++) {
            float px = (float)x + 0.5f, py = (float)y + 0.5f;
            float e[3] = { edge(b, c, px, py) * sg, edge(c, a, px, py) * sg, edge(a, b, px, py) * sg };
            if (e[0] < 0 || e[1] < 0 || e[2] < 0) continue;
            if ((e[0] == 0 && !owns[0]) || (e[1] == 0 && !owns[1]) || (e[2] == 0 && !owns[2])) continue;
            float w0 = e[0] * sg * inv, w1 = e[1] * sg * inv, w2 = e[2] * sg * inv;
            float depth = w0 * a->z + w1 * b->z + w2 * c->z;
            if (depth < 0.0f || depth > 1.0f) { if (depth < -1e-4f || depth > 1.0f + 1e-4f) continue; depth = clamp01(depth); }
            float iw = w0 * a->iw + w1 * b->iw + w2 * c->iw;
            if (iw <= 0) continue;
            float var[SR_NV];
            for (int k = 0; k < SR_NV; k++)
                var[k] = (w0 * a->var[k] * a->iw + w1 * b->var[k] * b->iw + w2 * c->var[k] * c->iw) / iw;
            frag(t, x, y, depth, var);
        }
}

static void to_window(const Vtx* v, Win* w)
{
    float iw = 1.0f / v->clip[3];
    w->iw = iw;
    w->x = (float)S.vp[0] + (v->clip[0] * iw * 0.5f + 0.5f) * (float)S.vp[2];
    w->y = (float)S.vp[1] + (0.5f - v->clip[1] * iw * 0.5f) * (float)S.vp[3];
    w->z = 1.0f + v->clip[2] * iw;
    memcpy(w->var, v->var, sizeof w->var);
}

void sr_draw(PlatMesh mh)
{
    if (!S.on || mh == 0 || mh > SR_MAX_MESH || !S.mesh[mh - 1].v || !S.plan_set) return;
    fog_prepare();
    const Mesh* m = &S.mesh[mh - 1];
    Target* t = &S.tgt[S.cur];
    Vtx* sv = (Vtx*)malloc((size_t)m->nv * sizeof *sv);
    if (!sv) return;
    for (int i = 0; i < m->nv; i++) shade_vertex(&m->v[i], &sv[i]);
    for (int i = 0; i + 2 < m->ni; i += 3) {
        uint16_t ix[3] = { m->idx[i], m->idx[i + 1], m->idx[i + 2] };
        if (ix[0] >= m->nv || ix[1] >= m->nv || ix[2] >= m->nv) continue;
        Vtx poly[3 + 2], tmp[3 + 2];
        poly[0] = sv[ix[0]]; poly[1] = sv[ix[1]]; poly[2] = sv[ix[2]];
        int n = clip_plane(poly, 3, tmp, 0);
        if (n < 3) continue;
        n = clip_plane(tmp, n, poly, 1);
        if (n < 3) continue;
        Win w[5];
        bool ok = true;
        for (int k = 0; k < n; k++) { if (!(poly[k].clip[3] > 0.0f)) { ok = false; break; } to_window(&poly[k], &w[k]); }
        if (!ok) continue;
        for (int k = 1; k + 1 < n; k++) raster_tri(t, &w[0], &w[k], &w[k + 1]);
    }
    free(sv);
}

bool sr_copy_screen_to_texture(PlatTexture dst, int x, int y, int w, int h)
{
    if (!S.on || dst == 0 || dst > SR_MAX_TEX || !S.tex[dst - 1].px) return false;
    Tex* tx = &S.tex[dst - 1];
    const Target* t = &S.tgt[S.cur];
    if (tx->w != w || tx->h != h || x < 0 || y < 0 || x + w > t->w || y + h > t->h) return false;
    for (int r = 0; r < h; r++)
        memcpy(tx->px + (size_t)r * w * 4, t->col + ((size_t)(y + r) * t->w + x) * 4, (size_t)w * 4);
    tx->ok = true;
    return true;
}
