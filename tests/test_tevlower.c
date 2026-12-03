/* TEV lowering: the PICA program must compute the same color as the GX program it came from. */
#include "platform/tevlower.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static unsigned rng_state = 12345;
static unsigned rnd(void) { rng_state = rng_state * 1664525u + 1013904223u; return rng_state >> 8; }
static float rnd_u8(void) { return (float)(rnd() % 256) / 255.0f; }

static PlatTevChannel ch(PlatTevInput a, PlatTevInput b, PlatTevInput c, PlatTevInput d)
{
    PlatTevChannel x;
    memset(&x, 0, sizeof x);
    x.a = a; x.b = b; x.c = c; x.d = d;
    x.op = PLAT_TEV_ADD; x.bias = PLAT_TEV_BIAS_0; x.scale = PLAT_TEV_SCALE_1; x.clamp = true; x.out_reg = 0;
    return x;
}
static PlatCombinerStage stage(PlatTevChannel c, PlatTevChannel a)
{
    PlatCombinerStage s;
    memset(&s, 0, sizeof s);
    s.color = c; s.alpha = a;
    return s;
}

/* Max |difference| between the GX program and its lowering over random inputs. -1 if it did not lower. */
static float compare(const PlatCombinerStage* st, int n, int samples, PlatCombinerResult* res)
{
    PicaProgram p;
    int bad = -2;
    PlatCombinerResult r = plat_tev_lower(st, n, &p, &bad);
    if (res) *res = r;
    if (r != PLAT_COMBINER_OK) return -1.0f;
    float worst = 0.0f;
    for (int i = 0; i < samples; i++) {
        float tex[PICA_MAX_UNITS][4], ras[4], g[4], h[4];
        for (int u = 0; u < PICA_MAX_UNITS; u++) for (int j = 0; j < 4; j++) tex[u][j] = rnd_u8();
        for (int j = 0; j < 4; j++) ras[j] = rnd_u8();
        plat_tev_eval_gx(st, n, tex, ras, g);
        plat_pica_eval(&p, tex, ras, h);
        for (int j = 0; j < 4; j++) { float d = fabsf(g[j] - h[j]); if (d > worst) worst = d; }
    }
    return worst;
}

#define T PLAT_TEV_TEXTURE
#define R PLAT_TEV_RASTER
#define Z PLAT_TEV_ZERO
#define O PLAT_TEV_ONE
#define H PLAT_TEV_HALF
#define K PLAT_TEV_KONST
#define P PLAT_TEV_PREV

static void expect_ok(const char* name, const PlatCombinerStage* st, int n)
{
    PlatCombinerResult r;
    float w = compare(st, n, 200, &r);
    if (r != PLAT_COMBINER_OK) { printf("FAIL %s: did not lower (%d)\n", name, (int)r); fails++; }
    else if (w > 0.012f) { printf("FAIL %s: max diff %.4f\n", name, w); fails++; }
}
static void expect_unsupported(const char* name, const PlatCombinerStage* st, int n)
{
    PicaProgram p; int bad = -2;
    PlatCombinerResult r = plat_tev_lower(st, n, &p, &bad);
    if (r == PLAT_COMBINER_OK) { printf("FAIL %s: expected unsupported\n", name); fails++; }
    else CHECK(bad >= 0);
}

