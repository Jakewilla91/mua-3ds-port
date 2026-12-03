#include "platform/fileutil.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static void write_file(const char* path, const void* d, size_t n) { FILE* f = fopen(path, "wb"); if (n) fwrite(d, 1, n, f); fclose(f); }

int main(void)
{
    char dir[] = "/tmp/fileutil_XXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    char path[300];
    snprintf(path, sizeof path, "%s/a.bin", dir);
    uint8_t data[100], buf[200];
    for (int i = 0; i < 100; i++) data[i] = (uint8_t)(i * 7 + 1);
    write_file(path, data, 100);
    size_t n = 99;

    CHECK(plat_stdio_read_all(path, buf, 200, &n) && n == 100 && memcmp(buf, data, 100) == 0);     /* roomy buffer */
    memset(buf, 0, sizeof buf);
    CHECK(plat_stdio_read_all(path, buf, 100, &n) && n == 100 && memcmp(buf, data, 100) == 0);     /* exact fit */
    CHECK(!plat_stdio_read_all(path, buf, 99, &n) && n == 100);                                    /* one byte short: refused, size reported */
    CHECK(!plat_stdio_read_all(path, buf, 0, &n) && n == 100);
    CHECK(!plat_stdio_read_all("/tmp/definitely/not/here.bin", buf, 10, &n) && n == 0);            /* missing */
    CHECK(plat_stdio_read_all(path, buf, 200, NULL));                                              /* out_n is optional */

    snprintf(path, sizeof path, "%s/empty.bin", dir);
    write_file(path, NULL, 0);
    CHECK(plat_stdio_read_all(path, buf, 10, &n) && n == 0);                                       /* empty file is a success */
    CHECK(plat_stdio_read_all(path, buf, 0, &n) && n == 0);

    /* size: position restored, errors reported */
    snprintf(path, sizeof path, "%s/a.bin", dir);
    FILE* f = fopen(path, "rb");
    fseek(f, 37, SEEK_SET);
    CHECK(plat_stdio_size(f) == 100 && ftell(f) == 37);
    fclose(f);
    CHECK(plat_stdio_size(NULL) == PLAT_FILE_SIZE_ERROR);
    char cmd[400];
    snprintf(cmd, sizeof cmd, "cat '%s'", path);
    FILE* p = popen(cmd, "r");                                                                    /* a pipe cannot seek */
    CHECK(p != NULL);
    if (p) { CHECK(plat_stdio_size(p) == PLAT_FILE_SIZE_ERROR); pclose(p); }

    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    if (system(cmd) != 0) printf("note: could not remove %s\n", dir);
    printf(fails ? "%d failure(s)\n" : "fileutil: all passed\n", fails);
    return fails != 0;
}
