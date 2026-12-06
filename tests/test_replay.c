/* Replay recording, file format, damage handling, comparison. */
#include "net/replay.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static uint32_t rs = 12345;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }

static LsInput rand_input(void)
{
    LsInput in;
    memset(&in, 0, sizeof in);
    in.held = rnd() & 0x0FFFu;
    in.lx = (int8_t)((int)(rnd() % 255) - 127); in.ly = (int8_t)((int)(rnd() % 255) - 127);
    in.rx = (int8_t)((int)(rnd() % 255) - 127); in.ry = (int8_t)((int)(rnd() % 255) - 127);
    if (rnd() % 3 == 0) { in.touch = 1; in.tx = (uint16_t)(rnd() % 320); in.ty = (uint16_t)(rnd() % 240); }
    return in;
}

static bool make(Replay* r, int players, int delay, uint32_t frames)
{
    if (!replay_init(r, players, delay, 30, frames)) return false;
    for (uint32_t i = 0; i < frames; i++) {
        LsInput in[LS_MAX_PLAYERS];
        for (int p = 0; p < players; p++) in[p] = rand_input();
        bool h = i % 30 == 0;
        if (!replay_add(r, in, h, h ? rnd() : 0)) return false;
    }
    return true;
}

static void test_init_and_add(void)
{
    Replay r;
    CHECK(!replay_init(&r, 1, 0, 0, 10) && r.f == NULL);
    CHECK(!replay_init(&r, 5, 0, 0, 10));
    CHECK(!replay_init(&r, 2, -1, 0, 10));
    CHECK(!replay_init(&r, 2, LS_MAX_DELAY + 1, 0, 10));
    CHECK(!replay_init(&r, 2, 0, 0, 0));
    CHECK(!replay_init(&r, 2, 0, 0, REPLAY_MAX_FRAMES + 1));
    replay_free(&r);                                                  /* after a failed init: safe */
    CHECK(replay_init(&r, 2, 3, 30, 2));
    LsInput in[2] = { rand_input(), rand_input() };
    CHECK(replay_add(&r, in, true, 77) && replay_add(&r, in, false, 99));
    CHECK(!replay_add(&r, in, false, 0) && r.frames == 2);           /* full */
    CHECK(r.f[1].hash == 0);                                          /* no hash: not stored */
    replay_free(&r);
    replay_free(&r);
    CHECK(!replay_add(&r, in, false, 0));                             /* freed: refuses */
}

static void test_roundtrip(void)
{
    for (int players = 2; players <= 4; players++) {
        Replay a, b;
        CHECK(make(&a, players, players, 200));
        size_t need = replay_encoded_size(&a), n = 0;
        uint8_t* buf = (uint8_t*)malloc(need);
        CHECK(!replay_encode(&a, buf, need - 1, &n));                 /* too small */
        CHECK(replay_encode(&a, buf, need, &n) && n == need);
        CHECK(replay_decode(buf, n, &b) == REPLAY_OK);
        CHECK(b.players == players && b.delay == players && b.frames == 200 && b.hash_interval == 30);
        uint32_t at;
        CHECK(replay_same(&a, &b, 200, &at));
        uint8_t* buf2 = (uint8_t*)malloc(need);
        size_t n2 = 0;
        CHECK(replay_encode(&b, buf2, need, &n2) && n2 == n && memcmp(buf, buf2, n) == 0);   /* encode(decode(x)) == x */
        free(buf2);
        replay_free(&b);
        free(buf);
        replay_free(&a);
    }
}

static void test_damage(void)
{
    Replay a, b;
    CHECK(make(&a, 3, 2, 60));
    size_t n = replay_encoded_size(&a);
    uint8_t* buf = (uint8_t*)malloc(n);
    CHECK(replay_encode(&a, buf, n, &n));

    /* every truncation is refused (never OK, never a crash) */
    for (size_t k = 0; k < n; k++) CHECK(replay_decode(buf, k, &b) != REPLAY_OK && b.f == NULL);
    /* every single-bit flip is refused: header, inputs, hashes and the CRC itself are all covered */
    int accepted = 0;
    for (size_t i = 0; i < n; i++)
        for (int bit = 0; bit < 8; bit++) {
            buf[i] ^= (uint8_t)(1u << bit);
            ReplayStatus s = replay_decode(buf, n, &b);
            if (s == REPLAY_OK) { accepted++; replay_free(&b); } else CHECK(b.f == NULL);
            buf[i] ^= (uint8_t)(1u << bit);
        }
    CHECK(accepted == 0);
    /* trailing garbage */
    uint8_t* more = (uint8_t*)malloc(n + 4);
    memcpy(more, buf, n); memset(more + n, 0, 4);
    CHECK(replay_decode(more, n + 4, &b) != REPLAY_OK);
    free(more);
    /* wrong magic and version */
    buf[0] = 'X'; CHECK(replay_decode(buf, n, &b) == REPLAY_BAD_MAGIC); buf[0] = 'M';
    buf[4] = 2;   CHECK(replay_decode(buf, n, &b) == REPLAY_BAD_VERSION); buf[4] = 1;
    CHECK(replay_decode(buf, n, &b) == REPLAY_OK); replay_free(&b);
    CHECK(replay_decode(buf, 0, &b) == REPLAY_BAD_MAGIC);
    free(buf);
    replay_free(&a);
}

