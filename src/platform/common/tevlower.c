/* GX TEV -> PICA combiner lowering. See include/platform/tevlower.h for the model.
 *
 * Steps for a program:
 *   1. Walk the stages in order, tracking where each GX register's rgb and alpha value
 *      lives right now: zero (never written), the chain (the previous PICA stage's output),
 *      or the buffer. Values needed more than one stage after they are produced must go
 *      to the buffer, and the buffer holds one value per rgb / alpha at a time.
 *   2. Resolve every input of a stage to a "ref": a constant (ZERO, ONE, HALF, KONST all
 *      become 8-bit constants) or a source + component.
 *   3. Match the channel's formula  (d +- ((1-c)a + cb) + bias) * scale  to one PICA
 *      function, folding constants where that is exact (see match_channel).
 *   4. Pick the stage's single constant color so every constant operand can be read
 *      from it, possibly through "one minus" or a component broadcast.
 */

#include "platform/tevlower.h"
#include <string.h>

/* ------------------------------------------------------------------ refs */
typedef struct {
    bool        is_const;
    int         c[3];        /* constant, 0..255 per component (alpha-only constants repeat) */
    PicaOperand src;         /* when !is_const */
} Ref;

static int q8(float v)
{
    if (!(v > 0.0f)) return 0;
    if (v >= 1.0f) return 255;
    return (int)(v * 255.0f + 0.5f);
}

static Ref mk_const(int r, int g, int b) { Ref x; memset(&x, 0, sizeof x); x.is_const = true; x.c[0] = r; x.c[1] = g; x.c[2] = b; return x; }
static Ref mk_scalar(int v) { return mk_const(v, v, v); }
static bool is_val(const Ref* r, int v) { return r->is_const && r->c[0] == v && r->c[1] == v && r->c[2] == v; }
static bool is_zero(const Ref* r) { return is_val(r, 0); }
static bool is_one(const Ref* r)  { return is_val(r, 255); }

/* ------------------------------------------------------------------ choice */
typedef struct {
    PlatCombFunc func;
    Ref          s[3];
    int          scale;      /* 1, 2, 4 */
} Choice;

static int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

static Ref add_const(const Ref* r, int delta)       /* component-wise, clamped to 0..255 */
{
    return mk_const(clampi(r->c[0] + delta, 0, 255), clampi(r->c[1] + delta, 0, 255), clampi(r->c[2] + delta, 0, 255));
}
static bool all_ge(const Ref* r, int v) { return r->c[0] >= v && r->c[1] >= v && r->c[2] >= v; }
static bool all_le(const Ref* r, int v) { return r->c[0] <= v && r->c[1] <= v && r->c[2] <= v; }

static bool set(Choice* o, PlatCombFunc f, Ref s0, Ref s1, Ref s2, int scale)
{
    o->func = f; o->s[0] = s0; o->s[1] = s1; o->s[2] = s2; o->scale = scale;
    return true;
}

/* Strip operands that make a function trivial (x * 1, x + 0, lerp with 0 or 1). */
static void simplify(Choice* o)
{
    if (o->func == PLAT_COMB_MODULATE) {
        if (is_one(&o->s[0])) set(o, PLAT_COMB_REPLACE, o->s[1], o->s[1], o->s[1], o->scale);
        else if (is_one(&o->s[1])) set(o, PLAT_COMB_REPLACE, o->s[0], o->s[0], o->s[0], o->scale);
        else if (is_zero(&o->s[0]) || is_zero(&o->s[1])) set(o, PLAT_COMB_REPLACE, mk_scalar(0), mk_scalar(0), mk_scalar(0), 1);
    } else if (o->func == PLAT_COMB_ADD) {
        if (is_zero(&o->s[0])) set(o, PLAT_COMB_REPLACE, o->s[1], o->s[1], o->s[1], o->scale);
        else if (is_zero(&o->s[1])) set(o, PLAT_COMB_REPLACE, o->s[0], o->s[0], o->s[0], o->scale);
    }
}

/* result = clamp((d (+|-) ((1-c)*a + c*b) + bias) * S), S in {1, 2, 4, 0.5}. half = S is 0.5.
 * bias is -128, 0 or +128 (8-bit units). Every rewrite below is exact within 8-bit
 * rounding; where a constant is folded into another, the cases where the folded value would
 * leave 0..255 are only accepted if the final clamp makes that unobservable (comments say why). */
