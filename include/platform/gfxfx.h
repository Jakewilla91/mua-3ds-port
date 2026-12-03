#ifndef PLATFORM_GFXFX_H
#define PLATFORM_GFXFX_H

/* Lighting, fog and texture-matrix math shared by the backends (src/platform/common/gfxfx.c).
 *
 * The 3DS has no GX-style fixed-function transform: lighting and texture coordinate
 * generation run in the vertex shader (shaders/vshader.v.pica), and fog is a lookup table
 * indexed by window depth. This file turns the platform interface's state into exactly
 * the numbers those need, and has CPU reference implementations of the same formulas so
 * the tests can check them (the shader is a line-by-line transcription of plat_light_eval
 * and plat_texcoord_eval).
 */

#include "platform/gfx.h"

/* ---------------------------------------------------------------- lighting
 * Model (per vertex, like GX):
 *   lit  = clamp(ambient + sum_i  color_i * max(N.L_i, 0) * atten_i, 0, 1)
 *   rgb  = material.rgb * lit,   a = material.a          (material = vertex color or the
 *                                                         material register, per PlatLightState)
 *   with lighting off the vertex color is used as is.
 * Point light:   L = normalize(pos - P), atten = 1 / (k0 + k1*d + k2*d*d), d = |pos - P|
 * Directional:   L = normalize(pos)  (pos = direction TOWARD the light, view space), atten = 1
 * P and N are in view space (modelview applied); N is rotated by the modelview's upper 3x3
 * and renormalized, so non-uniform scale in the modelview gives wrong normals (use
 * uniform scale, or pre-transform the normals). Not modelled: spot cones, specular, GX's
 * alpha lighting channel, per-light diffuse functions (clamp/sign/atten modes). */
#define PLAT_MAX_LIGHTS 8
#define PICA_TEXMTX_UNITS 3

typedef struct {
    float pos[PLAT_MAX_LIGHTS][4];     /* xyz = position or direction, w = 1 point / 0 directional */
    float color[PLAT_MAX_LIGHTS][4];   /* rgb, premultiplied; 0 for a disabled light */
    float atten[PLAT_MAX_LIGHTS][4];   /* k0, k1, k2 */
    float ambient[4];                  /* rgb */
    float material[4];                 /* the material register, rgba */
    float mode[4];                     /* x = 1 if material comes from the vertex color, y = 1 - x,
                                        * z = 1 if lighting is on */
} PlatLightUniforms;

/* Never emits a zero-length position/direction or a zero attenuation (the shader would
 * divide by zero): disabled lights become a harmless direction with color 0. light_count is
 * clamped to 0..8; lights past it, or with enabled = false, are off. */
void plat_light_pack(const PlatLightState* ls, PlatLightUniforms* out);

/* Reference evaluation of the shader's lighting for one vertex. vtx_color is 0..1 RGBA,
 * out is the color handed to the combiner. */
void plat_light_eval(const PlatLightUniforms* u, const float P[3], const float N[3],
                     const float vtx_color[4], float out[4]);

/* ---------------------------------------------------------------- texture coordinates
 * One texture matrix per unit, applied to the GX-convention coordinate (u, v, 0, 1) (v = 0 at
 * the top of the image). Only the first two rows matter; the 3DS cannot divide by a third
 * row (projective texgen is not supported). After the matrix, v is flipped for the 3DS (1 - v).
 * Each unit samples UV set uv_set[unit] of the vertex (0 or 1). */
typedef struct {
    float row[PICA_TEXMTX_UNITS * 2][4];   /* unit u: rows 2u and 2u+1 */
    float uvsel[4];                        /* per unit: 0 = UV set 0, 1 = UV set 1 */
} PlatTexUniforms;

void plat_texmtx_row(const float m[16], int r, float out[4]);   /* NULL = identity */
void plat_texcoord_eval(const PlatTexUniforms* u, int unit, const float uv0[2], const float uv1[2], float out[2]);

/* ---------------------------------------------------------------- fog
 * GX fog on eye-space distance z (positive in front of the camera):
 *   LINEAR  fog = clamp((z - start) / (end - start))
 *   EXP     fog = 1 - exp(-density * z)
 *   EXP2    fog = 1 - exp(-(density * z)^2)
 * The 3DS fog unit blends  frag * f + fog_color * (1 - f)  with f from a 128-entry table indexed
 * by window depth, so the table is f at the eye distance that depth corresponds to under the
 * current projection. The depth convention is the platform's: depth 0 = near, 1 = far, from a
 * GX projection (z_ndc -1 at near, 0 at far): depth = 1 + z_clip / w_clip. (GX's own fog is a
 * hardware approximation of these formulas; this is the textbook form.) */
float plat_fog_keep(const PlatFog* fog, float z);                  /* fraction of the fragment color kept, 0..1 */
float plat_fog_depth_to_distance(const float proj[16], float depth); /* eye distance for a window depth; <0 if none */

#define PLAT_FOG_LUT_SIZE 128
/* values[i] = keep fraction at depth i / 128, diffs[i] = values(i+1) - values(i) (the table
 * entry i covers depth [i/128, (i+1)/128)). */
void plat_fog_build_lut(const PlatFog* fog, const float proj[16], float values[PLAT_FOG_LUT_SIZE], float diffs[PLAT_FOG_LUT_SIZE]);

#endif
