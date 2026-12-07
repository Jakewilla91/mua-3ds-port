/* Save files: slot names, the container, crash-safe writing and recovery. Runs in a scratch directory. */
#include "platform/savefile.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static char dir[128], path[200], tmp[210], bak[210];

static void put(const char* p, const void* d, size_t n) { FILE* f = fopen(p, "wb"); if (f) { fwrite(d, 1, n, f); fclose(f); } }
static bool exists(const char* p) { FILE* f = fopen(p, "rb"); if (f) fclose(f); return f != NULL; }
static size_t fsize(const char* p) { FILE* f = fopen(p, "rb"); if (!f) return (size_t)-1; fseek(f, 0, SEEK_END); long n = ftell(f); fclose(f); return (size_t)n; }
static char legacy_p[220];
static void wipe(void) { remove(path); remove(tmp); remove(bak); remove(legacy_p); }

static bool rd(const char* expect, size_t n)
{
    unsigned char buf[256];
    size_t got = 0;
    return plat_savefile_read(path, buf, sizeof buf, &got) && got == n && (n == 0 || memcmp(buf, expect, n) == 0);
}

static void test_slots(void)
{
    CHECK(plat_save_slot_valid("netpad") && plat_save_slot_valid("slot_1-A") && plat_save_slot_valid("x"));
    CHECK(!plat_save_slot_valid(NULL) && !plat_save_slot_valid(""));
    CHECK(!plat_save_slot_valid("../x") && !plat_save_slot_valid("a/b") && !plat_save_slot_valid("a\\b"));
    CHECK(!plat_save_slot_valid("a.b") && !plat_save_slot_valid("a b") && !plat_save_slot_valid("sdmc:/x"));
    CHECK(!plat_save_slot_valid("a\n") && !plat_save_slot_valid("é"));
    char s[64];
    memset(s, 'a', 32); s[32] = 0; CHECK(plat_save_slot_valid(s));
    s[32] = 'a'; s[33] = 0;        CHECK(!plat_save_slot_valid(s));
    char out[32];
    CHECK(plat_savefile_path(out, sizeof out, "save_", "one") && strcmp(out, "save_one.bin") == 0);
    CHECK(!plat_savefile_path(out, sizeof out, "save_", "../one") && out[0] == 0);
    CHECK(!plat_savefile_path(out, 8, "save_", "one") && out[0] == 0);          /* does not fit */
    CHECK(!plat_savefile_path(out, 0, "save_", "one"));
}

static bool rd_raw(const char* expect, size_t n)
{
    unsigned char buf[256];
    size_t got = 0;
    return plat_savefile_read_ex(path, buf, sizeof buf, &got, PLAT_SAVE_ALLOW_RAW) && got == n && (n == 0 || memcmp(buf, expect, n) == 0);
}

static void test_container(void)
{
    CHECK(plat_crc32("123456789", 9) == 0xCBF43926u);                            /* the standard check value */
    uint8_t f[64]; size_t n;
    CHECK(plat_save_encode("hello", 5, f, sizeof f, &n) && n == PLAT_SAVE_HEADER_BYTES + 5);
    const void* p; size_t pn;
    CHECK(plat_save_decode(f, n, &p, &pn) == PLAT_SAVE_OK && pn == 5 && memcmp(p, "hello", 5) == 0);
    for (size_t i = 0; i < n; i++) {                                               /* any single flipped bit is caught */
        uint8_t g[64]; memcpy(g, f, n); g[i] ^= 0x10;
        PlatSaveDecode d = plat_save_decode(g, n, &p, &pn);
        CHECK(d == PLAT_SAVE_CORRUPT);                                             /* including the magic: damaged, NOT "legacy" */
    }
    for (size_t cut = 1; cut < n; cut++) CHECK(plat_save_decode(f, cut, &p, &pn) == PLAT_SAVE_CORRUPT);   /* truncation, even to 1 byte */
    uint8_t longer[80]; memcpy(longer, f, n); longer[n] = 0;
    CHECK(plat_save_decode(longer, n + 1, &p, &pn) == PLAT_SAVE_CORRUPT);          /* trailing junk */
    CHECK(plat_save_decode("raw!", 4, &p, &pn) == PLAT_SAVE_LEGACY && pn == 4);
    CHECK(plat_save_decode("ab", 2, &p, &pn) == PLAT_SAVE_LEGACY && pn == 2);
    CHECK(plat_save_decode("", 0, &p, &pn) == PLAT_SAVE_LEGACY && pn == 0);
    CHECK(!plat_save_encode("x", 1, f, PLAT_SAVE_HEADER_BYTES, &n));               /* too small */
    CHECK(!plat_save_encode("x", PLAT_SAVE_MAX_PAYLOAD + 1, f, sizeof f, &n));
    CHECK(plat_save_encode(NULL, 0, f, sizeof f, &n) && n == PLAT_SAVE_HEADER_BYTES);
    uint8_t v2[PLAT_SAVE_HEADER_BYTES]; size_t vn;
    plat_save_encode(NULL, 0, v2, sizeof v2, &vn); v2[4] = 2;
    CHECK(plat_save_decode(v2, vn, &p, &pn) == PLAT_SAVE_CORRUPT);                 /* unknown version */
}