static bool match_channel(bool op_sub, int bias, int scale, bool half,
                          Ref a, Ref b, Ref c, Ref d, Choice* o)
{
    const Ref Z = mk_scalar(0), H = mk_scalar(128);
    bool single = false;
    Ref X = Z;
    if (is_zero(&c))     { single = true; X = a; }
    else if (is_one(&c)) { single = true; X = b; }

    if (single) {
        if (!op_sub) {
            if (is_zero(&d)) {                                   /* (X + bias) * S */
                if (bias == 0)    return half ? set(o, PLAT_COMB_MODULATE, X, H, Z, 1) : set(o, PLAT_COMB_REPLACE, X, Z, Z, scale);
                if (bias < 0)     return half ? false : set(o, PLAT_COMB_ADD_SIGNED, X, Z, Z, scale);   /* X + 0 - 0.5 */
                /* bias > 0 */
                return half ? set(o, PLAT_COMB_INTERPOLATE, X, H, H, 1)         /* X/2 + 1/4 */
                            : set(o, PLAT_COMB_ADD, X, H, Z, scale);
            }
            if (bias == 0)
                return half ? set(o, PLAT_COMB_INTERPOLATE, d, X, H, 1)         /* (d + X) / 2 = lerp */
                            : set(o, PLAT_COMB_ADD, d, X, Z, scale);
            if (bias < 0) return half ? false : set(o, PLAT_COMB_ADD_SIGNED, d, X, Z, scale);
            /* d + X + 0.5: fold the 0.5 into a constant term. Rounding up past 1 is unobservable
             * for S >= 1 (the true sum is already > 1, so the clamped result is 1 either way); with
             * S = 0.5 it is not, so then the folded value must stay <= 1. */
            if (d.is_const) {
                Ref f = add_const(&d, 128);
                if (half && (d.c[0] + 128 > 255 || d.c[1] + 128 > 255 || d.c[2] + 128 > 255)) return false;
                return half ? set(o, PLAT_COMB_INTERPOLATE, f, X, H, 1) : set(o, PLAT_COMB_ADD, f, X, Z, scale);
            }
            if (X.is_const) {
                Ref f = add_const(&X, 128);
                if (half && (X.c[0] + 128 > 255 || X.c[1] + 128 > 255 || X.c[2] + 128 > 255)) return false;
                return half ? set(o, PLAT_COMB_INTERPOLATE, d, f, H, 1) : set(o, PLAT_COMB_ADD, d, f, Z, scale);
            }
            return false;
        }
        /* d - X */
        if (is_zero(&d)) {
            if (bias > 0) return half ? false : set(o, PLAT_COMB_SUBTRACT, H, X, Z, scale);   /* (0.5 - X) * S */
            return set(o, PLAT_COMB_REPLACE, Z, Z, Z, 1);        /* (-X + bias) <= 0 always clamps to 0 */
        }
        if (half) return false;
        if (bias == 0) return set(o, PLAT_COMB_SUBTRACT, d, X, Z, scale);
        if (bias > 0) {      /* d - X + 0.5 */
            if (d.is_const && all_le(&d, 127)) { Ref f = add_const(&d, 128); return set(o, PLAT_COMB_SUBTRACT, f, X, Z, scale); }
            if (X.is_const && all_ge(&X, 128)) { Ref f = add_const(&X, -128); return set(o, PLAT_COMB_SUBTRACT, d, f, Z, scale); }
            return false;
        }
        /* d - X - 0.5: raising X by 0.5 (capped at 1) or lowering d by 0.5 (floored at 0) only
         * changes values that were going to clamp to 0 anyway */
        if (X.is_const) { Ref f = add_const(&X, 128); return set(o, PLAT_COMB_SUBTRACT, d, f, Z, scale); }
        if (d.is_const) { Ref f = add_const(&d, -128); return set(o, PLAT_COMB_SUBTRACT, f, X, Z, scale); }
        return false;
    }

    if (op_sub) return false;                                    /* no multiply-subtract, no lerp-subtract */

    if (is_zero(&a)) {                                           /* T = b * c */
        if (is_zero(&d)) {
            if (bias == 0) {
                if (!half) return set(o, PLAT_COMB_MODULATE, b, c, Z, scale);
                if (b.is_const) { Ref f = mk_const((b.c[0] + 1) / 2, (b.c[1] + 1) / 2, (b.c[2] + 1) / 2); return set(o, PLAT_COMB_MODULATE, f, c, Z, 1); }
                if (c.is_const) { Ref f = mk_const((c.c[0] + 1) / 2, (c.c[1] + 1) / 2, (c.c[2] + 1) / 2); return set(o, PLAT_COMB_MODULATE, b, f, Z, 1); }
                return false;
            }
            if (bias > 0 && !half) return set(o, PLAT_COMB_MULTIPLY_ADD, b, c, H, scale);
            return false;
        }
        if (half) return false;
        if (bias == 0) return set(o, PLAT_COMB_MULTIPLY_ADD, b, c, d, scale);
        if (!d.is_const) return false;
        if (bias > 0) return set(o, PLAT_COMB_MULTIPLY_ADD, b, c, add_const(&d, 128), scale);   /* clamp-up unobservable, S >= 1 */
        if (all_ge(&d, 128)) return set(o, PLAT_COMB_MULTIPLY_ADD, b, c, add_const(&d, -128), scale);
        return false;
    }

    if (is_zero(&d) && bias == 0 && !half)                       /* a true lerp */
        return set(o, PLAT_COMB_INTERPOLATE, b, a, c, scale);   /* b*c + a*(1-c) */
    return false;
}

