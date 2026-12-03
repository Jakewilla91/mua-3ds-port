#include "platform/fileutil.h"
#include <limits.h>

size_t plat_stdio_size(FILE* fp)
{
    if (!fp) return PLAT_FILE_SIZE_ERROR;
    long cur = ftell(fp);
    if (cur < 0) return PLAT_FILE_SIZE_ERROR;
    if (fseek(fp, 0, SEEK_END) != 0) return PLAT_FILE_SIZE_ERROR;
    long end = ftell(fp);
    if (fseek(fp, cur, SEEK_SET) != 0) return PLAT_FILE_SIZE_ERROR;   /* failed to restore: do not trust anything */
    if (end < 0 || (unsigned long)end > (unsigned long)((size_t)-2)) return PLAT_FILE_SIZE_ERROR;
    return (size_t)end;
}

bool plat_stdio_read_all(const char* path, void* dst, size_t cap, size_t* out_n)
{
    if (out_n) *out_n = 0;
    FILE* fp = fopen(path, "rb");
    if (!fp) return false;
    size_t size = plat_stdio_size(fp);
    bool ok = false;
    if (size != PLAT_FILE_SIZE_ERROR) {
        if (size <= cap) {
            size_t r = size ? fread(dst, 1, size, fp) : 0;
            ok = r == size && !ferror(fp);
            if (ok && out_n) *out_n = r;
        } else if (out_n) *out_n = size;
    } else {
        /* cannot tell the size: read up to cap, then see whether anything is left */
        size_t r = cap ? fread(dst, 1, cap, fp) : 0;
        if (ferror(fp)) { fclose(fp); return false; }
        if (fgetc(fp) == EOF) { ok = !ferror(fp); if (ok && out_n) *out_n = r; }
        else if (out_n) *out_n = cap + 1;
    }
    fclose(fp);
    return ok;
}
