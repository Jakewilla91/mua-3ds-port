#ifndef SHADER_N3DS_H
#define SHADER_N3DS_H
#include <stdbool.h>

/* Loads the embedded vertex shader (shaders/vshader.v.pica, assembled by the
 * Makefile) and binds it. Call after C3D_Init. */
bool n3ds_shader_init(void);
void n3ds_shader_exit(void);

/* m is column-major float[16], as in platform/gfx.h. */
void n3ds_shader_set_modelview(const float m[16]);
void n3ds_shader_set_projection(const float m[16]);

#endif