static void test_common_stages(void)
{
    PlatCombinerStage s[6];
    /* modulate: tex * raster, alpha the same */
    s[0] = stage(ch(Z, T, R, Z), ch(Z, T, R, Z));
    expect_ok("modulate", s, 1);
    /* modulate x2 */
    s[0].color.scale = PLAT_TEV_SCALE_2;
    expect_ok("modulate x2", s, 1);
    /* replace texture */
    s[0] = stage(ch(T, Z, Z, Z), ch(T, Z, Z, Z));
    expect_ok("replace", s, 1);
    /* decal: lerp(raster, tex, texture alpha) -> c reads TEXA */
    s[0] = stage(ch(R, T, T, Z), ch(Z, Z, Z, R));
    s[0].color.alpha_mask = 1u << 2;
    expect_ok("decal (TEXA)", s, 1);
    /* constant color times texture, alpha from konst */
    s[0] = stage(ch(Z, T, K, Z), ch(Z, T, K, Z));
    s[0].konst_color[0] = 1.0f; s[0].konst_color[1] = 0.5f; s[0].konst_color[2] = 0.2f; s[0].konst_color[3] = 0.6f;
    expect_ok("konst modulate", s, 1);
    /* tex + raster, signed add, subtract */
    s[0] = stage(ch(Z, T, O, R), ch(Z, Z, Z, R));    /* d + b via c = ONE */
    expect_ok("add", s, 1);
    s[0].color.bias = PLAT_TEV_BIAS_MINUS_HALF;
    expect_ok("add signed", s, 1);
    s[0] = stage(ch(Z, T, O, R), ch(Z, Z, Z, R)); s[0].color.op = PLAT_TEV_SUBTRACT;
    expect_ok("subtract", s, 1);
    /* multiply-add: raster + tex * konst */
    s[0] = stage(ch(Z, T, K, R), ch(Z, Z, Z, R));
    s[0].konst_color[0] = 0.25f; s[0].konst_color[1] = 0.5f; s[0].konst_color[2] = 0.75f; s[0].konst_color[3] = 1.0f;
    expect_ok("multiply-add", s, 1);
    /* the 0.5x scale: replace, and (d + b) / 2 */
    s[0] = stage(ch(T, Z, Z, Z), ch(T, Z, Z, Z)); s[0].color.scale = PLAT_TEV_SCALE_HALF; s[0].alpha.scale = PLAT_TEV_SCALE_HALF;
    expect_ok("replace x0.5", s, 1);
    s[0] = stage(ch(Z, T, O, R), ch(Z, T, O, R)); s[0].color.scale = PLAT_TEV_SCALE_HALF; s[0].alpha.scale = PLAT_TEV_SCALE_HALF;
    expect_ok("average", s, 1);
    /* bias +0.5 */
    s[0] = stage(ch(T, Z, Z, Z), ch(T, Z, Z, Z)); s[0].color.bias = PLAT_TEV_BIAS_PLUS_HALF; s[0].alpha.bias = PLAT_TEV_BIAS_PLUS_HALF;
    expect_ok("tex + 0.5", s, 1);
    /* two stages through the chain: (tex * raster) then + konst */
    s[0] = stage(ch(Z, T, R, Z), ch(Z, T, R, Z));
    s[1] = stage(ch(Z, K, O, P), ch(Z, Z, Z, P));
    s[1].konst_color[0] = 0.3f; s[1].konst_color[1] = 0.1f; s[1].konst_color[2] = 0.2f;
    expect_ok("chain", s, 2);
}

