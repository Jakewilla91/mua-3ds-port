# Graphics mapping: Wii GX -> 3DS PICA200

Numbers below are from public documentation and my own notes. Verify against
your installed devkitPro / citro3d headers before relying on any of them.

| Feature | Wii (GX) | 3DS (PICA200 / citro3d) | Interface entry | Plan |
|---------|----------|-------------------------|-----------------|------|
| Color combiner stages | up to 16 TEV stages | 6 stages | `plat_gfx_set_combiner` | Classify each stage (`plat_combiner_classify`); stages the hardware cannot express return an error and the game layer substitutes a simpler setup |
| Combiner math | `(d ± ((1-c)a + cb) + bias) * scale` | fixed function set: replace, modulate, add, add-signed, subtract, interpolate, multiply-add, dot3 | `PlatCombFunc` | Pattern-match common GX settings (see `combiner.c`); everything else is a known gap |
| Combiner scale | 1, 2, 4, 0.5 | 1, 2, 4 | `PlatTevScale` | 0.5x unsupported, handled per stage |
| Color registers | PREV + 3 registers | previous-stage buffer only | `PLAT_TEV_REG0..2` | Unsupported in `gfx_n3ds.c` for now; may need stage rewriting or multipass |
| Texture units | 8 | 3 | `plat_gfx_bind_texture` | Combiners using more than 3 units need a multipass fallback |
| Texture formats | I4, I8, IA4, IA8, RGB565, RGB5A3, RGBA8, CMPR, ... | RGBA8, RGB8, RGBA4, RGB565, LA8, L8, A8, LA4, L4, A4, ETC1, ETC1A4 | `PlatTexFormat` | Convert offline in `tools/assetconv`; CMPR -> ETC1 |
| Texture size | arbitrary within limits | power of two, up to 1024 | `PlatGfxCaps` | Pad or resize in the converter; host backend warns on violations |
| Primitives | triangles, strips, fans, quads, lines, points | no quads or fans in hardware | `PlatPrimitive` | `plat_mesh_triangulate()` (`meshutil.c`) converts quads, fans and strips to triangle lists; lines/points need a separate path |
| Vertex format | descriptor-driven, indexed attribute arrays | vertex shader reads attribute loaders | `PlatVertexLayout` | Converter flattens indexed GX attribute streams into interleaved vertices |
| Vertex processing | fixed function | programmable vertex shader only | n/a | Write one general vertex shader that does GX-style transform, lighting inputs, and texgen |
| Lights | 8 hardware lights | 8 lights, LUT-based | `PlatLightState` | Per-vertex lighting in the vertex shader (point + directional, attenuation, ambient, material from vertex or register). Spot cones, specular and GX's other lighting modes are NOT done |
| Fog | GX fog modes | LUT-based fog | `PlatFog` | Lookup table rebuilt from type/start/end/density and the current projection (see below) |
| Alpha test / blend / depth | GX equivalents | citro3d equivalents | `PlatRenderState` | Implemented as direct table mapping in `gfx_n3ds.c` |
| EFB copy to texture | `GX_CopyTex` | render-to-texture | `plat_gfx_copy_screen_to_texture` | implemented, checked in Azahar (see Screen copy below) |
| Screens | 640x480 (or 16:9) | 400x240 top, 320x240 bottom, 3D | `PlatScreen`, `plat_gfx_set_stereo` | HUD redesign; framebuffers are rotated 90 degrees, so viewport and scissor swap axes |

## Biggest risks, in order

1. **Combiner coverage.** Until real stage setups are extracted from the game, we don't know how many fall outside the supported set. The host backend counts rejected combiners, so run the decompiled game on host and look at that number first.
2. **6-stage and 3-texture limits.** Some GX materials will need multipass or visual cuts.
3. **Memory.** Texture sizes and mesh data have to fit the 3DS app budget.
4. **Vertex shader coverage.** GX's fixed-function transform and texgen options all have to be folded into one shader or a small set of them.

## How to use the host backend for this

`mua_host` prints a graphics report at exit: draw count, live resources,
and counts of textures violating 3DS limits, rejected combiners, and meshes
that need quad conversion. Treat any nonzero "issues" line as a to-do list.


## Lighting, fog, texture matrices, KONST colors and combiner lowering

Status: implemented and unit-tested off-hardware (`tests/test_gfxfx.c`, `tests/test_tevlower.c`, `tests/test_meshutil.c`);
the vertex shader and the citro3d calls are compiled in CI but **never run**. Page 3 of the bottom screen (press A twice)
draws a probe for all of it, described at the top of `src/game/gfx_probe.c`.

