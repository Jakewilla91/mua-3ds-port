#ifndef PLATFORM_MEMBUDGET_H
#define PLATFORM_MEMBUDGET_H
/* Memory-budget accounting shared by the host and 3DS backends (src/platform/common/membudget.c).
 *
 * Every graphics and audio allocation that lives in the 3DS's scarce linear heap or VRAM is booked here by category:
 * bytes now, peak, number of allocations and frees, refusals. Optional per-pool budgets make an allocation fail the way
 * a full heap would, so the failure paths can be tested on the host, and `plat_mem_balanced()` after teardown is a leak
 * check. Sizes are what was ASKED for (texture/mesh/sound payloads, render target pixels + depth), not allocator
 * overhead or page rounding; the 3DS report prints the real free space next to them.
 *
 * Booked: textures, meshes (vertex + index data), audio (sound data, stream chunk buffers), render targets (VRAM).
 * Not booked: the C heap, command buffers, the DSP/GSP/romfs system allocations, and the vertex shader. */
#include "platform/gfx.h"
#include <stdbool.h>
#include <stddef.h>

typedef enum { PLAT_MEM_TEXTURE, PLAT_MEM_MESH, PLAT_MEM_AUDIO, PLAT_MEM_TARGET, PLAT_MEM_COUNT } PlatMemCat;
typedef enum { PLAT_POOL_LINEAR, PLAT_POOL_VRAM, PLAT_POOL_COUNT } PlatMemPool;

PlatMemPool plat_mem_pool_of(PlatMemCat c);            /* TEXTURE, MESH, AUDIO -> linear; TARGET -> VRAM */
const char* plat_mem_cat_name(PlatMemCat c);
const char* plat_mem_pool_name(PlatMemPool p);

/* Book `bytes` before allocating. False = over the pool's budget (counted as a refusal); the caller must fail the
 * allocation and must NOT release. If the real allocation then fails, call plat_mem_release with the same size. */
bool plat_mem_acquire(PlatMemCat c, size_t bytes);
void plat_mem_release(PlatMemCat c, size_t bytes);     /* releasing more than is booked is counted, not applied */

/* Pool budget in bytes; 0 = unlimited (the default). */
void plat_mem_set_budget(PlatMemPool p, size_t bytes);

typedef struct { size_t cur, peak; unsigned allocs, frees, refused; } PlatMemCatStats;
typedef struct { size_t cur, peak, budget; unsigned refused; } PlatMemPoolStats;
typedef struct {
    PlatMemCatStats  cat[PLAT_MEM_COUNT];
    PlatMemPoolStats pool[PLAT_POOL_COUNT];
    unsigned bad_releases;                             /* releases of more than was booked: a bookkeeping bug */
} PlatMemStats;
void plat_mem_get_stats(PlatMemStats* out);

void plat_mem_reset_peaks(void);                       /* peak := current, for measuring one level or scene */
void plat_mem_reset(void);                             /* everything to zero, budgets off (tests) */
bool plat_mem_balanced(void);                          /* nothing booked in any category */

/* Writes the report as lines ("linear: now 1.2 MB, peak ... "), returns bytes written (truncating at cap). */
size_t plat_mem_format_report(char* out, size_t cap);
void plat_mem_log_report(const char* label);           /* the same through plat_log (defined by each platform backend; the 3DS one adds the
                                                        * system's real free linear/VRAM space) */

/* Payload bytes of a w x h texture of this format (level 0, no mipmaps). ETC1 blocks are 4x4, so tiny sizes round up. */
size_t plat_tex_bytes(PlatTexFormat fmt, int w, int h);

#endif
