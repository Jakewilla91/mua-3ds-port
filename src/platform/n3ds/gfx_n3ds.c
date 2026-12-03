/* 3DS graphics backend (citro3d / PICA200).
 *
 * STATUS: compiles and links in CI against real libctru/citro3d; never run.
 * Implemented: state/format mapping, combiner translation, textures (native-layout
 * data only, no mipmaps), meshes (repacked to one canonical vertex format and
 * triangle lists), drawing, lazy screen binding with clear, viewport, scissor.
 * Still TODO: stereo, lighting, fog, KONST combiner colors, texture matrices,
 * render-to-texture. UNVERIFIED on a running system: viewport/scissor rotation,
 * the projection rotation in shader_n3ds.c, texture data size/layout. */

#include "platform/platform.h"
#include <3ds.h>
#include <citro3d.h>
#include <stdlib.h>
#include <string.h>
#include "platform/meshutil.h"
#include "shader_n3ds.h"
#include "gfx_n3ds.h"

extern C3D_RenderTarget* g_top;
extern C3D_RenderTarget* g_bottom;

/* ---------------- mapping tables ---------------- */

static GPU_TESTFUNC map_cmp(PlatCompare c)
{
    switch (c) {
        case PLAT_CMP_NEVER:    return GPU_NEVER;
        case PLAT_CMP_LESS:     return GPU_LESS;
        case PLAT_CMP_EQUAL:    return GPU_EQUAL;
        case PLAT_CMP_LEQUAL:   return GPU_LEQUAL;
        case PLAT_CMP_GREATER:  return GPU_GREATER;
        case PLAT_CMP_NOTEQUAL: return GPU_NOTEQUAL;
        case PLAT_CMP_GEQUAL:   return GPU_GEQUAL;
        default:                return GPU_ALWAYS;
    }
}

static GPU_BLENDFACTOR map_bf(PlatBlendFactor f)
{
    switch (f) {
        case PLAT_BF_ZERO:         return GPU_ZERO;
        case PLAT_BF_ONE:          return GPU_ONE;
        case PLAT_BF_SRC_COLOR:    return GPU_SRC_COLOR;
        case PLAT_BF_INV_SRC_COLOR:return GPU_ONE_MINUS_SRC_COLOR;
        case PLAT_BF_DST_COLOR:    return GPU_DST_COLOR;
        case PLAT_BF_INV_DST_COLOR:return GPU_ONE_MINUS_DST_COLOR;
        case PLAT_BF_SRC_ALPHA:    return GPU_SRC_ALPHA;
        case PLAT_BF_INV_SRC_ALPHA:return GPU_ONE_MINUS_SRC_ALPHA;
        case PLAT_BF_DST_ALPHA:    return GPU_DST_ALPHA;
        default:                   return GPU_ONE_MINUS_DST_ALPHA;
    }
}

static GPU_BLENDEQUATION map_blend_op(PlatBlendOp o)
{
    switch (o) {
        case PLAT_BLEND_SUB:     return GPU_BLEND_SUBTRACT;
        case PLAT_BLEND_REV_SUB: return GPU_BLEND_REVERSE_SUBTRACT;
        default:                 return GPU_BLEND_ADD;
    }
}

static GPU_TEXCOLOR map_tex_format(PlatTexFormat f)
{
    switch (f) {
        case PLAT_TEX_RGBA8:  return GPU_RGBA8;
        case PLAT_TEX_RGB8:   return GPU_RGB8;
        case PLAT_TEX_RGBA4:  return GPU_RGBA4;
        case PLAT_TEX_RGB565: return GPU_RGB565;
        case PLAT_TEX_LA8:    return GPU_LA8;
        case PLAT_TEX_L8:     return GPU_L8;
        case PLAT_TEX_A8:     return GPU_A8;
        case PLAT_TEX_LA4:    return GPU_LA4;
        case PLAT_TEX_L4:     return GPU_L4;
        case PLAT_TEX_A4:     return GPU_A4;
        case PLAT_TEX_ETC1:   return GPU_ETC1;
        default:              return GPU_ETC1A4;
    }
}
static GPU_TEXTURE_WRAP_PARAM map_wrap(PlatWrap w)
{
    switch (w) {
        case PLAT_WRAP_REPEAT: return GPU_REPEAT;
        case PLAT_WRAP_MIRROR: return GPU_MIRRORED_REPEAT;
        default:               return GPU_CLAMP_TO_EDGE;
    }
}

