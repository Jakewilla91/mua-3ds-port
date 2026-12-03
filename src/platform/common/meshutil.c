#include "platform/meshutil.h"
#include <stdlib.h>
#include <math.h>
#include <string.h>
#include <stdint.h>

int plat_mesh_max_triangle_indices(PlatPrimitive prim, int count)
{
    if (count < 0) return -1;
    switch (prim) {
        case PLAT_PRIM_TRIANGLES:      return count / 3 * 3;
        case PLAT_PRIM_TRIANGLE_STRIP:
        case PLAT_PRIM_TRIANGLE_FAN:   return count >= 3 ? (count - 2) * 3 : 0;
        case PLAT_PRIM_QUADS:          return count / 4 * 6;
        default:                       return -1;
    }
}

int plat_mesh_triangulate(PlatPrimitive prim, const uint16_t* indices, int count,
                          uint16_t* out, int out_cap)
{
    int need = plat_mesh_max_triangle_indices(prim, count);
    if (need < 0 || !out || out_cap < need) return -1;
    if (!indices && count > 65536) return -1;

#define IDX(i) (indices ? indices[(i)] : (uint16_t)(i))
    int n = 0;

    switch (prim) {
    case PLAT_PRIM_TRIANGLES:
        for (int i = 0; i < need; i++) out[n++] = IDX(i);
        break;

    case PLAT_PRIM_TRIANGLE_STRIP:
        for (int i = 0; i + 2 < count; i++) {
            uint16_t a = IDX(i), b = IDX(i + 1), c = IDX(i + 2);
            if (a == b || b == c || a == c) continue;     /* degenerate restart */
            if (i & 1) { out[n++] = b; out[n++] = a; out[n++] = c; }
            else       { out[n++] = a; out[n++] = b; out[n++] = c; }
        }
        break;

    case PLAT_PRIM_TRIANGLE_FAN:
        for (int i = 1; i + 1 < count; i++) {
            out[n++] = IDX(0); out[n++] = IDX(i); out[n++] = IDX(i + 1);
        }
        break;

    case PLAT_PRIM_QUADS:
        for (int q = 0; q + 3 < count; q += 4) {
            uint16_t v0 = IDX(q), v1 = IDX(q + 1), v2 = IDX(q + 2), v3 = IDX(q + 3);
            out[n++] = v0; out[n++] = v1; out[n++] = v2;
            out[n++] = v0; out[n++] = v2; out[n++] = v3;
        }
        break;

    default:
        return -1;
    }
#undef IDX
    return n;
}

int plat_mesh_split(const uint16_t* tris, int index_count, int max_chunk_vertices,
                    uint16_t* out_indices, uint16_t* out_vertex_map,
                    PlatMeshChunk* chunks, int max_chunks)
{
    if (!tris || !out_indices || !out_vertex_map || !chunks) return -1;
    if (index_count < 0 || index_count % 3 || max_chunk_vertices < 3 || max_chunks < 1) return -1;
    if (index_count == 0) return 0;
    if (max_chunk_vertices > 65536) max_chunk_vertices = 65536;

    uint32_t* stamp = (uint32_t*)calloc(65536, sizeof *stamp);   /* chunk id that last saw vertex v */
    uint16_t* local = (uint16_t*)malloc(65536 * sizeof *local);  /* v -> index within current chunk */
    if (!stamp || !local) { free(stamp); free(local); return -1; }

    uint32_t cur = 1;
    int nch = 0, vmap_n = 0;
    int chunk_first_index = 0, chunk_first_vertex = 0, chunk_vcount = 0;
    int ntri = index_count / 3;

    for (int t = 0; t < ntri; t++) {
        const uint16_t* tri = tris + 3 * t;
        int fresh = 0;
        for (int k = 0; k < 3; k++) {
            uint16_t v = tri[k];
            int dup = (k >= 1 && v == tri[0]) || (k == 2 && v == tri[1]);
            if (!dup && stamp[v] != cur) fresh++;
        }
        if (chunk_vcount + fresh > max_chunk_vertices) {
            if (nch >= max_chunks) { free(stamp); free(local); return -1; }
            chunks[nch].first_index  = chunk_first_index;
            chunks[nch].index_count  = 3 * t - chunk_first_index;
            chunks[nch].first_vertex = chunk_first_vertex;
            chunks[nch].vertex_count = chunk_vcount;
            nch++;
            cur++;
            chunk_first_index = 3 * t;
            chunk_first_vertex = vmap_n;
            chunk_vcount = 0;
        }
        for (int k = 0; k < 3; k++) {
            uint16_t v = tri[k];
            if (stamp[v] != cur) {
                stamp[v] = cur;
                local[v] = (uint16_t)chunk_vcount;
                out_vertex_map[vmap_n++] = v;
                chunk_vcount++;
            }
            out_indices[3 * t + k] = local[v];
        }
    }

    if (nch >= max_chunks) { free(stamp); free(local); return -1; }
    chunks[nch].first_index  = chunk_first_index;
    chunks[nch].index_count  = index_count - chunk_first_index;
    chunks[nch].first_vertex = chunk_first_vertex;
    chunks[nch].vertex_count = chunk_vcount;
    nch++;

    free(stamp);
    free(local);
    return nch;
}

