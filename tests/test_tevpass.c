/* Multipass planner: a plan must compute the same color as the GX program, single-pass programs must be
 * left exactly as plat_tev_lower makes them, and the executor must sequence targets correctly. */
#include "platform/tevpass.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static unsigned rng_state = 777;
static unsigned rnd(void) { rng_state = rng_state * 1664525u + 1013904223u; return rng_state >> 8; }
static float rnd_u8(void) { return (float)(rnd() % 256) / 255.0f; }

#define T PLAT_TEV_TEXTURE
#define R PLAT_TEV_RASTER
#define Z PLAT_TEV_ZERO
#define O PLAT_TEV_ONE
#define H PLAT_TEV_HALF
#define K PLAT_TEV_KONST
#define P PLAT_TEV_PREV
#define G0 PLAT_TEV_REG0
#define G1 PLAT_TEV_REG1
#define G2 PLAT_TEV_REG2

static PlatTevChannel ch(PlatTevInput a, PlatTevInput b, PlatTevInput c, PlatTevInput d, int out)
{
    PlatTevChannel x;
    memset(&x, 0, sizeof x);
    x.a = a; x.b = b; x.c = c; x.d = d;
    x.op = PLAT_TEV_ADD; x.bias = PLAT_TEV_BIAS_0; x.scale = PLAT_TEV_SCALE_1; x.clamp = true; x.out_reg = (uint8_t)out;
    return x;
}
static PlatCombinerStage stage(PlatTevChannel c, PlatTevChannel a, int unit)
{
    PlatCombinerStage s;
    memset(&s, 0, sizeof s);
    s.color = c; s.alpha = a; s.tex_unit = (uint8_t)unit;
    for (int i = 0; i < 4; i++) s.konst_color[i] = rnd_u8();
    return s;
}

/* Worst difference between the GX program and the plan over random inputs. */
static float compare(const PlatCombinerStage* st, int n, const PassPlan* plan, int samples)
{
    float worst = 0.0f;
    for (int i = 0; i < samples; i++) {
        float tex[TEV_GAME_UNITS][4], ras[4], zero[4] = { 0, 0, 0, 0 }, g[4], h[4];
        for (int u = 0; u < TEV_GAME_UNITS; u++) for (int j = 0; j < 4; j++) tex[u][j] = rnd_u8();
        for (int j = 0; j < 4; j++) ras[j] = rnd_u8();
        plat_tev_eval_gx_ex(st, n, tex, ras, zero, g);
        plat_pass_eval(plan, tex, ras, h);
        for (int j = 0; j < 4; j++) { float d = fabsf(g[j] - h[j]); if (d > worst) worst = d; }
    }
    return worst;
}

/* A stage built from shapes a PICA stage can run (replace, modulate, add, lerp, multiply-add), so that what the
 * planner has to solve is the resource limits, not unexpressible stages. reg_prob: percent of register inputs
 * and outputs that use REG0..2 instead of PREV. */
static PlatCombinerStage random_stage(int reg_prob, int nunits)
{
    static const PlatTevInput leaf[] = { O, H, K, T, R, T, R, K };
    PlatCombinerStage s;
    memset(&s, 0, sizeof s);
    PlatTevChannel* cs[2] = { &s.color, &s.alpha };
    for (int c = 0; c < 2; c++) {
        PlatTevChannel* x = cs[c];
        PlatTevInput v[4];
        for (int k = 0; k < 4; k++) {
            if (rnd() % 100 < 50) v[k] = (rnd() % 100 < (unsigned)reg_prob) ? (PlatTevInput)(G0 + rnd() % 3) : P;
            else v[k] = leaf[rnd() % 8];
        }
        switch (rnd() % 5) {
            case 0:  x->a = v[0]; x->b = Z; x->c = Z; x->d = Z; break;            /* replace */
            case 1:  x->a = Z; x->b = v[0]; x->c = v[1]; x->d = Z; break;         /* modulate */
            case 2:  x->a = v[0]; x->b = Z; x->c = Z; x->d = v[1]; break;         /* add */
            case 3:  x->a = v[0]; x->b = v[1]; x->c = v[2]; x->d = Z; break;      /* lerp */
            default: x->a = Z; x->b = v[0]; x->c = v[1]; x->d = v[2]; break;      /* multiply-add */
        }
        x->op = PLAT_TEV_ADD;
        x->bias = PLAT_TEV_BIAS_0;
        x->scale = (rnd() % 4 == 0) ? (rnd() & 1 ? PLAT_TEV_SCALE_2 : PLAT_TEV_SCALE_4) : PLAT_TEV_SCALE_1;
        x->clamp = true;
        x->out_reg = (uint8_t)((rnd() % 100 < (unsigned)reg_prob) ? 1 + rnd() % 3 : 0);
        x->alpha_mask = c == 0 && rnd() % 5 == 0 ? (uint8_t)(rnd() % 16) : 0;
    }
    for (int k = 0; k < 4; k++) s.konst_color[k] = rnd_u8();
    s.tex_unit = (uint8_t)(rnd() % nunits);
    s.texcoord = 0;
    return s;
}

