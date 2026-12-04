#ifndef PLATFORM_TEVPASS_H
#define PLATFORM_TEVPASS_H

/* Multipass execution of GX TEV programs the PICA cannot run in one pass
 * (src/platform/common/tevpass.c; shared by every backend).
 *
 * The hardware limits a pass to 6 stages, one extra live value (the buffer) and 3 texture units. A GX
 * program can have 16 stages, several live registers and up to 8 textures. Such a program is split in
 * passes. Every pass redraws the same mesh; all but the last render into an offscreen RGBA8 target,
 * and the next pass reads that target at the fragment's OWN pixel through PLAT_TEV_SCREEN. The last
 * pass draws into the real screen with the game's blend, depth test, alpha test and fog.
 *
 * What one pass hands to the next is ONE texel, (rgb of one value, alpha of one value), because a pass
 * has one color target and reads at most one earlier pass. So the plan is a chain, and at every cut at
 * most one rgb value and one alpha value may be live; anything else the later pass needs must be
 * recomputed from the raster color, textures and constants. The planner searches the cuts (any pair
 * made of the last definitions of GX registers at a stage boundary) for the fewest passes, and each
 * candidate pass is checked by actually lowering it with plat_tev_lower, so a plan is only returned if
 * the hardware model can run every pass. Programs that cannot be cut that way are rejected.
 *
 * Other things a plan changes:
 *   - stages whose results the pass does not need are dropped, and the dead channel of a kept stage
 *     becomes a constant write;
 *   - game texture units are renumbered onto hardware units when needed (a pass that reads the
 *     previous pass has only hardware units 1 and 2 for game textures, because the previous pass is
 *     sampled through unit 0 in projective mode);
 *   - a program that lowers in a single pass exactly as plat_tev_lower would is never changed
 *     (identity unit mapping, no dropped stages).
 *
 * Known approximation (document, not hidden): the intermediate target holds, per pixel, the fragment
 * the pass kept (depth test within the draw, or draw order without depth). If one draw covers a pixel
 * with several fragments that all survive the final pass's own tests (alpha blending, or depth test
 * off), the later pass sees only the kept one. Opaque meshes with a depth test are exact. */

#include "platform/tevlower.h"

#define TEV_MAX_STAGES    16      /* GX limit */
#define PASS_MAX_PASSES   4
#define PASS_UNIT_NONE    (-1)
#define PASS_UNIT_SCREEN  (-2)

typedef struct {
    PicaProgram prog;                       /* lowered; its units are HARDWARE units */
    int         unit_game[PICA_MAX_UNITS];  /* hardware unit -> game texture unit to bind, PASS_UNIT_SCREEN
                                             * (the previous pass's target), or PASS_UNIT_NONE */
} PassProgram;

typedef struct {
    int         count;                      /* 1..PASS_MAX_PASSES; pass k reads the result of pass k-1 */
    PassProgram pass[PASS_MAX_PASSES];
    bool        unclamped_requested;
    int         lowerings;                  /* how many lowerings the search needed (diagnostics) */
} PassPlan;

/* Plan a GX program. PLAT_COMBINER_OK fills *out. Otherwise *out is empty (count 0) and the result is
 * UNSUPPORTED_STAGE with *bad_stage = a stage that cannot be expressed even alone, or TOO_MANY_STAGES
 * with *bad_stage = count when every stage is fine but no chain of passes holds them. */
PlatCombinerResult plat_tev_plan(const PlatCombinerStage* stages, int count, PassPlan* out, int* bad_stage);

/* Reference evaluator: runs the plan the way the GPU would (each pass's result is rounded to 8 bits, like
 * the target it is stored in). tex is indexed by GAME unit. */
void plat_pass_eval(const PassPlan* plan, const float tex[TEV_GAME_UNITS][4], const float raster[4], float out[4]);

/* ---- executor ----------------------------------------------------------------------------------
 * plat_pass_run drives a plan through backend operations, so the sequencing (targets, ping-pong,
 * which pass reads what) is one piece of code that the tests run against a simulated backend.
 * Targets are numbered 0 and 1 and alternate: pass k writes target k & 1 and reads target (k-1) & 1;
 * the last pass writes the real screen (target -1). */
typedef struct {
    /* Prepare pass k: make `target` the destination (clear it) and `read_target` the source of the
     * SCREEN unit (-1: none). Return false if that cannot be done; the run stops. */
    bool (*begin)(void* ctx, int pass, int target, int read_target, const PassProgram* p);
    void (*draw)(void* ctx, int pass);
    void (*end)(void* ctx, int pass);          /* after the pass drew; every pass whose begin succeeded gets one */
} PassOps;

/* Returns true if every pass ran. If a begin fails, the run stops there: earlier passes were drawn and ended, the
 * failed one and the rest were not (the backend decides what to show; the 3DS draws nothing). */
bool plat_pass_run(const PassPlan* plan, const PassOps* ops, void* ctx);

#endif