/* ------------------------------------------------------------------ constants */
/* Which values the stage constant K = (kr,kg,kb,ka) can present to an operand. */
static bool can_present_rgb(const int k[4], const int want[3])
{
    const int r = k[0], g = k[1], b = k[2], a = k[3];
    const int tri[10][3] = {
        { r, g, b }, { 255 - r, 255 - g, 255 - b },
        { a, a, a }, { 255 - a, 255 - a, 255 - a },
        { r, r, r }, { 255 - r, 255 - r, 255 - r },
        { g, g, g }, { 255 - g, 255 - g, 255 - g },
        { b, b, b }, { 255 - b, 255 - b, 255 - b },
    };
    for (int i = 0; i < 10; i++)
        if (tri[i][0] == want[0] && tri[i][1] == want[1] && tri[i][2] == want[2]) return true;
    return false;
}

static bool can_present_alpha(const int k[4], int want)
{
    for (int i = 0; i < 4; i++) if (k[i] == want || 255 - k[i] == want) return true;
    return false;
}

/* Operand (comp, inv) that makes constant K present `want`. Mirrors can_present_*. */
static void pick_rgb_op(const int k[4], const int want[3], PicaOperand* o)
{
    const int comp_val[5][3] = {
        { k[0], k[1], k[2] }, { k[3], k[3], k[3] }, { k[0], k[0], k[0] }, { k[1], k[1], k[1] }, { k[2], k[2], k[2] }
    };
    const uint8_t comps[5] = { PICA_COMP_NATIVE, PICA_COMP_ALPHA, PICA_COMP_R, PICA_COMP_G, PICA_COMP_B };
    for (int i = 0; i < 5; i++)
        for (int inv = 0; inv < 2; inv++) {
            bool ok = true;
            for (int j = 0; j < 3; j++) ok = ok && ((inv ? 255 - comp_val[i][j] : comp_val[i][j]) == want[j]);
            if (ok) { o->src = PICA_SRC_CONST; o->comp = comps[i]; o->inv = inv != 0; return; }
        }
}

static void pick_alpha_op(const int k[4], int want, PicaOperand* o)
{
    const int comp_val[4] = { k[3], k[0], k[1], k[2] };
    const uint8_t comps[4] = { PICA_COMP_NATIVE, PICA_COMP_R, PICA_COMP_G, PICA_COMP_B };
    for (int i = 0; i < 4; i++)
        for (int inv = 0; inv < 2; inv++)
            if ((inv ? 255 - comp_val[i] : comp_val[i]) == want) { o->src = PICA_SRC_CONST; o->comp = comps[i]; o->inv = inv != 0; return; }
}

static int pool_add(int* pool, int n, int v)
{
    v = clampi(v, 0, 255);
    for (int i = 0; i < n; i++) if (pool[i] == v) return n;
    pool[n] = v;
    return n + 1;
}