static void test_single_pass_unchanged(void)
{
    int same = 0, total = 3000;
    for (int it = 0; it < total; it++) {
        int n = 1 + (int)(rnd() % 6);
        PlatCombinerStage s[6];
        for (int i = 0; i < n; i++) s[i] = random_stage(20, 3);
        PicaProgram direct; PassPlan plan; int bad1, bad2;
        PlatCombinerResult rd = plat_tev_lower(s, n, &direct, &bad1);
        PlatCombinerResult rp = plat_tev_plan(s, n, &plan, &bad2);
        if (rd == PLAT_COMBINER_OK) {
            CHECK(rp == PLAT_COMBINER_OK && plan.count == 1);
            CHECK(memcmp(&plan.pass[0].prog, &direct, sizeof direct) == 0);   /* byte for byte what it was */
            for (int u = 0; u < PICA_MAX_UNITS; u++) CHECK(plan.pass[0].unit_game[u] == (direct.uv_set[u] >= 0 ? u : PASS_UNIT_NONE));
            same++;
        }
    }
    printf("single pass: %d of %d programs lower directly and are untouched by the planner\n", same, total);
    CHECK(same > total / 10);
}

static void test_chain_programs(void)
{
    /* PREV-only chains of 7..14 stages: every cut has one live value, so all must plan and match. */
    int planned = 0, multi = 0, total = 400;
    float worst = 0.0f;
    for (int it = 0; it < total; it++) {
        int n = 7 + (int)(rnd() % 8);
        PlatCombinerStage s[TEV_MAX_STAGES];
        for (int i = 0; i < n; i++) s[i] = random_stage(0, 3);
        PassPlan plan; int bad;
        PlatCombinerResult r = plat_tev_plan(s, n, &plan, &bad);
        if (r != PLAT_COMBINER_OK) continue;      /* a stage the PICA cannot express alone (e.g. a multiply-subtract) */
        planned++;
        if (plan.count > 1) multi++;
        CHECK(plan.count >= 1 && plan.count <= PASS_MAX_PASSES);
        float w = compare(s, n, &plan, 6);
        if (w > worst) worst = w;
        if (w > 0.06f) { printf("FAIL chain %d (%d stages, %d passes): diff %.4f\n", it, n, plan.count, w); fails++; if (fails > 5) return; }
    }
    printf("chains: %d planned, %d needed several passes, worst diff %.4f (%d programs)\n", planned, multi, worst, total);
    CHECK(planned > total / 5 && multi > total / 10);
}

static void test_register_programs(void)
{
    int planned = 0, multi = 0, rejected = 0, total = 500;
    float worst = 0.0f;
    for (int it = 0; it < total; it++) {
        int n = 4 + (int)(rnd() % 9);
        PlatCombinerStage s[TEV_MAX_STAGES];
        for (int i = 0; i < n; i++) s[i] = random_stage(35, 3);
        PassPlan plan; int bad;
        PlatCombinerResult r = plat_tev_plan(s, n, &plan, &bad);
        if (r != PLAT_COMBINER_OK) { rejected++; CHECK(plan.count == 0); continue; }
        planned++;
        if (plan.count > 1) multi++;
        float w = compare(s, n, &plan, 6);
        if (w > worst) worst = w;
        if (w > 0.06f) { printf("FAIL registers %d (%d stages, %d passes): diff %.4f\n", it, n, plan.count, w); fails++; if (fails > 5) return; }
    }
    printf("registers: %d planned (%d multipass), %d rejected, worst diff %.4f (%d programs)\n", planned, multi, rejected, worst, total);
    CHECK(planned > total / 10 && multi > 0);
}

