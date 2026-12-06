/* Arena allocator: alignment, overflow, marks, reset, poisoning, statistics. */
#include "platform/arena.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static void test_basic(void)
{
    PlatArena a;
    CHECK(plat_arena_create(&a, 1024));
    uint8_t* p = (uint8_t*)plat_arena_alloc(&a, 10, 1);
    uint32_t* q = (uint32_t*)plat_arena_alloc(&a, 4, 4);
    uint64_t* r = (uint64_t*)plat_arena_alloc(&a, 8, 16);
    CHECK(p && q && r);
    CHECK(((uintptr_t)q & 3) == 0 && ((uintptr_t)r & 15) == 0);
    CHECK(q >= (uint32_t*)(p + 10) && (uint8_t*)r >= (uint8_t*)(q + 1));
    CHECK(a.allocs == 3 && a.used >= 22 && a.peak == a.used);
    CHECK(a.padding == a.used - 22);
    *q = 7; *r = 9; memset(p, 1, 10);                       /* all writable (ASan checks the bounds) */
    plat_arena_destroy(&a);
    CHECK(a.base == NULL && a.cap == 0);
    plat_arena_destroy(&a);                                 /* twice is fine */
}

static void test_zero_and_array(void)
{
    PlatArena a;
    CHECK(plat_arena_create(&a, 256));
    a.poison = false;                                       /* dirty the block through the arena: zeroing must be real */
    memset(plat_arena_alloc(&a, a.cap, 1), 0x55, a.cap);
    plat_arena_reset(&a);
    typedef struct { int x; double d; char c; } T;
    T* t = PLAT_ARENA_NEW(&a, T);
    CHECK(t && t->x == 0 && t->d == 0 && t->c == 0 && ((uintptr_t)t % _Alignof(T)) == 0);
    int* arr = PLAT_ARENA_ARRAY(&a, int, 16);
    CHECK(arr);
    for (int i = 0; arr && i < 16; i++) CHECK(arr[i] == 0);
    unsigned failed = a.failed;
    CHECK(plat_arena_alloc_array(&a, (size_t)-1 / 2, 4, 4) == NULL);          /* count * size wraps */
    CHECK(plat_arena_alloc_array(&a, (size_t)-1, (size_t)-1, 1) == NULL);
    CHECK(a.failed == failed + 2);
    CHECK(plat_arena_alloc_array(&a, 0, 4, 4) != NULL);                       /* empty array is fine */
    char* s = plat_arena_strdup(&a, "hello");
    CHECK(s && strcmp(s, "hello") == 0);
    CHECK(plat_arena_strdup(&a, NULL) == NULL);
    plat_arena_destroy(&a);
}

static void test_full_and_bad_args(void)
{
    PlatArena a;
    CHECK(plat_arena_create(&a, 64));
    CHECK(plat_arena_alloc(&a, 64, 1) != NULL);
    CHECK(plat_arena_remaining(&a) == 0);
    unsigned f = a.failed;
    CHECK(plat_arena_alloc(&a, 1, 1) == NULL && a.failed == f + 1 && a.failed_bytes == 1);
    CHECK(plat_arena_alloc(&a, (size_t)-1, 1) == NULL);                       /* huge */
    CHECK(plat_arena_alloc(&a, (size_t)-8, 8) == NULL);
    CHECK(a.used == 64);                                                      /* nothing consumed by failures */
    plat_arena_reset(&a);
    CHECK(plat_arena_alloc(&a, 8, 3) == NULL);                                /* alignment not a power of two */
    CHECK(plat_arena_alloc(&a, 8, 0) != NULL);                                /* 0 = no alignment need */
    CHECK(plat_arena_alloc(&a, 0, 1) != NULL);                                /* size 0 is valid */
    CHECK(a.used == 8);
    /* alignment padding that does not fit is a failure, not a wrap */
    plat_arena_reset(&a);
    CHECK(plat_arena_alloc(&a, 63, 1) != NULL);
    CHECK(plat_arena_alloc(&a, 1, 64) == NULL || ((uintptr_t)a.base + 63) % 64 == 0);
    plat_arena_destroy(&a);

    PlatArena e;                                                              /* empty / failed create */
    CHECK(!plat_arena_create(&e, 0));
    CHECK(plat_arena_alloc(&e, 1, 1) == NULL && e.failed == 1);
    plat_arena_destroy(&e);
    PlatArena z;
    memset(&z, 0, sizeof z);
    plat_arena_destroy(&z);
}

