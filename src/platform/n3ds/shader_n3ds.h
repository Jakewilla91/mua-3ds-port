#ifndef SHADER_N3DS_H
#define SHADER_N3DS_H
#include <stdbool.h>
#include "platform/gfxfx.h"

/* Loads the embedded vertex shader (shaders/vshader.v.pica, assembled by the
 * Makefile) and binds it. Call after C3D_Init. */
bool n3ds_shader_init(void);
void n3ds_shader_exit(void);

/* m is column-major float[16], as in platform/gfx.h. */
void n3ds_shader_set_modelview(const float m[16]);
void n3ds_shader_set_projection(const float m[16]);

/* Lighting, texture matrices, UV set selection (see platform/gfxfx.h and the shader header). */
void n3ds_shader_set_lighting(const PlatLightUniforms* u);
void n3ds_shader_set_texture(const PlatTexUniforms* u);

/* Multipass: par = { x scale, y scale, x offset, y offset } of the clip->texture mapping, or NULL for off
 * (texture unit 0 then behaves normally). See the shader header and platform/tevpass.h. */
void n3ds_shader_set_screen(const float par[4]);

#endif
