/* 3DS graphics backend (citro3d / PICA200).
 *
 * STATUS: UNTESTED. Written without a devkitPro toolchain available. Verify
 * every citro3d call and GPU_* constant against the headers you have
 * installed before relying on it. What is real here: the state/format
 * mapping tables and the combiner translation. What is TODO: buffers,
 * texture upload, shader setup, lighting, fog, stereo. */

#include "platform/platform.h"
#include <3ds.h>
#include <citro3d.h>
#include <string.h>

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
/* Referenced by the texture upload TODO below. */
static GPU_TEXCOLOR (*const k_map_tex_format)(PlatTexFormat) = map_tex_format;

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

void plat_gfx_begin_screen(PlatScreen s)
{
    C3D_FrameDrawOn(s == SCREEN_TOP ? g_top : g_bottom);
}

void plat_gfx_clear(uint32_t rgba)
{
    /* TODO: C3D_RenderTargetClear must run before C3D_FrameDrawOn for that
     * target. Restructure frame begin/end so each screen is cleared first. */
    (void)rgba;
}

void plat_gfx_set_viewport(int x, int y, int w, int h)
{
    /* TODO: C3D_SetViewport(y, x, h, w) (3DS framebuffers are rotated 90 degrees). */
    (void)x;(void)y;(void)w;(void)h;
}
void plat_gfx_set_scissor(bool enable, int x, int y, int w, int h)
{
    /* TODO: C3D_SetScissor(mode, ...) with the same rotation caveat. */
    (void)enable;(void)x;(void)y;(void)w;(void)h;
}
void plat_gfx_set_stereo(float separation)
{
    /* TODO: gfxSet3D(separation > 0); build left/right projections with
     * Mtx_PerspStereoTilt and render the top screen twice. */
    (void)separation;
}

/* ---------------- textures / meshes ---------------- */

PlatTexture plat_gfx_texture_create(const void* data, int w, int h,
                                    PlatTexFormat fmt, const PlatSampler* sampler)
{
    (void)data;(void)w;(void)h;(void)sampler;
    (void)k_map_tex_format;
    /* TODO: C3D_Tex in linear memory, C3D_TexInit(tex, w, h, map_tex_format(fmt)),
     * C3D_TexUpload with converter-produced swizzled data, sampler -> C3D_TexSetFilter / SetWrap. */
    (void)fmt;
    return PLAT_TEXTURE_NONE;
}
void plat_gfx_texture_destroy(PlatTexture t) { (void)t; }
bool plat_gfx_copy_screen_to_texture(PlatTexture dst, int x, int y, int w, int h)
{ (void)dst;(void)x;(void)y;(void)w;(void)h; /* TODO: render-to-texture via C3D_FrameBufTex */ return false; }

PlatMesh plat_gfx_mesh_create(const void* vertices, int vertex_count,
                              const PlatVertexLayout* layout,
                              const uint16_t* indices, int index_count,
                              PlatPrimitive prim)
{
    (void)vertices;(void)vertex_count;(void)layout;(void)indices;(void)index_count;(void)prim;
    /* TODO: copy into linearAlloc'd buffer; AttrInfo_AddLoader per attribute from `layout`;
     * for anything but triangle lists, convert with plat_mesh_triangulate()
     * (platform/meshutil.h); to bound per-draw vertex counts, plat_mesh_split(). */
    return PLAT_MESH_NONE;
}
void plat_gfx_mesh_destroy(PlatMesh m) { (void)m; }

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
{ (void)m; /* TODO: upload to the vertex shader's modelview uniform */ }
void plat_gfx_set_projection(const float m[16])
{ (void)m; /* TODO: upload to projection uniform; account for the rotated screen */ }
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
        for (int k = 0; ok && k < 3; k++) {
            ok = map_src(cm[i].src[k], stages[i].tex_unit, &csrc[i][k])
              && map_src(am[i].src[k], stages[i].tex_unit, &asrc[i][k]);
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
    /* TODO: neutralize unused stages (count..5) with a pass-through stage. */
    return PLAT_COMBINER_OK;
}

void plat_gfx_bind_texture(int unit, PlatTexture t, const PlatSampler* sampler_override)
{ (void)unit;(void)t;(void)sampler_override; /* TODO: C3D_TexBind(unit, tex) */ }

void plat_gfx_draw(PlatMesh m)
{ (void)m; /* TODO: bind attr info + buffer, C3D_DrawElements / C3D_DrawArrays */ }
