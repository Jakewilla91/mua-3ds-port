#include "platform/gfx.h"
#include <stdio.h>

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

static PlatTevChannel ch(PlatTevInput a, PlatTevInput b, PlatTevInput c, PlatTevInput d)
{
    PlatTevChannel x = { a, b, c, d, PLAT_TEV_ADD, PLAT_TEV_BIAS_0, PLAT_TEV_SCALE_1, true, 0 };
    return x;
}

static void test_operand_count(void)
{
    CHECK(plat_combiner_operand_count(PLAT_COMB_UNSUPPORTED) == 0);
    CHECK(plat_combiner_operand_count(PLAT_COMB_REPLACE) == 1);
    CHECK(plat_combiner_operand_count(PLAT_COMB_MODULATE) == 2);
    CHECK(plat_combiner_operand_count(PLAT_COMB_ADD) == 2);
    CHECK(plat_combiner_operand_count(PLAT_COMB_ADD_SIGNED) == 2);
    CHECK(plat_combiner_operand_count(PLAT_COMB_SUBTRACT) == 2);
    CHECK(plat_combiner_operand_count(PLAT_COMB_INTERPOLATE) == 3);
    CHECK(plat_combiner_operand_count(PLAT_COMB_MULTIPLY_ADD) == 3);
    CHECK(plat_combiner_operand_count((PlatCombFunc)99) == 0);

    /* The game's smoke-test stage (texture * raster): a modulate whose unused third
     * source is ZERO. This is the case that made game_init fail on the 3DS. */
    PlatTevChannel mod = { PLAT_TEV_ZERO, PLAT_TEV_TEXTURE, PLAT_TEV_RASTER, PLAT_TEV_ZERO,
                           PLAT_TEV_ADD, PLAT_TEV_BIAS_0, PLAT_TEV_SCALE_1, true, 0 };
    PlatCombMapping m = plat_combiner_classify(&mod);
    CHECK(m.func == PLAT_COMB_MODULATE);
    CHECK(plat_combiner_operand_count(m.func) == 2);
    CHECK(m.src[0] == PLAT_TEV_TEXTURE && m.src[1] == PLAT_TEV_RASTER);
    CHECK(m.src[2] == PLAT_TEV_ZERO);               /* unused slot is ZERO */
}

int main(void)
{
    test_operand_count();
    PlatCombMapping m;

    /* modulate texture * raster: a=0, b=TEX, c=RAS, d=0 */
    PlatTevChannel mod = ch(PLAT_TEV_ZERO, PLAT_TEV_TEXTURE, PLAT_TEV_RASTER, PLAT_TEV_ZERO);
    m = plat_combiner_classify(&mod);
    CHECK(m.func == PLAT_COMB_MODULATE);
    CHECK(m.src[0] == PLAT_TEV_TEXTURE && m.src[1] == PLAT_TEV_RASTER);

    /* replace with texture: a=0, b=0, c=0, d=TEX  -> c==ZERO so T=a=0, out=d */
    PlatTevChannel rep = ch(PLAT_TEV_ZERO, PLAT_TEV_ZERO, PLAT_TEV_ZERO, PLAT_TEV_TEXTURE);
    m = plat_combiner_classify(&rep);
    CHECK(m.func == PLAT_COMB_ADD);                 /* d + 0 */
    CHECK(m.src[0] == PLAT_TEV_TEXTURE && m.src[1] == PLAT_TEV_ZERO);

    /* pass-through of texture via b with c=ONE, d=0 */
    PlatTevChannel pass = ch(PLAT_TEV_ZERO, PLAT_TEV_TEXTURE, PLAT_TEV_ONE, PLAT_TEV_ZERO);
    m = plat_combiner_classify(&pass);
    CHECK(m.func == PLAT_COMB_REPLACE);
    CHECK(m.src[0] == PLAT_TEV_TEXTURE);

    /* lerp(PREV, TEX, RAS) */
    PlatTevChannel lerp = ch(PLAT_TEV_PREV, PLAT_TEV_TEXTURE, PLAT_TEV_RASTER, PLAT_TEV_ZERO);
    m = plat_combiner_classify(&lerp);
    CHECK(m.func == PLAT_COMB_INTERPOLATE);
    CHECK(m.src[0] == PLAT_TEV_TEXTURE && m.src[1] == PLAT_TEV_PREV && m.src[2] == PLAT_TEV_RASTER);

    /* multiply-add: d + b*c */
    PlatTevChannel mad = ch(PLAT_TEV_ZERO, PLAT_TEV_TEXTURE, PLAT_TEV_RASTER, PLAT_TEV_PREV);
    m = plat_combiner_classify(&mad);
    CHECK(m.func == PLAT_COMB_MULTIPLY_ADD);

    /* subtract: d - a (c==ZERO) */
    PlatTevChannel sub = ch(PLAT_TEV_TEXTURE, PLAT_TEV_ZERO, PLAT_TEV_ZERO, PLAT_TEV_PREV);
    sub.op = PLAT_TEV_SUBTRACT;
    m = plat_combiner_classify(&sub);
    CHECK(m.func == PLAT_COMB_SUBTRACT);
    CHECK(m.src[0] == PLAT_TEV_PREV && m.src[1] == PLAT_TEV_TEXTURE);

    /* add signed: bias -0.5 */
    PlatTevChannel as = ch(PLAT_TEV_TEXTURE, PLAT_TEV_ZERO, PLAT_TEV_ZERO, PLAT_TEV_RASTER);
    as.bias = PLAT_TEV_BIAS_MINUS_HALF;
    m = plat_combiner_classify(&as);
    CHECK(m.func == PLAT_COMB_ADD_SIGNED);

    /* scale x2 carried through */
    PlatTevChannel s2 = mod; s2.scale = PLAT_TEV_SCALE_2;
    m = plat_combiner_classify(&s2);
    CHECK(m.func == PLAT_COMB_MODULATE && m.scale == 2);

    /* unsupported: half scale, +0.5 bias, full general form */
    PlatTevChannel half = mod; half.scale = PLAT_TEV_SCALE_HALF;
    CHECK(plat_combiner_classify(&half).func == PLAT_COMB_UNSUPPORTED);
    PlatTevChannel plus = mod; plus.bias = PLAT_TEV_BIAS_PLUS_HALF;
    CHECK(plat_combiner_classify(&plus).func == PLAT_COMB_UNSUPPORTED);
    PlatTevChannel full = ch(PLAT_TEV_PREV, PLAT_TEV_TEXTURE, PLAT_TEV_RASTER, PLAT_TEV_REG0);
    CHECK(plat_combiner_classify(&full).func == PLAT_COMB_UNSUPPORTED);

    if (failures) { printf("%d failure(s)\n", failures); return 1; }
    printf("combiner classifier: all checks passed\n");
    return 0;
}