static void test_write_read(void)
{
    wipe();
    CHECK(!plat_savefile_read(path, (char[4]){0}, 4, NULL));                       /* missing */
    CHECK(plat_savefile_write(path, "one", 3) && rd("one", 3));
    CHECK(!exists(tmp) && !exists(bak));                                           /* nothing left behind */
    CHECK(plat_savefile_write(path, "second!", 7) && rd("second!", 7) && !exists(tmp) && !exists(bak));
    CHECK(plat_savefile_write(path, "", 0) && rd("", 0));                          /* zero-length save */
    size_t got = 99; char small[2];
    CHECK(plat_savefile_write(path, "toolong", 7));
    CHECK(!plat_savefile_read(path, small, sizeof small, &got) && got == 7);       /* larger than cap, never truncated */
    CHECK(!plat_savefile_write(NULL, "x", 1) && !plat_savefile_write(path, NULL, 1));
    CHECK(!plat_savefile_write(path, "x", PLAT_SAVE_MAX_PAYLOAD + 1));
    char* big = calloc(1, 100000);
    CHECK(plat_savefile_write(path, big, 100000) && fsize(path) == 100000 + PLAT_SAVE_HEADER_BYTES);
    free(big);
}

/* Finding: a damaged magic must not turn a damaged save into "legacy data". */
static void test_damaged_magic_is_not_legacy(void)
{
    uint8_t f[64]; size_t n;
    CHECK(plat_save_encode("payload-bytes", 13, f, sizeof f, &n));
    const void* p; size_t pn;
    /* every value of every magic byte, and every pair of magic bytes damaged at once */
    for (int pos = 0; pos < 4; pos++)
        for (int v = 0; v < 256; v++) {
            uint8_t g[64]; memcpy(g, f, n); g[pos] = (uint8_t)v;
            if (v == f[pos]) continue;
            CHECK(plat_save_decode(g, n, &p, &pn) == PLAT_SAVE_CORRUPT);
        }
    uint32_t r = 12345;
    for (int k = 0; k < 5000; k++) {                                              /* the whole magic randomised */
        uint8_t g[64]; memcpy(g, f, n);
        for (int i = 0; i < 4; i++) { r = r * 1664525u + 1013904223u; g[i] = (uint8_t)(r >> 24); }
        if (memcmp(g, "MUAS", 4) == 0) continue;
        CHECK(plat_save_decode(g, n, &p, &pn) == PLAT_SAVE_CORRUPT);              /* the intact length field gives it away */
    }
    /* files that really are raw are still raw: text configs, short files, binary junk */
    const char* texts[] = { "role=host\nport=4950\n", "# netpad\nrole=client\nhost=192.168.1.20\nplayer=2\n", "role=off\n", "x", "ab", "abc", "raw!" };
    for (size_t i = 0; i < sizeof texts / sizeof *texts; i++) CHECK(plat_save_decode(texts[i], strlen(texts[i]), &p, &pn) == PLAT_SAVE_LEGACY);
    int raw_as_container = 0;
    for (int k = 0; k < 100000; k++) {                                            /* random raw files: mistaken for a container only very rarely */
        uint8_t g[40];
        size_t len = 16 + (size_t)(k % 24);
        for (size_t i = 0; i < len; i++) { r = r * 1664525u + 1013904223u; g[i] = (uint8_t)(r >> 24); }
        if (plat_save_decode(g, len, &p, &pn) == PLAT_SAVE_CORRUPT) raw_as_container++;
    }
    printf("random raw files classified as damaged containers: %d of 100000\n", raw_as_container);
    CHECK(raw_as_container < 100);                                                 /* expected about 1 */
}

