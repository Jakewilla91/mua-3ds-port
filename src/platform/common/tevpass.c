/* Multipass planner, evaluator and executor. See include/platform/tevpass.h for the model.
 *
 * Data model: every stage has two channel "nodes" (color = 2*i, alpha = 2*i + 1). A node reads up to
 * four inputs; a register input resolves to the node that last wrote it (or to "never written" = zero).
 * A pass computes a target (color node, alpha node) from a backward slice of the node graph that
 * stops at the nodes the previous pass delivered. */

#include "platform/tevpass.h"
#include <string.h>

#define MAX_NODES   (2 * TEV_MAX_STAGES)
#define MAX_STATES  (TEV_MAX_STAGES * 16 + 1)
#define LOWER_BUDGET 4000          /* lowerings per plan; the search gives up (TOO_MANY_STAGES) past it */

typedef struct { int c, a; } State;     /* node ids, -1 = zero */

typedef struct {
    const PlatCombinerStage* st;
    int  n;
    int  dep[MAX_NODES][4];             /* >= 0 node; -1 register never written; -2 not a register input */
    int  snap_c[TEV_MAX_STAGES + 1][4]; /* last color / alpha definition of each register before stage b */
    int  snap_a[TEV_MAX_STAGES + 1][4];
    State fin;
    int  lowerings;
} Graph;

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

static PlatTevInput* in_ptr(PlatTevChannel* c, int m) { return m == 0 ? &c->a : m == 1 ? &c->b : m == 2 ? &c->c : &c->d; }
static PlatTevInput  in_get(const PlatTevChannel* c, int m) { return m == 0 ? c->a : m == 1 ? c->b : m == 2 ? c->c : c->d; }

static void graph_build(Graph* g, const PlatCombinerStage* st, int n)
{
    int lc[4] = { -1, -1, -1, -1 }, la[4] = { -1, -1, -1, -1 };
    memset(g, 0, sizeof *g);
    g->st = st; g->n = n;
    for (int i = 0; i < n; i++) {
        memcpy(g->snap_c[i], lc, sizeof lc);
        memcpy(g->snap_a[i], la, sizeof la);
        for (int ch = 0; ch < 2; ch++) {
            const PlatTevChannel* c = ch ? &st[i].alpha : &st[i].color;
            for (int m = 0; m < 4; m++) {
                int r = reg_of(in_get(c, m));
                int grp = ch ? 1 : ((c->alpha_mask >> m) & 1);
                g->dep[2 * i + ch][m] = r < 0 ? -2 : (grp ? la[r] : lc[r]);
            }
        }
        lc[st[i].color.out_reg & 3] = 2 * i;
        la[st[i].alpha.out_reg & 3] = 2 * i + 1;
    }
    memcpy(g->snap_c[n], lc, sizeof lc);
    memcpy(g->snap_a[n], la, sizeof la);
    g->fin.c = lc[0]; g->fin.a = la[0];
}

static bool state_eq(State x, State y) { return x.c == y.c && x.a == y.a; }

static PlatTevChannel zero_channel(int out_reg)
{
    PlatTevChannel x;
    memset(&x, 0, sizeof x);
    x.a = x.b = x.c = x.d = PLAT_TEV_ZERO;
    x.op = PLAT_TEV_ADD; x.bias = PLAT_TEV_BIAS_0; x.scale = PLAT_TEV_SCALE_1; x.clamp = true;
    x.out_reg = (uint8_t)out_reg;
    return x;
}

static PlatTevInput reg_input(int r) { return r == 0 ? PLAT_TEV_PREV : r == 1 ? PLAT_TEV_REG0 : r == 2 ? PLAT_TEV_REG1 : PLAT_TEV_REG2; }

