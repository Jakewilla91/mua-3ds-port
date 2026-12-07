/* 3DS graphics backend (citro3d / PICA200).
 *
 * STATUS: compiles and links in CI against real libctru/citro3d; never run.
 * Implemented: state/format mapping, combiner translation, textures (native-layout
 * data only, no mipmaps), meshes (repacked to one canonical vertex format and
 * triangle lists), drawing, lazy screen binding with clear, viewport, scissor.
 * Also: combiner programs lowered by platform/tevlower.c (registers via the PICA buffer,
 * KONST/ZERO/ONE/HALF via the stage constant), per-vertex lighting and texture matrices in
 * the vertex shader, fog through a depth-indexed lookup table (platform/gfxfx.c).
 * Multipass: combiner programs that do not fit one pass are split by platform/tevpass.c; this file runs the
 * passes (offscreen targets, per-pass state). Still TODO: stereo, copy-screen-to-texture. UNVERIFIED on a running system: viewport/scissor rotation,
 * the projection rotation in shader_n3ds.c, texture data size/layout. */

#include "platform/platform.h"
#include <3ds.h>
#include <citro3d.h>
#include <stdlib.h>
#include <string.h>
#include "platform/meshutil.h"
#include "platform/tevlower.h"
#include "platform/tevpass.h"
#include "platform/gfxfx.h"
#include "platform/screencopy.h"
#include "platform/membudget.h"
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
static C3D_RenderTarget* g_active;      /* the screen target bound by activate_target */
static int               g_vp[4];       /* the viewport as handed to C3D_SetViewport: x, y, w, h in framebuffer pixels */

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
    g_active = g_pending;
    g_vp[0] = 0; g_vp[1] = 0; g_vp[2] = 240; g_vp[3] = (g_pending == g_top) ? 400 : 320;   /* FrameDrawOn's default */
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
    g_vp[0] = y; g_vp[1] = x; g_vp[2] = h; g_vp[3] = w;
}

static struct { bool on; int x, y, w, h; } g_sc;     /* the scissor as the game set it (landscape), re-applied after a target switch */

static void scissor_apply(void)
{
    if (!g_sc.on) { C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0); return; }
    C3D_SetScissor(GPU_SCISSOR_NORMAL, (u32)g_sc.y, (u32)g_sc.x, (u32)(g_sc.y + g_sc.h), (u32)(g_sc.x + g_sc.w));
}