/* A damaged-magic main file with a good backup: the backup is used, not the damaged file passed on as data. */
static void test_damaged_main_uses_backup(void)
{
    wipe();
    uint8_t good[64], bad[64]; size_t n;
    plat_save_encode("good", 4, good, sizeof good, &n);
    memcpy(bad, good, n); bad[1] ^= 0x04;                                           /* one bit of the magic */
    put(path, bad, n); put(bak, good, n);
    CHECK(rd("good", 4));
    CHECK(rd_raw("good", 4));                                                       /* also where raw files are allowed */
    wipe();
    put(path, bad, n);                                                              /* damaged and no backup: nothing, not garbage */
    CHECK(!rd("", 0) && !rd_raw("", 0));
    unsigned char buf[64]; size_t got = 99;
    CHECK(!plat_savefile_read(path, buf, sizeof buf, &got) && got == 0);
    /* a write over a damaged-magic file does not keep it as the backup, and succeeds with and without rename-replace */
    for (int mode = 0; mode < 2; mode++) {
        plat_savefile_test_rename_noreplace(mode == 1);
        wipe();
        put(path, bad, n);
        CHECK(plat_savefile_write(path, "fresh", 5) && rd("fresh", 5) && !exists(bak) && !exists(tmp));
    }
    plat_savefile_test_rename_noreplace(false);
    wipe();
}

static void test_raw_policy(void)
{
    CHECK(plat_save_slot_allows_raw("netpad"));
    CHECK(!plat_save_slot_allows_raw("slot1") && !plat_save_slot_allows_raw("netpad2") && !plat_save_slot_allows_raw("Netpad"));
    CHECK(!plat_save_slot_allows_raw(NULL) && !plat_save_slot_allows_raw("") && !plat_save_slot_allows_raw("../netpad"));
    wipe();
    put(path, "role=off\n", 9);
    CHECK(!rd("role=off\n", 9) && rd_raw("role=off\n", 9));
    wipe();
}

static void test_import_raw(void)
{
    wipe();
    CHECK(plat_savefile_import_raw(path, 11) == PLAT_IMPORT_NOTHING);               /* no file */
    put(path, "legacy data", 11);
    CHECK(plat_savefile_import_raw(path, 12) == PLAT_IMPORT_REFUSED && fsize(path) == 11 && !exists(legacy_p));   /* wrong size: untouched */
    CHECK(plat_savefile_import_raw(path, 0) == PLAT_IMPORT_REFUSED);
    CHECK(plat_savefile_import_raw(NULL, 11) == PLAT_IMPORT_FAILED);
    CHECK(plat_savefile_import_raw(path, 11) == PLAT_IMPORT_DONE);
    CHECK(rd("legacy data", 11) && fsize(path) == PLAT_SAVE_HEADER_BYTES + 11);     /* now a container, strict-readable */
    CHECK(fsize(legacy_p) == 11 && !exists(tmp) && !exists(bak));                   /* the original is kept */
    unsigned char keep[16]; FILE* fp = fopen(legacy_p, "rb"); CHECK(fp && fread(keep, 1, 11, fp) == 11 && memcmp(keep, "legacy data", 11) == 0); if (fp) fclose(fp);
    CHECK(plat_savefile_import_raw(path, 11) == PLAT_IMPORT_NOTHING);               /* already migrated */

    /* a damaged container is never imported as if it were raw data */
    wipe();
    uint8_t good[64], bad[64]; size_t n;
    plat_save_encode("0123456789a", 11, good, sizeof good, &n);                     /* 27 bytes */
    memcpy(bad, good, n); bad[2] ^= 0x01;
    put(path, bad, n);
    CHECK(plat_savefile_import_raw(path, n) == PLAT_IMPORT_REFUSED && !exists(legacy_p) && fsize(path) == n);
    memset(bad, 0xFF, 4);                                                           /* magic destroyed entirely: the length field gives it away */
    memcpy(bad + 4, good + 4, n - 4);
    put(path, bad, n);
    CHECK(plat_savefile_import_raw(path, n) == PLAT_IMPORT_REFUSED);

    /* the .legacy copy cannot be made: FAILED, and the original is untouched */
    wipe();
    put(path, "legacy data", 11);
    CHECK(mkdir(legacy_p, 0700) == 0);
    CHECK(plat_savefile_import_raw(path, 11) == PLAT_IMPORT_FAILED && fsize(path) == 11 && !rd("", 0));
    CHECK(rmdir(legacy_p) == 0);
    wipe();
}