static GPU_TEXTURE_FILTER_PARAM map_filter(PlatFilter f)
{
    return f == PLAT_FILTER_LINEAR ? GPU_LINEAR : GPU_NEAREST;
}

static bool is_pow2(int v) { return v > 0 && (v & (v - 1)) == 0; }

/* ---------------- caps / screens ---------------- */

void plat_gfx_get_caps(PlatGfxCaps* out)
{
    out->max_combiner_stages = 6;
    out->max_texture_units   = 3;
    out->max_lights          = 8;
    out->max_texture_size    = 1024;
    out->texture_pow2_only   = true;
    out->supports_quads      = false;
    out->supports_stereo     = true;
}

/* Screen targets are bound lazily. C3D_RenderTargetClear has to run before
 * C3D_FrameDrawOn for that target, but the game calls begin_screen first and
 * clear after. So begin_screen only records the target; the first clear, draw,
 * viewport or scissor call actually binds it. Call order per screen must be:
 * begin_screen, [clear], then everything else. A clear after the target has
 * been bound (by a draw or viewport call) is ignored. */
static C3D_RenderTarget* g_pending;

/* Depth convention. The platform interface keeps GX semantics so ported game code
 * needs no changes: depth 0 = near, 1 = far, LEQUAL passes, cleared to far.
 * GX projections produce clip z in [-w, 0] (near = -w), the same range the PICA
 * takes. citro3d's default maps that to depth = -z (near = 1, far = 0, GREATER,
 * clear to 0); mapping it as depth = z + 1 instead gives GX semantics.
 * UNVERIFIED formula: depth = z_ndc * zScale + zOffset. The test scene in game.c
 * draws a nearer and a farther triangle to check it. */
#define N3DS_DEPTH_FAR_CLEAR 0x00FFFFFFu   /* 24-bit depth all ones, stencil 0 */

void n3ds_gfx_init(void)
{
    C3D_DepthMap(true, 1.0f, 1.0f);
}

static void activate_target(void)
{
    if (!g_pending) return;
    C3D_FrameDrawOn(g_pending);
    g_pending = NULL;
}

void plat_gfx_begin_screen(PlatScreen s)
{
    g_pending = (s == SCREEN_TOP) ? g_top : g_bottom;
}

void plat_gfx_clear(uint32_t rgba)
{
    if (!g_pending) return;
    C3D_RenderTargetClear(g_pending, C3D_CLEAR_ALL, rgba, N3DS_DEPTH_FAR_CLEAR);   /* rgba is 0xRRGGBBAA */
    activate_target();
}

void plat_gfx_set_viewport(int x, int y, int w, int h)
{
    activate_target();
    /* Framebuffers are rotated 90 degrees: landscape (x, y, w, h) becomes (y, x, h, w).
     * UNVERIFIED: the origin/direction of y. */
    C3D_SetViewport((u32)y, (u32)x, (u32)h, (u32)w);
}

void plat_gfx_set_scissor(bool enable, int x, int y, int w, int h)
{
    activate_target();
    if (!enable) { C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0); return; }
    /* Same rotation as the viewport: left, top, right, bottom in framebuffer coordinates.
     * UNVERIFIED. */
    C3D_SetScissor(GPU_SCISSOR_NORMAL, (u32)y, (u32)x, (u32)(y + h), (u32)(x + w));
}
void plat_gfx_set_stereo(float separation)
{
    /* TODO: gfxSet3D(separation > 0); build left/right projections with
     * Mtx_PerspStereoTilt and render the top screen twice. */
    (void)separation;
}

/* ---------------- textures / meshes ---------------- */

#define MAX_TEXTURES 256
#define MAX_MESHES   512

/* Linear heap kept free for everything that is not a mesh or texture (audio buffers, network
 * sockets, the command buffer's growth, libctru itself). A mesh or texture that would eat into
 * this is refused (NONE) so the caller can degrade, instead of the next unrelated allocation
 * failing somewhere nobody checks. The size is a guess, not measured on hardware. */
#define LINEAR_RESERVE (512u * 1024u)

typedef struct { bool used; C3D_Tex tex; } TexSlot;
static TexSlot g_tex[MAX_TEXTURES];
static unsigned g_failed_creates;

