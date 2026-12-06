#ifndef SOFT_RASTER_H
#define SOFT_RASTER_H
/* Reference software rasterizer behind the headless host graphics backend (test hook, not part of the platform
 * interface). Off by default: the host backend only validates and counts. Switch it on with host_gfx_enable_raster
 * BEFORE creating textures and meshes (resources created while it is off are not captured).
 *
 * It exists to give the host build pictures for golden-image tests. It evaluates the same shared reference code the 3DS
 * path is built from (plat_light_eval, plat_texcoord_eval, plat_pass_eval, the fog lookup table) and follows the
 * documented conventions: GX projection (depth 0 = near), CCW front, GX texture coordinates, 3DS-tiled RGBA8 textures,
 * landscape framebuffers 400x240 (top) and 320x240 (bottom) with the origin at the top left and y down.
 *
 * Assumptions that nothing has verified on the console: the viewport and scissor origin is the top left with y down (the
 * 3DS backend marks the same thing UNVERIFIED), and a pixel centre exactly on a shared edge follows the usual top-left rule.
 *
 * It is a REFERENCE, not the GPU: rounding, filtering details and the fog table are close but not bit exact.
 * Only RGBA8 textures are supported (others sample as magenta). Lines and points are not drawn. */
#include <stdbool.h>
#include <stdint.h>
#include "platform/gfx.h"
#include "platform/tevpass.h"

bool sr_active(void);
void sr_enable(bool on);          /* on: allocate framebuffers; off: free everything */
void sr_reset(void);              /* forget textures/meshes/state (keeps the enabled flag) */

void sr_tex_create(PlatTexture h, const void* tiled, int w, int h_px, PlatTexFormat fmt, const PlatSampler* s);
void sr_tex_destroy(PlatTexture h);
/* tris: triangle list indices into the canonical vertices (36 bytes each, platform/meshutil.h) */
void sr_mesh_create(PlatMesh h, const void* canon, int vertex_count, const uint16_t* tris, int index_count);
void sr_mesh_destroy(PlatMesh h);

void sr_begin_screen(PlatScreen s);
void sr_clear(uint32_t rgba);
void sr_set_viewport(int x, int y, int w, int h);
void sr_set_scissor(bool e, int x, int y, int w, int h);
void sr_set_render_state(const PlatRenderState* rs);
void sr_set_fog(const PlatFog* fog);
void sr_set_lighting(const PlatLightState* ls);
void sr_set_modelview(const float m[16]);
void sr_set_projection(const float m[16]);
void sr_set_texture_matrix(int unit, const float* m16_or_null);
void sr_set_combiner(const PlatCombinerStage* stages, int count, const PassPlan* plan);
void sr_bind_texture(int unit, PlatTexture t, const PlatSampler* s);
void sr_draw(PlatMesh m);
bool sr_copy_screen_to_texture(PlatTexture dst, int x, int y, int w, int h);

/* RGBA8, row 0 = top. NULL if inactive. */
const uint8_t* sr_framebuffer(PlatScreen s, int* w, int* h);
unsigned sr_pixels_drawn(void);
#endif