static void test_registers(void)
{
    PlatCombinerStage s[6];
    /* stage 0: tex -> REG0; stage 1: raster -> REG1; stage 2: REG0 * REG1.
     * REG0 must survive stage 1, so it goes to the buffer; REG1 is read the next stage (chain). */
    s[0] = stage(ch(T, Z, Z, Z), ch(T, Z, Z, Z)); s[0].color.out_reg = 1; s[0].alpha.out_reg = 1;
    s[1] = stage(ch(R, Z, Z, Z), ch(R, Z, Z, Z)); s[1].color.out_reg = 2; s[1].alpha.out_reg = 2;
    s[2] = stage(ch(Z, PLAT_TEV_REG0, PLAT_TEV_REG1, Z), ch(Z, PLAT_TEV_REG0, PLAT_TEV_REG1, Z));
    expect_ok("two registers", s, 3);

    /* PREV never written but read: reads as zero */
    s[0] = stage(ch(Z, P, T, Z), ch(Z, P, T, Z));
    expect_ok("read before write", s, 1);

    /* the final PREV was written early and a register written last: needs a copy stage */
    s[0] = stage(ch(T, Z, Z, Z), ch(T, Z, Z, Z));
    s[1] = stage(ch(R, Z, Z, Z), ch(R, Z, Z, Z)); s[1].color.out_reg = 1; s[1].alpha.out_reg = 1;
    expect_ok("copy stage", s, 2);
    PicaProgram p; int bad;
    CHECK(plat_tev_lower(s, 2, &p, &bad) == PLAT_COMBINER_OK && p.count == 3);

    /* three values live at once: one buffer cannot hold them */
    s[0] = stage(ch(T, Z, Z, Z), ch(T, Z, Z, Z)); s[0].color.out_reg = 1; s[0].alpha.out_reg = 1;
    s[1] = stage(ch(R, Z, Z, Z), ch(R, Z, Z, Z)); s[1].color.out_reg = 2; s[1].alpha.out_reg = 2;
    s[2] = stage(ch(K, Z, Z, Z), ch(K, Z, Z, Z)); s[2].color.out_reg = 3; s[2].alpha.out_reg = 3;
    s[3] = stage(ch(PLAT_TEV_REG0, PLAT_TEV_REG1, PLAT_TEV_REG2, Z), ch(PLAT_TEV_REG0, PLAT_TEV_REG1, PLAT_TEV_REG2, Z));
    expect_unsupported("three live registers", s, 4);

    /* a buffered value is only available after stages 0..3 */
    PlatCombinerStage q[6];
    for (int i = 0; i < 4; i++) q[i] = stage(ch(R, Z, Z, Z), ch(R, Z, Z, Z));
    q[4] = stage(ch(T, Z, Z, Z), ch(T, Z, Z, Z)); q[4].color.out_reg = 1; q[4].alpha.out_reg = 1;
    q[5] = stage(ch(R, Z, Z, Z), ch(R, Z, Z, Z)); q[5].color.out_reg = 2; q[5].alpha.out_reg = 2;
    /* PREV was last written at stage 3 but stages 4 and 5 produce other values, so the final
     * color needs a copy stage: a 7th. Reported as a failure, not silently dropped. */
    expect_unsupported("copy stage would be the 7th", q, 6);
    expect_ok("late def, five stages (copy is the 6th)", q, 5);
}

static void test_limits(void)
{
    PlatCombinerStage s[7];
    for (int i = 0; i < 7; i++) s[i] = stage(ch(R, Z, Z, Z), ch(R, Z, Z, Z));
    PicaProgram p; int bad;
    CHECK(plat_tev_lower(s, 7, &p, &bad) == PLAT_COMBINER_TOO_MANY_STAGES);
    CHECK(p.count == 0);                                   /* out defined and empty on failure */

    /* texture unit 3 does not exist; UV set 2 does not exist; one unit, two UV sets */
    s[0] = stage(ch(T, Z, Z, Z), ch(T, Z, Z, Z)); s[0].tex_unit = 3;
    CHECK(plat_tev_lower(s, 1, &p, &bad) == PLAT_COMBINER_UNSUPPORTED_STAGE && bad == 0);
    s[0].tex_unit = 0; s[0].texcoord = 2;
    CHECK(plat_tev_lower(s, 1, &p, &bad) == PLAT_COMBINER_UNSUPPORTED_STAGE && bad == 0);
    s[0].texcoord = 1;
    CHECK(plat_tev_lower(s, 1, &p, &bad) == PLAT_COMBINER_OK && p.uv_set[0] == 1 && p.uv_set[1] == -1);
    s[1] = stage(ch(T, Z, Z, Z), ch(T, Z, Z, Z)); s[1].tex_unit = 0; s[1].texcoord = 0;
    CHECK(plat_tev_lower(s, 2, &p, &bad) == PLAT_COMBINER_UNSUPPORTED_STAGE && bad == 1);

    /* a stage that needs two different constants that one color cannot present */
    s[0] = stage(ch(Z, K, PLAT_TEV_REG0, Z), ch(Z, Z, Z, Z));   /* just a sanity: valid */
    s[0] = stage(ch(Z, K, K, K), ch(Z, Z, Z, Z));               /* konst^2 + konst: all the same constant */
    s[0].konst_color[0] = 0.3f; s[0].konst_color[1] = 0.6f; s[0].konst_color[2] = 0.9f;
    expect_ok("konst*konst+konst", s, 1);

    /* bad enum values do not crash */
    s[0] = stage(ch(T, Z, Z, Z), ch(T, Z, Z, Z)); s[0].color.out_reg = 9;
    CHECK(plat_tev_lower(s, 1, &p, &bad) == PLAT_COMBINER_UNSUPPORTED_STAGE);

    /* empty program: PREV is zero */
    CHECK(plat_tev_lower(s, 0, &p, &bad) == PLAT_COMBINER_OK && p.count == 0);
}

