#ifndef LEVEL_H
#define LEVEL_H
/* Per-level memory lifecycle.
 *
 * One level is active at a time. level_begin() creates the level's arena (platform/arena.h) and a baseline of the
 * memory counters (platform/membudget.h); everything the level owns is allocated through this module, and level_end()
 * releases ALL of it at once and says what was left over:
 *
 *   level_begin(3, 2 * 1024 * 1024);
 *   Actor* a = PLAT_ARENA_NEW(level_arena(), Actor);            // gone at level_end, no free needed
 *   PlatTexture t = level_texture_create(...);                  // destroyed at level_end if still alive
 *   ... play ...
 *   LevelReport r = level_end();                                // r.clean == false: something leaked, see the fields
 *
 * What counts as a leak: after level_end destroyed the tracked textures/meshes and the arena, the linear-heap / VRAM
 * counters must be back at the baseline taken at level_begin. Textures or meshes created in the level with plat_gfx_*
 * directly (not through level_*_create) and not destroyed show up there (leaked_bytes). Memory on the C heap outside the
 * arena is not tracked.
 *
 * Failure behavior: level_begin returns false if a level is already active or the arena cannot be created (nothing is
 * left active). level_*_create return NONE when no level is active, the tracking table is full, or the backend refuses
 * (the usual "resource failed" path). Never aborts. Not thread-safe. */
#include "platform/arena.h"
#include "platform/gfx.h"
#include <stdbool.h>
#include <stddef.h>

#define LEVEL_MAX_TRACKED 128            /* textures and meshes each */

typedef struct {
    bool     ran;                        /* false: level_end without an active level (everything else zero) */
    int      id;
    size_t   arena_cap, arena_peak;      /* bytes */
    unsigned arena_allocs, arena_failed; /* failed > 0: the arena was too small for what the level asked */
    size_t   arena_failed_bytes;         /* how much too small, at least */
    unsigned textures_created, meshes_created;
    unsigned textures_freed_at_end, meshes_freed_at_end;   /* still alive at level_end (the level did not free them itself) */
    unsigned refused;                    /* creations refused: table full, no level, or the backend said no */
    unsigned bad_destroys;               /* level_*_destroy of a handle this level does not own */
    size_t   gpu_peak_linear, gpu_peak_vram;   /* peak of the pools while the level ran (includes resources that were already loaded) */
    size_t   leaked_bytes;               /* counters above the baseline after everything was released */
    bool     clean;                      /* leaked_bytes == 0 and no bad destroys */
} LevelReport;

bool        level_begin(int id, size_t arena_bytes);
bool        level_active(void);
int         level_id(void);              /* -1 when none */
PlatArena*  level_arena(void);           /* NULL when none */

PlatTexture level_texture_create(const void* data, int w, int h, PlatTexFormat fmt, const PlatSampler* sampler);
PlatMesh    level_mesh_create(const void* vertices, int vertex_count, const PlatVertexLayout* layout,
                              const uint16_t* indices, int index_count, PlatPrimitive prim);
bool        level_texture_destroy(PlatTexture t);   /* early release; false if this level does not own it */
bool        level_mesh_destroy(PlatMesh m);

/* Releases everything and logs one line (arena + peaks). Safe to call with no level active. */
LevelReport level_end(void);

#endif