static bool linear_room_for(size_t bytes)
{
    size_t free_now = (size_t)linearSpaceFree();
    return free_now >= bytes && free_now - bytes >= LINEAR_RESERVE;
}


/* `data` must already be in the native 3DS layout for `fmt` (8x8 Morton-tiled,
 * as written by tools/assetconv), exactly w*h*bits-per-pixel/8 bytes (not checked:
 * the caller owns the size; RGBA8 = 32 bpp, RGB8 24, RGBA4/RGB565/LA8 16, L8/A8/LA4/ETC1A4 8, L4/A4/ETC1 4). Mipmaps are
 * not supported yet (sampler->mipmaps is ignored). w and h: powers of two, 8..1024. */
PlatTexture plat_gfx_texture_create(const void* data, int w, int h,
                                    PlatTexFormat fmt, const PlatSampler* sampler)
{
    if (!data || !is_pow2(w) || !is_pow2(h) || w < 8 || h < 8 || w > 1024 || h > 1024)
        return PLAT_TEXTURE_NONE;
    /* Upper bound of the texture's size (RGBA8, 4 bytes/pixel; the real size is smaller or equal). */
    if (!linear_room_for((size_t)w * (size_t)h * 4u)) {
        g_failed_creates++;
        plat_log("gfx: texture %dx%d refused, linear heap low (free %u, reserve %u)",
                 w, h, (unsigned)linearSpaceFree(), (unsigned)LINEAR_RESERVE);
        return PLAT_TEXTURE_NONE;
    }
    for (int i = 0; i < MAX_TEXTURES; i++) {
        if (g_tex[i].used) continue;
        C3D_Tex* t = &g_tex[i].tex;
        if (!C3D_TexInit(t, (u16)w, (u16)h, map_tex_format(fmt))) {
            g_failed_creates++;
            plat_log("gfx: C3D_TexInit %dx%d failed (linear free %u, vram free %u)",
                     w, h, (unsigned)linearSpaceFree(), (unsigned)vramSpaceFree());
            memset(t, 0, sizeof *t);
            return PLAT_TEXTURE_NONE;
        }
        C3D_TexLoadImage(t, data, GPU_TEXFACE_2D, 0);
        if (sampler) {
            C3D_TexSetFilter(t, map_filter(sampler->mag_filter), map_filter(sampler->min_filter));
            C3D_TexSetWrap(t, map_wrap(sampler->wrap_s), map_wrap(sampler->wrap_t));
        }
        g_tex[i].used = true;
        return (PlatTexture)(i + 1);
    }
    g_failed_creates++;
    plat_log("gfx: texture table full (%d slots)", MAX_TEXTURES);
    return PLAT_TEXTURE_NONE;
}

void plat_gfx_texture_destroy(PlatTexture t)
{
    if (t == PLAT_TEXTURE_NONE || t > MAX_TEXTURES || !g_tex[t - 1].used) return;
    C3D_TexDelete(&g_tex[t - 1].tex);
    g_tex[t - 1].used = false;
}

bool plat_gfx_copy_screen_to_texture(PlatTexture dst, int x, int y, int w, int h)
{ (void)dst;(void)x;(void)y;(void)w;(void)h; /* TODO: render-to-texture via C3D_FrameBufTex */ return false; }

typedef struct {
    bool        used;
    void*       vbo;      /* PlatCanonVertex[], linear memory */
    uint16_t*   ibo;      /* triangle list, linear memory */
    int         index_count;
    C3D_BufInfo buf;
} MeshSlot;
static MeshSlot g_mesh[MAX_MESHES];

void plat_gfx_get_stats(PlatGfxStats* out)
{
    memset(out, 0, sizeof *out);
    for (int i = 0; i < MAX_TEXTURES; i++) if (g_tex[i].used) out->textures_live++;
    for (int i = 0; i < MAX_MESHES; i++)   if (g_mesh[i].used) out->meshes_live++;
    out->texture_slots  = MAX_TEXTURES;
    out->mesh_slots     = MAX_MESHES;
    out->linear_free    = (uint32_t)linearSpaceFree();
    out->vram_free      = (uint32_t)vramSpaceFree();
    out->failed_creates = g_failed_creates;
}
static C3D_AttrInfo g_attr;
static bool g_attr_ready;

