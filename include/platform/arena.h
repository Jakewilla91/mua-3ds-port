#ifndef PLATFORM_ARENA_H
#define PLATFORM_ARENA_H
/* Arena (bump) allocator for per-level memory (src/platform/common/arena.c).
 *
 * Everything a level needs (actors, scripts, lookup tables, scratch lists) is allocated from one block and thrown away
 * together when the level ends: no per-object free, no fragmentation, no leaks across levels, and the 3DS's small heap
 * is used the same way every run. It does NOT hold textures, meshes or sounds: those live in the linear heap / VRAM and
 * are booked in platform/membudget.h.
 *
 *   PlatArena level;
 *   plat_arena_create(&level, 6 * 1024 * 1024);          // once, or per level
 *   Actor* a = PLAT_ARENA_NEW(&level, Actor);             // zeroed
 *   int* ids = PLAT_ARENA_ARRAY(&level, int, 256);        // zeroed, overflow checked
 *   PlatArenaMark m = plat_arena_mark(&level);            // nested scope (a cutscene, a loading step)
 *   ... scratch allocations ...
 *   plat_arena_rewind(&level, m);                         // frees everything after the mark
 *   plat_arena_reset(&level);                             // level over: frees everything
 *
 * Rules:
 *  - Allocation never aborts. When the block is full the call returns NULL, nothing is consumed, and `failed` counts it:
 *    callers must handle NULL (the 3DS has no spare memory to hide a failure in). A request that overflows size_t is a
 *    failure, not a wrap-around.
 *  - Pointers die at reset / rewind. With poisoning on (the default) the freed bytes are overwritten with 0xDD, and in
 *    an AddressSanitizer build they are also poisoned, so a use after reset is a crash on the host instead of a quiet
 *    corruption on the console.
 *  - Marks follow stack discipline. Rewinding to a mark that is older than another live mark invalidates that one;
 *    a mark from before a reset, or beyond the current top, is refused (counted in `bad_rewinds`), the arena is unchanged.
 *  - Not thread-safe; one arena per thread or one lock outside.
 *  - Destroying an arena frees only a block it created itself; a block handed to plat_arena_init stays the caller's. */
#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint8_t* base;
    size_t   cap, used, peak;      /* bytes: size of the block, in use now, highest use since create / reset_peak */
    bool     owns;                 /* base came from plat_arena_create */
    bool     poison;               /* overwrite freed bytes with 0xDD (default on; it costs a memset per reset) */
    uint32_t epoch;                /* bumped by every reset; marks from an older epoch are refused */
    unsigned allocs, failed;       /* successful / refused allocations */
    unsigned resets, bad_rewinds;
    size_t   failed_bytes;         /* total bytes asked for by refused allocations: how much too small the block was */
    size_t   padding;              /* bytes spent on alignment */
} PlatArena;

typedef struct { size_t used; uint32_t epoch; } PlatArenaMark;

/* Allocate a block of `cap` bytes from the C heap. False (arena left empty and safe to use: every allocation fails) if
 * cap is 0 or the heap is full. */
bool plat_arena_create(PlatArena* a, size_t cap);
/* Use caller memory (not freed by destroy). buf may be NULL only with cap 0. */
void plat_arena_init(PlatArena* a, void* buf, size_t cap);
void plat_arena_destroy(PlatArena* a);              /* safe on a zeroed or already destroyed arena */

/* align must be a power of two (0 means 1). Returns NULL when it does not fit, and for a bad alignment. size 0 returns a
 * valid, non-dereferenceable pointer. Memory is NOT cleared by plat_arena_alloc. */
void* plat_arena_alloc(PlatArena* a, size_t size, size_t align);
void* plat_arena_alloc_zero(PlatArena* a, size_t size, size_t align);
/* count * size with overflow check, zeroed. */
void* plat_arena_alloc_array(PlatArena* a, size_t count, size_t size, size_t align);
char* plat_arena_strdup(PlatArena* a, const char* s);   /* NULL if s is NULL or it does not fit */

#define PLAT_ARENA_NEW(a, T)          ((T*)plat_arena_alloc_zero((a), sizeof(T), _Alignof(T)))
#define PLAT_ARENA_ARRAY(a, T, n)     ((T*)plat_arena_alloc_array((a), (n), sizeof(T), _Alignof(T)))

PlatArenaMark plat_arena_mark(const PlatArena* a);
bool plat_arena_rewind(PlatArena* a, PlatArenaMark m);  /* false = refused (stale or beyond the top); nothing changes */
void plat_arena_reset(PlatArena* a);                    /* frees everything; keeps the block; bumps the epoch */

size_t plat_arena_remaining(const PlatArena* a);        /* bytes left, ignoring alignment of the next request */
void plat_arena_reset_peak(PlatArena* a);               /* peak := used, to measure one level */
/* One line: "level: 1.20 MB of 6.00 MB used, peak 3.10 MB, 4210 allocs, 0 failed ...". Returns bytes written (truncated at cap). */
size_t plat_arena_format_report(const PlatArena* a, const char* name, char* out, size_t cap);

#endif
