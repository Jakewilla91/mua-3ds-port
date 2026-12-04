#ifndef GFX_N3DS_H
#define GFX_N3DS_H

/* One-time graphics setup beyond what plat_init does with citro3d itself.
 * Call after C3D_Init. Currently: the depth mapping (see gfx_n3ds.c). */
void n3ds_gfx_init(void);

/* Releases the offscreen render targets of multipass drawing. Call outside a frame, before C3D_Fini. */
void n3ds_gfx_exit(void);

#endif