/* Find K so every requirement can be read. needs_rgb/needs_a: counts. Returns false if none. */
static bool solve_constant(const Ref rgb_needs[], int n_rgb, const int a_needs[], int n_a, int k_out[4])
{
    int pool[64], np = 0;
    np = pool_add(pool, np, 0);
    for (int i = 0; i < n_rgb; i++) for (int j = 0; j < 3; j++) { np = pool_add(pool, np, rgb_needs[i].c[j]); np = pool_add(pool, np, 255 - rgb_needs[i].c[j]); }
    for (int i = 0; i < n_a; i++) { np = pool_add(pool, np, a_needs[i]); np = pool_add(pool, np, 255 - a_needs[i]); }
    if (np > 14) np = 14;                       /* bounded search; 3 constants per channel at most in practice */
    for (int ir = 0; ir < np; ir++) for (int ig = 0; ig < np; ig++) for (int ib = 0; ib < np; ib++) for (int ia = 0; ia < np; ia++) {
        int k[4] = { pool[ir], pool[ig], pool[ib], pool[ia] };
        bool ok = true;
        for (int i = 0; ok && i < n_rgb; i++) ok = can_present_rgb(k, rgb_needs[i].c);
        for (int i = 0; ok && i < n_a; i++) ok = can_present_alpha(k, a_needs[i]);
        if (ok) { memcpy(k_out, k, sizeof k); return true; }
    }
    return false;
}

/* ------------------------------------------------------------------ lowering */
enum { W_ZERO = 0, W_CHAIN, W_BUFFER, W_DEAD };

static int reg_of(PlatTevInput in)
{
    switch (in) {
        case PLAT_TEV_PREV: return 0;
        case PLAT_TEV_REG0: return 1;
        case PLAT_TEV_REG1: return 2;
        case PLAT_TEV_REG2: return 3;
        default:            return -1;
    }
}

static const PlatTevInput* inputs_of(const PlatTevChannel* c, PlatTevInput in[4])
{
    in[0] = c->a; in[1] = c->b; in[2] = c->c; in[3] = c->d;
    return in;
}

/* Does stage j read register r's component group g (0 = rgb, 1 = alpha)? */
static bool stage_reads(const PlatCombinerStage* s, int r, int g)
{
    PlatTevInput in[4];
    inputs_of(&s->color, in);
    for (int i = 0; i < 4; i++) if (reg_of(in[i]) == r && (((s->color.alpha_mask >> i) & 1) ? 1 : 0) == g) return true;
    inputs_of(&s->alpha, in);
    if (g == 1) for (int i = 0; i < 4; i++) if (reg_of(in[i]) == r) return true;
    return false;
}

static int out_reg_of(const PlatCombinerStage* s, int g) { return g == 0 ? s->color.out_reg : s->alpha.out_reg; }

static PlatCombinerResult fail(PicaProgram* out, int* bad, int stage, PlatCombinerResult r)
{
    if (out) { memset(out, 0, sizeof *out); for (int i = 0; i < PICA_MAX_UNITS; i++) out->uv_set[i] = -1; }
    if (bad) *bad = stage;
    return r;
}

static void default_operand(PicaOperand* o) { o->src = PICA_SRC_PRIMARY; o->comp = PICA_COMP_NATIVE; o->inv = false; }