/* Build the pass that turns `from` (NULL = nothing yet) into `to`, and lower it. */
static bool build_pass(Graph* g, const State* from, State to, bool is_final, PassProgram* out)
{
    bool in[MAX_NODES];
    int  stack[2 * MAX_NODES], sp = 0;
    memset(in, 0, sizeof in);
#define IS_FROM(d) (from && ((d) == from->c || (d) == from->a))
    if (to.c >= 0 && !IS_FROM(to.c)) stack[sp++] = to.c;
    if (to.a >= 0 && !IS_FROM(to.a)) stack[sp++] = to.a;
    while (sp) {
        int d = stack[--sp];
        if (in[d]) continue;
        in[d] = true;
        for (int m = 0; m < 4; m++) {
            int dep = g->dep[d][m];
            if (dep >= 0 && !IS_FROM(dep) && !in[dep]) stack[sp++] = dep;
        }
    }

    PlatCombinerStage list[PICA_MAX_STAGES + 1];
    int  nl = 0;
    bool screen = false;
    for (int i = 0; i < g->n; i++) {
        if (!in[2 * i] && !in[2 * i + 1]) continue;
        if (nl >= PICA_MAX_STAGES) return false;
        PlatCombinerStage s = g->st[i];
        for (int ch = 0; ch < 2; ch++) {
            PlatTevChannel* c = ch ? &s.alpha : &s.color;
            if (!in[2 * i + ch]) { *c = zero_channel(c->out_reg); continue; }
            for (int m = 0; m < 4; m++) {
                int dep = g->dep[2 * i + ch][m];
                if (dep >= 0 && IS_FROM(dep)) { *in_ptr(c, m) = PLAT_TEV_SCREEN; screen = true; }
            }
        }
        list[nl++] = s;
    }

    /* Does the lowering's own "final color is PREV" rule give (to.c, to.a)? If not, add a copy stage. */
    bool ok_c = to.c < 0 || (in[to.c] && g->st[to.c / 2].color.out_reg == 0);
    bool ok_a = to.a < 0 || (in[to.a] && g->st[to.a / 2].alpha.out_reg == 0);
    if (nl == 0 || !ok_c || !ok_a) {
        if (nl >= PICA_MAX_STAGES) return false;
        PlatCombinerStage f;
        memset(&f, 0, sizeof f);
        f.color = zero_channel(0); f.alpha = zero_channel(0);
        f.color.a = to.c < 0 ? PLAT_TEV_ZERO : IS_FROM(to.c) ? PLAT_TEV_SCREEN : reg_input(g->st[to.c / 2].color.out_reg & 3);
        f.alpha.a = to.a < 0 ? PLAT_TEV_ZERO : IS_FROM(to.a) ? PLAT_TEV_SCREEN : reg_input(g->st[to.a / 2].alpha.out_reg & 3);
        if (f.color.a == PLAT_TEV_SCREEN || f.alpha.a == PLAT_TEV_SCREEN) screen = true;
        list[nl++] = f;
    }
#undef IS_FROM
    (void)is_final;

    /* Game units -> hardware units. Identity when it fits (keeps ordinary programs as they were). */
    int order[TEV_GAME_UNITS], nu = 0;
    for (int i = 0; i < nl; i++) {
        bool uses = false;
        for (int ch = 0; ch < 2; ch++) {
            const PlatTevChannel* c = ch ? &list[i].alpha : &list[i].color;
            for (int m = 0; m < 4; m++) if (in_get(c, m) == PLAT_TEV_TEXTURE) uses = true;
        }
        if (!uses) continue;
        int u = list[i].tex_unit;
        if (u >= TEV_GAME_UNITS) return false;
        bool seen = false;
        for (int k = 0; k < nu; k++) seen = seen || order[k] == u;
        if (!seen) order[nu++] = u;
    }
    int hw_of[TEV_GAME_UNITS];
    for (int u = 0; u < TEV_GAME_UNITS; u++) hw_of[u] = -1;
    bool ident = !screen;
    for (int k = 0; k < nu; k++) if (order[k] >= PICA_MAX_UNITS) ident = false;
    int first_hw = screen ? 1 : 0;
    if (nu > PICA_MAX_UNITS - first_hw) return false;
    for (int k = 0; k < nu; k++) hw_of[order[k]] = ident ? order[k] : first_hw + k;

    for (int u = 0; u < PICA_MAX_UNITS; u++) out->unit_game[u] = PASS_UNIT_NONE;
    for (int u = 0; u < TEV_GAME_UNITS; u++) if (hw_of[u] >= 0) out->unit_game[hw_of[u]] = u;
    if (screen) out->unit_game[0] = PASS_UNIT_SCREEN;
    for (int i = 0; i < nl; i++) {
        bool uses = false;
        for (int ch = 0; ch < 2; ch++) {
            const PlatTevChannel* c = ch ? &list[i].alpha : &list[i].color;
            for (int m = 0; m < 4; m++) if (in_get(c, m) == PLAT_TEV_TEXTURE) uses = true;
        }
        if (uses) list[i].tex_unit = (uint8_t)hw_of[list[i].tex_unit];
    }

    g->lowerings++;
    int bad = 0;
    if (plat_tev_lower(list, nl, &out->prog, &bad) != PLAT_COMBINER_OK) return false;
    return true;
}