void plat_gfx_set_scissor(bool enable, int x, int y, int w, int h)
{
    activate_target();
    g_sc.on = enable; g_sc.x = x; g_sc.y = y; g_sc.w = w; g_sc.h = h;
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

typedef struct { bool used; C3D_Tex tex; size_t booked; } TexSlot;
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
    size_t tbytes = plat_tex_bytes(fmt, w, h);
    if (!plat_mem_acquire(PLAT_MEM_TEXTURE, tbytes)) { g_failed_creates++; plat_log("gfx: texture %dx%d over the memory budget", w, h); return PLAT_TEXTURE_NONE; }
    for (int i = 0; i < MAX_TEXTURES; i++) {
        if (g_tex[i].used) continue;
        C3D_Tex* t = &g_tex[i].tex;
        if (!C3D_TexInit(t, (u16)w, (u16)h, map_tex_format(fmt))) {
            plat_mem_release(PLAT_MEM_TEXTURE, tbytes);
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
        g_tex[i].booked = tbytes;
        return (PlatTexture)(i + 1);
    }
    plat_mem_release(PLAT_MEM_TEXTURE, tbytes);
    g_failed_creates++;
    plat_log("gfx: texture table full (%d slots)", MAX_TEXTURES);
    return PLAT_TEXTURE_NONE;
}

void plat_gfx_texture_destroy(PlatTexture t)
{
    if (t == PLAT_TEXTURE_NONE || t > MAX_TEXTURES || !g_tex[t - 1].used) return;
    C3D_TexDelete(&g_tex[t - 1].tex);
    plat_mem_release(PLAT_MEM_TEXTURE, g_tex[t - 1].booked);
    g_tex[t - 1].used = false;
}

typedef struct {
    bool        used;
    size_t      booked;   /* bytes booked in platform/membudget.h */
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
    AttrInfo_AddLoader(&g_attr, 1, GPU_FLOAT, 2);           /* v1: texcoord set 0 */
    AttrInfo_AddLoader(&g_attr, 2, GPU_FLOAT, 2);           /* v2: texcoord set 1 */
    AttrInfo_AddLoader(&g_attr, 3, GPU_UNSIGNED_BYTE, 4);   /* v3: color, raw 0..255, scaled in the shader */
    AttrInfo_AddLoader(&g_attr, 4, GPU_BYTE, 4);            /* v4: normal, raw -127..127, w unused */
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
    if (!plat_mem_acquire(PLAT_MEM_MESH, vbytes + ibytes)) {
        free(tris);
        g_failed_creates++;
        plat_log("gfx: mesh (%d vertices) over the memory budget", vertex_count);
        return PLAT_MESH_NONE;
    }
    void* vbo = linearAlloc(vbytes);
    uint16_t* ibo = (uint16_t*)linearAlloc(ibytes);
    if (!vbo || !ibo || !plat_mesh_repack(vertices, vertex_count, layout, (PlatCanonVertex*)vbo)) {
        plat_mem_release(PLAT_MEM_MESH, vbytes + ibytes);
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
    m->booked = vbytes + ibytes;
    m->vbo = vbo;
    m->ibo = ibo;
    m->index_count = nout;
    BufInfo_Init(&m->buf);
    BufInfo_Add(&m->buf, vbo, PLAT_CANON_VERTEX_BYTES, 5, 0x43210);   /* attributes 0..4 in memory order */
    return (PlatMesh)(slot + 1);
}

void plat_gfx_mesh_destroy(PlatMesh h)
{
    if (h == PLAT_MESH_NONE || h > MAX_MESHES || !g_mesh[h - 1].used) return;
    MeshSlot* m = &g_mesh[h - 1];
    linearFree(m->vbo);
    linearFree(m->ibo);
    plat_mem_release(PLAT_MEM_MESH, m->booked);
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

static PlatRenderState g_rs;            /* what the game last asked for (multipass re-applies it) */
static bool            g_rs_set;

static void apply_render_state(const PlatRenderState* rs)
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

void plat_gfx_set_render_state(const PlatRenderState* rs)
{
    g_rs = *rs;
    g_rs_set = true;
    apply_render_state(rs);
}

/* ---------------- fog, lighting, texture matrices ---------------- */

/* Fog is a 128-entry table indexed by window depth. Its contents depend on both the fog
 * parameters and the projection (distance <-> depth), so it is rebuilt lazily before a draw
 * after either changes. The depth convention (depth 0 = near, from C3D_DepthMap) and the
 * C3D_FogLut / FogLut_FromArray layout (128 values then 128 differences) are
 * UNVERIFIED on a running system. */
static C3D_FogLut g_fog_lut;
static PlatFog    g_fog = { PLAT_FOG_NONE, 0.0f, 0.0f, 0.0f, 0 };
static float      g_proj[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 0, 0, 1 };
static bool       g_fog_dirty = true;

static void fog_apply(void)
{
    if (!g_fog_dirty) return;
    g_fog_dirty = false;
    if (g_fog.type == PLAT_FOG_NONE) {
        C3D_FogGasMode(GPU_NO_FOG, GPU_PLAIN_DENSITY, false);
        return;
    }
    float v[PLAT_FOG_LUT_SIZE], d[PLAT_FOG_LUT_SIZE], data[2 * PLAT_FOG_LUT_SIZE];
    plat_fog_build_lut(&g_fog, g_proj, v, d);
    memcpy(data, v, sizeof v);
    memcpy(data + PLAT_FOG_LUT_SIZE, d, sizeof d);
    FogLut_FromArray(&g_fog_lut, data);
    C3D_FogLutBind(&g_fog_lut);
    /* rgba is 0xRRGGBBAA; the fog color register wants R in the low byte */
    u32 r = (g_fog.rgba >> 24) & 0xFF, g = (g_fog.rgba >> 16) & 0xFF, b = (g_fog.rgba >> 8) & 0xFF;
    C3D_FogColor(r | (g << 8) | (b << 16));
    C3D_FogGasMode(GPU_FOG, GPU_PLAIN_DENSITY, false);
}

void plat_gfx_set_fog(const PlatFog* fog)
{
    PlatFog f = fog ? *fog : (PlatFog){ PLAT_FOG_NONE, 0.0f, 0.0f, 0.0f, 0 };
    if (memcmp(&f, &g_fog, sizeof f) == 0) return;
    g_fog = f;
    g_fog_dirty = true;
}

/* Kept so a screen copy (which draws with its own matrices and no lighting) can put them back. */
static PlatLightUniforms g_lightu;
static bool              g_lightu_set;
static float             g_mv[16];
static bool              g_mv_set;

void plat_gfx_set_lighting(const PlatLightState* ls)
{
    PlatLightState none;
    if (!ls) { memset(&none, 0, sizeof none); ls = &none; }
    PlatLightUniforms u;
    plat_light_pack(ls, &u);
    g_lightu = u; g_lightu_set = true;
    n3ds_shader_set_lighting(&u);
}

void plat_gfx_set_modelview(const float m[16])
{
    memcpy(g_mv, m, sizeof g_mv); g_mv_set = true;
    n3ds_shader_set_modelview(m);
}

void plat_gfx_set_projection(const float m[16])
{
    n3ds_shader_set_projection(m);
    if (g_fog.type != PLAT_FOG_NONE && memcmp(g_proj, m, sizeof g_proj) != 0) g_fog_dirty = true;
    memcpy(g_proj, m, sizeof g_proj);
}

/* Texture matrices and the UV set each unit samples go to the shader together. */
static PlatTexUniforms g_texu;
static bool            g_texu_init;

static void texu_init(void)
{
    if (g_texu_init) return;
    memset(&g_texu, 0, sizeof g_texu);
    for (int u = 0; u < PICA_TEXMTX_UNITS; u++) {
        plat_texmtx_row(NULL, 0, g_texu.row[2 * u]);
        plat_texmtx_row(NULL, 1, g_texu.row[2 * u + 1]);
    }
    g_texu_init = true;
}

void plat_gfx_set_texture_matrix(int unit, const float m[16])
{
    if (unit < 0 || unit >= PICA_TEXMTX_UNITS) return;
    texu_init();
    plat_texmtx_row(m, 0, g_texu.row[2 * unit]);
    plat_texmtx_row(m, 1, g_texu.row[2 * unit + 1]);
    n3ds_shader_set_texture(&g_texu);
}

/* ---------------- combiner ---------------- */

static GPU_TEVSRC map_src(uint8_t src)
{
    switch (src) {
        case PICA_SRC_PRIMARY: return GPU_PRIMARY_COLOR;
        case PICA_SRC_TEX0:    return GPU_TEXTURE0;
        case PICA_SRC_TEX1:    return GPU_TEXTURE1;
        case PICA_SRC_TEX2:    return GPU_TEXTURE2;
        case PICA_SRC_PREV:    return GPU_PREVIOUS;
        case PICA_SRC_BUFFER:  return GPU_PREVIOUS_BUFFER;
        default:               return GPU_CONSTANT;
    }
}

static GPU_TEVOP_RGB map_op_rgb(const PicaOperand* o)
{
    switch (o->comp) {
        case PICA_COMP_ALPHA: return o->inv ? GPU_TEVOP_RGB_ONE_MINUS_SRC_ALPHA : GPU_TEVOP_RGB_SRC_ALPHA;
        case PICA_COMP_R:     return o->inv ? GPU_TEVOP_RGB_ONE_MINUS_SRC_R : GPU_TEVOP_RGB_SRC_R;
        case PICA_COMP_G:     return o->inv ? GPU_TEVOP_RGB_ONE_MINUS_SRC_G : GPU_TEVOP_RGB_SRC_G;
        case PICA_COMP_B:     return o->inv ? GPU_TEVOP_RGB_ONE_MINUS_SRC_B : GPU_TEVOP_RGB_SRC_B;
        default:              return o->inv ? GPU_TEVOP_RGB_ONE_MINUS_SRC_COLOR : GPU_TEVOP_RGB_SRC_COLOR;
    }
}

static GPU_TEVOP_A map_op_alpha(const PicaOperand* o)
{
    switch (o->comp) {
        case PICA_COMP_R: return o->inv ? GPU_TEVOP_A_ONE_MINUS_SRC_R : GPU_TEVOP_A_SRC_R;
        case PICA_COMP_G: return o->inv ? GPU_TEVOP_A_ONE_MINUS_SRC_G : GPU_TEVOP_A_SRC_G;
        case PICA_COMP_B: return o->inv ? GPU_TEVOP_A_ONE_MINUS_SRC_B : GPU_TEVOP_A_SRC_B;
        default:          return o->inv ? GPU_TEVOP_A_ONE_MINUS_SRC_ALPHA : GPU_TEVOP_A_SRC_ALPHA;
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

/* Program the combiner stages, the buffer and the UV set selection for one lowered pass. */
static void program_pica(const PicaProgram* prog_in)
{
    const PicaProgram* prog = prog_in;
    u32 buf_rgb = 0, buf_a = 0;
    for (int i = 0; i < prog->count; i++) {
        const PicaStage* ps = &prog->st[i];
        C3D_TexEnv* env = C3D_GetTexEnv(i);
        C3D_TexEnvInit(env);
        C3D_TexEnvSrc(env, C3D_RGB,   map_src(ps->rgb.op[0].src), map_src(ps->rgb.op[1].src), map_src(ps->rgb.op[2].src));
        C3D_TexEnvSrc(env, C3D_Alpha, map_src(ps->a.op[0].src),   map_src(ps->a.op[1].src),   map_src(ps->a.op[2].src));
        C3D_TexEnvOpRgb(env, map_op_rgb(&ps->rgb.op[0]), map_op_rgb(&ps->rgb.op[1]), map_op_rgb(&ps->rgb.op[2]));
        C3D_TexEnvOpAlpha(env, map_op_alpha(&ps->a.op[0]), map_op_alpha(&ps->a.op[1]), map_op_alpha(&ps->a.op[2]));
        C3D_TexEnvFunc(env, C3D_RGB,   map_func(ps->rgb.func));
        C3D_TexEnvFunc(env, C3D_Alpha, map_func(ps->a.func));
        C3D_TexEnvScale(env, C3D_RGB,   map_scale(ps->rgb.scale));
        C3D_TexEnvScale(env, C3D_Alpha, map_scale(ps->a.scale));
        /* the stage constant, R in the low byte */
        C3D_TexEnvColor(env, (u32)ps->konst[0] | ((u32)ps->konst[1] << 8) | ((u32)ps->konst[2] << 16) | ((u32)ps->konst[3] << 24));
        if (i < 4) {
            if (ps->buf_rgb) buf_rgb |= 1u << i;
            if (ps->buf_a)   buf_a   |= 1u << i;
        }
    }
    /* Stages past the program may hold an older combiner: reset to previous-stage passthrough. */
    for (int i = prog->count; i < 6; i++) C3D_TexEnvInit(C3D_GetTexEnv(i));

    /* The buffer: which of stages 0..3 copy their output into it (rgb and alpha separately).
     * It starts at zero, like an unwritten GX register. */
    C3D_TexEnvBufColor(0x00000000);
    C3D_TexEnvBufUpdate(C3D_RGB,   GPU_TEV_BUFFER_WRITE_CONFIG(buf_rgb & 1, (buf_rgb >> 1) & 1, (buf_rgb >> 2) & 1, (buf_rgb >> 3) & 1));
    C3D_TexEnvBufUpdate(C3D_Alpha, GPU_TEV_BUFFER_WRITE_CONFIG(buf_a & 1,   (buf_a >> 1) & 1,   (buf_a >> 2) & 1,   (buf_a >> 3) & 1));

    /* which UV set each texture unit samples (the previous-pass unit ignores it: the shader's screen mode takes over) */
    texu_init();
    for (int u = 0; u < PICA_MAX_UNITS; u++) g_texu.uvsel[u] = prog->uv_set[u] == 1 ? 1.0f : 0.0f;
    n3ds_shader_set_texture(&g_texu);
}

/* ---------------- multipass ---------------- */

/* The installed program. One pass with the identity unit mapping (what every program was before multipass
 * existed) is programmed once and drawn directly; anything else goes through plat_pass_run at draw time. */
static PassPlan g_plan;
static bool     g_plan_set;
static bool     g_plan_direct = true;

/* Offscreen targets. A texture that is sampled needs power-of-two sides, so they are 256x512, enough for
 * both screens' framebuffers (240x400 and 240x320, which are rotated); the viewport selects the part used.
 * Two are enough: pass k writes k & 1 and reads (k - 1) & 1. Created on first use; they live until
 * n3ds_gfx_exit (C3D_RenderTargetDelete must not run inside a frame). */
#define PASS_TEX_W 256
#define PASS_TEX_H 512
/* UNVERIFIED: texture row = framebuffer row (v grows with window y). Set to 1 if the previous pass shows up
 * upside down. */
#define N3DS_PASS_FLIP_V 0

/* VRAM booked per target: the RGBA8 texture plus its 24-bit-depth + stencil buffer (4 bytes a pixel; a 16-bit fallback uses less) */
#define PASS_TARGET_BYTES ((size_t)PASS_TEX_W * PASS_TEX_H * 8)
typedef struct { C3D_Tex tex; C3D_RenderTarget* rt; bool tex_ok; bool booked; } PassTarget;
static PassTarget g_pt[2];
static bool g_pt_ready, g_pt_failed;
static bool g_pass_warned;

static void pass_target_free(PassTarget* t)
{
    if (t->rt) { C3D_RenderTargetDelete(t->rt); t->rt = NULL; }
    if (t->tex_ok) { C3D_TexDelete(&t->tex); t->tex_ok = false; }
    if (t->booked) { plat_mem_release(PLAT_MEM_TARGET, PASS_TARGET_BYTES); t->booked = false; }
}

static bool pass_targets_ensure(void)
{
    if (g_pt_ready) return true;
    if (g_pt_failed) return false;
    for (int i = 0; i < 2; i++) {
        PassTarget* t = &g_pt[i];
        if (!plat_mem_acquire(PLAT_MEM_TARGET, PASS_TARGET_BYTES)) {
            plat_log("gfx: multipass target %d over the VRAM budget", i);
            g_pt_failed = true; g_failed_creates++;
            return false;
        }
        t->booked = true;
        if (!C3D_TexInitVRAM(&t->tex, PASS_TEX_W, PASS_TEX_H, GPU_RGBA8)) {
            plat_log("gfx: multipass target %d: C3D_TexInitVRAM failed (vram free %u)", i, (unsigned)vramSpaceFree());
            g_pt_failed = true; g_failed_creates++;
            return false;
        }
        t->tex_ok = true;
        /* the previous pass is read per pixel, projectively (texture unit 0 only), nearest, no wrap */
        C3D_TexSetFilter(&t->tex, GPU_NEAREST, GPU_NEAREST);
        C3D_TexSetWrap(&t->tex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
        t->tex.param = (t->tex.param & ~GPU_TEXTURE_MODE(7)) | GPU_TEXTURE_MODE(GPU_TEX_PROJECTION);
        t->rt = C3D_RenderTargetCreateFromTex(&t->tex, GPU_TEXFACE_2D, 0, GPU_RB_DEPTH24_STENCIL8);
        if (!t->rt) t->rt = C3D_RenderTargetCreateFromTex(&t->tex, GPU_TEXFACE_2D, 0, GPU_RB_DEPTH16);
        if (!t->rt) {
            plat_log("gfx: multipass target %d: render target creation failed (vram free %u)", i, (unsigned)vramSpaceFree());
            g_pt_failed = true; g_failed_creates++;
            return false;       /* what was created stays until n3ds_gfx_exit: deleting a target here could be mid-frame */
        }
    }
    g_pt_ready = true;
    plat_log("gfx: multipass targets ready (2 x %dx%d, vram free %u)", PASS_TEX_W, PASS_TEX_H, (unsigned)vramSpaceFree());
    return true;
}

static void copy_quad_free(void);

void n3ds_gfx_exit(void)
{
    copy_quad_free();
    for (int i = 0; i < 2; i++) pass_target_free(&g_pt[i]);
    g_pt_ready = false;
}

/* What an intermediate pass uses of the game's render state: its own depth test inside the draw (so the
 * target keeps the nearest fragment like the screen will), no blending, no alpha test, every channel written. */
static PlatRenderState pass_state(const PlatRenderState* rs)
{
    PlatRenderState o = *rs;
    o.blend_enable = false;
    o.alpha_test = false;
    o.write_r = o.write_g = o.write_b = o.write_a = true;
    if (rs->depth_test && (rs->depth_func == PLAT_CMP_LESS || rs->depth_func == PLAT_CMP_LEQUAL)) {
        o.depth_func = PLAT_CMP_LEQUAL; o.depth_write = true;
    } else {
        o.depth_test = false; o.depth_write = false;      /* painter's order, like the screen pass */
    }
    return o;
}

static PlatTexture g_bound[TEV_GAME_UNITS];         /* what the game bound to each GAME unit */

static void bind_hw_unit(int hw, int game)
{
    PlatTexture t = (game >= 0 && game < TEV_GAME_UNITS) ? g_bound[game] : PLAT_TEXTURE_NONE;
    if (t == PLAT_TEXTURE_NONE || t > MAX_TEXTURES || !g_tex[t - 1].used) C3D_TexBind(hw, NULL);
    else C3D_TexBind(hw, &g_tex[t - 1].tex);
}

static MeshSlot* g_run_mesh;
static bool      g_run_dirty;       /* an intermediate pass switched the framebuffer */

static bool op_begin(void* ctx, int pass, int target, int read_target, const PassProgram* p)
{
    (void)ctx; (void)pass;
    if ((target >= 0 || read_target >= 0) && !pass_targets_ensure()) return false;
    if (!g_rs_set) { plat_gfx_default_render_state(&g_rs); g_rs_set = true; }

    program_pica(&p->prog);
    for (int h = 0; h < PICA_MAX_UNITS; h++) {
        int g = p->unit_game[h];
        if (g == PASS_UNIT_SCREEN && read_target >= 0) C3D_TexBind(h, &g_pt[read_target].tex);
        else bind_hw_unit(h, g >= 0 ? g : -1);
    }
    if (read_target >= 0) {
        float sx = 0.5f * (float)g_vp[2] / PASS_TEX_W, ox = ((float)g_vp[0] + 0.5f * (float)g_vp[2]) / PASS_TEX_W;
        float sy = 0.5f * (float)g_vp[3] / PASS_TEX_H, oy = ((float)g_vp[1] + 0.5f * (float)g_vp[3]) / PASS_TEX_H;
#if N3DS_PASS_FLIP_V
        sy = -sy; oy = 1.0f - oy;
#endif
        float par[4] = { sx, sy, ox, oy };
        n3ds_shader_set_screen(par);
    } else {
        n3ds_shader_set_screen(NULL);
    }

    if (target >= 0) {
        C3D_RenderTargetClear(g_pt[target].rt, C3D_CLEAR_ALL, 0x00000000, N3DS_DEPTH_FAR_CLEAR);
        C3D_FrameDrawOn(g_pt[target].rt);
        C3D_SetViewport((u32)g_vp[0], (u32)g_vp[1], (u32)g_vp[2], (u32)g_vp[3]);
        PlatRenderState ps = pass_state(&g_rs);
        apply_render_state(&ps);
        C3D_FogGasMode(GPU_NO_FOG, GPU_PLAIN_DENSITY, false);     /* fog belongs to the last pass only */
        g_fog_dirty = true;
        g_run_dirty = true;
    } else {
        if (g_run_dirty) {
            C3D_FrameDrawOn(g_active);
            C3D_SetViewport((u32)g_vp[0], (u32)g_vp[1], (u32)g_vp[2], (u32)g_vp[3]);
            scissor_apply();
            g_run_dirty = false;
        }
        apply_render_state(&g_rs);
        fog_apply();
    }
    return true;
}

static void op_draw(void* ctx, int pass)
{
    (void)ctx; (void)pass;
    C3D_SetAttrInfo(&g_attr);
    C3D_SetBufInfo(&g_run_mesh->buf);
    C3D_DrawElements(GPU_TRIANGLES, g_run_mesh->index_count, C3D_UNSIGNED_SHORT, g_run_mesh->ibo);
}

static void op_end(void* ctx, int pass) { (void)ctx; (void)pass; }

/* Put back what the next ordinary draw expects: the screen target, the game's bindings and state. */
static void multipass_restore(void)
{
    if (g_run_dirty) {
        C3D_FrameDrawOn(g_active);
        C3D_SetViewport((u32)g_vp[0], (u32)g_vp[1], (u32)g_vp[2], (u32)g_vp[3]);
        scissor_apply();
        g_run_dirty = false;
        apply_render_state(&g_rs);
        g_fog_dirty = true;
    }
    for (int u = 0; u < PICA_MAX_UNITS; u++) bind_hw_unit(u, u);
    n3ds_shader_set_screen(NULL);
}

PlatCombinerResult plat_gfx_set_combiner(const PlatCombinerStage* stages, int count, int* bad_stage)
{
    /* Plan (and lower) first: a failure leaves hardware state untouched. */
    PassPlan plan;
    PlatCombinerResult r = plat_tev_plan(stages, count, &plan, bad_stage);
    if (r != PLAT_COMBINER_OK) return r;
    if (plan.count > 1 && !pass_targets_ensure()) {      /* no offscreen targets: let the caller pick a simpler combiner */
        if (bad_stage) *bad_stage = 0;
        return PLAT_COMBINER_UNSUPPORTED_STAGE;
    }
    bool identity = plan.count == 1;
    for (int u = 0; identity && u < PICA_MAX_UNITS; u++)
        identity = plan.pass[0].unit_game[u] == (plan.pass[0].prog.uv_set[u] >= 0 ? u : PASS_UNIT_NONE);
    g_plan = plan;
    g_plan_set = true;
    g_plan_direct = identity;
    g_pass_warned = false;
    if (identity) program_pica(&plan.pass[0].prog);
    return PLAT_COMBINER_OK;
}

int plat_gfx_combiner_passes(void) { return g_plan_set ? g_plan.count : 0; }

void plat_gfx_bind_texture(int unit, PlatTexture t, const PlatSampler* sampler_override)
{
    if (unit < 0 || unit >= TEV_GAME_UNITS) return;
    bool valid = !(t == PLAT_TEXTURE_NONE || t > MAX_TEXTURES || !g_tex[t - 1].used);
    g_bound[unit] = valid ? t : PLAT_TEXTURE_NONE;
    if (valid && sampler_override) {      /* note: changes the texture's own sampler state */
        C3D_Tex* tex = &g_tex[t - 1].tex;
        C3D_TexSetFilter(tex, map_filter(sampler_override->mag_filter), map_filter(sampler_override->min_filter));
        C3D_TexSetWrap(tex, map_wrap(sampler_override->wrap_s), map_wrap(sampler_override->wrap_t));
    }
    /* Units 0..2 are bound right away; a program with a non-identity or multipass mapping rebinds per pass. */
    if (unit < PICA_MAX_UNITS) {
        if (valid) C3D_TexBind(unit, &g_tex[t - 1].tex);
        else C3D_TexBind(unit, NULL);
    }
}

void plat_gfx_draw(PlatMesh h)
{
    if (h == PLAT_MESH_NONE || h > MAX_MESHES || !g_mesh[h - 1].used) return;
    activate_target();
    attr_setup();
    MeshSlot* m = &g_mesh[h - 1];
    if (g_plan_set && !g_plan_direct) {
        static const PassOps ops = { op_begin, op_draw, op_end };
        g_run_mesh = m;
        g_run_dirty = false;
        if (!plat_pass_run(&g_plan, &ops, NULL) && !g_pass_warned) {
            g_pass_warned = true;
            plat_log("gfx: multipass draw skipped, no offscreen target");
        }
        multipass_restore();
        return;
    }
    fog_apply();
    C3D_SetAttrInfo(&g_attr);
    C3D_SetBufInfo(&m->buf);
    C3D_DrawElements(GPU_TRIANGLES, m->index_count, C3D_UNSIGNED_SHORT, m->ibo);
}

/* ---------------- screen copy (GX_CopyTex) ---------------- */

/* The screen's color buffer is a rotated, 8x8-tiled RGBA8 image, 240 pixels wide, that is not a texture (not a power
 * of two wide). Three queued steps turn a landscape rectangle of it into an upright texture:
 *   1. raw-copy the whole buffer into pass target 0's texture (256 wide: a pitch conversion, 30 tiles -> 32 per row);
 *   2. draw one quad into pass target 1 that samples it with the 90 degree rotation undone and the rectangle
 *      selected by the texture coordinates (nearest, 1:1, so the pixels are exact);
 *   3. raw-copy the rows of target 1 that hold the result (a tile-aligned block) into the destination texture.
 * Every draw state the game may have set is replaced for step 2 and put back afterwards.
 * UNVERIFIED on a running system: the TextureCopy flag value and its width/gap encoding, that a texture sees the
 * copied data without an explicit cache flush, and the row order assumed below (the same one multipass relies on:
 * window y = 0 is the LAST row of a render target's memory). */
#define N3DS_COPY_FLAGS 8u            /* raw copy (GX_TRANSFER_RAW_COPY(1)): UNVERIFIED */

/* One vertex buffer per call, rotating. A draw is only recorded here; the GPU reads the vertices later, when the frame is
 * submitted. A single shared buffer would be rewritten by the next call before the first draw ran, so two copies in one frame
 * would both sample the second rectangle (seen in the first Azahar run of probe page 5). */
#define COPY_QUADS 8
static void*       g_cq_vbo[COPY_QUADS];
static uint16_t*   g_cq_ibo;
static C3D_BufInfo g_cq_buf[COPY_QUADS];
static int         g_cq_next;
static bool        g_cq_ready;

#define COPY_QUAD_BYTES (COPY_QUADS * 4 * PLAT_CANON_VERTEX_BYTES + 6 * sizeof(uint16_t))
static void copy_quad_free(void)
{
    if (!g_cq_ready) return;
    for (int i = 0; i < COPY_QUADS; i++) { if (g_cq_vbo[i]) linearFree(g_cq_vbo[i]); g_cq_vbo[i] = NULL; }
    if (g_cq_ibo) linearFree(g_cq_ibo);
    g_cq_ibo = NULL;
    plat_mem_release(PLAT_MEM_MESH, COPY_QUAD_BYTES);
    g_cq_ready = false; g_cq_next = 0;
}

static bool copy_quad_ensure(void)
{
    if (g_cq_ready) return true;
    if (!linear_room_for(COPY_QUAD_BYTES) || !plat_mem_acquire(PLAT_MEM_MESH, COPY_QUAD_BYTES)) return false;
    g_cq_ready = true;                                   /* so copy_quad_free releases what was booked, even on a partial failure */
    g_cq_ibo = (uint16_t*)linearAlloc(6 * sizeof(uint16_t));
    bool ok = g_cq_ibo != NULL;
    for (int i = 0; i < COPY_QUADS && ok; i++) { g_cq_vbo[i] = linearAlloc(4 * PLAT_CANON_VERTEX_BYTES); ok = g_cq_vbo[i] != NULL; }
    if (!ok) { copy_quad_free(); return false; }
    static const uint16_t idx[6] = { 0, 1, 2, 0, 2, 3 };
    memcpy(g_cq_ibo, idx, sizeof idx);
    GSPGPU_FlushDataCache(g_cq_ibo, sizeof idx);
    for (int i = 0; i < COPY_QUADS; i++) {
        BufInfo_Init(&g_cq_buf[i]);
        BufInfo_Add(&g_cq_buf[i], g_cq_vbo[i], PLAT_CANON_VERTEX_BYTES, 5, 0x43210);
    }
    return true;
}

static void pt_set_mode(PassTarget* t, int mode)
{
    t->tex.param = (t->tex.param & ~GPU_TEXTURE_MODE(7)) | GPU_TEXTURE_MODE(mode);
}

bool plat_gfx_copy_screen_to_texture(PlatTexture dst, int x, int y, int w, int h)
{
    if (dst == PLAT_TEXTURE_NONE || dst > MAX_TEXTURES || !g_tex[dst - 1].used) return false;
    C3D_Tex* dt = &g_tex[dst - 1].tex;
    if (dt->fmt != GPU_RGBA8 || dt->width != w || dt->height != h) return false;
    activate_target();
    if (!g_active) return false;
    const int lw = (g_active == g_top) ? 400 : 320;          /* landscape width = framebuffer height */
    if (!plat_screencopy_valid(lw, x, y, w, h)) return false;
    if (!pass_targets_ensure() || !copy_quad_ensure()) return false;

    /* texture-space rows: see the UNVERIFIED note above; N3DS_PASS_FLIP_V=1 mirrors it */
    const bool flip = N3DS_PASS_FLIP_V != 0;
    const u32 row_bytes = PASS_TEX_W / 8 * 256;               /* one tile row of a pass target */
    const u32 fb_tile_rows = (u32)lw / 8, fb_row_bytes = 240 / 8 * 256;

    /* 1. the whole screen buffer -> target 0 (the last rows of it, so that window y matches the texture's) */
    u8* t0 = (u8*)g_pt[0].tex.data + (flip ? 0 : (u32)(PASS_TEX_H - lw) / 8 * row_bytes);
    C3D_SyncTextureCopy((u32*)g_active->frameBuf.colorBuf, GX_BUFFER_DIM(fb_row_bytes / 16, 0),
                        (u32*)t0, GX_BUFFER_DIM(fb_row_bytes / 16, (row_bytes - fb_row_bytes) / 16),
                        fb_tile_rows * fb_row_bytes, N3DS_COPY_FLAGS);

    /* 2. the quad. Corner (tx, ty) in 0..1 is the fraction across and UP the rectangle. Landscape point (lx, ly_down)
     *    is at framebuffer window (240 - ly_down, lw - lx). */
    const int cq = g_cq_next;
    g_cq_next = (g_cq_next + 1) % COPY_QUADS;
    PlatCanonVertex* v = (PlatCanonVertex*)g_cq_vbo[cq];
    for (int k = 0; k < 4; k++) {
        float tx = (k == 1 || k == 2) ? 1.0f : 0.0f, ty = (k >= 2) ? 1.0f : 0.0f;
        /* with the last-rows layout window y = 0 is the bottom of the rectangle; if N3DS_PASS_FLIP_V is set it is the top */
        float nx = tx * 2.0f - 1.0f, ny = (flip ? 1.0f - ty : ty) * 2.0f - 1.0f;
        float u, vv;
        plat_screencopy_uv(lw, x, y, w, h, tx, ty, &u, &vv);
        if (flip) vv = 1.0f - vv;
        memset(&v[k], 0, sizeof v[k]);
        v[k].pos[0] = -ny; v[k].pos[1] = nx; v[k].pos[2] = -0.5f;      /* the shader rotates (x, y) -> (y, -x) */
        v[k].uv[0] = u; v[k].uv[1] = 1.0f - vv;                        /* canonical v is flipped in the shader */
        memset(v[k].color, 255, 4);
        v[k].normal[2] = 127;
    }
    GSPGPU_FlushDataCache(g_cq_vbo[cq], 4 * PLAT_CANON_VERTEX_BYTES);

    PlatCombinerStage st;
    memset(&st, 0, sizeof st);
    st.color.a = st.alpha.a = PLAT_TEV_TEXTURE;
    st.color.b = st.alpha.b = PLAT_TEV_ZERO;
    st.color.c = st.alpha.c = PLAT_TEV_ZERO;
    st.color.d = st.alpha.d = PLAT_TEV_ZERO;
    st.color.scale = st.alpha.scale = PLAT_TEV_SCALE_1;
    st.color.clamp = st.alpha.clamp = true;
    PassPlan plan;
    if (plat_tev_plan(&st, 1, &plan, NULL) != PLAT_COMBINER_OK || plan.count != 1) return false;

    static const float ident[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 0, 0, 1 };
    PlatLightUniforms nolight;
    plat_light_pack(&(PlatLightState){0}, &nolight);
    PlatTexUniforms ntex;
    memset(&ntex, 0, sizeof ntex);
    for (int u = 0; u < PICA_TEXMTX_UNITS; u++) {
        plat_texmtx_row(NULL, 0, ntex.row[2 * u]);
        plat_texmtx_row(NULL, 1, ntex.row[2 * u + 1]);
    }
    n3ds_shader_set_projection(ident);
    n3ds_shader_set_modelview(ident);
    n3ds_shader_set_lighting(&nolight);
    n3ds_shader_set_texture(&ntex);
    n3ds_shader_set_screen(NULL);
    program_pica(&plan.pass[0].prog);
    pt_set_mode(&g_pt[0], GPU_TEX_2D);
    C3D_TexBind(0, &g_pt[0].tex);
    for (int u = 1; u < PICA_MAX_UNITS; u++) C3D_TexBind(u, NULL);

    PlatRenderState rs;
    plat_gfx_default_render_state(&rs);
    rs.depth_test = false; rs.depth_write = false; rs.cull = PLAT_CULL_NONE;
    apply_render_state(&rs);
    C3D_FogGasMode(GPU_NO_FOG, GPU_PLAIN_DENSITY, false);
    g_fog_dirty = true;

    C3D_FrameDrawOn(g_pt[1].rt);
    C3D_SetViewport(0, 0, (u32)w, (u32)h);
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    C3D_SetAttrInfo(&g_attr);
    C3D_SetBufInfo(&g_cq_buf[cq]);
    C3D_DrawElements(GPU_TRIANGLES, 6, C3D_UNSIGNED_SHORT, g_cq_ibo);
    pt_set_mode(&g_pt[0], GPU_TEX_PROJECTION);   /* the draw above has been recorded; multipass reads it that way */

    /* 3. the rows of target 1 that hold the rectangle -> the texture (C3D_SyncTextureCopy splits the frame first,
     *    so the draw is complete before the copy runs) */
    const u32 line = (u32)w / 8 * 256;                        /* bytes of one tile row of the rectangle */
    u8* src = (u8*)g_pt[1].tex.data + (flip ? 0 : (u32)(PASS_TEX_H - h) / 8 * row_bytes);
    C3D_SyncTextureCopy((u32*)src, GX_BUFFER_DIM(line / 16, (row_bytes - line) / 16),
                        (u32*)dt->data, GX_BUFFER_DIM(line / 16, 0),
                        (u32)h / 8 * line, N3DS_COPY_FLAGS);

    /* put everything back: target, viewport, scissor, render state, fog, bindings, program, matrices, lighting */
    g_run_dirty = true;
    multipass_restore();
    if (g_plan_set && g_plan_direct) program_pica(&g_plan.pass[0].prog);
    n3ds_shader_set_projection(g_proj);
    if (g_mv_set) n3ds_shader_set_modelview(g_mv);
    if (g_lightu_set) n3ds_shader_set_lighting(&g_lightu);
    else n3ds_shader_set_lighting(&nolight);
    if (g_texu_init) n3ds_shader_set_texture(&g_texu);
    return true;
}