PlatCombinerResult plat_tev_lower(const PlatCombinerStage* stages, int count,
                                  PicaProgram* out, int* bad_stage)
{
    PicaProgram P;
    memset(&P, 0, sizeof P);
    for (int i = 0; i < PICA_MAX_UNITS; i++) P.uv_set[i] = -1;
    if (count < 0 || count > PICA_MAX_STAGES) return fail(out, bad_stage, PICA_MAX_STAGES, PLAT_COMBINER_TOO_MANY_STAGES);

    int where[2][4];
    for (int g = 0; g < 2; g++) for (int r = 0; r < 4; r++) where[g][r] = W_ZERO;
    int buf_last_use[2] = { -1, -1 };      /* last stage that reads the buffer's current value */

    for (int k = 0; k < count; k++) {
        const PlatCombinerStage* s = &stages[k];
        PicaStage* ps = &P.st[k];
        memset(ps, 0, sizeof *ps);
        for (int ch = 0; ch < 2; ch++) for (int i = 0; i < 3; i++) default_operand(ch ? &ps->a.op[i] : &ps->rgb.op[i]);
        if (s->color.out_reg > 3 || s->alpha.out_reg > 3) return fail(out, bad_stage, k, PLAT_COMBINER_UNSUPPORTED_STAGE);
        if (s->color.scale > PLAT_TEV_SCALE_HALF || s->alpha.scale > PLAT_TEV_SCALE_HALF ||
            s->color.bias > PLAT_TEV_BIAS_MINUS_HALF || s->alpha.bias > PLAT_TEV_BIAS_MINUS_HALF)
            return fail(out, bad_stage, k, PLAT_COMBINER_UNSUPPORTED_STAGE);
        if (!s->color.clamp || !s->alpha.clamp) P.unclamped_requested = true;

        /* texture unit and UV set (only when something reads the texture) */
        int unit = s->tex_unit;
        bool uses_tex = false, uses_screen = false;
        for (int ch = 0; ch < 2; ch++) {
            PlatTevInput in[4]; inputs_of(ch ? &s->alpha : &s->color, in);
            for (int i = 0; i < 4; i++) {
                if (in[i] == PLAT_TEV_TEXTURE) uses_tex = true;
                if (in[i] == PLAT_TEV_SCREEN) uses_screen = true;
            }
        }
        if (uses_screen) {          /* the previous pass is sampled through unit 0 */
            if (P.uv_set[0] >= 0 && P.uv_set[0] != PICA_UV_SCREEN) return fail(out, bad_stage, k, PLAT_COMBINER_UNSUPPORTED_STAGE);
            P.uv_set[0] = PICA_UV_SCREEN;
        }
        if (uses_tex) {
            if (unit >= PICA_MAX_UNITS || s->texcoord >= PICA_UV_SETS) return fail(out, bad_stage, k, PLAT_COMBINER_UNSUPPORTED_STAGE);
            if (P.uv_set[unit] >= 0 && P.uv_set[unit] != s->texcoord) return fail(out, bad_stage, k, PLAT_COMBINER_UNSUPPORTED_STAGE);
            P.uv_set[unit] = s->texcoord;
        }

        /* resolve inputs to refs */
        Ref refs[2][4];
        for (int ch = 0; ch < 2; ch++) {
            const PlatTevChannel* c = ch ? &s->alpha : &s->color;
            PlatTevInput in[4]; inputs_of(c, in);
            for (int i = 0; i < 4; i++) {
                int g = ch ? 1 : (((c->alpha_mask >> i) & 1) ? 1 : 0);        /* component group read */
                Ref* r = &refs[ch][i];
                int rg = reg_of(in[i]);
                switch (in[i]) {
                    case PLAT_TEV_ZERO: *r = mk_scalar(0); break;
                    case PLAT_TEV_ONE:  *r = mk_scalar(255); break;
                    case PLAT_TEV_HALF: *r = mk_scalar(128); break;
                    case PLAT_TEV_KONST:
                        *r = g ? mk_scalar(q8(s->konst_color[3]))
                               : mk_const(q8(s->konst_color[0]), q8(s->konst_color[1]), q8(s->konst_color[2]));
                        break;
                    case PLAT_TEV_RASTER:
                    case PLAT_TEV_SCREEN:
                    case PLAT_TEV_TEXTURE:
                        memset(r, 0, sizeof *r);
                        r->src.src = in[i] == PLAT_TEV_RASTER ? PICA_SRC_PRIMARY
                                   : in[i] == PLAT_TEV_SCREEN ? PICA_SRC_TEX0 : (uint8_t)(PICA_SRC_TEX0 + unit);
                        r->src.comp = (!ch && g) ? PICA_COMP_ALPHA : PICA_COMP_NATIVE;
                        break;
                    default:
                        if (rg < 0) return fail(out, bad_stage, k, PLAT_COMBINER_UNSUPPORTED_STAGE);
                        if (where[g][rg] == W_ZERO) *r = mk_scalar(0);
                        else if (where[g][rg] == W_DEAD) return fail(out, bad_stage, k, PLAT_COMBINER_UNSUPPORTED_STAGE);
                        else {
                            memset(r, 0, sizeof *r);
                            r->src.src = where[g][rg] == W_CHAIN ? PICA_SRC_PREV : PICA_SRC_BUFFER;
                            r->src.comp = (!ch && g) ? PICA_COMP_ALPHA : PICA_COMP_NATIVE;
                            if (where[g][rg] == W_BUFFER && buf_last_use[g] < k) buf_last_use[g] = k;   /* defensive */
                        }
                        break;
                }
            }
        }

        /* match each channel */
        Choice ch_choice[2];
        for (int ch = 0; ch < 2; ch++) {
            const PlatTevChannel* c = ch ? &s->alpha : &s->color;
            int bias = c->bias == PLAT_TEV_BIAS_PLUS_HALF ? 128 : (c->bias == PLAT_TEV_BIAS_MINUS_HALF ? -128 : 0);
            int scale = c->scale == PLAT_TEV_SCALE_2 ? 2 : (c->scale == PLAT_TEV_SCALE_4 ? 4 : 1);
            bool half = c->scale == PLAT_TEV_SCALE_HALF;
            if (!match_channel(c->op == PLAT_TEV_SUBTRACT, bias, scale, half,
                               refs[ch][0], refs[ch][1], refs[ch][2], refs[ch][3], &ch_choice[ch]))
                return fail(out, bad_stage, k, PLAT_COMBINER_UNSUPPORTED_STAGE);
            simplify(&ch_choice[ch]);
        }

        /* the stage constant */
        Ref rgb_need[3]; int n_rgb = 0; int a_need[3]; int n_a = 0;
        for (int ch = 0; ch < 2; ch++) {
            int n = plat_combiner_operand_count(ch_choice[ch].func);
            for (int i = 0; i < n; i++) {
                const Ref* r = &ch_choice[ch].s[i];
                if (!r->is_const) continue;
                if (ch == 0) rgb_need[n_rgb++] = *r; else a_need[n_a++] = r->c[0];
            }
        }
        int K[4] = { 0, 0, 0, 0 };
        if ((n_rgb || n_a) && !solve_constant(rgb_need, n_rgb, a_need, n_a, K))
            return fail(out, bad_stage, k, PLAT_COMBINER_UNSUPPORTED_STAGE);
        for (int i = 0; i < 4; i++) ps->konst[i] = (uint8_t)K[i];

        for (int ch = 0; ch < 2; ch++) {
            PicaChannel* pc = ch ? &ps->a : &ps->rgb;
            pc->func = ch_choice[ch].func;
            pc->scale = ch_choice[ch].scale;
            int n = plat_combiner_operand_count(pc->func);
            for (int i = 0; i < n; i++) {
                const Ref* r = &ch_choice[ch].s[i];
                if (!r->is_const) { pc->op[i] = r->src; continue; }
                if (ch == 0) pick_rgb_op(K, r->c, &pc->op[i]); else pick_alpha_op(K, r->c[0], &pc->op[i]);
            }
        }

        /* Writes: decide chain or buffer for each group's new value. Looks ahead for uses. */
        for (int g = 0; g < 2; g++) {
            int X = out_reg_of(s, g);
            int last_use = -1;
            bool end_use = false;
            bool killed = false;
            for (int j = k + 1; j < count && !killed; j++) {
                if (stage_reads(&stages[j], X, g)) last_use = j;
                if (out_reg_of(&stages[j], g) == X) killed = true;    /* reads at j still saw the old value */
            }
            if (!killed && X == 0) end_use = true;
            bool need_buffer = (last_use >= k + 2) || (end_use && k != count - 1);
            if (need_buffer) {
                int hold_until = end_use ? count : last_use;
                if (k > 3 || buf_last_use[g] > k) return fail(out, bad_stage, k, PLAT_COMBINER_UNSUPPORTED_STAGE);
                if (g == 0) ps->buf_rgb = true; else ps->buf_a = true;
                buf_last_use[g] = hold_until;
            }
            where[g][X] = need_buffer ? W_BUFFER : W_CHAIN;           /* provisional */
        }
        /* Everything that was in the chain before this stage's output replaced it is gone,
         * except the values just produced. */
        for (int g = 0; g < 2; g++) {
            int X = out_reg_of(s, g);
            for (int r = 0; r < 4; r++) if (r != X && where[g][r] == W_CHAIN) where[g][r] = W_DEAD;
        }
        P.count = k + 1;
    }

    /* Final color is PREV. If either part is not in the chain, append a copy stage. */
    bool in_chain = where[0][0] == W_CHAIN && where[1][0] == W_CHAIN;
    if (count == 0) { if (out) *out = P; return PLAT_COMBINER_OK; }
    if (!in_chain) {
        if (count >= PICA_MAX_STAGES) return fail(out, bad_stage, count, PLAT_COMBINER_TOO_MANY_STAGES);
        PicaStage* ps = &P.st[count];
        memset(ps, 0, sizeof *ps);
        for (int g = 0; g < 2; g++) {
            PicaChannel* pc = g ? &ps->a : &ps->rgb;
            pc->func = PLAT_COMB_REPLACE; pc->scale = 1;
            for (int i = 0; i < 3; i++) default_operand(&pc->op[i]);
            int w = where[g][0];
            if (w == W_ZERO) { pc->op[0].src = PICA_SRC_CONST; }                    /* constant (0,0,0,0) */
            else if (w == W_BUFFER) pc->op[0].src = PICA_SRC_BUFFER;
            else if (w == W_CHAIN) pc->op[0].src = PICA_SRC_PREV;
            else return fail(out, bad_stage, count, PLAT_COMBINER_UNSUPPORTED_STAGE);
        }
        P.count = count + 1;
    }
    if (out) *out = P;
    return PLAT_COMBINER_OK;
}