/* First stage that cannot be expressed on the PICA even alone with every register fed from a texel. */
static int find_culprit(const PlatCombinerStage* st, int n)
{
    for (int i = 0; i < n; i++) {
        PlatCombinerStage s = st[i];
        s.color.out_reg = 0; s.alpha.out_reg = 0;
        for (int ch = 0; ch < 2; ch++) {
            PlatTevChannel* c = ch ? &s.alpha : &s.color;
            for (int m = 0; m < 4; m++) if (reg_of(in_get(c, m)) >= 0) *in_ptr(c, m) = PLAT_TEV_SCREEN;
        }
        bool uses = false;
        for (int ch = 0; ch < 2; ch++) {
            const PlatTevChannel* c = ch ? &s.alpha : &s.color;
            for (int m = 0; m < 4; m++) if (in_get(c, m) == PLAT_TEV_TEXTURE) uses = true;
        }
        if (uses) s.tex_unit = 1;       /* any unit but 0: only the stage's own shape is tested */
        PicaProgram p;
        int bad;
        if (plat_tev_lower(&s, 1, &p, &bad) != PLAT_COMBINER_OK) return i;
    }
    return -1;
}

static PlatCombinerResult plan_fail(PassPlan* out, int* bad, int stage, PlatCombinerResult r)
{
    if (out) memset(out, 0, sizeof *out);
    if (bad) *bad = stage;
    return r;
}

PlatCombinerResult plat_tev_plan(const PlatCombinerStage* stages, int count, PassPlan* out, int* bad_stage)
{
    PassPlan P;
    memset(&P, 0, sizeof P);
    if (!stages || count < 0 || count > TEV_MAX_STAGES) return plan_fail(out, bad_stage, count < 0 ? 0 : TEV_MAX_STAGES, PLAT_COMBINER_TOO_MANY_STAGES);
    for (int i = 0; i < count; i++) {
        const PlatCombinerStage* s = &stages[i];
        if (s->color.out_reg > 3 || s->alpha.out_reg > 3 ||
            s->color.scale > PLAT_TEV_SCALE_HALF || s->alpha.scale > PLAT_TEV_SCALE_HALF ||
            s->color.bias > PLAT_TEV_BIAS_MINUS_HALF || s->alpha.bias > PLAT_TEV_BIAS_MINUS_HALF)
            return plan_fail(out, bad_stage, i, PLAT_COMBINER_UNSUPPORTED_STAGE);
        bool has_unit_use = false;
        for (int ch = 0; ch < 2; ch++) {
            const PlatTevChannel* c = ch ? &s->alpha : &s->color;
            for (int m = 0; m < 4; m++) {
                if (in_get(c, m) == PLAT_TEV_SCREEN) return plan_fail(out, bad_stage, i, PLAT_COMBINER_UNSUPPORTED_STAGE);
                if (in_get(c, m) == PLAT_TEV_TEXTURE) has_unit_use = true;
            }
        }
        if (has_unit_use && s->tex_unit >= TEV_GAME_UNITS) return plan_fail(out, bad_stage, i, PLAT_COMBINER_UNSUPPORTED_STAGE);
    }

    /* 1. As before: one pass, exactly plat_tev_lower's result. */
    {
        bool units_ok = true;
        for (int i = 0; i < count; i++) {
            bool uses = false;
            for (int ch = 0; ch < 2; ch++) {
                const PlatTevChannel* c = ch ? &stages[i].alpha : &stages[i].color;
                for (int m = 0; m < 4; m++) if (in_get(c, m) == PLAT_TEV_TEXTURE) uses = true;
            }
            if (uses && stages[i].tex_unit >= PICA_MAX_UNITS) units_ok = false;
        }
        PassProgram* p0 = &P.pass[0];
        int bad = 0;
        if (units_ok && count <= PICA_MAX_STAGES && plat_tev_lower(stages, count, &p0->prog, &bad) == PLAT_COMBINER_OK) {
            for (int u = 0; u < PICA_MAX_UNITS; u++) p0->unit_game[u] = p0->prog.uv_set[u] >= 0 ? u : PASS_UNIT_NONE;
            P.count = 1;
            P.unclamped_requested = p0->prog.unclamped_requested;
            P.lowerings = 1;
            if (out) *out = P;
            return PLAT_COMBINER_OK;
        }
    }

    int culprit = find_culprit(stages, count);
    if (culprit >= 0) return plan_fail(out, bad_stage, culprit, PLAT_COMBINER_UNSUPPORTED_STAGE);

    /* 2. Search a chain of passes. */
    static Graph g;                 /* big; the planner is not reentrant */
    graph_build(&g, stages, count);
    State S[MAX_STATES];
    int ns = 0;
    for (int b = 1; b < count; b++)
        for (int rc = 0; rc < 4; rc++) for (int ra = 0; ra < 4; ra++) {
            State s = { g.snap_c[b][rc], g.snap_a[b][ra] };
            if (s.c < 0 && s.a < 0) continue;
            if (state_eq(s, g.fin)) continue;
            bool dup = false;
            for (int k = 0; k < ns && !dup; k++) dup = state_eq(S[k], s);
            if (!dup && ns < MAX_STATES) S[ns++] = s;
        }

    int  dist[MAX_STATES], prev[MAX_STATES];
    static PassProgram progs[MAX_STATES];       /* the pass that produces state i from prev[i] */
    for (int i = 0; i < ns; i++) { dist[i] = 1 << 20; prev[i] = -1; }

    PassProgram fin_prog;
    int fin_from = -2, total = 0;
    for (int level = 0; level < PASS_MAX_PASSES && fin_from == -2; level++) {
        /* level 0: from nothing. level L: from states reached in L passes. */
        if (level == 0) {
            if (build_pass(&g, NULL, g.fin, true, &fin_prog)) { fin_from = -1; total = 1; break; }
            for (int j = 0; j < ns; j++)
                if (g.lowerings < LOWER_BUDGET && build_pass(&g, NULL, S[j], false, &progs[j])) { dist[j] = 1; prev[j] = -1; }
        } else {
            for (int i = 0; i < ns && fin_from == -2; i++) {
                if (dist[i] != level) continue;
                if (g.lowerings < LOWER_BUDGET && build_pass(&g, &S[i], g.fin, true, &fin_prog)) { fin_from = i; total = level + 1; }
            }
            if (fin_from != -2 || level + 1 >= PASS_MAX_PASSES) break;
            for (int i = 0; i < ns; i++) {
                if (dist[i] != level) continue;
                for (int j = 0; j < ns; j++) {
                    if (dist[j] <= level + 1 || i == j) continue;
                    if (g.lowerings < LOWER_BUDGET && build_pass(&g, &S[i], S[j], false, &progs[j]) ) { dist[j] = level + 1; prev[j] = i; }
                }
            }
        }
    }
    P.lowerings = g.lowerings;
    if (fin_from == -2) return plan_fail(out, bad_stage, count, PLAT_COMBINER_TOO_MANY_STAGES);

    /* Walk back. Rebuild instead of keeping every candidate's program: progs[j] may have been
     * overwritten by a later, longer candidate path only if dist improved, which never happens
     * (dist only decreases when strictly smaller), so progs[] of the chosen path are the ones kept. */
    int path[PASS_MAX_PASSES], np = 0;
    for (int i = fin_from; i >= 0; i = prev[i]) path[np++] = i;
    P.count = 0;
    for (int k = np - 1; k >= 0; k--) P.pass[P.count++] = progs[path[k]];
    P.pass[P.count++] = fin_prog;
    (void)total;
    for (int k = 0; k < P.count; k++) if (P.pass[k].prog.unclamped_requested) P.unclamped_requested = true;
    if (out) *out = P;
    return PLAT_COMBINER_OK;
}

