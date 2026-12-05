#ifndef HOST_GFX_H
#define HOST_GFX_H
/* Test hooks of the headless graphics backend (not part of the platform interface). */
void host_gfx_reset(void);                  /* forget all handles, counters and injected faults */
void host_gfx_fail_texture_in(unsigned n);  /* the Nth next plat_gfx_texture_create fails (1 = the next) */
void host_gfx_fail_mesh_in(unsigned n);     /* same for plat_gfx_mesh_create */
void host_gfx_fail_pass_in(unsigned n);     /* the Nth next offscreen pass target is unavailable (1 = the next) */
void host_gfx_pass_stats(unsigned* multipass_draws, unsigned* failed_draws, unsigned* errors);
void host_gfx_copy_stats(unsigned* accepted, unsigned* refused);   /* plat_gfx_copy_screen_to_texture calls */
void host_gfx_report(void);
#endif
