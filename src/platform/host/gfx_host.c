/* Headless graphics backend.
 *
 * Draws nothing, but validates what the game asks for using the same limits
 * the 3DS backend has. That way combiner/texture problems show up on the PC
 * build long before they reach hardware. */

#include "platform/platform.h"
#include "platform/meshutil.h"
#include "host_gfx.h"
#include "soft_raster.h"
#include "platform/tevlower.h"
#include "platform/tevpass.h"
#include "platform/gfxfx.h"
#include <math.h>
#include "platform/screencopy.h"
#include "platform/membudget.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HOST_MAX_COMBINER_STAGES 6
#define HOST_MAX_TEX_UNITS       3
#define HOST_MAX_TEX_SIZE        1024
#define HOST_MAX_TEXTURES        256      /* same slot counts as the 3DS backend */
#define HOST_MAX_MESHES          512

static struct {
    unsigned draws, textures_live, meshes_live, state_sets;
    unsigned bad_textures, bad_combiners, converted_meshes, unsupported_prims, bad_indices;
    unsigned bad_state, unclamped_combiners;
    unsigned bad_destroys;                 /* destroy of NONE-valid but unused / out-of-range handle */
    unsigned failed_textures, failed_meshes;
    unsigned fail_tex_in, fail_mesh_in;    /* fault injection: fail the Nth next creation (1 = next) */
    bool     tex_used[HOST_MAX_TEXTURES];
    int      tex_w[HOST_MAX_TEXTURES], tex_h[HOST_MAX_TEXTURES];
    size_t   tex_bytes[HOST_MAX_TEXTURES], mesh_bytes[HOST_MAX_MESHES];   /* booked in platform/membudget.h */
    PlatTexFormat tex_fmt[HOST_MAX_TEXTURES];
    int      screen;                       /* 0 = no begin_screen yet, else 1 + PlatScreen (zero-init safe) */
    unsigned copies, bad_copies;           /* plat_gfx_copy_screen_to_texture: accepted / refused */
    bool     mesh_used[HOST_MAX_MESHES];
    int      combiner_stages;
    unsigned multipass_programs, multipass_draws, failed_pass_draws, pass_errors, fail_pass_in;
} g;
static PassPlan g_plan;                 /* the installed program; count 0 = none yet */
static bool     g_plan_set;

void host_gfx_reset(void) { memset(&g, 0, sizeof g); memset(&g_plan, 0, sizeof g_plan); g_plan_set = false; sr_reset(); }
void host_gfx_enable_raster(bool on) { sr_enable(on); }
const uint8_t* host_gfx_framebuffer(PlatScreen s, int* w, int* h) { return sr_framebuffer(s, w, h); }
void host_gfx_copy_stats(unsigned* accepted, unsigned* refused)
{
    if (accepted) *accepted = g.copies;
    if (refused)  *refused = g.bad_copies;
}
void host_gfx_fail_pass_in(unsigned n)    { g.fail_pass_in = n; }
void host_gfx_pass_stats(unsigned* multipass_draws, unsigned* failed_draws, unsigned* errors)
{
    if (multipass_draws) *multipass_draws = g.multipass_draws;
    if (failed_draws)    *failed_draws = g.failed_pass_draws;
    if (errors)          *errors = g.pass_errors;
}
void host_gfx_fail_texture_in(unsigned n) { g.fail_tex_in = n; }
void host_gfx_fail_mesh_in(unsigned n)    { g.fail_mesh_in = n; }

/* True when this creation call should fail (injected). Counts down per call. */
static bool inject(unsigned* in)
{
    if (!*in) return false;
    return --*in == 0;
}

void plat_gfx_get_stats(PlatGfxStats* out)
{
    out->textures_live = g.textures_live;
    out->meshes_live   = g.meshes_live;
    out->texture_slots = HOST_MAX_TEXTURES;
    out->mesh_slots    = HOST_MAX_MESHES;
    out->linear_free   = 0;     /* the host has no memory model */
    out->vram_free     = 0;
    out->failed_creates = g.failed_textures + g.failed_meshes;
}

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

