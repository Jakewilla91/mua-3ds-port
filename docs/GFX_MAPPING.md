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
| Lights | 8 hardware lights | 8 lights, LUT-based | `PlatLightState` | Map point/directional lights; spot cones and special GX lighting modes need review |
| Fog | GX fog modes | LUT-based fog | `PlatFog` | Build the lookup table from type/start/end/density |
| Alpha test / blend / depth | GX equivalents | citro3d equivalents | `PlatRenderState` | Implemented as direct table mapping in `gfx_n3ds.c` |
| EFB copy to texture | `GX_CopyTex` | render-to-texture | `plat_gfx_copy_screen_to_texture` | TODO; some effects (reflections, blur) may be cut |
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