static void test_caller_buffer(void)
{
    uint8_t buf[200];
    PlatArena a;
    plat_arena_init(&a, buf + 1, 100);                                        /* deliberately misaligned start */
    uint32_t* p = (uint32_t*)plat_arena_alloc(&a, 4, 4);
    CHECK(p && ((uintptr_t)p & 3) == 0 && (uint8_t*)p >= buf + 1 && (uint8_t*)p + 4 <= buf + 101);
    void* big = plat_arena_alloc(&a, 100, 1);
    CHECK(big == NULL);                                                       /* the pad left too little */
    plat_arena_destroy(&a);                                                   /* must not free the caller's buffer */
    CHECK(a.base == NULL);
    plat_arena_init(&a, NULL, 50);                                            /* NULL buffer = no memory */
    CHECK(a.cap == 0 && plat_arena_alloc(&a, 1, 1) == NULL);
}

static void test_marks(void)
{
    PlatArena a;
    CHECK(plat_arena_create(&a, 256));
    CHECK(plat_arena_alloc(&a, 16, 1));
    PlatArenaMark m1 = plat_arena_mark(&a);
    uint8_t* x = (uint8_t*)plat_arena_alloc(&a, 32, 1);
    PlatArenaMark m2 = plat_arena_mark(&a);
    CHECK(plat_arena_alloc(&a, 32, 1));
    CHECK(x && a.used == 80);
    CHECK(plat_arena_rewind(&a, m2) && a.used == 48);
    CHECK(plat_arena_rewind(&a, m1) && a.used == 16);
    CHECK(a.peak == 80);                                                      /* peak stays */
    CHECK(!plat_arena_rewind(&a, m2) && a.bad_rewinds == 1 && a.used == 16);  /* beyond the top now */
    CHECK(plat_arena_alloc(&a, 64, 1));                                       /* top is above m2 again, m2 is stale-but-in-range */
    CHECK(plat_arena_rewind(&a, m2));                                         /* documented: stack discipline is the caller's job */
    PlatArenaMark old = plat_arena_mark(&a);
    plat_arena_reset(&a);
    CHECK(a.used == 0 && a.resets == 1);
    CHECK(plat_arena_alloc(&a, 200, 1));
    CHECK(!plat_arena_rewind(&a, old) && a.used == 200);                      /* from before the reset: refused */
    plat_arena_reset_peak(&a);
    CHECK(a.peak == 200);
    plat_arena_destroy(&a);
}

static void test_poison(void)
{
    uint8_t buf[64];
    PlatArena a;
    plat_arena_init(&a, buf, sizeof buf);
#if defined(__SANITIZE_ADDRESS__)
    /* freed bytes are ASan-poisoned: do not read them here; check the pattern only without ASan */
    plat_arena_destroy(&a);
    (void)buf;
#else
    uint8_t* p = (uint8_t*)plat_arena_alloc(&a, 16, 1);
    memset(p, 0x11, 16);
    plat_arena_reset(&a);
    for (int i = 0; i < 16; i++) CHECK(buf[i] == 0xDD);
    a.poison = false;
    p = (uint8_t*)plat_arena_alloc(&a, 16, 1);
    memset(p, 0x22, 16);
    plat_arena_reset(&a);
    for (int i = 0; i < 16; i++) CHECK(buf[i] == 0x22);                       /* poisoning off: untouched */
    plat_arena_destroy(&a);
#endif
}

static void test_level_cycle(void)
{
    /* a level loop: allocate a lot, reset, repeat; usage and peak are the same every time, no growth */
    PlatArena a;
    CHECK(plat_arena_create(&a, 64 * 1024));
    for (int level = 0; level < 20; level++) {
        for (int i = 0; i < 500; i++) CHECK(plat_arena_alloc(&a, 16 + (size_t)(i % 7), 8));
        CHECK(a.used > 0 && a.failed == 0);
        plat_arena_reset(&a);
        CHECK(a.used == 0);
    }
    CHECK(a.resets == 20 && a.allocs == 10000);
    char rep[256];
    size_t n = plat_arena_format_report(&a, "level", rep, sizeof rep);
    CHECK(n > 0 && strncmp(rep, "level: ", 7) == 0 && strstr(rep, "20 resets"));
    char tiny[8];
    n = plat_arena_format_report(&a, "level", tiny, sizeof tiny);
    CHECK(n == 7 && tiny[7] == 0);                                            /* truncated, terminated */
    CHECK(plat_arena_format_report(&a, NULL, tiny, 0) == 0);
    plat_arena_destroy(&a);
}

int main(void)
{
    test_basic();
    test_zero_and_array();
    test_full_and_bad_args();
    test_caller_buffer();
    test_marks();
    test_poison();
    test_level_cycle();
    if (fails) { printf("%d failure(s)\n", fails); return 1; }
    printf("arena: all passed\n");
    return 0;
}