static void test_texture_units(void)
{
    /* four distinct game textures in one program: more than the three units; also units 4..7 exist in GX */
    PlatCombinerStage s[4];
    s[0] = stage(ch(Z, T, R, Z, 0), ch(Z, T, R, Z, 0), 4);
    s[1] = stage(ch(Z, T, P, Z, 0), ch(Z, T, P, Z, 0), 5);
    s[2] = stage(ch(Z, T, P, Z, 0), ch(Z, T, P, Z, 0), 6);
    s[3] = stage(ch(Z, T, P, Z, 0), ch(Z, T, P, Z, 0), 7);
    PassPlan plan; int bad = -1;
    PlatCombinerResult r = plat_tev_plan(s, 4, &plan, &bad);
    CHECK(r == PLAT_COMBINER_OK);
    if (r == PLAT_COMBINER_OK) {
        CHECK(plan.count == 2);
        CHECK(compare(s, 4, &plan, 20) < 0.02f);
        for (int k = 0; k < plan.count; k++) {
            const PassProgram* p = &plan.pass[k];
            for (int h = 0; h < PICA_MAX_UNITS; h++) {
                if (p->unit_game[h] == PASS_UNIT_SCREEN) CHECK(h == 0 && k > 0);
                if (p->unit_game[h] >= 0) CHECK(p->unit_game[h] >= 4 && (k == 0 || h >= 1));
            }
        }
    }
    /* three textures on units 5,6,7, one pass, renumbered */
    PlatCombinerStage t3[3] = { s[1], s[2], s[3] };
    r = plat_tev_plan(t3, 3, &plan, &bad);
    CHECK(r == PLAT_COMBINER_OK && plan.count == 1);
    CHECK(compare(t3, 3, &plan, 20) < 0.02f);
    /* a unit that does not exist */
    t3[0].tex_unit = 8;
    CHECK(plat_tev_plan(t3, 3, &plan, &bad) == PLAT_COMBINER_UNSUPPORTED_STAGE && bad == 0);
}

static void test_rejections(void)
{
    PassPlan plan; int bad = -1;
    /* a multiply-subtract cannot be a PICA stage in any pass */
    PlatCombinerStage s[8];
    for (int i = 0; i < 8; i++) s[i] = stage(ch(Z, R, P, Z, 0), ch(Z, R, P, Z, 0), 0);
    s[5].color = ch(Z, T, R, P, 0); s[5].color.op = PLAT_TEV_SUBTRACT;
    CHECK(plat_tev_plan(s, 8, &plan, &bad) == PLAT_COMBINER_UNSUPPORTED_STAGE && bad == 5 && plan.count == 0);

    /* two independent 6-stage chains combined in the last stage: one texel cannot carry both */
    PlatCombinerStage c[13];
    for (int i = 0; i < 6; i++) c[i] = stage(ch(Z, T, i ? G0 : R, Z, 1), ch(Z, T, i ? G0 : R, Z, 1), 0);
    for (int i = 0; i < 6; i++) c[6 + i] = stage(ch(Z, T, i ? G1 : R, Z, 2), ch(Z, T, i ? G1 : R, Z, 2), 1);
    c[12] = stage(ch(Z, G0, G1, Z, 0), ch(Z, G0, G1, Z, 0), 0);
    CHECK(plat_tev_plan(c, 13, &plan, &bad) == PLAT_COMBINER_TOO_MANY_STAGES && bad == 13 && plan.count == 0);

    /* more than GX's 16 stages; SCREEN from game code; out-of-range enum */
    PlatCombinerStage big[17];
    for (int i = 0; i < 17; i++) big[i] = stage(ch(Z, R, P, Z, 0), ch(Z, R, P, Z, 0), 0);
    CHECK(plat_tev_plan(big, 17, &plan, &bad) == PLAT_COMBINER_TOO_MANY_STAGES);
    s[0] = stage(ch(Z, PLAT_TEV_SCREEN, R, Z, 0), ch(Z, R, R, Z, 0), 0);
    CHECK(plat_tev_plan(s, 1, &plan, &bad) == PLAT_COMBINER_UNSUPPORTED_STAGE && bad == 0);
    s[0] = stage(ch(Z, R, R, Z, 9), ch(Z, R, R, Z, 0), 0);
    CHECK(plat_tev_plan(s, 1, &plan, &bad) == PLAT_COMBINER_UNSUPPORTED_STAGE && bad == 0);

    /* empty program and a long program whose result is constant */
    CHECK(plat_tev_plan(s, 0, &plan, &bad) == PLAT_COMBINER_OK && plan.count == 1);
    for (int i = 0; i < 10; i++) big[i] = stage(ch(Z, R, P, Z, 1), ch(Z, R, P, Z, 1), 0);   /* writes REG0 only */
    CHECK(plat_tev_plan(big, 10, &plan, &bad) == PLAT_COMBINER_OK);
    float tex[TEV_GAME_UNITS][4] = { { 0 } }, ras[4] = { 1, 1, 1, 1 }, out[4];
    plat_pass_eval(&plan, tex, ras, out);
    CHECK(out[0] == 0.0f && out[1] == 0.0f && out[2] == 0.0f && out[3] == 0.0f);     /* PREV never written */
}

/* ---- the executor against a simulated one-pixel backend ------------------------------------------ */
typedef struct {
    float target[2][4];
    bool  written[2];
    float result[4];
    bool  have_result;
    float tex[TEV_GAME_UNITS][4], ras[4];
    float cur[4];
    int   cur_target, cur_read;
    const PassProgram* prog;
    int   begins, draws, ends, fail_begin_at;
    int   order_errors;
} Sim;