void plat_gfx_begin_screen(PlatScreen s) { g.screen = 1 + (int)s; sr_begin_screen(s); }
void plat_gfx_clear(uint32_t rgba) { sr_clear(rgba); }
void plat_gfx_set_viewport(int x, int y, int w, int h) { sr_set_viewport(x, y, w, h); g.state_sets++; }
void plat_gfx_set_scissor(bool e, int x, int y, int w, int h) { sr_set_scissor(e, x, y, w, h); g.state_sets++; }
void plat_gfx_set_stereo(float separation) { (void)separation; }

PlatTexture plat_gfx_texture_create(const void* data, int w, int h,
                                    PlatTexFormat fmt, const PlatSampler* sampler)
{
    /* The 3DS backend rejects these (returns NONE); the host does too, and counts it so
     * a decompiled caller that relies on them shows up in the report. */
    if (!data || !is_pow2(w) || !is_pow2(h) || w < 8 || h < 8 || w > HOST_MAX_TEX_SIZE || h > HOST_MAX_TEX_SIZE) {
        fprintf(stderr, "[host gfx] texture %dx%d violates 3DS limits (pow2, 8..%d)\n", w, h, HOST_MAX_TEX_SIZE);
        g.bad_textures++;
        return PLAT_TEXTURE_NONE;
    }
    if (inject(&g.fail_tex_in)) { g.failed_textures++; return PLAT_TEXTURE_NONE; }
    size_t tbytes = plat_tex_bytes(fmt, w, h);
    if (!plat_mem_acquire(PLAT_MEM_TEXTURE, tbytes)) { g.failed_textures++; return PLAT_TEXTURE_NONE; }   /* over budget */
    for (int i = 0; i < HOST_MAX_TEXTURES; i++) {
        if (g.tex_used[i]) continue;
        g.tex_used[i] = true;
        g.tex_bytes[i] = tbytes;
        g.tex_w[i] = w; g.tex_h[i] = h; g.tex_fmt[i] = fmt;
        sr_tex_create((PlatTexture)(i + 1), data, w, h, fmt, sampler);
        g.textures_live++;
        return (PlatTexture)(i + 1);
    }
    plat_mem_release(PLAT_MEM_TEXTURE, tbytes);
    g.failed_textures++;
    return PLAT_TEXTURE_NONE;
}
void plat_gfx_texture_destroy(PlatTexture t)
{
    if (t == PLAT_TEXTURE_NONE) return;                       /* destroying NONE is always fine */
    if (t > HOST_MAX_TEXTURES || !g.tex_used[t - 1]) { g.bad_destroys++; return; }
    g.tex_used[t - 1] = false;
    sr_tex_destroy(t);
    plat_mem_release(PLAT_MEM_TEXTURE, g.tex_bytes[t - 1]);
    g.textures_live--;
}
/* Same contract as the 3DS backend (include/platform/gfx.h): inside a screen, dst a live RGBA8 texture of exactly
 * w x h, x/y/w/h multiples of 8, w and h at most 256, the rectangle inside the screen (400x240 top, 320x240 bottom,
 * origin top-left). Anything else is refused and counted. */
bool plat_gfx_copy_screen_to_texture(PlatTexture dst, int x, int y, int w, int h)
{
    bool ok = g.screen != 0 && dst != PLAT_TEXTURE_NONE && dst <= HOST_MAX_TEXTURES && g.tex_used[dst - 1]
           && g.tex_fmt[dst - 1] == PLAT_TEX_RGBA8 && g.tex_w[dst - 1] == w && g.tex_h[dst - 1] == h
           && plat_screencopy_valid(g.screen == 1 + (int)SCREEN_TOP ? 400 : 320, x, y, w, h);
    if (!ok) { g.bad_copies++; return false; }
    if (sr_active() && !sr_copy_screen_to_texture(dst, x, y, w, h)) { g.bad_copies++; return false; }
    g.copies++;
    return true;
}

