#include "platform/arena.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__SANITIZE_ADDRESS__)
#include <sanitizer/asan_interface.h>
#define ARENA_POISON(p, n)   ASAN_POISON_MEMORY_REGION((p), (n))
#define ARENA_UNPOISON(p, n) ASAN_UNPOISON_MEMORY_REGION((p), (n))
#else
#define ARENA_POISON(p, n)   ((void)(p), (void)(n))
#define ARENA_UNPOISON(p, n) ((void)(p), (void)(n))
#endif

void plat_arena_init(PlatArena* a, void* buf, size_t cap)
{
    memset(a, 0, sizeof *a);
    a->poison = true;
    if (!buf) cap = 0;
    a->base = (uint8_t*)buf;
    a->cap = cap;
    ARENA_POISON(a->base, a->cap);       /* nothing is allocated yet */
}

bool plat_arena_create(PlatArena* a, size_t cap)
{
    plat_arena_init(a, NULL, 0);
    if (cap == 0) return false;
    uint8_t* p = (uint8_t*)malloc(cap);
    if (!p) return false;
    a->base = p; a->cap = cap; a->owns = true;
    ARENA_POISON(a->base, a->cap);
    return true;
}

void plat_arena_destroy(PlatArena* a)
{
    if (a->base) ARENA_UNPOISON(a->base, a->cap);
    if (a->owns) free(a->base);
    memset(a, 0, sizeof *a);
}

static void release_range(PlatArena* a, size_t from, size_t to)
{
    if (to <= from) return;
    if (a->poison) { ARENA_UNPOISON(a->base + from, to - from); memset(a->base + from, 0xDD, to - from); }
    ARENA_POISON(a->base + from, to - from);
}

void* plat_arena_alloc(PlatArena* a, size_t size, size_t align)
{
    if (align == 0) align = 1;
    if (align & (align - 1)) { a->failed++; return NULL; }                   /* not a power of two */
    if (!a->base && a->cap == 0) { a->failed++; a->failed_bytes += size; return NULL; }
    /* address-based alignment, so a caller buffer that is itself unaligned still hands out aligned pointers */
    uintptr_t cur = (uintptr_t)a->base + a->used;
    size_t pad = (size_t)(((cur + (align - 1)) & ~(uintptr_t)(align - 1)) - cur);
    size_t room = a->cap - a->used;
    if (pad > room || size > room - pad) { a->failed++; a->failed_bytes += size; return NULL; }
    uint8_t* p = a->base + a->used + pad;
    if (size == 0) return p;
    a->used += pad + size;
    a->padding += pad;
    if (a->used > a->peak) a->peak = a->used;
    a->allocs++;
    ARENA_UNPOISON(p, size);
    return p;
}

void* plat_arena_alloc_zero(PlatArena* a, size_t size, size_t align)
{
    void* p = plat_arena_alloc(a, size, align);
    if (p && size) memset(p, 0, size);
    return p;
}

void* plat_arena_alloc_array(PlatArena* a, size_t count, size_t size, size_t align)
{
    if (size && count > (size_t)-1 / size) { a->failed++; return NULL; }     /* count * size would wrap */
    return plat_arena_alloc_zero(a, count * size, align);
}

char* plat_arena_strdup(PlatArena* a, const char* s)
{
    if (!s) return NULL;
    size_t n = strlen(s) + 1;
    char* p = (char*)plat_arena_alloc(a, n, 1);
    if (p) memcpy(p, s, n);
    return p;
}

PlatArenaMark plat_arena_mark(const PlatArena* a)
{
    PlatArenaMark m = { a->used, a->epoch };
    return m;
}

bool plat_arena_rewind(PlatArena* a, PlatArenaMark m)
{
    if (m.epoch != a->epoch || m.used > a->used) { a->bad_rewinds++; return false; }
    release_range(a, m.used, a->used);
    a->used = m.used;
    return true;
}

void plat_arena_reset(PlatArena* a)
{
    release_range(a, 0, a->used);
    a->used = 0;
    a->epoch++;
    a->resets++;
}

size_t plat_arena_remaining(const PlatArena* a) { return a->cap - a->used; }
void plat_arena_reset_peak(PlatArena* a) { a->peak = a->used; }

static void human(char* out, size_t cap, size_t b)
{
    if (b >= 1024u * 1024u) snprintf(out, cap, "%.2f MB", (double)b / (1024.0 * 1024.0));
    else if (b >= 1024u) snprintf(out, cap, "%.1f KB", (double)b / 1024.0);
    else snprintf(out, cap, "%zu B", b);
}

size_t plat_arena_format_report(const PlatArena* a, const char* name, char* out, size_t cap)
{
    if (!cap) return 0;
    char u[32], c[32], p[32], f[32];
    human(u, sizeof u, a->used); human(c, sizeof c, a->cap); human(p, sizeof p, a->peak); human(f, sizeof f, a->failed_bytes);
    int n = snprintf(out, cap, "%s: %s of %s used, peak %s, %u allocs, %u failed (%s asked), %u resets, %zu B padding%s",
                     name ? name : "arena", u, c, p, a->allocs, a->failed, f, a->resets, a->padding,
                     a->bad_rewinds ? ", BAD REWINDS" : "");
    if (n < 0) { out[0] = 0; return 0; }
    return (size_t)n < cap ? (size_t)n : cap - 1;
}
