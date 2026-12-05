#ifndef PLATFORM_GFX_H
#define PLATFORM_GFX_H

/* Graphics interface.
 *
 * Shaped after what a Wii (GX) title asks of its renderer: vertex attribute
 * layouts, fixed-function render state, hardware lights, and TEV color
 * combiner stages. Backends translate these into whatever the target does:
 *   - host: logs/validates, draws nothing
 *   - n3ds: citro3d / PICA200 (see docs/GFX_MAPPING.md for the gaps)
 *
 * Keep this header free of platform types. Game code only sees this file.
 */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/* ------------------------------------------------------------------ */
/* Capabilities: query these instead of hard-coding hardware limits.   */
/* ------------------------------------------------------------------ */
typedef struct {
    int  max_combiner_stages;   /* 3DS: 6   (GX: 16) */
    int  max_texture_units;     /* 3DS: 3   (GX: 8)  */
    int  max_lights;            /* 3DS: 8   (GX: 8)  */
    int  max_texture_size;      /* 3DS: 1024 */
    bool texture_pow2_only;     /* 3DS: true */
    bool supports_quads;        /* 3DS: false; mesh_create converts to triangles */
    bool supports_stereo;
} PlatGfxCaps;

void plat_gfx_get_caps(PlatGfxCaps* out);

/* Resource usage, for budgeting and for logging when something fails. Zero in a
 * memory field means "this backend cannot tell". Creation never aborts: a failed
 * plat_gfx_texture_create / plat_gfx_mesh_create returns the NONE handle, leaves nothing
 * allocated and leaves the backend usable; destroying NONE is a no-op, and drawing or
 * binding NONE draws nothing. Callers decide what a missing resource means. */
typedef struct {
    unsigned textures_live, meshes_live;
    unsigned texture_slots, mesh_slots;     /* hard limits */
    uint32_t linear_free;                   /* bytes of linear heap left (3DS) */
    uint32_t vram_free;                     /* bytes of VRAM left (3DS) */
    unsigned failed_creates;                /* creations refused since start */
} PlatGfxStats;

void plat_gfx_get_stats(PlatGfxStats* out);

/* ------------------------------------------------------------------ */
/* Frame / screens                                                     */
/* ------------------------------------------------------------------ */
typedef enum { SCREEN_TOP = 0, SCREEN_BOTTOM = 1 } PlatScreen;

void plat_gfx_begin_screen(PlatScreen s);
void plat_gfx_clear(uint32_t rgba);
void plat_gfx_set_viewport(int x, int y, int w, int h);
void plat_gfx_set_scissor(bool enable, int x, int y, int w, int h);
/* 3DS top screen only. separation 0..1; 0 disables the second eye. */
void plat_gfx_set_stereo(float separation);

/* ------------------------------------------------------------------ */
/* Textures                                                            */
/* ------------------------------------------------------------------ */
typedef uint32_t PlatTexture;
#define PLAT_TEXTURE_NONE 0u

/* Formats the *converted* assets use. Wii source formats are converted
 * offline (tools/assetconv): CMPR -> ETC1, RGB5A3 -> RGBA4, etc. */
typedef enum {
    PLAT_TEX_RGBA8, PLAT_TEX_RGB8, PLAT_TEX_RGBA4, PLAT_TEX_RGB565,
    PLAT_TEX_LA8, PLAT_TEX_L8, PLAT_TEX_A8, PLAT_TEX_LA4, PLAT_TEX_L4, PLAT_TEX_A4,
    PLAT_TEX_ETC1, PLAT_TEX_ETC1A4
} PlatTexFormat;

typedef enum { PLAT_WRAP_CLAMP, PLAT_WRAP_REPEAT, PLAT_WRAP_MIRROR } PlatWrap;
typedef enum { PLAT_FILTER_NEAREST, PLAT_FILTER_LINEAR } PlatFilter;

typedef struct {
    PlatWrap   wrap_s, wrap_t;
    PlatFilter min_filter, mag_filter;
    bool       mipmaps;     /* true if the data contains the full mip chain */
} PlatSampler;