static void attr_setup(void)
{
    if (g_attr_ready) return;
    AttrInfo_Init(&g_attr);
    AttrInfo_AddLoader(&g_attr, 0, GPU_FLOAT, 3);           /* v0: position */
    AttrInfo_AddLoader(&g_attr, 1, GPU_FLOAT, 2);           /* v1: texcoord0 */
    AttrInfo_AddLoader(&g_attr, 2, GPU_UNSIGNED_BYTE, 4);   /* v2: color, raw 0..255, scaled in the shader */
    g_attr_ready = true;
}

/* Every mesh is converted to the canonical vertex (PlatCanonVertex) and a triangle
 * list, so one attribute setup and one shader draw everything. Lines and points are
 * not supported (returns PLAT_MESH_NONE), nor are out-of-range indices or more than
 * 65535 vertices. */
PlatMesh plat_gfx_mesh_create(const void* vertices, int vertex_count,
                              const PlatVertexLayout* layout,
                              const uint16_t* indices, int index_count,
                              PlatPrimitive prim)
{
    if (!vertices || !layout || vertex_count <= 0 || vertex_count > 65535) return PLAT_MESH_NONE;
    int n = indices ? index_count : vertex_count;
    int cap = plat_mesh_max_triangle_indices(prim, n);
    if (cap <= 0) return PLAT_MESH_NONE;

    int slot = -1;
    for (int i = 0; i < MAX_MESHES; i++) if (!g_mesh[i].used) { slot = i; break; }
    if (slot < 0) { g_failed_creates++; plat_log("gfx: mesh table full (%d slots)", MAX_MESHES); return PLAT_MESH_NONE; }
    if (!linear_room_for((size_t)vertex_count * PLAT_CANON_VERTEX_BYTES + (size_t)cap * sizeof(uint16_t))) {
        g_failed_creates++;
        plat_log("gfx: mesh (%d vertices) refused, linear heap low (free %u, reserve %u)",
                 vertex_count, (unsigned)linearSpaceFree(), (unsigned)LINEAR_RESERVE);
        return PLAT_MESH_NONE;
    }

    uint16_t* tris = (uint16_t*)malloc((size_t)cap * sizeof(uint16_t));
    if (!tris) return PLAT_MESH_NONE;
    int nout = plat_mesh_triangulate(prim, indices, n, tris, cap);
    bool ok = nout > 0;
    for (int i = 0; ok && i < nout; i++) ok = tris[i] < vertex_count;
    if (!ok) { free(tris); return PLAT_MESH_NONE; }

    size_t vbytes = (size_t)vertex_count * PLAT_CANON_VERTEX_BYTES;
    size_t ibytes = (size_t)nout * sizeof(uint16_t);
    void* vbo = linearAlloc(vbytes);
    uint16_t* ibo = (uint16_t*)linearAlloc(ibytes);
    if (!vbo || !ibo || !plat_mesh_repack(vertices, vertex_count, layout, (PlatCanonVertex*)vbo)) {
        if (vbo) linearFree(vbo);
        if (ibo) linearFree(ibo);
        free(tris);
        g_failed_creates++;
        plat_log("gfx: mesh allocation failed (%d vertices, linear free %u)", vertex_count, (unsigned)linearSpaceFree());
        return PLAT_MESH_NONE;
    }
    memcpy(ibo, tris, ibytes);
    free(tris);
    GSPGPU_FlushDataCache(vbo, (u32)vbytes);
    GSPGPU_FlushDataCache(ibo, (u32)ibytes);

    MeshSlot* m = &g_mesh[slot];
    m->used = true;
    m->vbo = vbo;
    m->ibo = ibo;
    m->index_count = nout;
    BufInfo_Init(&m->buf);
    BufInfo_Add(&m->buf, vbo, PLAT_CANON_VERTEX_BYTES, 3, 0x210);   /* attributes 0,1,2 in memory order */
    return (PlatMesh)(slot + 1);
}

void plat_gfx_mesh_destroy(PlatMesh h)
{
    if (h == PLAT_MESH_NONE || h > MAX_MESHES || !g_mesh[h - 1].used) return;
    MeshSlot* m = &g_mesh[h - 1];
    linearFree(m->vbo);
    linearFree(m->ibo);
    memset(m, 0, sizeof *m);
}