static void test_recovery(void)
{
    wipe();
    /* a raw file is not a save for a strict slot, readable where raw is allowed, and replaced by the next write */
    put(path, "legacy data", 11);
    CHECK(!rd("legacy data", 11));
    CHECK(rd_raw("legacy data", 11));
    CHECK(plat_savefile_write(path, "new", 3) && rd("new", 3) && fsize(path) == PLAT_SAVE_HEADER_BYTES + 3);

    /* a corrupt main file falls back to the backup */
    wipe();
    uint8_t good[64], bad[64]; size_t n;
    plat_save_encode("good", 4, good, sizeof good, &n);
    memcpy(bad, good, n); bad[n - 1] ^= 1;
    put(path, bad, n); put(bak, good, n);
    CHECK(rd("good", 4));
    put(bak, bad, n);
    CHECK(!plat_savefile_read(path, (char[8]){0}, 8, NULL));                       /* both bad: no answer, not garbage */

    /* power loss between the two renames: main missing, backup and finished tmp present */
    wipe();
    put(bak, good, n); put(tmp, good, n);
    CHECK(rd("good", 4));
    /* power loss while writing the tmp file: a half tmp never matters */
    wipe();
    plat_savefile_write(path, "keep", 4);
    put(tmp, good, n / 2);
    CHECK(rd("keep", 4));
    CHECK(plat_savefile_write(path, "next", 4) && rd("next", 4) && !exists(tmp));   /* and is cleaned by the next write */

    /* a valid-but-too-big main file is not answered with an older backup */
    wipe();
    put(path, good, n); put(bak, good, n);
    plat_save_encode("tiny", 4, good, sizeof good, &n); put(bak, good, n);
    char s2[2]; size_t got;
    CHECK(!plat_savefile_read(path, s2, 2, &got));
}

static void test_noreplace_rename(void)
{
    wipe();
    plat_savefile_test_rename_noreplace(true);                                     /* like the 3DS SD card */
    CHECK(plat_savefile_write(path, "a", 1) && rd("a", 1));                        /* first write: nothing to replace */
    CHECK(plat_savefile_write(path, "bb", 2) && rd("bb", 2) && !exists(tmp) && !exists(bak));
    CHECK(plat_savefile_write(path, "ccc", 3) && rd("ccc", 3) && !exists(tmp) && !exists(bak));
    put(path, "xx", 2);                                                            /* a corrupt-looking? no: legacy, still valid */
    CHECK(plat_savefile_write(path, "dddd", 4) && rd("dddd", 4) && !exists(bak));
    uint8_t good[64], bad[64]; size_t n;                                           /* corrupt main is replaced, not kept */
    plat_save_encode("g", 1, good, sizeof good, &n); memcpy(bad, good, n); bad[n - 1] ^= 1;
    put(path, bad, n);
    CHECK(plat_savefile_write(path, "eeeee", 5) && rd("eeeee", 5) && !exists(bak) && !exists(tmp));
    plat_savefile_test_rename_noreplace(false);
}

/* The final rename fails (the save path is a directory that has something in it): the write reports failure, leaves no
 * temp file behind, and does not touch what is at the path. */
static void test_rename_failure(void)
{
    wipe();
    CHECK(mkdir(path, 0700) == 0);
    char inner[300];
    snprintf(inner, sizeof inner, "%s/keep.txt", path);
    put(inner, "k", 1);
    CHECK(!plat_savefile_write(path, "data", 4));
    CHECK(!exists(tmp));
    CHECK(exists(inner));
    plat_savefile_test_rename_noreplace(true);                                     /* the same with SD-card rename semantics */
    CHECK(!plat_savefile_write(path, "data", 4));
    CHECK(!exists(tmp) && exists(inner));
    plat_savefile_test_rename_noreplace(false);
    CHECK(remove(inner) == 0 && rmdir(path) == 0);
    wipe();
    CHECK(plat_savefile_write(path, "after", 5) && rd("after", 5));                /* and the slot is usable again */
}

int main(void)
{
    snprintf(dir, sizeof dir, "/tmp/mua_savetest_%d", (int)getpid());
    if (mkdir(dir, 0700) != 0) { printf("cannot make %s\n", dir); return 1; }
    snprintf(path, sizeof path, "%s/slot.bin", dir);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    snprintf(bak, sizeof bak, "%s.bak", path);
    snprintf(legacy_p, sizeof legacy_p, "%s.legacy", path);
    test_slots();
    test_container();
    test_write_read();
    test_damaged_magic_is_not_legacy();
    test_damaged_main_uses_backup();
    test_raw_policy();
    test_import_raw();
    test_recovery();
    test_noreplace_rename();
    test_rename_failure();
    wipe();
    rmdir(dir);
    printf(fails ? "%d failure(s)\n" : "savefile: all passed\n", fails);
    return fails != 0;
}