/* ------------------------------------------------------------ repacking */
static int comp_size(PlatCompType t)
{
    switch (t) {
        case PLAT_COMP_F32: return 4;
        case PLAT_COMP_S16: return 2;
        case PLAT_COMP_S8:
        case PLAT_COMP_U8:  return 1;
        default:            return 0;
    }
}

static bool attr_ok(const PlatAttr* a, int stride)
{
    int sz = comp_size(a->type);
    if (!sz || a->count < 1 || a->count > 4) return false;
    return (int)a->offset + sz * a->count <= stride;
}

/* Read component i of an attribute as a float in "natural" units. */
static float read_comp(const uint8_t* p, const PlatAttr* a, int i)
{
    switch (a->type) {
        case PLAT_COMP_F32: { float f; memcpy(&f, p + 4 * i, 4); return f; }
        case PLAT_COMP_S16: { int16_t v; memcpy(&v, p + 2 * i, 2); return a->normalized ? (float)v / 32767.0f : (float)v; }
        case PLAT_COMP_S8:  { int8_t v = (int8_t)p[i]; return a->normalized ? (float)v / 127.0f : (float)v; }
        default:            return a->normalized ? (float)p[i] / 255.0f : (float)p[i];
    }
}

static uint8_t to_byte(float v, bool unit_range)
{
    if (unit_range) v *= 255.0f;
    if (!(v > 0.0f)) return 0;           /* also catches NaN */
    if (v >= 255.0f) return 255;
    return (uint8_t)(v + 0.5f);
}

bool plat_mesh_repack(const void* src, int vertex_count, const PlatVertexLayout* layout,
                      PlatCanonVertex* dst)
{
    if (!src || !dst || !layout || vertex_count < 0 || layout->stride == 0) return false;
    const PlatAttr* pos = &layout->attr[PLAT_ATTR_POSITION];
    const PlatAttr* uv  = &layout->attr[PLAT_ATTR_TEXCOORD0];
    const PlatAttr* uv1 = &layout->attr[PLAT_ATTR_TEXCOORD1];
    const PlatAttr* nrm = &layout->attr[PLAT_ATTR_NORMAL];
    const PlatAttr* col = &layout->attr[PLAT_ATTR_COLOR0];
    int stride = layout->stride;

    if (!pos->present || pos->normalized || !attr_ok(pos, stride)) return false;
    if (uv->present && !attr_ok(uv, stride)) return false;
    if (uv1->present && !attr_ok(uv1, stride)) return false;
    if (nrm->present && !attr_ok(nrm, stride)) return false;
    if (col->present && !attr_ok(col, stride)) return false;

    /* Colors are "unit range" (0..1 -> 0..255) when float or normalized. */
    bool col_unit = col->present && (col->type == PLAT_COMP_F32 || col->normalized);

    const uint8_t* base = (const uint8_t*)src;
    for (int v = 0; v < vertex_count; v++) {
        const uint8_t* vp = base + (size_t)v * stride;
        PlatCanonVertex* o = &dst[v];

        o->pos[0] = read_comp(vp + pos->offset, pos, 0);
        o->pos[1] = read_comp(vp + pos->offset, pos, 1 < pos->count ? 1 : 0);
        o->pos[2] = pos->count >= 3 ? read_comp(vp + pos->offset, pos, 2) : 0.0f;
        if (pos->count < 2) o->pos[1] = 0.0f;

        const PlatAttr* uvs[2] = { uv, uv1 };
        float* uvo[2] = { o->uv, o->uv1 };
        for (int t = 0; t < 2; t++) {
            uvo[t][0] = uvo[t][1] = 0.0f;
            if (!uvs[t]->present) continue;
            uvo[t][0] = read_comp(vp + uvs[t]->offset, uvs[t], 0);
            uvo[t][1] = uvs[t]->count >= 2 ? read_comp(vp + uvs[t]->offset, uvs[t], 1) : 0.0f;
        }

        {   /* normal: direction only, so S8 with a GX fraction, normalized or float all work */
            float n[3] = { 0.0f, 0.0f, 1.0f };
            if (nrm->present) {
                for (int k = 0; k < 3; k++) n[k] = k < nrm->count ? read_comp(vp + nrm->offset, nrm, k) : 0.0f;
                float len2 = n[0] * n[0] + n[1] * n[1] + n[2] * n[2];
                if (!(len2 > 1e-20f) || !isfinite(len2)) { n[0] = 0.0f; n[1] = 0.0f; n[2] = 1.0f; len2 = 1.0f; }
                float inv = 1.0f / sqrtf(len2);
                for (int k = 0; k < 3; k++) n[k] *= inv;
            }
            for (int k = 0; k < 3; k++) {
                float q = n[k] * 127.0f;
                o->normal[k] = (int8_t)(q >= 0.0f ? q + 0.5f : q - 0.5f);
            }
            o->normal[3] = 0;
        }

        for (int k = 0; k < 4; k++) o->color[k] = 255;
        if (col->present) {
            for (int k = 0; k < 4 && k < col->count; k++)
                o->color[k] = to_byte(read_comp(vp + col->offset, col, k), col_unit);
        }
    }
    return true;
}