PlatMesh plat_gfx_mesh_create(const void* vertices, int vertex_count,
                              const PlatVertexLayout* layout,
                              const uint16_t* indices, int index_count,
                              PlatPrimitive prim)
{
    if (!vertices || vertex_count <= 0 || vertex_count > 65535) { g.failed_meshes++; return PLAT_MESH_NONE; }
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
    if (inject(&g.fail_mesh_in)) { g.failed_meshes++; return PLAT_MESH_NONE; }
    int tri_cap = plat_mesh_max_triangle_indices(prim, n);
    size_t mbytes = (size_t)vertex_count * PLAT_CANON_VERTEX_BYTES + (size_t)(tri_cap > 0 ? tri_cap : n) * sizeof(uint16_t);
    if (!plat_mem_acquire(PLAT_MEM_MESH, mbytes)) { g.failed_meshes++; return PLAT_MESH_NONE; }   /* over budget */
    for (int i = 0; i < HOST_MAX_MESHES; i++) {
        if (g.mesh_used[i]) continue;
        g.mesh_used[i] = true;
        g.mesh_bytes[i] = mbytes;
        if (sr_active()) {
            PlatCanonVertex* cv = (PlatCanonVertex*)malloc((size_t)vertex_count * sizeof *cv);
            int cap = plat_mesh_max_triangle_indices(prim, n);
            uint16_t* tri = cap > 0 ? (uint16_t*)malloc((size_t)cap * sizeof *tri) : NULL;
            if (cv && tri && layout && plat_mesh_repack(vertices, vertex_count, layout, cv)) {
                int ni = plat_mesh_triangulate(prim, indices, n, tri, cap);
                if (ni > 0) sr_mesh_create((PlatMesh)(i + 1), cv, vertex_count, tri, ni);
            }
            free(cv); free(tri);
        }
        g.meshes_live++;
        return (PlatMesh)(i + 1);
    }
    plat_mem_release(PLAT_MEM_MESH, mbytes);
    g.failed_meshes++;
    return PLAT_MESH_NONE;
}
void plat_gfx_mesh_destroy(PlatMesh m)
{
    if (m == PLAT_MESH_NONE) return;
    if (m > HOST_MAX_MESHES || !g.mesh_used[m - 1]) { g.bad_destroys++; return; }
    g.mesh_used[m - 1] = false;
    sr_mesh_destroy(m);
    plat_mem_release(PLAT_MEM_MESH, g.mesh_bytes[m - 1]);
    g.meshes_live--;
}

void plat_gfx_default_render_state(PlatRenderState* o)
{
    memset(o, 0, sizeof *o);
    o->blend_src = PLAT_BF_ONE;  o->blend_dst = PLAT_BF_ZERO;  o->blend_op = PLAT_BLEND_ADD;
    o->depth_test = true; o->depth_write = true; o->depth_func = PLAT_CMP_LEQUAL;
    o->alpha_func = PLAT_CMP_ALWAYS;
    o->cull = PLAT_CULL_BACK;
    o->write_r = o->write_g = o->write_b = o->write_a = true;
}

void plat_gfx_set_render_state(const PlatRenderState* rs) { sr_set_render_state(rs); g.state_sets++; }
void plat_gfx_set_fog(const PlatFog* fog)
{
    g.state_sets++;
    sr_set_fog(fog);
    if (fog && fog->type != PLAT_FOG_NONE && (!isfinite(fog->start) || !isfinite(fog->end) || !isfinite(fog->density) ||
        (fog->type == PLAT_FOG_LINEAR && fog->end < fog->start) || (fog->type != PLAT_FOG_LINEAR && fog->density < 0.0f)))
        g.bad_state++;
}
void plat_gfx_set_lighting(const PlatLightState* ls)
{
    g.state_sets++;
    if (!ls) return;
    sr_set_lighting(ls);
    if (ls->light_count < 0 || ls->light_count > PLAT_MAX_LIGHTS) g.bad_state++;
    PlatLightUniforms u;
    plat_light_pack(ls, &u);        /* the same packing the 3DS uploads */
}
void plat_gfx_set_modelview(const float m[16]) { sr_set_modelview(m); }
void plat_gfx_set_projection(const float m[16]) { sr_set_projection(m); }
void plat_gfx_set_texture_matrix(int unit, const float m[16])
{
    sr_set_texture_matrix(unit, m);
    if (unit < 0 || unit >= PICA_TEXMTX_UNITS) g.bad_state++;
}