PlatTexture plat_gfx_texture_create(const void* data, int w, int h,
                                    PlatTexFormat fmt, const PlatSampler* sampler);
void        plat_gfx_texture_destroy(PlatTexture t);

/* GX_CopyTex equivalent: capture a rectangle of the current screen's color buffer (everything drawn to it so far
 * this frame) into a texture, for reflections, screen effects, blur. Contract (platform/screencopy.h):
 *   - dst is a live RGBA8 texture of exactly w x h;
 *   - x, y, w, h are multiples of 8, w and h are 8..256;
 *   - the rectangle is inside the screen (landscape 400x240 top, 320x240 bottom), origin top-left, y down;
 *   - called after plat_gfx_begin_screen.
 * Returns false (nothing copied) if any of that is violated or the backend lacks the offscreen memory. On the 3DS the
 * copy is queued with the frame, so draws after the call see the new texture. The call replaces and restores the
 * draw state it uses (matrices, lighting, combiner, bindings, render state, fog, viewport, scissor). */
bool plat_gfx_copy_screen_to_texture(PlatTexture dst, int x, int y, int w, int h);

/* ------------------------------------------------------------------ */
/* Meshes                                                              */
/* ------------------------------------------------------------------ */
typedef uint32_t PlatMesh;
#define PLAT_MESH_NONE 0u

typedef enum {
    PLAT_ATTR_POSITION, PLAT_ATTR_NORMAL, PLAT_ATTR_COLOR0, PLAT_ATTR_COLOR1,
    PLAT_ATTR_TEXCOORD0, PLAT_ATTR_TEXCOORD1, PLAT_ATTR_TEXCOORD2,
    PLAT_ATTR_COUNT
} PlatAttrKind;

typedef enum { PLAT_COMP_F32, PLAT_COMP_S16, PLAT_COMP_S8, PLAT_COMP_U8 } PlatCompType;

typedef struct {
    bool         present;
    PlatCompType type;
    uint8_t      count;       /* components: 2 or 3 for position, 2 for uv, 4 for color...
                               * Texture coordinates use the GX convention: (0,0) is the TOP-left
                               * of the image, v grows downward. Backends adapt as needed. */
    bool         normalized;  /* integer -> 0..1 / -1..1 */
    uint16_t     offset;      /* bytes from vertex start */
} PlatAttr;

typedef struct {
    PlatAttr attr[PLAT_ATTR_COUNT];
    uint16_t stride;          /* bytes per vertex */
} PlatVertexLayout;

typedef enum {
    PLAT_PRIM_TRIANGLES, PLAT_PRIM_TRIANGLE_STRIP, PLAT_PRIM_TRIANGLE_FAN,
    PLAT_PRIM_QUADS,       /* GX has quads; backends without them convert */
    PLAT_PRIM_LINES, PLAT_PRIM_LINE_STRIP, PLAT_PRIM_POINTS
} PlatPrimitive;

/* indices may be NULL for non-indexed. index_count/vertex_count in elements.
 * Indices are u16. The backend may re-order or re-triangulate (e.g. quads). */
PlatMesh plat_gfx_mesh_create(const void* vertices, int vertex_count,
                              const PlatVertexLayout* layout,
                              const uint16_t* indices, int index_count,
                              PlatPrimitive prim);
void     plat_gfx_mesh_destroy(PlatMesh m);

/* ------------------------------------------------------------------ */
/* Fixed-function render state                                         */
/* ------------------------------------------------------------------ */
typedef enum {
    PLAT_BF_ZERO, PLAT_BF_ONE, PLAT_BF_SRC_COLOR, PLAT_BF_INV_SRC_COLOR,
    PLAT_BF_DST_COLOR, PLAT_BF_INV_DST_COLOR, PLAT_BF_SRC_ALPHA,
    PLAT_BF_INV_SRC_ALPHA, PLAT_BF_DST_ALPHA, PLAT_BF_INV_DST_ALPHA
} PlatBlendFactor;