### Canonical vertex (36 bytes)
position 3f, texcoord set 0 2f, texcoord set 1 2f, color 4 u8, normal 4 s8 (unit * 127). Texture coordinates stay in the GX
convention; the shader applies the texture matrix and THEN flips v (`1 - v`), so a matrix sees GX coordinates.
Normals are renormalized when repacked, so any source scale works (GX's 1/64 fixed point included).

### Lighting (`include/platform/gfxfx.h`, `shaders/vshader.v.pica`)
Per vertex, like GX: `rgb = material * clamp(ambient + sum color_i * max(N.L,0) * atten_i)`, alpha = material alpha.
The material is the vertex color or `material_diffuse` (`PlatLightState.material_from_vertex`; zero-init = register).
Not modelled: spot cones, specular, GX alpha channel lighting, per-light diffuse/attenuation function modes, non-uniform
scale in the modelview (normals use its upper 3x3). `plat_light_eval` is the CPU reference of the shader and is tested
against hand-worked values; the shader itself is a transcription that cannot be run here.

### Texture matrices
One per unit (3), applied to `(u, v, 0, 1)`, rows 0 and 1 only: projective texgen (a third row) is not possible.
Each unit samples UV set 0 or 1 (chosen by the combiner stage that reads it; one unit cannot be asked for two sets).
UV set 2 and above are unsupported (the canonical vertex has two).

### Fog
GX formulas on eye distance (linear, exp, exp2 - the textbook forms, not GX's hardware approximation). The PICA fog unit
is a 128-entry table over window depth, so the table is rebuilt (lazily, before a draw) when the fog or the projection
changes: `plat_fog_depth_to_distance` inverts `depth = 1 + z_clip / w_clip` for the current projection. Uses `FogLut_FromArray`
with 128 values followed by 128 differences, `C3D_FogGasMode(GPU_FOG, GPU_PLAIN_DENSITY, false)`.

### Combiner (`include/platform/tevlower.h`, `src/platform/common/tevlower.c`)
`plat_tev_lower` turns a GX stage list into a PICA program; the host backend runs it too.
- ZERO/ONE/HALF/KONST become 8-bit constants read from the stage's single constant color, through "one minus", the alpha
  broadcast or an R/G/B broadcast. A stage whose constants one color cannot present (for example two unrelated KONST colors
  in different operands) is rejected, not approximated.
- PREV and REG0..2 start at zero. The previous stage's output is the chain; ONE extra value (rgb and alpha separately) can
  live in the buffer, loaded after stage 0..3. Values needed two or more stages later, or PREV's final value when it was
  written early, use it; a final copy stage is appended when needed (and counts against the 6 stages).
- `alpha_mask` lets color inputs read alpha (TEXA, RASA, A0).
- 0.5x scale and +/-0.5 bias are folded where exact (lerp for averages, constant folding); otherwise rejected.
- Not possible in ONE pass: more than one register live across stages, more than 6 stages, more than 3 texture units,
  multiply-subtract, negative constants, `clamp = false` (the 3DS always clamps; the host backend counts these). The
  first three are handled by the multipass planner below; the rest are still rejected.
Equivalence of every accepted program with the GX evaluator is tested on random programs (worst difference 0.008, 8-bit
constants); mutation checks caught 4 of 6 deliberate bugs, the other two were a 1/255 rounding change and a guard that is
unreachable by construction.

### Multipass (`include/platform/tevpass.h`, `src/platform/common/tevpass.c`, `gfx_n3ds.c`)
`plat_gfx_set_combiner` now plans instead of lowering directly. A program that `plat_tev_lower` accepts is installed
exactly as before (same bytes, identity unit mapping, programmed once). Otherwise `plat_tev_plan` searches a chain of at
most 4 passes. Pass k redraws the mesh into offscreen target k & 1; pass k+1 reads it through `PLAT_TEV_SCREEN`; the last
pass draws into the real screen with the game's blend, depth, alpha test, fog and masks.
- A cut hands over ONE texel: (rgb of one value, alpha of one value). Everything else a later pass needs is recomputed
  from raster color, textures and constants, so a stage that is not needed by a pass is dropped from it and the dead
  channel of a kept stage becomes a constant write. A program that needs two independent results from earlier passes
  (two separate 6-stage chains multiplied together, for example) is rejected: `TOO_MANY_STAGES`, `bad_stage = count`.
  A stage that cannot be a PICA stage even alone is `UNSUPPORTED_STAGE` with its index.
- Each candidate pass is checked by really lowering it, so a returned plan only holds passes the model can run.
- Texture units: game units 0..7 are renumbered onto hardware units. A pass that reads the previous pass has only
  hardware units 1 and 2 for game textures, because the previous pass is sampled through unit 0 in projective mode, the
  only unit that has it.
- The vertex shader emits clip-space-derived coordinates (x', y', w) for unit 0 (`scrpar`, `scrflag` uniforms and the
  `texcoord0w` output); with projection mode the per-pixel divide makes them the pixel's own position regardless of
  perspective. Offscreen targets are 256x512 RGBA8 (sampled textures need power-of-two sides), two of them, created on
  first use, freed in `n3ds_gfx_exit`. If they cannot be created `plat_gfx_set_combiner` returns `UNSUPPORTED_STAGE` so the
  caller can pick a simpler program.
- Intermediate passes: no blend, no alpha test, all channels written, no fog; own depth test inside the draw (LESS and
  LEQUAL games get LEQUAL, any other depth setting gets painter's order).
- Approximation: the target keeps one fragment per pixel. Opaque meshes with a depth test are exact; alpha-blended
  geometry or overlapping fragments with depth test off see the kept fragment in later passes.
- Tests: `test_tevpass` (about 1,200 random programs, worst difference to the GX evaluator 0.008 with 8-bit rounding
  between passes; single-pass programs byte-identical to `plat_tev_lower`; the executor against a simulated one-pixel
  backend, including a failing target), `test_resources` (host backend sequencing, failed target, the probe page).
- Probe: bottom screen page 4 (press A three times), pairs of cells that must look the same; see the header of
  `src/game/gfx_probe.c`. Seen in Azahar: every pair matched (single pass vs multipass), so projective sampling of the
  previous pass, the texture orientation and the pass sequencing behave on that emulator. Hardware is untested.

### Unverified (taken from libctru/citro3d documentation, not from a running system)
- Multipass on a real 3DS (Azahar showed the pairs matching): `GPU_TEX_PROJECTION` on unit 0 together with the `texcoord0w` output as the shader
  writes it; that a texture row equals a framebuffer row (`N3DS_PASS_FLIP_V` in `gfx_n3ds.c` flips it if the previous pass
  shows upside down); that a render target created from a texture can be sampled in the same frame with no explicit
  flush or split (Azahar tracks surfaces itself, so it cannot answer this for hardware); `C3D_FrameDrawOn` back to the
  screen target keeping its contents; VRAM use (about 2 MB for the two targets).
- `GPU_TEV_BUFFER_WRITE_CONFIG` stage indexing: "stage k's output is written to the buffer and read by later stages".
- Buffer initial value (set to 0 explicitly) and what PREVIOUS reads in stage 0 (never emitted; PREV is lowered to a constant).
- Fog: depth convention (0 = near, matching `C3D_DepthMap(true, 1, 1)`), table layout and entry-to-depth mapping.
- The 512 KB linear-heap reserve is a guess.
- picasso accepting the shader exactly as written (CI assembles it; semantics are untested).

## Screen copy (`plat_gfx_copy_screen_to_texture`)

Contract: `include/platform/gfx.h` (RGBA8 destination of exactly w x h, x/y/w/h multiples of 8, w/h at most 256, rectangle inside
the screen, origin top-left). The host backend validates it with the same function (`platform/screencopy.h`) and counts refusals.

The screen buffer is rotated, tiled, 240 wide: not samplable. Three steps, all queued with the frame:
1. `C3D_SyncTextureCopy` of the whole buffer into pass target 0 (a raw copy that converts the row pitch, 30 tiles to 32; placed in the
   LAST rows so that window y matches the texture's, as multipass reads it);
2. one quad drawn into pass target 1 (identity matrices, no lighting/fog/depth, texture-only combiner, nearest) whose texture
   coordinates undo the rotation and pick the rectangle (`plat_screencopy_uv`, tested against the shader's (x, y) -> (y, -x));
3. `C3D_SyncTextureCopy` of the tile-aligned rows of target 1 that hold the result into the destination texture.
The call then restores target, viewport, scissor, render state, fog, bindings, program, matrices and lighting. Each of the two copies
splits the frame once (an extra command-list submission).

Checked in Azahar (probe page 5: the 128x128 copy is identical to the original, the 64x64 sub-rectangle copy is right; emulator only, no hardware). Still unverified on hardware: the `TextureCopy` flag value (`N3DS_COPY_FLAGS`) and the width/gap encoding
(16-byte units, assumed), that the GPU sees the copied data without an explicit cache flush, the row order (shared with the multipass
`N3DS_PASS_FLIP_V` assumption: if the probe shows the copy upside down or from the wrong rows, flip that macro), and
that the destination being in linear memory is fine for a copy written by the PPF. Probe: page 5 (press A four times).
