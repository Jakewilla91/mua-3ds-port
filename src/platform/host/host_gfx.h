#ifndef HOST_GFX_H
#define HOST_GFX_H
#include <stdbool.h>
#include <stdint.h>
#include "platform/gfx.h"
/* Test hooks of the headless graphics backend (not part of the platform interface). */
void host_gfx_reset(void);                  /* forget all handles, counters and injected faults */
void host_gfx_fail_texture_in(unsigned n);  /* the Nth next plat_gfx_texture_create fails (1 = the next) */
void host_gfx_fail_mesh_in(unsigned n);     /* same for plat_gfx_mesh_create */
void host_gfx_fail_pass_in(unsigned n);     /* the Nth next offscreen pass target is unavailable (1 = the next) */
void host_gfx_pass_stats(unsigned* multipass_draws, unsigned* failed_draws, unsigned* errors);
void host_gfx_copy_stats(unsigned* accepted, unsigned* refused);   /* plat_gfx_copy_screen_to_texture calls */
void host_gfx_report(void);
/* Reference software rasterizer (soft_raster.h): off by default. Enable BEFORE creating textures and meshes.
 * host_gfx_framebuffer returns RGBA8, row 0 = top (400x240 top, 320x240 bottom), or NULL when disabled. */
void host_gfx_enable_raster(bool on);
const uint8_t* host_gfx_framebuffer(PlatScreen s, int* w, int* h);
#endif