typedef enum { PLAT_BLEND_ADD, PLAT_BLEND_SUB, PLAT_BLEND_REV_SUB } PlatBlendOp;

typedef enum {
    PLAT_CMP_NEVER, PLAT_CMP_LESS, PLAT_CMP_EQUAL, PLAT_CMP_LEQUAL,
    PLAT_CMP_GREATER, PLAT_CMP_NOTEQUAL, PLAT_CMP_GEQUAL, PLAT_CMP_ALWAYS
} PlatCompare;

typedef enum { PLAT_CULL_NONE, PLAT_CULL_FRONT, PLAT_CULL_BACK } PlatCull;

typedef struct {
    bool            blend_enable;
    PlatBlendFactor blend_src, blend_dst;
    PlatBlendOp     blend_op;

    bool        depth_test, depth_write;
    PlatCompare depth_func;

    bool        alpha_test;
    PlatCompare alpha_func;
    uint8_t     alpha_ref;

    PlatCull    cull;
    bool        write_r, write_g, write_b, write_a;
} PlatRenderState;

void plat_gfx_set_render_state(const PlatRenderState* rs);
/* Sensible defaults: no blend, depth test+write LEQUAL, cull back, all writes on. */
void plat_gfx_default_render_state(PlatRenderState* out);

typedef enum { PLAT_FOG_NONE, PLAT_FOG_LINEAR, PLAT_FOG_EXP, PLAT_FOG_EXP2 } PlatFogType;
typedef struct { PlatFogType type; float start, end, density; uint32_t rgba; } PlatFog;
void plat_gfx_set_fog(const PlatFog* fog);

/* ------------------------------------------------------------------ */
/* Lighting                                                            */
/* ------------------------------------------------------------------ */
typedef struct {
    bool     enabled;
    float    pos[3];          /* view space. Point light: its position. Directional: the direction
                               * TOWARD the light (need not be unit length; zero is replaced) */
    bool     directional;
    float    color[3];
    float    atten[3];        /* constant, linear, quadratic (point lights) */
} PlatLight;

typedef struct {
    bool     lighting;
    float    ambient[3];
    float    material_diffuse[4];
    int      light_count;
    PlatLight lights[8];
    bool     material_from_vertex;  /* GX_SRC_VTX: the vertex color is the material; false: material_diffuse
                                     * (a zero-initialized state means the material register) */
} PlatLightState;

void plat_gfx_set_lighting(const PlatLightState* ls);

/* ------------------------------------------------------------------ */
/* Matrices (column-major, as float[16])                               */
/* ------------------------------------------------------------------ */
void plat_gfx_set_modelview(const float m[16]);
void plat_gfx_set_projection(const float m[16]);
void plat_gfx_set_texture_matrix(int unit, const float m[16]);   /* NULL = identity */

/* ------------------------------------------------------------------ */
/* Color combiner (GX TEV)                                             */
/*                                                                     */
/* GX stage formula:  out = (d  (+|-)  ((1-c)*a + c*b)  + bias) * scale */
/* Inputs a,b,c,d each pick one source below.                          */
/* ------------------------------------------------------------------ */
typedef enum {
    PLAT_TEV_ZERO, PLAT_TEV_ONE, PLAT_TEV_HALF,
    PLAT_TEV_KONST,            /* per-stage constant color/alpha */
    PLAT_TEV_PREV,             /* previous stage output */
    PLAT_TEV_REG0, PLAT_TEV_REG1, PLAT_TEV_REG2,
    PLAT_TEV_TEXTURE,          /* texture sample for this stage's tex unit */
    PLAT_TEV_RASTER,           /* interpolated vertex/lit color */
    PLAT_TEV_SCREEN            /* multipass planner only (platform/tevpass.h): the previous pass's result at this
                                * pixel. Game code never passes it; plat_gfx_set_combiner rejects it. */
} PlatTevInput;

