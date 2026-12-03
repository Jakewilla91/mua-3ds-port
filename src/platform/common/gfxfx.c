/* Lighting, fog and texture-matrix math. See include/platform/gfxfx.h for the model. */

#include "platform/gfxfx.h"
#include <math.h>
#include <string.h>

static float clamp01(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }

/* ---------------------------------------------------------------- lighting */
void plat_light_pack(const PlatLightState* ls, PlatLightUniforms* u)
{
    memset(u, 0, sizeof *u);
    int n = ls->light_count < 0 ? 0 : (ls->light_count > PLAT_MAX_LIGHTS ? PLAT_MAX_LIGHTS : ls->light_count);
    for (int i = 0; i < PLAT_MAX_LIGHTS; i++) {
        /* defaults for an off light: a unit direction, no color, attenuation 1 */
        u->pos[i][0] = 0; u->pos[i][1] = 0; u->pos[i][2] = 1; u->pos[i][3] = 0;
        u->atten[i][0] = 1; u->atten[i][1] = 0; u->atten[i][2] = 0;
        if (i >= n || !ls->lights[i].enabled) continue;
        const PlatLight* l = &ls->lights[i];
        float x = l->pos[0], y = l->pos[1], z = l->pos[2];
        if (!isfinite(x) || !isfinite(y) || !isfinite(z)) continue;      /* garbage in: light stays off */
        if (l->directional) {
            float len = sqrtf(x * x + y * y + z * z);
            if (len > 1e-12f) { u->pos[i][0] = x / len; u->pos[i][1] = y / len; u->pos[i][2] = z / len; }
            u->pos[i][3] = 0;
        } else {
            u->pos[i][0] = x; u->pos[i][1] = y; u->pos[i][2] = z; u->pos[i][3] = 1;
            float k0 = l->atten[0], k1 = l->atten[1], k2 = l->atten[2];
            if (isfinite(k0) && isfinite(k1) && isfinite(k2) && (k0 > 0.0f || k1 > 0.0f || k2 > 0.0f) &&
                k0 >= 0.0f && k1 >= 0.0f && k2 >= 0.0f) {
                u->atten[i][0] = k0; u->atten[i][1] = k1; u->atten[i][2] = k2;
            }       /* otherwise: no attenuation, instead of dividing by zero */
        }
        for (int k = 0; k < 3; k++) u->color[i][k] = isfinite(l->color[k]) ? l->color[k] : 0.0f;
    }
    for (int k = 0; k < 3; k++) u->ambient[k] = ls->ambient[k];
    for (int k = 0; k < 4; k++) u->material[k] = ls->material_diffuse[k];
    u->mode[0] = ls->material_from_vertex ? 1.0f : 0.0f;
    u->mode[1] = 1.0f - u->mode[0];
    u->mode[2] = ls->lighting ? 1.0f : 0.0f;
}

void plat_light_eval(const PlatLightUniforms* u, const float P[3], const float N[3],
                     const float vtx[4], float out[4])
{
    float lit[3] = { u->ambient[0], u->ambient[1], u->ambient[2] };
    for (int i = 0; i < PLAT_MAX_LIGHTS; i++) {
        float L[3];
        for (int k = 0; k < 3; k++) L[k] = u->pos[i][k] - P[k] * u->pos[i][3];
        float d2 = L[0] * L[0] + L[1] * L[1] + L[2] * L[2];
        float inv = 1.0f / sqrtf(d2);
        float ndl = (N[0] * L[0] + N[1] * L[1] + N[2] * L[2]) * inv;
        if (ndl < 0.0f) ndl = 0.0f;
        float d = d2 * inv;
        float att = 1.0f / (u->atten[i][0] + u->atten[i][1] * d + u->atten[i][2] * d2);
        float f = ndl * att;
        for (int k = 0; k < 3; k++) lit[k] += u->color[i][k] * f;
    }
    float mat[4];
    for (int k = 0; k < 4; k++) mat[k] = u->mode[0] * vtx[k] + u->mode[1] * u->material[k];
    float lc[4] = { mat[0] * (lit[0] > 1.0f ? 1.0f : lit[0]), mat[1] * (lit[1] > 1.0f ? 1.0f : lit[1]),
                    mat[2] * (lit[2] > 1.0f ? 1.0f : lit[2]), mat[3] };
    for (int k = 0; k < 4; k++) out[k] = vtx[k] + u->mode[2] * (lc[k] - vtx[k]);
}

/* ---------------------------------------------------------------- texture coordinates */
void plat_texmtx_row(const float m[16], int r, float out[4])
{
    if (!m) { for (int k = 0; k < 4; k++) out[k] = (k == r) ? 1.0f : 0.0f; return; }
    out[0] = m[r]; out[1] = m[4 + r]; out[2] = m[8 + r]; out[3] = m[12 + r];
}

void plat_texcoord_eval(const PlatTexUniforms* u, int unit, const float uv0[2], const float uv1[2], float out[2])
{
    float s = u->uvsel[unit];
    float x = uv0[0] + s * (uv1[0] - uv0[0]), y = uv0[1] + s * (uv1[1] - uv0[1]);
    const float* r0 = u->row[2 * unit];
    const float* r1 = u->row[2 * unit + 1];
    out[0] = r0[0] * x + r0[1] * y + r0[3];
    out[1] = 1.0f - (r1[0] * x + r1[1] * y + r1[3]);
}

/* ---------------------------------------------------------------- fog */
float plat_fog_keep(const PlatFog* fog, float z)
{
    if (z < 0.0f) z = 0.0f;
    float fogged;
    switch (fog->type) {
        case PLAT_FOG_LINEAR:
            if (fog->end == fog->start) fogged = z >= fog->end ? 1.0f : 0.0f;
            else fogged = clamp01((z - fog->start) / (fog->end - fog->start));
            break;
        case PLAT_FOG_EXP:  fogged = 1.0f - expf(-fog->density * z); break;
        case PLAT_FOG_EXP2: { float t = fog->density * z; fogged = 1.0f - expf(-t * t); break; }
        default: return 1.0f;
    }
    return clamp01(1.0f - fogged);
}

float plat_fog_depth_to_distance(const float m[16], float depth)
{
    /* depth = 1 + z_clip / w_clip with z_clip = m10*ze + m14, w_clip = m11*ze + m15 (the x and y
     * terms of those rows are zero for the projections games build). Solve for ze. */
    float e = depth - 1.0f;
    float den = e * m[11] - m[10];
    if (fabsf(den) < 1e-12f) return -1.0f;
    float ze = (m[14] - e * m[15]) / den;
    if (!isfinite(ze)) return -1.0f;
    return -ze;
}

void plat_fog_build_lut(const PlatFog* fog, const float proj[16], float values[PLAT_FOG_LUT_SIZE], float diffs[PLAT_FOG_LUT_SIZE])
{
    float v[PLAT_FOG_LUT_SIZE + 1];
    float last = 1.0f;
    for (int i = 0; i <= PLAT_FOG_LUT_SIZE; i++) {
        float z = plat_fog_depth_to_distance(proj, (float)i / (float)PLAT_FOG_LUT_SIZE);
        v[i] = z < 0.0f ? last : plat_fog_keep(fog, z);   /* no distance for this depth: hold the previous entry */
        last = v[i];
    }
    for (int i = 0; i < PLAT_FOG_LUT_SIZE; i++) { values[i] = v[i]; diffs[i] = v[i + 1] - v[i]; }
}
