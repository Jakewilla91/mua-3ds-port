#ifndef PLATFORM_TEVLOWER_H
#define PLATFORM_TEVLOWER_H

/* GX TEV program -> PICA200 combiner program (src/platform/common/tevlower.c).
 *
 * Shared by every backend: the 3DS backend programs citro3d from a PicaProgram, the host
 * backend lowers the same way so unsupported combiners show up on the PC.
 *
 * What the GX side means here (a PlatCombinerStage list):
 *   - PREV and REG0..REG2 start at (0,0,0,0) when the program starts.
 *   - each channel writes its result to out_reg (0 = PREV, 1..3 = REG0..REG2); color and
 *     alpha have separate out_regs, and rgb and alpha of a register are separate values.
 *   - the final color is PREV after the last stage.
 *   - PlatTevChannel.alpha_mask picks the alpha component for color-channel inputs.
 *   - PLAT_TEV_SCREEN (planner-made programs only) reads the previous pass's pixel. It uses texture
 *     unit 0 of the PICA, so such a program may not sample a game texture through unit 0.
 *
 * What the PICA side is (model, see docs/GFX_MAPPING.md for the sources of each point):
 *   - up to 6 stages. Each stage: per channel 3 operands, one function, a scale of 1/2/4,
 *     and ONE constant color per stage shared by both channels.
 *   - an operand = a source (primary color, texture 0..2, previous stage, buffer, constant),
 *     a component (native, alpha, R, G, B) and an optional "one minus".
 *   - the output of every stage is the next stage's PREV. A second, longer-lived value, the
 *     buffer, can be loaded with a stage's output (rgb and alpha separately), only for
 *     stages 0..3, and is read by later stages. That is the only storage beyond the chain,
 *     so at most one GX register value (per rgb/alpha) can live across stages.
 *   - results are clamped to 0..1 (so PlatTevChannel.clamp = false is treated as true).
 *   - there is no 0.5x scale, no negative constants and no multiply-subtract.
 */

#include "platform/gfx.h"

#define PICA_MAX_STAGES 6
#define PICA_MAX_UNITS  3
#define PICA_UV_SETS    2        /* texture coordinate sets in the canonical vertex */
#define PICA_UV_SCREEN  2        /* uv_set value of a unit that samples the previous pass at the pixel's own position */

typedef enum {
    PICA_SRC_CONST = 0, PICA_SRC_PRIMARY, PICA_SRC_TEX0, PICA_SRC_TEX1, PICA_SRC_TEX2,
    PICA_SRC_PREV, PICA_SRC_BUFFER
} PicaSrc;

typedef enum {
    PICA_COMP_NATIVE = 0,     /* rgb for a color operand, alpha for an alpha operand */
    PICA_COMP_ALPHA,          /* color operands only: alpha broadcast to rgb */
    PICA_COMP_R, PICA_COMP_G, PICA_COMP_B
} PicaComp;

typedef struct { uint8_t src; uint8_t comp; bool inv; } PicaOperand;

typedef struct {
    PlatCombFunc func;
    PicaOperand  op[3];       /* only plat_combiner_operand_count(func) of them are read */
    int          scale;       /* 1, 2 or 4 */
} PicaChannel;

typedef struct {
    PicaChannel rgb, a;
    uint8_t     konst[4];     /* the stage's constant color, RGBA, 0..255 */
    bool        buf_rgb, buf_a;   /* after this stage, copy its rgb / alpha output into the buffer */
} PicaStage;

typedef struct {
    int       count;
    PicaStage st[PICA_MAX_STAGES];
    int       uv_set[PICA_MAX_UNITS];   /* UV set each texture unit samples, -1 = unit unused */
    bool      unclamped_requested;      /* some channel had clamp = false (PICA always clamps) */
} PicaProgram;

/* Lower a GX combiner program. On success returns PLAT_COMBINER_OK and fills *out (count may be
 * stages+1: a final copy stage when PREV's value ended up somewhere else). On failure
 * returns PLAT_COMBINER_TOO_MANY_STAGES or PLAT_COMBINER_UNSUPPORTED_STAGE with *bad_stage
 * set, and *out is left in a defined, empty state. */
PlatCombinerResult plat_tev_lower(const PlatCombinerStage* stages, int count,
                                  PicaProgram* out, int* bad_stage);

/* Reference evaluators (floats 0..1), used by the tests to prove a lowering computes the
 * same color as the GX program. tex[unit] and raster are RGBA. */
void plat_tev_eval_gx(const PlatCombinerStage* stages, int count,
                      const float tex[PICA_MAX_UNITS][4], const float raster[4], float out[4]);
/* Same with up to 8 game texture units (GX has 8) and a SCREEN value (zeros for a first pass). */
#define TEV_GAME_UNITS 8
void plat_tev_eval_gx_ex(const PlatCombinerStage* stages, int count,
                         const float tex[TEV_GAME_UNITS][4], const float raster[4], const float screen[4],
                         float out[4]);
void plat_pica_eval(const PicaProgram* p, const float tex[PICA_MAX_UNITS][4],
                    const float primary[4], float out[4]);

#endif
