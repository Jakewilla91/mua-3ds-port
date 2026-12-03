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

/* ---- vertex repacking ----
 * The 3DS backend draws every mesh from one fixed vertex format so a single
 * attribute setup and shader serve them all. */
#define PLAT_CANON_VERTEX_BYTES 36
typedef struct {
    float   pos[3];       /* offset 0 */
    float   uv[2];        /* offset 12; texture coordinate set 0, GX convention (v = 0 at the top) */
    float   uv1[2];       /* offset 20; set 1, same convention */
    uint8_t color[4];     /* offset 28, RGBA, 0..255 */
    int8_t  normal[4];    /* offset 32, unit normal * 127 in xyz, w = 0 */
} PlatCanonVertex;        /* exactly PLAT_CANON_VERTEX_BYTES, no padding */

/* Convert vertex_count vertices from `layout` into PlatCanonVertex.
 *
 *   position   required; 2 components get z = 0; 3 or 4 components use xyz.
 *   texcoord0/1 optional; missing -> (0, 0). Texture coordinates stay in the GX convention
 *              (v = 0 at the TOP of the image): the 3DS wants v = 0 at the bottom, but that flip
 *              happens in the vertex shader AFTER the texture matrix (so the matrix sees GX
 *              coordinates). A missing second component reads as 0.
 *   normal     optional; any component type/scale: the direction is normalized and stored as
 *              signed bytes (x127). Missing, zero-length or non-finite -> (0, 0, 1).
 *   color0     optional; missing -> opaque white; 3 components get alpha 255.
 *
 * Component types: F32 as is; S16/S8/U8 are taken as raw integers, or scaled to
 * 0..1 (unsigned) / -1..1 (signed) when `normalized` is set. Colors end up as
 * bytes: float and normalized values are clamped to 0..1 and rounded, raw
 * integers are clamped to 0..255. Position must not be normalized (rejected).
 *
 * dst needs vertex_count * PLAT_CANON_VERTEX_BYTES bytes. Returns false on a
 * missing/invalid position, bad component counts (1..4), an attribute that does
 * not fit inside the stride, or NULL pointers. dst is not written on failure. */
bool plat_mesh_repack(const void* src, int vertex_count, const PlatVertexLayout* layout,
                      PlatCanonVertex* dst);

#endif /* PLATFORM_MESHUTIL_H */