/* ------------------------------------------------------------------ evaluators */
static float clamp01(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }

void plat_tev_eval_gx(const PlatCombinerStage* stages, int count,
                      const float tex[PICA_MAX_UNITS][4], const float raster[4], float out[4])
{
    float t8[TEV_GAME_UNITS][4] = { { 0 } }, zero[4] = { 0, 0, 0, 0 };
    memcpy(t8, tex, sizeof(float) * 4 * PICA_MAX_UNITS);
    plat_tev_eval_gx_ex(stages, count, t8, raster, zero, out);
}

void plat_tev_eval_gx_ex(const PlatCombinerStage* stages, int count,
                         const float tex[TEV_GAME_UNITS][4], const float raster[4], const float screen[4],
                         float out[4])
{
    float reg[4][4] = { { 0 } };
    for (int k = 0; k < count; k++) {
        const PlatCombinerStage* s = &stages[k];
        float res[4];
        for (int ch = 0; ch < 2; ch++) {
            const PlatTevChannel* c = ch ? &s->alpha : &s->color;
            PlatTevInput in[4]; inputs_of(c, in);
            int nc = ch ? 1 : 3;
            float v[4][3];
            for (int i = 0; i < 4; i++) {
                bool use_a = ch ? true : (((c->alpha_mask >> i) & 1) != 0);
                float rgba[4] = { 0, 0, 0, 0 };
                switch (in[i]) {
                    case PLAT_TEV_ZERO: break;
                    case PLAT_TEV_ONE:  rgba[0] = rgba[1] = rgba[2] = rgba[3] = 1.0f; break;
                    case PLAT_TEV_HALF: rgba[0] = rgba[1] = rgba[2] = rgba[3] = 0.5f; break;
                    case PLAT_TEV_KONST: memcpy(rgba, s->konst_color, sizeof rgba); break;
                    case PLAT_TEV_RASTER: memcpy(rgba, raster, sizeof rgba); break;
                    case PLAT_TEV_TEXTURE: memcpy(rgba, tex[s->tex_unit < TEV_GAME_UNITS ? s->tex_unit : 0], sizeof rgba); break;
                    case PLAT_TEV_SCREEN:  memcpy(rgba, screen, sizeof rgba); break;
                    default: { int r = reg_of(in[i]); if (r >= 0) memcpy(rgba, reg[r], sizeof rgba); }
                }
                for (int j = 0; j < nc; j++) v[i][j] = (ch || use_a) ? rgba[3] : rgba[j];
            }
            float scale = c->scale == PLAT_TEV_SCALE_2 ? 2.0f : c->scale == PLAT_TEV_SCALE_4 ? 4.0f :
                          c->scale == PLAT_TEV_SCALE_HALF ? 0.5f : 1.0f;
            float bias = c->bias == PLAT_TEV_BIAS_PLUS_HALF ? 0.5f : c->bias == PLAT_TEV_BIAS_MINUS_HALF ? -0.5f : 0.0f;
            for (int j = 0; j < nc; j++) {
                float t = (1.0f - v[2][j]) * v[0][j] + v[2][j] * v[1][j];
                float r = (c->op == PLAT_TEV_SUBTRACT ? v[3][j] - t : v[3][j] + t) + bias;
                res[ch ? 3 : j] = clamp01(r * scale);
            }
        }
        float* dst_rgb = reg[s->color.out_reg & 3];
        float* dst_a = reg[s->alpha.out_reg & 3];
        for (int j = 0; j < 3; j++) dst_rgb[j] = res[j];
        dst_a[3] = res[3];
    }
    memcpy(out, reg[0], 4 * sizeof(float));
}

