#ifndef PLATFORM_MESHUTIL_H
#define PLATFORM_MESHUTIL_H

/* Mesh helpers shared by every backend (src/platform/common/meshutil.c).
 *
 * The 3DS GPU draws triangle lists (and strips); it has no quads or fans, and
 * GX has all of them. These helpers convert primitive streams to triangle
 * lists, and split big meshes into chunks with a bounded number of vertices
 * (for example to respect shader-uniform limits on skinned meshes).
 *
 * Indices are u16 throughout. Every function returns -1 on invalid input and
 * never writes past the capacities it is given.
 */

#include "platform/gfx.h"

/* Largest number of indices plat_mesh_triangulate can emit for `count` input
 * indices (or vertices, when indices are NULL). -1 if prim is not triangle-based
 * (lines and points cannot be turned into triangles). */
int plat_mesh_max_triangle_indices(PlatPrimitive prim, int count);

/* Convert a primitive stream to a triangle list, keeping winding consistent.
 *
 *   indices == NULL  -> treated as the sequence 0..count-1 (count <= 65536)
 *   TRIANGLES        -> copied (a trailing partial triangle is dropped)
 *   TRIANGLE_STRIP   -> alternate winding fixed up; degenerate triangles
 *                       (repeated index, used as strip restarts) are dropped
 *   TRIANGLE_FAN     -> (v0, vi, vi+1)
 *   QUADS            -> (v0,v1,v2) (v0,v2,v3) per quad; trailing partial dropped
 *
 * out_cap must be >= plat_mesh_max_triangle_indices(prim, count).
 * Returns the number of indices written (a multiple of 3), or -1. */
int plat_mesh_triangulate(PlatPrimitive prim, const uint16_t* indices, int count,
                          uint16_t* out, int out_cap);

typedef struct {
    int first_index;     /* offset into the split index output */
    int index_count;     /* multiple of 3 */
    int first_vertex;    /* offset into the vertex map output */
    int vertex_count;    /* unique vertices used by this chunk */
} PlatMeshChunk;

/* Split a triangle list into chunks that each use at most max_chunk_vertices
 * unique vertices (>= 3). Triangle order is preserved.
 *
 *   out_indices     index_count entries: chunk-local indices (0..vertex_count-1)
 *   out_vertex_map  index_count entries (worst case): for chunk c, entries
 *                   [first_vertex, first_vertex + vertex_count) hold the ORIGINAL
 *                   vertex index of each local index, so vertex data can be
 *                   re-gathered per chunk
 *   chunks          up to max_chunks descriptors
 *
 * Returns the number of chunks, or -1 (bad arguments, index_count not a multiple
 * of 3, max_chunks too small, or out of memory). */
int plat_mesh_split(const uint16_t* tris, int index_count, int max_chunk_vertices,
                    uint16_t* out_indices, uint16_t* out_vertex_map,
                    PlatMeshChunk* chunks, int max_chunks);

#endif /* PLATFORM_MESHUTIL_H */
