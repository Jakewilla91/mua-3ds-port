#include "platform/meshutil.h"
#include <stdlib.h>
#include <string.h>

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