/* ------------------------------------------------------------------ evaluator and executor */
static float q8f(float v)
{
    if (!(v > 0.0f)) return 0.0f;
    if (v >= 1.0f) return 1.0f;
    return (float)(int)(v * 255.0f + 0.5f) / 255.0f;
}

void plat_pass_eval(const PassPlan* plan, const float tex[TEV_GAME_UNITS][4], const float raster[4], float out[4])
{
    float screen[4] = { 0, 0, 0, 0 };
    for (int k = 0; k < plan->count; k++) {
        const PassProgram* p = &plan->pass[k];
        float hw[PICA_MAX_UNITS][4], res[4];
        for (int h = 0; h < PICA_MAX_UNITS; h++) {
            int g = p->unit_game[h];
            if (g >= 0) memcpy(hw[h], tex[g], sizeof hw[h]);
            else if (g == PASS_UNIT_SCREEN) memcpy(hw[h], screen, sizeof hw[h]);
            else memset(hw[h], 0, sizeof hw[h]);
        }
        plat_pica_eval(&p->prog, hw, raster, res);
        for (int j = 0; j < 4; j++) screen[j] = q8f(res[j]);       /* stored in an RGBA8 target */
        if (k == plan->count - 1) memcpy(out, res, sizeof res);
    }
    if (plan->count == 0) memset(out, 0, 4 * sizeof(float));
}

bool plat_pass_run(const PassPlan* plan, const PassOps* ops, void* ctx)
{
    if (!plan || !ops || plan->count < 1 || plan->count > PASS_MAX_PASSES) return false;
    for (int k = 0; k < plan->count; k++) {
        int target = (k == plan->count - 1) ? -1 : (k & 1);
        int read = k == 0 ? -1 : ((k - 1) & 1);
        if (!ops->begin(ctx, k, target, read, &plan->pass[k])) return false;
        ops->draw(ctx, k);
        ops->end(ctx, k);
    }
    return true;
}