static bool sim_begin(void* ctx, int pass, int target, int read_target, const PassProgram* p)
{
    Sim* s = (Sim*)ctx;
    if (pass == s->fail_begin_at) return false;
    s->begins++;
    if (read_target >= 0 && !s->written[read_target]) s->order_errors++;     /* reading before it was drawn */
    if (read_target >= 0 && read_target == target) s->order_errors++;        /* reading what it is writing */
    if (target >= 0) { memset(s->target[target], 0, sizeof s->target[target]); s->written[target] = false; }
    s->cur_target = target; s->cur_read = read_target; s->prog = p;
    return true;
}
static void sim_draw(void* ctx, int pass)
{
    Sim* s = (Sim*)ctx;
    (void)pass;
    float hw[PICA_MAX_UNITS][4];
    for (int h = 0; h < PICA_MAX_UNITS; h++) {
        int g = s->prog->unit_game[h];
        if (g >= 0) memcpy(hw[h], s->tex[g], sizeof hw[h]);
        else if (g == PASS_UNIT_SCREEN) { if (s->cur_read < 0) s->order_errors++; else memcpy(hw[h], s->target[s->cur_read], sizeof hw[h]); }
        else memset(hw[h], 0, sizeof hw[h]);
    }
    plat_pica_eval(&s->prog->prog, hw, s->ras, s->cur);
    s->draws++;
}
static void sim_end(void* ctx, int pass)
{
    Sim* s = (Sim*)ctx;
    (void)pass;
    s->ends++;
    if (s->cur_target >= 0) {
        for (int j = 0; j < 4; j++) s->target[s->cur_target][j] = (float)(int)(s->cur[j] * 255.0f + 0.5f) / 255.0f;
        s->written[s->cur_target] = true;
    } else { memcpy(s->result, s->cur, sizeof s->result); s->have_result = true; }
}

static void test_executor(void)
{
    static const PassOps ops = { sim_begin, sim_draw, sim_end };
    int ran = 0, total = 300, multi = 0;
    float worst = 0.0f;
    for (int it = 0; it < total; it++) {
        int n = 5 + (int)(rnd() % 10);
        PlatCombinerStage s[TEV_MAX_STAGES];
        for (int i = 0; i < n; i++) s[i] = random_stage(10, 4 + (int)(rnd() % 3));
        PassPlan plan; int bad;
        if (plat_tev_plan(s, n, &plan, &bad) != PLAT_COMBINER_OK) continue;
        Sim sim;
        memset(&sim, 0, sizeof sim);
        sim.fail_begin_at = -1;
        for (int u = 0; u < TEV_GAME_UNITS; u++) for (int j = 0; j < 4; j++) sim.tex[u][j] = rnd_u8();
        for (int j = 0; j < 4; j++) sim.ras[j] = rnd_u8();
        CHECK(plat_pass_run(&plan, &ops, &sim));
        CHECK(sim.order_errors == 0 && sim.begins == plan.count && sim.draws == plan.count && sim.ends == plan.count && sim.have_result);
        float g[4], zero[4] = { 0, 0, 0, 0 };
        plat_tev_eval_gx_ex(s, n, sim.tex, sim.ras, zero, g);
        for (int j = 0; j < 4; j++) { float d = fabsf(g[j] - sim.result[j]); if (d > worst) worst = d; }
        ran++;
        if (plan.count > 1) multi++;

        if (plan.count > 1) {          /* a begin that fails stops the run without drawing the rest */
            Sim f = sim;
            memset(&f.written, 0, sizeof f.written); f.have_result = false; f.begins = f.draws = f.ends = 0; f.order_errors = 0;
            f.fail_begin_at = plan.count - 1;
            CHECK(!plat_pass_run(&plan, &ops, &f));
            CHECK(f.begins == plan.count - 1 && f.draws == plan.count - 1 && f.ends == plan.count - 1 && !f.have_result);
        }
    }
    printf("executor: %d programs run through the simulated backend (%d multipass), worst diff %.4f\n", ran, multi, worst);
    CHECK(worst < 0.06f && ran > total / 5 && multi > 0);
    PassPlan none; memset(&none, 0, sizeof none);
    CHECK(!plat_pass_run(&none, &ops, NULL) && !plat_pass_run(NULL, &ops, NULL));
}

int main(void)
{
    test_single_pass_unchanged();
    test_chain_programs();
    test_register_programs();
    test_texture_units();
    test_rejections();
    test_executor();
    printf(fails ? "%d failure(s)\n" : "tevpass: all passed\n", fails);
    return fails != 0;
}
