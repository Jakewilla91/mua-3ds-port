/* Portable TEV -> single-stage-combiner classifier.
 *
 * GX stage:   out = (d (+|-) ((1-c)*a + c*b) + bias) * scale
 *
 * The inner term T = (1-c)*a + c*b simplifies for common settings:
 *   c == ZERO            -> T = a
 *   c == ONE             -> T = b
 *   a == ZERO            -> T = c*b      (product)
 *   d == ZERO, otherwise -> T is a true lerp(a, b, c)
 * Anything else needs more than one stage and is reported UNSUPPORTED so the
 * backend can fall back (split across stages, or a simpler material).
 */

#include "platform/gfx.h"

static PlatCombMapping unsupported(void)
{
    PlatCombMapping m = { PLAT_COMB_UNSUPPORTED, { PLAT_TEV_ZERO, PLAT_TEV_ZERO, PLAT_TEV_ZERO }, 1 };
    return m;
}

int plat_combiner_operand_count(PlatCombFunc f)
{
    switch (f) {
        case PLAT_COMB_REPLACE:      return 1;
        case PLAT_COMB_MODULATE:
        case PLAT_COMB_ADD:
        case PLAT_COMB_ADD_SIGNED:
        case PLAT_COMB_SUBTRACT:     return 2;
        case PLAT_COMB_INTERPOLATE:
        case PLAT_COMB_MULTIPLY_ADD: return 3;
        default:                     return 0;
    }
}

PlatCombMapping plat_combiner_classify(const PlatTevChannel* ch)
{
    PlatCombMapping m = unsupported();

    switch (ch->scale) {
        case PLAT_TEV_SCALE_1: m.scale = 1; break;
        case PLAT_TEV_SCALE_2: m.scale = 2; break;
        case PLAT_TEV_SCALE_4: m.scale = 4; break;
        default: return unsupported();           /* 0.5x not available */
    }
    if (ch->bias == PLAT_TEV_BIAS_PLUS_HALF) return unsupported();

    const bool minus_half = (ch->bias == PLAT_TEV_BIAS_MINUS_HALF);
    const PlatTevInput a = ch->a, b = ch->b, c = ch->c, d = ch->d;

    /* Reduce T to a single term X, or detect product / lerp forms. */
    bool have_single = false;
    PlatTevInput X = PLAT_TEV_ZERO;
    if (c == PLAT_TEV_ZERO)      { have_single = true; X = a; }
    else if (c == PLAT_TEV_ONE)  { have_single = true; X = b; }

    if (ch->op == PLAT_TEV_SUBTRACT) {
        /* d - T, only for single-term T and no bias */
        if (minus_half || !have_single || d == PLAT_TEV_ZERO) return unsupported();
        m.func = PLAT_COMB_SUBTRACT;
        m.src[0] = d; m.src[1] = X;
        return m;
    }

    /* op == ADD */
    if (have_single) {
        if (d == PLAT_TEV_ZERO) {
            if (minus_half) return unsupported();
            m.func = PLAT_COMB_REPLACE; m.src[0] = X;
        } else if (minus_half) {
            m.func = PLAT_COMB_ADD_SIGNED; m.src[0] = d; m.src[1] = X;
        } else {
            m.func = PLAT_COMB_ADD; m.src[0] = d; m.src[1] = X;
        }
        return m;
    }

    if (minus_half) return unsupported();

    if (a == PLAT_TEV_ZERO) {
        if (d == PLAT_TEV_ZERO) {
            m.func = PLAT_COMB_MODULATE; m.src[0] = b; m.src[1] = c;
        } else {
            m.func = PLAT_COMB_MULTIPLY_ADD; m.src[0] = b; m.src[1] = c; m.src[2] = d;
        }
        return m;
    }

    if (d == PLAT_TEV_ZERO) {
        /* lerp: a*(1-c) + b*c  ==  INTERPOLATE(src0=b, src1=a, src2=c) */
        m.func = PLAT_COMB_INTERPOLATE;
        m.src[0] = b; m.src[1] = a; m.src[2] = c;
        return m;
    }

    return unsupported();
}