static float opval(const PicaOperand* o, bool alpha_channel, const float rgba[4], int j)
{
    float v;
    if (alpha_channel) {
        v = o->comp == PICA_COMP_R ? rgba[0] : o->comp == PICA_COMP_G ? rgba[1] : o->comp == PICA_COMP_B ? rgba[2] : rgba[3];
    } else {
        switch (o->comp) {
            case PICA_COMP_ALPHA: v = rgba[3]; break;
            case PICA_COMP_R: v = rgba[0]; break;
            case PICA_COMP_G: v = rgba[1]; break;
            case PICA_COMP_B: v = rgba[2]; break;
            default: v = rgba[j]; break;
        }
    }
    return o->inv ? 1.0f - v : v;
}

static float run_func(PlatCombFunc f, float s0, float s1, float s2)
{
    switch (f) {
        case PLAT_COMB_REPLACE:      return s0;
        case PLAT_COMB_MODULATE:     return s0 * s1;
        case PLAT_COMB_ADD:          return s0 + s1;
        case PLAT_COMB_ADD_SIGNED:   return s0 + s1 - 0.5f;
        case PLAT_COMB_SUBTRACT:     return s0 - s1;
        case PLAT_COMB_INTERPOLATE:  return s0 * s2 + s1 * (1.0f - s2);
        case PLAT_COMB_MULTIPLY_ADD: return s0 * s1 + s2;
        default:                     return 0.0f;
    }
}

