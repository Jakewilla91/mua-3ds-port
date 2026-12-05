#include "platform/savefile.h"
#include "platform/fileutil.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool g_noreplace;
void plat_savefile_test_rename_noreplace(bool on) { g_noreplace = on; }

bool plat_save_slot_valid(const char* s)
{
    if (!s) return false;
    size_t n = 0;
    for (; s[n]; n++) {
        char c = s[n];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok || n >= PLAT_SAVE_SLOT_MAX) return false;
    }
    return n > 0;
}

bool plat_savefile_path(char* out, size_t cap, const char* prefix, const char* slot)
{
    if (out && cap) out[0] = 0;
    if (!out || !cap || !prefix || !plat_save_slot_valid(slot)) return false;
    int w = snprintf(out, cap, "%s%s.bin", prefix, slot);
    if (w < 0 || (size_t)w >= cap) { out[0] = 0; return false; }
    return true;
}

uint32_t plat_crc32(const void* data, size_t n)
{
    const uint8_t* p = (const uint8_t*)data;
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}

static void put32(uint8_t* d, uint32_t v) { d[0] = (uint8_t)v; d[1] = (uint8_t)(v >> 8); d[2] = (uint8_t)(v >> 16); d[3] = (uint8_t)(v >> 24); }
static uint32_t get32(const uint8_t* d) { return d[0] | ((uint32_t)d[1] << 8) | ((uint32_t)d[2] << 16) | ((uint32_t)d[3] << 24); }

bool plat_save_encode(const void* payload, size_t n, void* out, size_t cap, size_t* out_n)
{
    if (out_n) *out_n = 0;
    if ((!payload && n) || !out || n > PLAT_SAVE_MAX_PAYLOAD || cap < PLAT_SAVE_HEADER_BYTES + n) return false;
    uint8_t* o = (uint8_t*)out;
    memcpy(o, "MUAS", 4);
    o[4] = 1; o[5] = 0; o[6] = 0; o[7] = 0;
    put32(o + 8, (uint32_t)n);
    put32(o + 12, plat_crc32(payload, n));
    if (n) memcpy(o + PLAT_SAVE_HEADER_BYTES, payload, n);
    if (out_n) *out_n = PLAT_SAVE_HEADER_BYTES + n;
    return true;
}

PlatSaveDecode plat_save_decode(const void* file, size_t file_n, const void** payload, size_t* n)
{
    const uint8_t* f = (const uint8_t*)file;
    if (file_n < 4 || memcmp(f, "MUAS", 4) != 0) { *payload = file; *n = file_n; return PLAT_SAVE_LEGACY; }
    if (file_n < PLAT_SAVE_HEADER_BYTES || f[4] != 1 || f[5] != 0 || f[6] != 0 || f[7] != 0) return PLAT_SAVE_CORRUPT;
    uint32_t len = get32(f + 8);
    if (len > PLAT_SAVE_MAX_PAYLOAD || file_n != PLAT_SAVE_HEADER_BYTES + (size_t)len) return PLAT_SAVE_CORRUPT;
    if (plat_crc32(f + PLAT_SAVE_HEADER_BYTES, len) != get32(f + 12)) return PLAT_SAVE_CORRUPT;
    *payload = f + PLAT_SAVE_HEADER_BYTES; *n = len;
    return PLAT_SAVE_OK;
}

#define SAVE_PATH_MAX 300

static bool derived(char* out, const char* path, const char* ext)
{
    int w = snprintf(out, SAVE_PATH_MAX, "%s%s", path, ext);
    return w > 0 && w < SAVE_PATH_MAX;
}

/* Read a whole file into a new buffer. NULL if missing or unreadable. */
static uint8_t* slurp(const char* path, size_t* n)
{
    FILE* fp = fopen(path, "rb");
    if (!fp) return NULL;
    size_t size = plat_stdio_size(fp);
    uint8_t* b = NULL;
    if (size != PLAT_FILE_SIZE_ERROR && size <= PLAT_SAVE_MAX_PAYLOAD + PLAT_SAVE_HEADER_BYTES) {
        b = (uint8_t*)malloc(size ? size : 1);
        if (b && size && fread(b, 1, size, fp) != size) { free(b); b = NULL; }
        if (b) *n = size;
    }
    fclose(fp);
    return b;
}