/* A header that promises a huge frame count in a tiny file must not allocate it (and must say truncated). */
static void test_lying_header(void)
{
    uint8_t f[64];
    memset(f, 0, sizeof f);
    memcpy(f, "MUAR", 4); f[4] = 1; f[6] = 2; f[7] = 0;
    f[12] = 0xFF; f[13] = 0xFF; f[14] = 0x3F; f[15] = 0x00;           /* 4,194,303 frames: just under the limit */
    Replay r;
    CHECK(replay_decode(f, sizeof f, &r) == REPLAY_TRUNCATED && r.f == NULL);
    f[15] = 0xFF;                                                      /* over the limit */
    CHECK(replay_decode(f, sizeof f, &r) == REPLAY_BAD_HEADER);
    f[12] = f[13] = f[14] = f[15] = 0;                                 /* zero frames */
    CHECK(replay_decode(f, sizeof f, &r) == REPLAY_BAD_HEADER);
}

static void test_invalid_input_values(void)
{
    /* a well-formed file (valid CRC) holding a value no pad can produce is still refused */
    Replay a, b;
    CHECK(replay_init(&a, 2, 0, 0, 1));
    LsInput in[2]; memset(in, 0, sizeof in);
    in[1].held = 0x8000u;                                              /* unknown button bits */
    CHECK(replay_add(&a, in, false, 0));
    size_t n = replay_encoded_size(&a);
    uint8_t* buf = (uint8_t*)malloc(n);
    CHECK(replay_encode(&a, buf, n, &n));
    CHECK(replay_decode(buf, n, &b) == REPLAY_CORRUPT && b.f == NULL);
    free(buf);
    replay_free(&a);
}

static void test_playback_matches_live_derivation(void)
{
    Replay r;
    CHECK(replay_init(&r, 2, 0, 0, 3));
    LsInput f0[2], f1[2], f2[2];
    memset(f0, 0, sizeof f0); memset(f1, 0, sizeof f1); memset(f2, 0, sizeof f2);
    f0[0].held = 0x1; f1[0].held = 0x3; f2[0].held = 0x2;
    f1[1].touch = 1; f1[1].tx = 10; f1[1].ty = 20;
    f0[0].lx = 127; f0[0].ly = -127;
    CHECK(replay_add(&r, f0, false, 0) && replay_add(&r, f1, false, 0) && replay_add(&r, f2, false, 0));
    PlatInput in;
    CHECK(replay_input(&r, 0, 0, &in) && in.held == 1 && in.down == 1 && in.lstick_x == 1.0f && in.lstick_y == -1.0f);
    CHECK(replay_input(&r, 1, 0, &in) && in.held == 3 && in.down == 2);          /* only the newly pressed bit */
    CHECK(replay_input(&r, 2, 0, &in) && in.held == 2 && in.down == 0);
    CHECK(replay_input(&r, 1, 1, &in) && in.touch_down && in.touch_x == 10 && in.touch_y == 20);
    CHECK(!replay_input(&r, 3, 0, &in) && in.held == 0);
    CHECK(!replay_input(&r, 0, 2, &in) && !replay_input(&r, 0, -1, &in));
    replay_free(&r);
}

static void test_compare(void)
{
    Replay a, b;
    CHECK(make(&a, 2, 1, 100));
    CHECK(replay_init(&b, 2, 1, 30, 100));
    for (uint32_t i = 0; i < 100; i++) CHECK(replay_add(&b, a.f[i].in, a.f[i].has_hash, a.f[i].hash));
    uint32_t at = 99;
    CHECK(replay_same(&a, &b, 100, &at));
    b.f[57].in[1].lx ^= 1;
    CHECK(!replay_same(&a, &b, 100, &at) && at == 57);
    CHECK(replay_same(&a, &b, 57, &at));                               /* before the difference */
    b.f[57].in[1].lx ^= 1;
    b.f[60].hash ^= 1;                                                 /* frame 60 has a hash */
    CHECK(!replay_same(&a, &b, 100, &at) && at == 60);
    b.f[60].hash ^= 1;
    CHECK(!replay_same(&a, &b, 101, &at) && at == 100);                /* past the end counts as different */

    /* divergence of a re-run against the recorded hashes */
    uint32_t own[100];
    for (uint32_t i = 0; i < 100; i++) own[i] = a.f[i].has_hash ? a.f[i].hash : 0xDEADBEEFu;   /* frames without a recorded hash are not compared */
    CHECK(replay_first_divergence(&a, own, 100, &at));
    own[90] ^= 4;
    CHECK(!replay_first_divergence(&a, own, 100, &at) && at == 90);
    own[30] ^= 1;
    CHECK(!replay_first_divergence(&a, own, 100, &at) && at == 30);
    CHECK(replay_first_divergence(&a, own, 30, &at));                  /* a shorter run is checked only as far as it got */
    own[91] ^= 4; own[90] ^= 4; own[30] ^= 1;
    replay_free(&a); replay_free(&b);
}