void plat_pica_eval(const PicaProgram* p, const float tex[PICA_MAX_UNITS][4],
                    const float primary[4], float out[4])
{
    float prev[4] = { 0, 0, 0, 0 }, buf[4] = { 0, 0, 0, 0 };
    for (int k = 0; k < p->count; k++) {
        const PicaStage* s = &p->st[k];
        float K[4];
        for (int i = 0; i < 4; i++) K[i] = (float)s->konst[i] / 255.0f;
        float res[4];
        for (int ch = 0; ch < 2; ch++) {
            const PicaChannel* c = ch ? &s->a : &s->rgb;
            int n = plat_combiner_operand_count(c->func);
            int nc = ch ? 1 : 3;
            for (int j = 0; j < nc; j++) {
                float v[3] = { 0, 0, 0 };
                for (int i = 0; i < n && i < 3; i++) {
                    const float* px = K;
                    switch (c->op[i].src) {
                        case PICA_SRC_PRIMARY: px = primary; break;
                        case PICA_SRC_TEX0: px = tex[0]; break;
                        case PICA_SRC_TEX1: px = tex[1]; break;
                        case PICA_SRC_TEX2: px = tex[2]; break;
                        case PICA_SRC_PREV: px = prev; break;
                        case PICA_SRC_BUFFER: px = buf; break;
                        default: px = K; break;
                    }
                    v[i] = opval(&c->op[i], ch != 0, px, j);
                }
                float r = clamp01(run_func(c->func, v[0], v[1], v[2]));
                res[ch ? 3 : j] = clamp01(r * (float)c->scale);
            }
        }
        if (s->buf_rgb) { buf[0] = res[0]; buf[1] = res[1]; buf[2] = res[2]; }
        if (s->buf_a) buf[3] = res[3];
        memcpy(prev, res, sizeof prev);
    }
    memcpy(out, prev, sizeof prev);
}
