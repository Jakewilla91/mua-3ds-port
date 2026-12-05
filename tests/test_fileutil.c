#include "platform/fileutil.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/wait.h>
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

    /* ---- edge cases ---- */
    /* invalid arguments and paths: refused, never a crash */
    CHECK(!plat_stdio_read_all(NULL, buf, 10, &n) && n == 0);
    CHECK(!plat_stdio_read_all("", buf, 10, &n) && n == 0);
    char longpath[5000];
    memset(longpath, 'x', sizeof longpath - 1); longpath[sizeof longpath - 1] = 0;
    CHECK(!plat_stdio_read_all(longpath, buf, 10, &n) && n == 0);
    CHECK(!plat_stdio_read_all(path, NULL, 100, &n) && n == 0);                                    /* NULL buffer with room claimed */
    snprintf(path, sizeof path, "%s/empty.bin", dir);
    CHECK(plat_stdio_read_all(path, NULL, 0, &n) && n == 0);                                       /* zero-length buffer, empty file */
    snprintf(path, sizeof path, "%s/a.bin", dir);
    CHECK(!plat_stdio_read_all(path, NULL, 0, &n) && n == 100);                                    /* zero-length buffer, non-empty file */

    /* a directory is not a file */
    CHECK(!plat_stdio_read_all(dir, buf, sizeof buf, &n));
    {
        FILE* d = fopen(dir, "rb");
        if (d) { size_t sz = plat_stdio_size(d); CHECK(sz == PLAT_FILE_SIZE_ERROR); fclose(d); }
    }

    /* an unreadable file (skipped when running as root, which can read anything) */
    snprintf(path, sizeof path, "%s/noread.bin", dir);
    write_file(path, data, 100);
    chmod(path, 0000);
    if (geteuid() != 0) CHECK(!plat_stdio_read_all(path, buf, 200, &n) && n == 0);
    chmod(path, 0600);

    /* huge files: the size is reported without reading or allocating anything */
    snprintf(path, sizeof path, "%s/huge.bin", dir);
    {
        FILE* h = fopen(path, "wb");
        CHECK(h != NULL);
        if (h) {
            bool sparse = fseeko(h, (off_t)5 * 1024 * 1024 * 1024 - 1, SEEK_SET) == 0 && fputc(0, h) != EOF;
            fclose(h);
            if (sparse) {
                size_t want = 5ull * 1024 * 1024 * 1024;
                if (sizeof(size_t) >= 8) {
                    CHECK(!plat_stdio_read_all(path, buf, sizeof buf, &n) && n == want);
                    FILE* hf = fopen(path, "rb");
                    CHECK(hf && plat_stdio_size(hf) == want);
                    if (hf) fclose(hf);
                } else {
                    CHECK(!plat_stdio_read_all(path, buf, sizeof buf, &n));           /* 32-bit size_t: refused either way */
                }
            } else printf("note: no sparse files here, huge-file case skipped\n");
        }
    }

    /* streams of unknown size (a FIFO cannot seek): up to cap succeeds, one byte more is refused, never truncated */
    snprintf(path, sizeof path, "%s/fifo", dir);
    if (mkfifo(path, 0600) == 0) {
        static const size_t sizes[] = { 0, 1, 99, 100, 101, 5000 };
        static const size_t caps[]  = { 100, 100, 100, 100, 100, 5000 };
        for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
            pid_t pid = fork();
            if (pid == 0) {                                     /* the writer */
                FILE* w = fopen(path, "wb");
                if (w) { for (size_t k = 0; k < sizes[i]; k++) fputc((int)(k & 0xFF), w); fclose(w); }
                _exit(0);
            }
            uint8_t* big = (uint8_t*)calloc(1, 6000);
            size_t got = 77;
            bool ok = plat_stdio_read_all(path, big, caps[i], &got);
            if (sizes[i] <= caps[i]) {
                CHECK(ok && got == sizes[i]);
                bool same = true;
                for (size_t k = 0; k < sizes[i]; k++) same = same && big[k] == (uint8_t)(k & 0xFF);
                CHECK(same);
            } else {
                CHECK(!ok && got == caps[i] + 1);               /* refused; the size is "more than cap" */
            }
            free(big);
            int st; waitpid(pid, &st, 0);
        }
    } else printf("note: no FIFOs here, stream case skipped\n");

    /* the exact-size boundary on a real file, with a canary after the buffer: nothing is ever written past cap */
    snprintf(path, sizeof path, "%s/a.bin", dir);
    for (size_t cap = 0; cap <= 102; cap++) {
        uint8_t guard[110];
        memset(guard, 0xA5, sizeof guard);
        bool ok = plat_stdio_read_all(path, guard, cap, &n);
        CHECK(ok == (cap >= 100));
        bool intact = true;
        for (size_t k = cap; k < sizeof guard; k++) intact = intact && guard[k] == 0xA5;
        CHECK(intact);
        CHECK(n == 100 || (ok && n == 100));
    }

    /* the size query on a file that grows after the call is simply the size at that moment */
    {
        snprintf(path, sizeof path, "%s/grow.bin", dir);
        write_file(path, data, 10);
        FILE* g = fopen(path, "rb");
        CHECK(g && plat_stdio_size(g) == 10);
        FILE* a = fopen(path, "ab");
        if (a) { fwrite(data, 1, 50, a); fclose(a); }
        CHECK(g && plat_stdio_size(g) == 60);
        if (g) fclose(g);
    }

    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    if (system(cmd) != 0) printf("note: could not remove %s\n", dir);
    printf(fails ? "%d failure(s)\n" : "fileutil: all passed\n", fails);
    return fails != 0;
}