/* The conversion from the live pad to the network form (lockstep_input_from_plat) is what every machine feeds the session:
 * wrong clamping here is a desync or a stuck stick. */
static void test_input_conversion(void)
{
    PlatInput in;
    LsInput o;
    memset(&in, 0, sizeof in);
    in.held = 0xFFFFFFFFu;                                          /* bits beyond the 12 real buttons are dropped */
    lockstep_input_from_plat(&in, &o);
    CHECK(o.held == 0x0FFFu && o.lx == 0 && o.ly == 0 && o.touch == 0 && o.tx == 0 && o.ty == 0);

    float vals[]    = { 0.0f, 1.0f, -1.0f, 0.5f, -0.5f, 2.0f, -2.0f, 1e30f, -1e30f, 0.0039f };
    int   expect[]  = { 0,    127,  -127,  64,   -64,   127,  -127,  127,   -127,   0 };   /* never -128: it is not a valid wire value */
    for (size_t i = 0; i < sizeof vals / sizeof *vals; i++) {
        memset(&in, 0, sizeof in);
        in.lstick_x = vals[i]; in.lstick_y = -vals[i]; in.rstick_x = vals[i]; in.rstick_y = vals[i];
        lockstep_input_from_plat(&in, &o);
        CHECK(o.lx == expect[i] && o.ly == -expect[i] && o.rx == expect[i] && o.ry == expect[i]);
        uint8_t wire[LS_INPUT_BYTES];
        LsInput back;
        lockstep_input_encode(wire, &o);
        CHECK(lockstep_input_decode(wire, &back) && back.lx == o.lx);          /* everything it produces is a valid wire value */
    }
    memset(&in, 0, sizeof in);
    in.lstick_x = NAN; in.lstick_y = INFINITY; in.rstick_x = -INFINITY; in.rstick_y = 0.0f;
    lockstep_input_from_plat(&in, &o);
    CHECK(o.lx == 0 && o.ly == 127 && o.rx == -127 && o.ry == 0);               /* NaN is neutral, infinities clamp */

    memset(&in, 0, sizeof in);                                      /* touch: coordinates are clamped onto the screen */
    in.touch_down = true; in.touch_x = -5; in.touch_y = 9999;
    lockstep_input_from_plat(&in, &o);
    CHECK(o.touch == 1 && o.tx == 0 && o.ty == 239);
    in.touch_x = 400; in.touch_y = 100;
    lockstep_input_from_plat(&in, &o);
    CHECK(o.tx == 319 && o.ty == 100);
    in.touch_down = false; in.touch_x = 50; in.touch_y = 50;                    /* no touch: coordinates are ignored */
    lockstep_input_from_plat(&in, &o);
    CHECK(o.touch == 0 && o.tx == 0 && o.ty == 0);

    /* and back: the game sees the stick it was given, to within the 1/127 quantisation */
    memset(&in, 0, sizeof in);
    in.held = 0x0A5u; in.lstick_x = 0.3f; in.lstick_y = -0.7f; in.touch_down = true; in.touch_x = 123; in.touch_y = 45;
    lockstep_input_from_plat(&in, &o);
    PlatInput back;
    lockstep_input_to_plat(&o, 0x001u, &back);
    CHECK(back.held == 0x0A5u && back.down == (0x0A5u & ~0x001u));
    CHECK(fabsf(back.lstick_x - 0.3f) < 0.01f && fabsf(back.lstick_y + 0.7f) < 0.01f);
    CHECK(back.touch_down && back.touch_x == 123 && back.touch_y == 45);
}

int main(void)
{
    test_init_and_add();
    test_roundtrip();
    test_damage();
    test_lying_header();
    test_invalid_input_values();
    test_playback_matches_live_derivation();
    test_compare();
    test_input_conversion();
    if (fails) { printf("replay: %d FAILED\n", fails); return 1; }
    printf("replay: all passed\n");
    return 0;
}