/* ---------------- render state (implemented) ---------------- */

void plat_gfx_default_render_state(PlatRenderState* o)
{
    memset(o, 0, sizeof *o);
    o->blend_src = PLAT_BF_ONE;  o->blend_dst = PLAT_BF_ZERO;  o->blend_op = PLAT_BLEND_ADD;
    o->depth_test = true; o->depth_write = true; o->depth_func = PLAT_CMP_LEQUAL;
    o->alpha_func = PLAT_CMP_ALWAYS;
    o->cull = PLAT_CULL_BACK;
    o->write_r = o->write_g = o->write_b = o->write_a = true;
}

void plat_gfx_set_render_state(const PlatRenderState* rs)
{
    u32 mask = 0;
    if (rs->write_r) mask |= GPU_WRITE_RED;
    if (rs->write_g) mask |= GPU_WRITE_GREEN;
    if (rs->write_b) mask |= GPU_WRITE_BLUE;
    if (rs->write_a) mask |= GPU_WRITE_ALPHA;
    if (rs->depth_write) mask |= GPU_WRITE_DEPTH;
    C3D_DepthTest(rs->depth_test, map_cmp(rs->depth_func), (GPU_WRITEMASK)mask);

    GPU_CULLMODE cull = GPU_CULL_NONE;
    if (rs->cull == PLAT_CULL_BACK)  cull = GPU_CULL_BACK_CCW;
    if (rs->cull == PLAT_CULL_FRONT) cull = GPU_CULL_FRONT_CCW;
    C3D_CullFace(cull);

    C3D_AlphaTest(rs->alpha_test, map_cmp(rs->alpha_func), rs->alpha_ref);

    if (rs->blend_enable) {
        GPU_BLENDEQUATION eq = map_blend_op(rs->blend_op);
        GPU_BLENDFACTOR s = map_bf(rs->blend_src), d = map_bf(rs->blend_dst);
        C3D_AlphaBlend(eq, eq, s, d, s, d);
    } else {
        C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
    }
}

void plat_gfx_set_fog(const PlatFog* fog)
{ (void)fog; /* TODO: build a fog lookup table (C3D_FogLut) from type/start/end/density */ }
void plat_gfx_set_lighting(const PlatLightState* ls)
{ (void)ls; /* TODO: C3D_LightEnv + C3D_Light per entry; PICA lighting is LUT-based */ }
void plat_gfx_set_modelview(const float m[16])
{ n3ds_shader_set_modelview(m); }
void plat_gfx_set_projection(const float m[16])
{ n3ds_shader_set_projection(m); }
void plat_gfx_set_texture_matrix(int unit, const float m[16])
{ (void)unit;(void)m; /* TODO: shader uniform per unit, or pre-bake into UVs offline */ }

/* ---------------- combiner (implemented, minus the TODO sources) ---------------- */

static bool map_src(PlatTevInput in, int tex_unit, GPU_TEVSRC* out)
{
    switch (in) {
        case PLAT_TEV_PREV:    *out = GPU_PREVIOUS; return true;
        case PLAT_TEV_KONST:   *out = GPU_CONSTANT; return true;
        case PLAT_TEV_RASTER:  *out = GPU_PRIMARY_COLOR; return true;
        case PLAT_TEV_TEXTURE:
            *out = (GPU_TEVSRC)(GPU_TEXTURE0 + (tex_unit > 2 ? 2 : tex_unit));
            return true;
        default:
            /* ZERO / ONE / HALF need the stage's single constant slot, and
             * REG0..2 have no direct PICA equivalent (only the previous
             * stage buffer). TODO: lower these during classification by
             * rewriting stages, then remove this fallback. */
            return false;
    }
}

static GPU_COMBINEFUNC map_func(PlatCombFunc f)
{
    switch (f) {
        case PLAT_COMB_REPLACE:      return GPU_REPLACE;
        case PLAT_COMB_MODULATE:     return GPU_MODULATE;
        case PLAT_COMB_ADD:          return GPU_ADD;
        case PLAT_COMB_ADD_SIGNED:   return GPU_ADD_SIGNED;
        case PLAT_COMB_SUBTRACT:     return GPU_SUBTRACT;
        case PLAT_COMB_INTERPOLATE:  return GPU_INTERPOLATE;
        default:                     return GPU_MULTIPLY_ADD;
    }
}

