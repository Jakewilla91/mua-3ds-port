# Port plan

## Milestones

1. **Host boots (this skeleton).** `mua_host` runs the main loop headless.
2. **Tooling + baseline.** Obtain the game files from your rights holder or your own disc. Set up Ghidra (PowerPC / Gekko-Broadway), decomp-toolkit and objdiff. Record Dolphin reference behavior.
3. **Decompile game logic on host.** Reconstruct subsystems into `src/game/`, replacing Wii SDK calls (OS, DVD, PAD/WPAD, GX, AX) with `plat_*`. Boot to the main menu on host with stubbed graphics.
4. **Asset pipeline.** Reverse each file format, add a handler in `tools/assetconv`. Byte-swap offline, recompress textures to ETC1/ETC1A4, requantize meshes.
5. **3DS renderer.** Implement `plat_gfx_*` with citro3d. Map the game's GX/TEV setups onto PICA200 combiners. Start with a single textured, lit mesh; grow from there.
6. **3DS boots to menu**, then first playable level on New 3DS hardware.
7. **Performance and memory pass.** Fit Wii's ~88 MB budget into the 3DS app budget: texture downscaling, mesh LODs, streaming, fewer simultaneous characters/effects.
8. **Controls and UI.** Remap Wiimote/Nunchuk actions; rework HUD for the 400x240 top screen and 320x240 touch screen (map, roster, power menus are good bottom-screen candidates).
9. **Packaging.** `.3dsx` for development, then `.cia` via makerom/bannertool.

## Control mapping (decide early)

| Wii | 3DS |
|-----|-----|
| Nunchuk stick | Circle pad |
| Pointer aim / camera | C-stick (New 3DS) or touch |
| A / B | A / B |
| Shake / motion attacks | Dedicated button or touch gesture |
| D-pad character swap | D-pad |

Fill in once the game's real input handling is understood.

## Risks

- **GX -> PICA200** is the largest unknown. PICA200 has a fixed set of combiner stages and limited vertex-shader instruction count.
- **Memory.** Original 3DS is likely not viable; target New 3DS.
- **Unknown middleware.** If the game uses licensed libraries (physics, audio, video), check what you may redistribute and whether replacements are needed.
- **Endianness bugs** in any data the code reads directly as structs.
