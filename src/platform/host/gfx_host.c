/* Headless graphics backend.
 *
 * Draws nothing, but validates what the game asks for using the same limits
 * the 3DS backend has. That way combiner/texture problems show up on the PC
 * build long before they reach hardware. */

#include "platform/platform.h"
#include "platform/meshutil.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HOST_MAX_COMBINER_STAGES 6
#define HOST_MAX_TEX_UNITS       3
#define HOST_MAX_TEX_SIZE        1024

static struct {
    unsigned draws, textures_live, meshes_live, state_sets;
    unsigned bad_textures, bad_combiners, converted_meshes, unsupported_prims, bad_indices;
    uint32_t next_handle;
    int      combiner_stages;
} g;

static bool is_pow2(int v) { return v > 0 && (v & (v - 1)) == 0; }

void plat_gfx_get_caps(PlatGfxCaps* out)
{
    out->max_combiner_stages = HOST_MAX_COMBINER_STAGES;
    out->max_texture_units   = HOST_MAX_TEX_UNITS;
    out->max_lights          = 8;
    out->max_texture_size    = HOST_MAX_TEX_SIZE;
    out->texture_pow2_only   = true;
    out->supports_quads      = false;
    out->supports_stereo     = true;
}

void plat_gfx_begin_screen(PlatScreen s) { (void)s; }
void plat_gfx_clear(uint32_t rgba) { (void)rgba; }
void plat_gfx_set_viewport(int x, int y, int w, int h) { (void)x;(void)y;(void)w;(void)h; g.state_sets++; }
void plat_gfx_set_scissor(bool e, int x, int y, int w, int h) { (void)e;(void)x;(void)y;(void)w;(void)h; g.state_sets++; }
void plat_gfx_set_stereo(float separation) { (void)separation; }

PlatTexture plat_gfx_texture_create(const void* data, int w, int h,
                                    PlatTexFormat fmt, const PlatSampler* sampler)
{
    (void)data; (void)fmt; (void)sampler;
    if (!is_pow2(w) || !is_pow2(h) || w > HOST_MAX_TEX_SIZE || h > HOST_MAX_TEX_SIZE) {
        fprintf(stderr, "[host gfx] texture %dx%d violates 3DS limits (pow2, <=%d)\n", w, h, HOST_MAX_TEX_SIZE);
        g.bad_textures++;
    }
    g.textures_live++;
    return ++g.next_handle;
}
void plat_gfx_texture_destroy(PlatTexture t) { if (t != PLAT_TEXTURE_NONE && g.textures_live) g.textures_live--; }
bool plat_gfx_copy_screen_to_texture(PlatTexture dst, int x, int y, int w, int h)
{ (void)dst;(void)x;(void)y;(void)w;(void)h; return true; }

PlatMesh plat_gfx_mesh_create(const void* vertices, int vertex_count,
                              const PlatVertexLayout* layout,
                              const uint16_t* indices, int index_count,
                              PlatPrimitive prim)
{
    (void)vertices; (void)layout;
    int n = indices ? index_count : vertex_count;

    /* Indices must point at real vertices; a bad one means a decompilation bug. */
    for (int i = 0; indices && i < index_count; i++)
        if (indices[i] >= vertex_count) { g.bad_indices++; break; }

    if (prim != PLAT_PRIM_TRIANGLES) {
        /* Same conversion the 3DS backend has to do (no quads or fans in hardware). */
        int cap = plat_mesh_max_triangle_indices(prim, n);
        if (cap < 0) {
            g.unsupported_prims++;            /* lines/points: need a different path on 3DS */
        } else {
            uint16_t* tmp = (uint16_t*)malloc((size_t)(cap ? cap : 1) * sizeof *tmp);
            if (!tmp || plat_mesh_triangulate(prim, indices, n, tmp, cap) < 0) g.unsupported_prims++;
            else if (prim == PLAT_PRIM_QUADS || prim == PLAT_PRIM_TRIANGLE_FAN) g.converted_meshes++;
            free(tmp);
        }
    }
    g.meshes_live++;
    return ++g.next_handle;
}
void plat_gfx_mesh_destroy(PlatMesh m) { if (m != PLAT_MESH_NONE && g.meshes_live) g.meshes_live--; }

void plat_gfx_default_render_state(PlatRenderState* o)
{
    memset(o, 0, sizeof *o);
    o->blend_src = PLAT_BF_ONE;  o->blend_dst = PLAT_BF_ZERO;  o->blend_op = PLAT_BLEND_ADD;
    o->depth_test = true; o->depth_write = true; o->depth_func = PLAT_CMP_LEQUAL;
    o->alpha_func = PLAT_CMP_ALWAYS;
    o->cull = PLAT_CULL_BACK;
    o->write_r = o->write_g = o->write_b = o->write_a = true;
}

void plat_gfx_set_render_state(const PlatRenderState* rs) { (void)rs; g.state_sets++; }
void plat_gfx_set_fog(const PlatFog* fog) { (void)fog; g.state_sets++; }
void plat_gfx_set_lighting(const PlatLightState* ls) { (void)ls; g.state_sets++; }
void plat_gfx_set_modelview(const float m[16]) { (void)m; }
void plat_gfx_set_projection(const float m[16]) { (void)m; }
void plat_gfx_set_texture_matrix(int unit, const float m[16]) { (void)unit; (void)m; }

PlatCombinerResult plat_gfx_set_combiner(const PlatCombinerStage* stages, int count, int* bad_stage)
{
    if (count > HOST_MAX_COMBINER_STAGES) {
        g.bad_combiners++;
        if (bad_stage) *bad_stage = HOST_MAX_COMBINER_STAGES;
        return PLAT_COMBINER_TOO_MANY_STAGES;
    }
    for (int i = 0; i < count; i++) {
        PlatCombMapping c = plat_combiner_classify(&stages[i].color);
        PlatCombMapping a = plat_combiner_classify(&stages[i].alpha);
        if (c.func == PLAT_COMB_UNSUPPORTED || a.func == PLAT_COMB_UNSUPPORTED) {
            g.bad_combiners++;
            if (bad_stage) *bad_stage = i;
            return PLAT_COMBINER_UNSUPPORTED_STAGE;
        }
    }
    g.combiner_stages = count;
    return PLAT_COMBINER_OK;
}

void plat_gfx_bind_texture(int unit, PlatTexture t, const PlatSampler* s)
{ (void)t; (void)s; if (unit >= HOST_MAX_TEX_UNITS) g.bad_textures++; }

void plat_gfx_draw(PlatMesh m) { (void)m; g.draws++; }

void host_gfx_report(void)
{
    printf("[host gfx] draws=%u live textures=%u meshes=%u state-sets=%u\n",
           g.draws, g.textures_live, g.meshes_live, g.state_sets);
    if (g.bad_textures || g.bad_combiners || g.converted_meshes || g.unsupported_prims || g.bad_indices)
        printf("[host gfx] issues: bad textures/units=%u, bad combiners=%u, quad/fan meshes converted=%u, "
               "unsupported primitives=%u, meshes with out-of-range indices=%u\n",
               g.bad_textures, g.bad_combiners, g.converted_meshes, g.unsupported_prims, g.bad_indices);
}