static GPU_TEVSCALE map_scale(int s)
{
    return s == 4 ? GPU_TEVSCALE_4 : (s == 2 ? GPU_TEVSCALE_2 : GPU_TEVSCALE_1);
}

PlatCombinerResult plat_gfx_set_combiner(const PlatCombinerStage* stages, int count, int* bad_stage)
{
    if (count > 6) {
        if (bad_stage) *bad_stage = 6;
        return PLAT_COMBINER_TOO_MANY_STAGES;
    }

    /* Validate everything first so a failure leaves hardware state untouched. */
    PlatCombMapping cm[6], am[6];
    GPU_TEVSRC csrc[6][3], asrc[6][3];
    for (int i = 0; i < count; i++) {
        cm[i] = plat_combiner_classify(&stages[i].color);
        am[i] = plat_combiner_classify(&stages[i].alpha);
        bool ok = cm[i].func != PLAT_COMB_UNSUPPORTED && am[i].func != PLAT_COMB_UNSUPPORTED;
        int cn = plat_combiner_operand_count(cm[i].func);
        int an = plat_combiner_operand_count(am[i].func);
        for (int k = 0; ok && k < 3; k++) {
            /* Unused operand slots are don't-care (classify leaves them ZERO, which
             * map_src rejects); give them a harmless source instead of failing. */
            if (k < cn) ok = map_src(cm[i].src[k], stages[i].tex_unit, &csrc[i][k]);
            else        csrc[i][k] = GPU_PREVIOUS;
            if (ok && k < an) ok = map_src(am[i].src[k], stages[i].tex_unit, &asrc[i][k]);
            else if (ok)      asrc[i][k] = GPU_PREVIOUS;
        }
        if (!ok) { if (bad_stage) *bad_stage = i; return PLAT_COMBINER_UNSUPPORTED_STAGE; }
    }

    for (int i = 0; i < count; i++) {
        C3D_TexEnv* env = C3D_GetTexEnv(i);
        C3D_TexEnvInit(env);
        C3D_TexEnvSrc(env, C3D_RGB,   csrc[i][0], csrc[i][1], csrc[i][2]);
        C3D_TexEnvSrc(env, C3D_Alpha, asrc[i][0], asrc[i][1], asrc[i][2]);
        C3D_TexEnvFunc(env, C3D_RGB,   map_func(cm[i].func));
        C3D_TexEnvFunc(env, C3D_Alpha, map_func(am[i].func));
        C3D_TexEnvScale(env, C3D_RGB,   map_scale(cm[i].scale));
        C3D_TexEnvScale(env, C3D_Alpha, map_scale(am[i].scale));
        /* TODO: C3D_TexEnvColor(env, packed konst_color) when KONST is used. */
    }
    /* Stages past `count` may hold an older combiner: reset them to the default
     * (previous-stage passthrough). */
    for (int i = count; i < 6; i++) C3D_TexEnvInit(C3D_GetTexEnv(i));
    return PLAT_COMBINER_OK;
}

void plat_gfx_bind_texture(int unit, PlatTexture t, const PlatSampler* sampler_override)
{
    if (unit < 0 || unit > 2) return;
    if (t == PLAT_TEXTURE_NONE || t > MAX_TEXTURES || !g_tex[t - 1].used) {
        C3D_TexBind(unit, NULL);
        return;
    }
    C3D_Tex* tex = &g_tex[t - 1].tex;
    if (sampler_override) {      /* note: changes the texture's own sampler state */
        C3D_TexSetFilter(tex, map_filter(sampler_override->mag_filter), map_filter(sampler_override->min_filter));
        C3D_TexSetWrap(tex, map_wrap(sampler_override->wrap_s), map_wrap(sampler_override->wrap_t));
    }
    C3D_TexBind(unit, tex);
}

void plat_gfx_draw(PlatMesh h)
{
    if (h == PLAT_MESH_NONE || h > MAX_MESHES || !g_mesh[h - 1].used) return;
    activate_target();
    attr_setup();
    MeshSlot* m = &g_mesh[h - 1];
    C3D_SetAttrInfo(&g_attr);
    C3D_SetBufInfo(&m->buf);
    C3D_DrawElements(GPU_TRIANGLES, m->index_count, C3D_UNSIGNED_SHORT, m->ibo);
}