PlatCombinerResult plat_gfx_set_combiner(const PlatCombinerStage* stages, int count, int* bad_stage)
{
    /* Same planner the 3DS backend programs the GPU from, so anything it cannot do shows up here. */
    PassPlan plan;
    PlatCombinerResult r = plat_tev_plan(stages, count, &plan, bad_stage);
    if (r != PLAT_COMBINER_OK) { g.bad_combiners++; return r; }       /* the previous program stays installed */
    g_plan = plan;
    g_plan_set = true;
    sr_set_combiner(stages, count, &plan);
    g.combiner_stages = 0;
    for (int k = 0; k < plan.count; k++) if (plan.pass[k].prog.count > g.combiner_stages) g.combiner_stages = plan.pass[k].prog.count;
    if (plan.count > 1) g.multipass_programs++;
    if (plan.unclamped_requested) g.unclamped_combiners++;
    return PLAT_COMBINER_OK;
}

int plat_gfx_combiner_passes(void) { return g_plan_set ? g_plan.count : 0; }

/* The headless executor: draws nothing, but checks the sequencing the real backends rely on. */
typedef struct { bool written[2]; int cur_target; } HostRun;

static bool host_pass_begin(void* ctx, int pass, int target, int read_target, const PassProgram* p)
{
    HostRun* h = (HostRun*)ctx;
    (void)pass;
    if (target >= 0 && inject(&g.fail_pass_in)) return false;                      /* offscreen target unavailable */
    if (read_target >= 0 && !h->written[read_target]) g.pass_errors++;             /* read before it was drawn */
    if (read_target >= 0 && read_target == target) g.pass_errors++;
    bool screen_unit = false;
    for (int u = 0; u < PICA_MAX_UNITS; u++) if (p->unit_game[u] == PASS_UNIT_SCREEN) screen_unit = (u == 0);
    if (screen_unit != (read_target >= 0)) g.pass_errors++;                        /* SCREEN is unit 0 iff a target is read */
    if (target >= 0) h->written[target] = false;
    h->cur_target = target;
    return true;
}
static void host_pass_draw(void* ctx, int pass) { (void)ctx; (void)pass; }
static void host_pass_end(void* ctx, int pass)
{
    HostRun* h = (HostRun*)ctx;
    (void)pass;
    if (h->cur_target >= 0) h->written[h->cur_target] = true;
}

void plat_gfx_bind_texture(int unit, PlatTexture t, const PlatSampler* s)
{ sr_bind_texture(unit, t, s); if (unit >= HOST_MAX_TEX_UNITS) g.bad_textures++; }

void plat_gfx_draw(PlatMesh m)
{
    sr_draw(m);
    g.draws++;
    if (g_plan_set && g_plan.count > 1) {
        static const PassOps ops = { host_pass_begin, host_pass_draw, host_pass_end };
        HostRun run;
        memset(&run, 0, sizeof run);
        g.multipass_draws++;
        if (!plat_pass_run(&g_plan, &ops, &run)) g.failed_pass_draws++;
    }
}

void host_gfx_report(void)
{
    printf("[host gfx] draws=%u live textures=%u meshes=%u state-sets=%u\n",
           g.draws, g.textures_live, g.meshes_live, g.state_sets);
    if (g.bad_destroys || g.failed_textures || g.failed_meshes)
        printf("[host gfx] resource problems: failed texture creates=%u, failed mesh creates=%u, bad destroys=%u\n",
               g.failed_textures, g.failed_meshes, g.bad_destroys);
    if (g.copies || g.bad_copies)
        printf("[host gfx] screen copies: accepted=%u, refused (bad texture, size, alignment or rectangle)=%u\n",
               g.copies, g.bad_copies);
    if (g.multipass_programs || g.multipass_draws)
        printf("[host gfx] multipass: programs=%u draws=%u, draws without an offscreen target=%u, sequencing errors=%u\n",
               g.multipass_programs, g.multipass_draws, g.failed_pass_draws, g.pass_errors);
    if (g.bad_state || g.unclamped_combiners)
        printf("[host gfx] state issues: invalid fog/lighting/texture-matrix arguments=%u, combiners that asked for "
               "unclamped output (the 3DS always clamps)=%u\n", g.bad_state, g.unclamped_combiners);
    if (g.bad_textures || g.bad_combiners || g.converted_meshes || g.unsupported_prims || g.bad_indices)
        printf("[host gfx] issues: bad textures/units=%u, bad combiners=%u, quad/fan meshes converted=%u, "
               "unsupported primitives=%u, meshes with out-of-range indices=%u\n",
               g.bad_textures, g.bad_combiners, g.converted_meshes, g.unsupported_prims, g.bad_indices);
}