typedef enum { PLAT_TEV_ADD, PLAT_TEV_SUBTRACT } PlatTevOp;
typedef enum { PLAT_TEV_BIAS_0, PLAT_TEV_BIAS_PLUS_HALF, PLAT_TEV_BIAS_MINUS_HALF } PlatTevBias;
typedef enum { PLAT_TEV_SCALE_1, PLAT_TEV_SCALE_2, PLAT_TEV_SCALE_4, PLAT_TEV_SCALE_HALF } PlatTevScale;

typedef struct {
    PlatTevInput a, b, c, d;
    PlatTevOp    op;
    PlatTevBias  bias;
    PlatTevScale scale;
    bool         clamp;        /* false is treated as true on the 3DS (its combiner always clamps) */
    uint8_t      out_reg;      /* 0 = PREV, 1..3 = REG0..REG2 */
    uint8_t      alpha_mask;   /* COLOR channel only: bit 0..3 = input a..d reads the ALPHA of its
                                * source (broadcast to rgb) instead of its color, like GX's
                                * TEXA / RASA / A0. Ignored in the alpha channel. */
} PlatTevChannel;

typedef struct {
    PlatTevChannel color;
    PlatTevChannel alpha;
    uint8_t        tex_unit;       /* which texture feeds PLAT_TEV_TEXTURE */
    uint8_t        texcoord;       /* which UV set it samples with */
    float          konst_color[4]; /* value for PLAT_TEV_KONST */
} PlatCombinerStage;

typedef enum {
    PLAT_COMBINER_OK = 0,
    PLAT_COMBINER_TOO_MANY_STAGES,
    PLAT_COMBINER_UNSUPPORTED_STAGE   /* see index in *bad_stage */
} PlatCombinerResult;

/* Install the combiner program for subsequent draws. Backends that cannot
 * express a stage return an error so the game layer can substitute a
 * simpler setup instead of rendering garbage. */
PlatCombinerResult plat_gfx_set_combiner(const PlatCombinerStage* stages, int count, int* bad_stage);

/* A program that does not fit one PICA pass (more than 6 stages, more live registers or texture units than
 * the hardware has) is split into several passes that each redraw the mesh into an offscreen target; see
 * platform/tevpass.h. Number of passes of the installed program: 1 = ordinary, >1 = multipass, 0 = none yet. */
int plat_gfx_combiner_passes(void);

/* Texture bound to each unit for the next draw. */
void plat_gfx_bind_texture(int unit, PlatTexture t, const PlatSampler* sampler_override);

/* ------------------------------------------------------------------ */
/* Draw                                                                */
/* ------------------------------------------------------------------ */
void plat_gfx_draw(PlatMesh m);

/* ------------------------------------------------------------------ */
/* Portable helper (src/platform/common/combiner.c, shared by backends) */
/* Classifies one TEV channel into the small set of operations a       */
/* PICA200-style combiner can run in a single stage.                   */
/* ------------------------------------------------------------------ */
typedef enum {
    PLAT_COMB_UNSUPPORTED = 0,
    PLAT_COMB_REPLACE,        /* src0 */
    PLAT_COMB_MODULATE,       /* src0 * src1 */
    PLAT_COMB_ADD,            /* src0 + src1 */
    PLAT_COMB_ADD_SIGNED,     /* src0 + src1 - 0.5 */
    PLAT_COMB_SUBTRACT,       /* src0 - src1 */
    PLAT_COMB_INTERPOLATE,    /* src0*src2 + src1*(1-src2) */
    PLAT_COMB_MULTIPLY_ADD    /* src0*src1 + src2 */
} PlatCombFunc;

typedef struct {
    PlatCombFunc func;
    PlatTevInput src[3];
    int          scale;       /* 1, 2 or 4 */
} PlatCombMapping;

PlatCombMapping plat_combiner_classify(const PlatTevChannel* ch);

/* How many of a mapping's src[] entries the function actually reads (0 for
 * PLAT_COMB_UNSUPPORTED or an unknown value). The rest are don't-care, and
 * classify leaves them as ZERO, which a backend must not treat as an error. */
int plat_combiner_operand_count(PlatCombFunc f);

#endif /* PLATFORM_GFX_H */
