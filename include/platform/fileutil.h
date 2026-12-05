#ifndef PLATFORM_FILEUTIL_H
#define PLATFORM_FILEUTIL_H

/* stdio helpers shared by the host and 3DS file/save functions (src/platform/common/fileutil.c). */
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

#define PLAT_FILE_SIZE_ERROR ((size_t)-1)

/* Size of an open regular file; the read position is restored. PLAT_FILE_SIZE_ERROR if the stream cannot
 * seek or tell (pipes), or is not a regular file (directory) or the size does not fit a size_t. (An empty file is 0.) */
size_t plat_stdio_size(FILE* fp);

/* Read a whole file into dst.
 *   true   the complete file was read; *out_n = its size (may be 0)
 *   false  missing/unreadable file (*out_n = 0), or the file is LARGER than cap: nothing is
 *          reported as read, *out_n = the file's size when it can be told (otherwise cap + 1),
 *          and dst contents are unspecified. A save is never silently truncated. */
bool plat_stdio_read_all(const char* path, void* dst, size_t cap, size_t* out_n);

#endif
