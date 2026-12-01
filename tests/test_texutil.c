#include "platform/texutil.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

/* Independent inverse: native index -> (x, y from bottom), by de-interleaving. */
static void unmorton(int m, int* x, int* y)
{
    *x = (m & 1) | ((m >> 1) & 2) | ((m >> 2) & 4);
    *y = ((m >> 1) & 1) | ((m >> 2) & 2) | ((m >> 3) & 4);
}

static void test_morton(void)
{
    int seen[64] = { 0 };
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++) {
            int m = plat_tex_morton8(x, y);
            CHECK(m >= 0 && m < 64);
            seen[m]++;
            int ux, uy; unmorton(m, &ux, &uy);
            CHECK(ux == x && uy == y);
        }
    for (int i = 0; i < 64; i++) CHECK(seen[i] == 1);          /* a bijection */
    /* the first few entries of the Z-order curve, spelled out */
    CHECK(plat_tex_morton8(0, 0) == 0 && plat_tex_morton8(1, 0) == 1);
    CHECK(plat_tex_morton8(0, 1) == 2 && plat_tex_morton8(1, 1) == 3);
    CHECK(plat_tex_morton8(2, 0) == 4 && plat_tex_morton8(0, 2) == 8);
    CHECK(plat_tex_morton8(4, 0) == 16 && plat_tex_morton8(0, 4) == 32);
    CHECK(plat_tex_morton8(7, 7) == 63);
}

static void test_sizes(void)
{
    CHECK(plat_tex_rgba8_bytes(8, 8) == 256);
    CHECK(plat_tex_rgba8_bytes(64, 32) == 64 * 32 * 4);
    CHECK(plat_tex_rgba8_bytes(1024, 1024) == 1024u * 1024u * 4u);
    CHECK(plat_tex_rgba8_bytes(0, 8) == 0 && plat_tex_rgba8_bytes(8, 0) == 0);
    CHECK(plat_tex_rgba8_bytes(12, 8) == 0 && plat_tex_rgba8_bytes(8, 12) == 0);
    CHECK(plat_tex_rgba8_bytes(2048, 8) == 0 && plat_tex_rgba8_bytes(-8, 8) == 0);
}

/* Every source pixel must land exactly where the documented layout says, with channels
 * reordered, checked through the independent inverse above. */
static void check_layout(int w, int h)
{
    uint8_t* src = malloc((size_t)w * h * 4);
    uint8_t* dst = malloc((size_t)w * h * 4);
    memset(dst, 0xEE, (size_t)w * h * 4);
    for (int i = 0; i < w * h; i++) {
        src[i * 4 + 0] = (uint8_t)(i * 7 + 1);
        src[i * 4 + 1] = (uint8_t)(i * 13 + 2);
        src[i * 4 + 2] = (uint8_t)(i * 29 + 3);
        src[i * 4 + 3] = (uint8_t)(i * 31 + 4);
    }
    CHECK(plat_tex_tile_rgba8(src, w, h, dst));

    int tiles_x = w / 8, covered = 0;
    for (int idx = 0; idx < w * h; idx++) {
        int tile = idx / 64, mx, my;
        unmorton(idx % 64, &mx, &my);
        int x = (tile % tiles_x) * 8 + mx;
        int row = (tile / tiles_x) * 8 + my;       /* from the bottom */
        int y = h - 1 - row;                       /* top-down source row */
        const uint8_t* s = src + ((size_t)y * w + x) * 4;
        const uint8_t* d = dst + (size_t)idx * 4;
        if (d[0] == s[3] && d[1] == s[2] && d[2] == s[1] && d[3] == s[0]) covered++;
    }
    CHECK(covered == w * h);
    free(src); free(dst);
}

static void test_tile(void)
{
    check_layout(8, 8);
    check_layout(64, 64);
    check_layout(32, 16);
    check_layout(16, 64);

    /* hand-checked corners of a 16x8 image (2 tiles wide, 1 tile tall) */
    uint8_t src[16 * 8 * 4], dst[16 * 8 * 4];
    memset(src, 0, sizeof src);
    #define PX(x, y) (src + ((y) * 16 + (x)) * 4)
    PX(0, 0)[0] = 1;  PX(0, 0)[3] = 11;        /* top-left:     R=1, A=11 */
    PX(15, 7)[1] = 2; PX(15, 7)[3] = 22;       /* bottom-right: G=2, A=22 */
    CHECK(plat_tex_tile_rgba8(src, 16, 8, dst));
    /* top-left pixel is on image row 0 = stored row 7 of tile 0, x = 0: morton(0,7) = 42 */
    CHECK(plat_tex_morton8(0, 7) == 42);
    CHECK(dst[42 * 4 + 3] == 1 && dst[42 * 4 + 0] == 11);
    /* bottom-right is stored row 0 of tile 1, x = 7: morton(7,0) = 21 -> index 64 + 21 */
    CHECK(plat_tex_morton8(7, 0) == 21);
    CHECK(dst[(64 + 21) * 4 + 2] == 2 && dst[(64 + 21) * 4 + 0] == 22);

    /* failure leaves dst alone */
    memset(dst, 0x77, sizeof dst);
    CHECK(!plat_tex_tile_rgba8(NULL, 16, 8, dst));
    CHECK(!plat_tex_tile_rgba8(src, 12, 8, dst));
    CHECK(!plat_tex_tile_rgba8(src, 16, 8, NULL));
    CHECK(dst[0] == 0x77 && dst[sizeof dst - 1] == 0x77);
}

int main(void)
{
    test_morton();
    test_sizes();
    test_tile();
    if (failures) { printf("%d failure(s)\n", failures); return 1; }
    printf("texutil: all checks passed\n");
    return 0;
}
