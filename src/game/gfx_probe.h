#ifndef GFX_PROBE_H
#define GFX_PROBE_H
#include <stdbool.h>

/* Bottom-screen probe page for lighting, fog, texture matrices, KONST colors and combiner
 * registers (page 2 of the A-button cycle). Everything it draws is generated here. */
bool gfx_probe_init(void);                 /* false only if the combiner setup is rejected */
void gfx_probe_shutdown(void);
void gfx_probe_render(float time);         /* draws into the bottom screen, already begun */
void gfx_probe_render_multipass(float time); /* page 3: pairs of single-pass / multipass programs that must match */
void gfx_probe_render_copy(float time);      /* page 4: screen copy (plat_gfx_copy_screen_to_texture); see gfx_probe.c */
int  gfx_probe_copy_failures(void);          /* copies the backend refused on that page (want 0) */
int  gfx_probe_failed_resources(void);
int  gfx_probe_rejected_combiners(void);    /* programs the backend refused so far */
int  gfx_probe_sphere_bad_triangles(void);  /* triangles wound clockwise seen from outside (want 0) */

#endif