static bool file_valid(const char* path)
{
    size_t n = 0;
    uint8_t* b = slurp(path, &n);
    if (!b) return false;
    const void* p; size_t pn;
    bool ok = plat_save_decode(b, n, &p, &pn) != PLAT_SAVE_CORRUPT;
    free(b);
    return ok;
}

static int do_rename(const char* from, const char* to)
{
    if (g_noreplace) { FILE* t = fopen(to, "rb"); if (t) { fclose(t); return -1; } }
    return rename(from, to);
}

bool plat_savefile_write(const char* path, const void* data, size_t n)
{
    char tmp[SAVE_PATH_MAX], bak[SAVE_PATH_MAX];
    if (!path || !derived(tmp, path, ".tmp") || !derived(bak, path, ".bak")) return false;
    if (n > PLAT_SAVE_MAX_PAYLOAD || (!data && n)) return false;

    size_t total = 0;
    uint8_t* buf = (uint8_t*)malloc(PLAT_SAVE_HEADER_BYTES + n);
    if (!buf || !plat_save_encode(data, n, buf, PLAT_SAVE_HEADER_BYTES + n, &total)) { free(buf); return false; }

    /* 1. the complete new file next to the old one */
    FILE* fp = fopen(tmp, "wb");
    bool ok = fp != NULL;
    if (fp) {
        ok = fwrite(buf, 1, total, fp) == total;
        ok = fflush(fp) == 0 && ok;
        ok = fclose(fp) == 0 && ok;
    }
    free(buf);
    /* 2. read it back: a short or damaged write must never replace a good save */
    size_t rn = 0; const void* rp; size_t rpn;
    uint8_t* back = ok ? slurp(tmp, &rn) : NULL;
    ok = back && plat_save_decode(back, rn, &rp, &rpn) == PLAT_SAVE_OK && rpn == n && (n == 0 || memcmp(rp, data, n) == 0);
    free(back);
    if (!ok) { remove(tmp); return false; }

    /* 3. swap. First try to replace in one step (POSIX); where rename will not replace, move the old file to .bak. */
    if (do_rename(tmp, path) == 0) { remove(bak); return true; }
    bool had_old = false;
    if (file_valid(path)) {
        remove(bak);
        if (rename(path, bak) != 0) { remove(tmp); return false; }
        had_old = true;
    } else {
        remove(path);                       /* a corrupt main file is not worth keeping */
    }
    if (do_rename(tmp, path) != 0) {
        if (had_old) rename(bak, path);      /* put the old one back */
        remove(tmp);
        return false;
    }
    remove(bak);
    return true;
}

static bool read_one(const char* path, void* dst, size_t cap, size_t* out_n, bool* too_big)
{
    size_t n = 0;
    uint8_t* b = slurp(path, &n);
    if (!b) return false;
    const void* p; size_t pn;
    bool ok = false;
    if (plat_save_decode(b, n, &p, &pn) != PLAT_SAVE_CORRUPT) {
        if (pn <= cap) { if (pn) memcpy(dst, p, pn); if (out_n) *out_n = pn; ok = true; }
        else { if (out_n) *out_n = pn; *too_big = true; }
    }
    free(b);
    return ok;
}

bool plat_savefile_read(const char* path, void* dst, size_t cap, size_t* out_n)
{
    if (out_n) *out_n = 0;
    char bak[SAVE_PATH_MAX];
    if (!path || !derived(bak, path, ".bak") || (!dst && cap)) return false;
    bool too_big = false;
    if (read_one(path, dst, cap, out_n, &too_big)) return true;
    if (too_big) return false;               /* a valid save that does not fit: do not answer with an older one */
    return read_one(bak, dst, cap, out_n, &too_big);
}