/* Random programs: whatever lowers must be equivalent; and a healthy share must lower. */
static void test_random(void)
{
    int ok = 0, unsupported = 0, total = 6000;
    float worst = 0.0f;
    static const PlatTevInput pool_in[] = { Z, O, H, K, P, PLAT_TEV_REG0, PLAT_TEV_REG1, PLAT_TEV_REG2, T, R };
    for (int it = 0; it < total; it++) {
        int n = 1 + (int)(rnd() % 6);
        PlatCombinerStage s[6];
        for (int i = 0; i < n; i++) {
            memset(&s[i], 0, sizeof s[i]);
            PlatTevChannel* cs[2] = { &s[i].color, &s[i].alpha };
            for (int c = 0; c < 2; c++) {
                PlatTevChannel* x = cs[c];
                /* mostly "sensible" shapes: pick two or three real inputs, zero the rest */
                PlatTevInput in[4];
                for (int k = 0; k < 4; k++) in[k] = pool_in[rnd() % 10];
                if (rnd() % 3 == 0) in[0] = Z;
                if (rnd() % 3 == 0) in[3] = Z;
                if (rnd() % 4 == 0) in[2] = (rnd() & 1) ? Z : O;
                x->a = in[0]; x->b = in[1]; x->c = in[2]; x->d = in[3];
                x->op = (rnd() % 5 == 0) ? PLAT_TEV_SUBTRACT : PLAT_TEV_ADD;
                x->bias = (PlatTevBias)(rnd() % 3);
                x->scale = (PlatTevScale)(rnd() % 4);
                x->clamp = true;
                x->out_reg = (uint8_t)((rnd() % 4 == 0) ? 1 + rnd() % 3 : 0);
                x->alpha_mask = c == 0 ? (uint8_t)(rnd() % 16) : 0;
                if (rnd() % 2) x->alpha_mask = 0;
            }
            for (int k = 0; k < 4; k++) s[i].konst_color[k] = rnd_u8();
            s[i].tex_unit = (uint8_t)(rnd() % 3);
            s[i].texcoord = (uint8_t)(rnd() % 2);
        }
        PlatCombinerResult r;
        float w = compare(s, n, 8, &r);
        if (r == PLAT_COMBINER_OK) {
            ok++;
            if (w > worst) worst = w;
            if (w > 0.03f) {
                printf("FAIL random program %d (%d stages): max diff %.4f\n", it, n, w);
                fails++;
                if (fails > 5) return;
            }
        } else unsupported++;
    }
    printf("random: %d lowered, %d unsupported of %d (worst diff %.4f)\n", ok, unsupported, total, worst);
    CHECK(ok > total / 10);                       /* not vacuous */
}

int main(void)
{
    test_common_stages();
    test_registers();
    test_limits();
    test_random();
    printf(fails ? "%d failure(s)\n" : "tevlower: all passed\n", fails);
    return fails != 0;
}
