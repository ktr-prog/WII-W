# Wii-native Mii Plaza (rebuild from scratch)

Decision (2027-01-01, user): stop running the Wii U menu's code on the Wii (wii/loader HLE port).
Rebuild the Wii U Menu's Mii Plaza as a native Wii homebrew app, written in C for the Wii's own
hardware (Broadway CPU, Flipper/Hollywood GPU through GX), using the Wii U menu as the reference.

## Rule (user, 2027-01-01)

Never estimate. Every value (camera, positions, sizes, counts, colours, light, fog, timing) comes
from the original menu code or data: read it from the disassembly/rpxrecomp output, from the
menu's data files, or measure it by running the original code in the HLE harness
(wii/tools/run_dol.py). Values that are not yet measured stay marked as such; no guessed layouts.
The current preview layout (ring of cubes, Mii groups, camera, fog) is a placeholder and gets
replaced by the measured values.

## Why

The HLE port runs the Wii U menu unchanged and draws its GX2/R600 shaders in software: the picture
is at most 160x90, slow, and every missing GamePad-launcher step has to be found and patched
(camera, pause, scene calc, Mii holder ...). A native app draws with the GPU at 640x480 and only
does what the plaza needs.

## What we keep

- The original assets, converted on the PC from the user's own dump (never committed):
  LoungeFloor, LoungeVR (sky), Cube00/Cube01, MiiAnim, AccountMiiBodyMiddle (bfres v3 in
  Common/Model/*.szs), plaza layouts and sounds later.
- Reference for behaviour: the menu's code (disassembly, rpxrecomp's C output, the findings in
  wii-plaza-miis.md: camera pose, holder/assigner logic, Mii records).
- From wii/loader: startup (crt0, link.ld), VI/XFB, SD/FAT reading, Wiimote (bt.c, input.c),
  audio (ax.c/DSP) where useful.

Note: rpxrecomp's C output is a machine translation (registers and memory accesses), not
readable source; it is a reference for logic, not code to compile for the Wii.

## Milestones

1. **GX base** (wii/plaza/gx.c): own minimal GX (FIFO, XF/BP/CP registers, vertex formats, TEV,
   textures, copy to XFB) after libogc's gx.c as reference; clear + triangle on screen.
2. **Converter** (wii/tools/bfres2wii.py): bfres FMDL/FVTX/FSHP/FTEX -> simple mesh file
   (positions, normals, UVs, indices) + textures as GX formats (CMPR/RGB5A3/I8), GX2 deswizzle via
   gx2tex.py. Output to SD:/wiiu/plaza/.
3. **Plaza scene**: floor, sky, cubes with the Wii U camera pose (pos (0,243,744), target
   (0,181,0)), simple lighting, 640x480 60 fps. First test build here.
4. **Miis**: Wii Miis from RFL_DB.dat drawn with the Wii's own face library data
   (RFL_Res.dat from NAND shared2/menu/FaceLib) or our own Mii renderer; bodies from
   AccountMiiBodyMiddle; walking/idle animations from MiiAnim.
5. **Plaza behaviour**: Miis walk in, wander, gather; camera moves; Wiimote pointer to pick a Mii;
   sounds/music.
