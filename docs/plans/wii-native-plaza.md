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

## Measured in the original (HLE harness, 2027-01-01)

- Plaza camera (look-at camera at camera controller +0x7ec): intro starts at position
  (0, -74.088, 1473.1), target (0, 438.9, 0), up (0, 1, 0) = preset table 0x80aa3680
  (target y 438.9, pitch -19.2 deg, distance 1560). It interpolates towards a closer pose; in the
  harness it was still moving when the scene stopped (last: position (0, 242.878, 743.641), target
  (0, 180.662, 0)), so the final pose is not measured yet.
- Projection: fovy 11.94 deg (focal 9.562) during the intro, aspect 1.778, near 10, far 100000.
- Camera presets: 6 floats (x, target y, pitch deg (down), ?, distance, fovy deg). The intro entry
  (0, 438.9, -19.2, 0, 1560, 15) is copied to 0x80b65078 at startup (0x8059e15c). With the
  launcher's plaza path running (harness NOBLOCKWIN + NOASSERT, title icons reported ready) the
  camera settles after ~85 updates on the entry at 0x80aa36e0: (0, 16.8, 20, 0.03, 230, 10).
  Measured final look-at: position (0, 95.46, 216.12), target (0, 16.8, 0), up (0, 1, 0)
  = target + 230 * (0, sin 20, cos 20). fovy 10 deg (table; 11.94 measured mid-interpolation
  between 15 and 10).
  Other entries in the table (0x80aa3698: 40, 14, 30, 0, 1950, 10; 0x80aa36b0: -10, 7, 23, 0.025,
  1400, 10; 0x80aa36c8: 0, 18, 22.5, 0.02, 600, 10) belong to other zoom levels/scenes (to check).
- Floor model world matrix: identity (floor at y = 0, radius 500).
- The scene stops after ~23 frames because the menu status bit 2 ("blocking window pending",
  0x80462704, from a launcher applet/dialog) makes the scene task pause its children (0x80481ac4).
  Harness NOBLOCKWIN keeps the children running (0x80481abc); then the launcher itself reaches its
  plaza-enter state (0x80641c0x: 0x8061ee00 starts the plaza object at +0x18, 0x806411cc the next
  step) and asserts (0x58, already started) because the loader's plaza_start did that step first.
  Without plaza_start (NOPLAZASTART) the launcher asserts earlier. So the final camera and the
  Mii/cube placement need the launcher's own plaza path to run (replace plaza_start by it), or
  the camera controller's target selection read statically (preset table 0x80aa3680, 6 floats
  per entry: x?, target y, pitch deg, ?, distance, ?; entry 0 = intro pose).
- Actors (same run, late frame): 11 LoungeCube actors (vtable 0x80aa1988 at actor+0x78, position
  at vtable word + 4) all still at (0, 0, 0), scale 1: no cube placed; the cube positions depend
  on the title list (MCP_TitleListByAppType is stubbed, the app grid removed) - to be measured
  with titles supplied. 12 LoungeMii actors (vtable 0x80aa20cc): the one with a Mii (from
  RFL_DB.dat) appears at (264.04, 0, -420.0), scale 1, and walks to (245.89, 0, -187.11)
  (vtable word + 0x290); the other 11 have no Mii and stay at the origin.
- Cube slots (measured): diorama controller +0x330 holds 11 positions (count at +0x438), read by
  0x805ac668 when a LoungeCube is placed (0x8057e2d4): slot 0 (0, 0, 0), slots 1-10 on a ring of
  radius 180.6: (-45.965, 0, +-174.651), (-129.570, 0, +-131.634), (-189.733, 0, -9.420),
  (45.965, 0, +-174.651), (129.570, 0, +-131.634), (189.733, 0, -9.420). A second table at +0x43c
  has the same x with z - 80. The measured final camera (target (0, 16.8, 0), distance 230)
  looks at the centre cube (slot 0). Cube rotation and height above the floor: not measured yet.
- Harness switches for measuring: NOPLAZACAM (original camera), NOBLOCKWIN, NOASSERT (menu
  asserts return).
- Environment data: Common/Env/Men.szs -> Env.genvb (AAMP v1: env.baglenv, env.bagllmap,
  env.bagldof, env.baglblm, env.bgenv, lounge.baglcube ...), read with wii/tools/aamp1.py
  (parameter names are CRC32 hashes: Color, Intensity, DiffuseColor, SpecularColor,
  BacksideColor, Direction, SkyColor, GroundColor, Start, End). From env.baglenv (group Field):
  - Field_AmbLgt_00: Color (0.094, 0.094, 0.094), Intensity 1
  - Field_DirLgt_00: Diffuse (1, 1, 1), Direction (0.5, -0.7071, -0.5)
  - Field_DirLgt_01: Diffuse (0.5922, 0.8314, 1.0), Direction (-0.6765, 0.291, 0.6765)
  - Field_DilLgt_02: Diffuse (0.5294, 0.7451, 0.6706), Specular (1, 1, 1), Intensity 1.272,
    Direction (-0.8386, 0.4873, 0.2436)
  - HighLight_00: Diffuse (1.0, 0.803, 1.0), Specular (1, 1, 1), Direction (0.3833, -0.5358, -0.7523)
  - Sky_DirLight_00: Diffuse (0.6392, 0.8471, 0.8588), Direction (-0.7538, -0.1812, -0.6316)
  - HemisphereLight0: Sky (0.6392 x3), Ground (0.3843, 0.4392, 0.4745), Dir (0.04, 0.286, -0.272)
  - HemisphereLight1: Sky (0.8392, 0.8392, 0.9569), Ground (0.47, 0.35, 0.25), Dir (0, 1, 0)
  - LoungeSky: Sky (1, 1, 1), Ground (0.2706, 0.3608, 0.3882), Intensity 0.952, Dir (-0.912, 0.346, -0.124)
  - MiiBody_HemisphereLight: Sky (0.447, 0.429, 0.256), Ground (0.0392, 0.1529, 0.149)
  - MiiFace_HemiLight: Sky (0.6039, 0.8784, 0.8784), Ground (0.6196, 0.3608, 0.2392), Dir (0, 0.784, 0)
  - Field_Fog_00: Start 2160, End 2610, Color (1, 1, 1), Direction (0, 0, -1)
  - Field_Fog_01: Start 0.6, End 0, Color (0.4039, 0.5216, 0.5216), Direction (0, -1, 0)
  Light maps (env.bagllmap, `aamp1.py FILE --tree`): each light map lists up to six lights
  (AmbientLight, DirectionalLight x4, HemisphereLight) with lut_name, effect, pow, pow_mip_max,
  enable_mip0/1, plus rim light settings. The floor material's light map Field_Diff_00:
  ambient (effect 1), Field_DirLgt_00 (Lambert, effect 1.15, pow 0.344), Field_DirLgt_01
  (Half-Lambert, effect 1.0, pow 2.156), Field_DilLgt_02 (Lambert, effect 1.0, pow 1.0),
  HemisphereLight0 (effect 0.962); rim: light Field_DirLgt_00, rim_effect 1.0, width 0.2,
  angle 1.0, pow 2.0. The LUT curves are in the root object (parameter type 9, header u32 9,
  u32 7, then points): Lambert, Half-Lambert and Hemisphere are all (0,0), (0.5,0.5), (1,1),
  i.e. y = x; MiiLUT01/MiiLUT02 differ. Shading used in tools/plaza_measured_preview.py: per
  light colour * intensity * effect * lut(x)^pow with x = max(N.L, 0) (Lambert) or
  N.L * 0.5 + 0.5 (Half-Lambert), L = -Direction, plus the hemisphere light mixed by N.Dir. The
  way effect/pow combine is read from the parameter names; the agl shader code is still to be
  checked for it (rim light not applied yet).

### Camera zoom levels (decoded from code, 2027-01-01)
- Parameter block 0x80b65074 (initializer 0x8059e0ec): 5 entries of 0xa0 bytes, one per zoom level.
  Each entry gets: 6 floats from 0x80aa3680 (+4..+0x18), 11 floats from 0x80aa36f8 (+0x1c, pan
  limits used by 0x8059b20c), 7 floats from 0x80aa37d4, fog start/end from 0x80aa3604, 8 floats from
  0x80aa3860.
- The 6 floats (0x8059b578..0x8059b630): target z offset, target y, pitch in degrees, yaw factor
  (yaw = -factor * target x, in degrees), distance, fovy. Rotation: sead Quat::setRPY(-pitch, yaw, 0)
  with 2^32/360 angle units (0x80aa33dc). There is no fixed yaw: the camera turns only when it pans
  sideways.
- Levels: 0 intro (0, 438.9, -19.2, 0, 1560, 15; fog -1000..2060); 1 overview (40, 14, 30, 0, 1950,
  10); 2 (-10, 7, 23, 0.025, 1400, 10); 3 (0, 18, 22.5, 0.02, 600, 10); 4 close-up (0, 16.8, 20, 0.03,
  230, 10). Levels 1-4 use fog 2160..2610 (the same as Env Fog_00).
- The pan centre 0x8c..0x94 comes from the caller of 0x8059b720 (measured (0,0,0) at level 4). Still
  open: who selects a level, and the meaning of the 7-float and 8-float tables.

### Materials (FMAT, read by bfres2wii.material_info)
- Render state: mode 1 opaque / 3 translucent; DB_DEPTH_CONTROL bit 2 = z write; CB_COLOR_CONTROL bit 8
  = blend on; CB_BLEND_CONTROL src/dst (GX2 1 one, 4 src alpha, 5 1-src alpha).
- Cube00: m_CoverBack, m_Icon opaque; m_CoverFront translucent, alpha blend, no z write, pass
  xlu_indirect, transparency 0.75; m_Shadow translucent alpha blend, transparency 0.5; m_Caustics
  translucent ADDITIVE (src alpha, one), transparency 0.503, emission 1.868.
- LoungeFloor m_floor: opaque, tex_mtx0 rotation 0.7854 (45 degrees), albedo_tex_color (0.748,
  0.824, 0.908), emission_color (0.4, 0.565, 0.6) x 1.25, specular 2.1, shadow_density 0.2.
- Open: how the gsys shader combines albedo, emission, light map and transparency. Applying them by
  their names overexposed the floor, so the preview uses only render state, texture SRT and fog until
  the shader binary (Env/shader archive) is read.

### Model shader (2027-01-02)
- The materials name the shader archive "barista_uber" / "barista_uber_xlu" (FMAT +0x24), but no such
  archive is in the dump: the menu loads only SeadResource/GSysRoot/gsys_model_shader_cafe.szs, which
  holds gsys_system.sharcfb (programs gsys_default (entries 0/1), gsys_gbuffer (432 variations),
  gsys_z_only, gsys_motion_blur, gsys_hide, gsys_velocity_map, gsys_outline, gsys_dilate,
  gsys_reflection). None of its uniforms are albedo_tex_color, emission_* or transparency: those
  barista parameters are not read by any shader the menu has.
- gsys_default pixel shader (entry 1, decoded with tools/r600.py; uniform offsets from its
  GX2PixelShader header): n = normalize(normal);
  c = albedoTex.rgb * (cLightAmbColor + lerp(cLightHemiGroundColor, cLightHemiSkyColor,
      dot(n, cLightHemiDir) + 0.5) + sat(-dot(n, cLightDir0)) * cLightColor0
      + sat(-dot(n, cLightDir1)) * cLightColor1);
  out.rgb = lerp(c, fogColor, fogFactor) (both from the vertex shader); out.a = albedoTex.a *
  cXluZPrePassAlpha. Env block: amb +0, sky +4, ground +8, hemi dir +12, dir0 +16, colour0 +20,
  spec0 +24, dir1 +28, colour1 +32 (floats).
- Open: which Env lights the engine puts into that block (two directional lights of three in
  env.baglenv), and whether gsys_gbuffer + the agl light map pass replace this path for the plaza.
  The harness does not draw the plaza models yet (frame 120: 39 draws, none with a gsys shader),
  so the Env block is not measured; the overlay's gsys archive is stripped (tools/sharcstrip.py).
- Zoom level at start: the camera controller constructor (0x805a6684) sets level 0 (intro) for
  both cameras (+0x2e8/+0x2ec); levels 1-4 are set later (writers of +0x2e8 not yet sorted out).

- Lights of the shader (env.baglenvset, set type Standard, name "gsys_default"): Field_DirLgt_00
  (light 0: white, dir (0.5, -0.7071, -0.5)), Field_DirLgt_01 (light 1: (0.5922, 0.8314, 1), dir
  (-0.6765, 0.291, 0.6765)), HemisphereLight0 (sky 0.6392, ground (0.3843, 0.4392, 0.4745), dir
  (0.04, 0.286, -0.272)), Field_Fog_00 (2160..2610, white), Field_Fog_01 (height fog, not applied).
  No AmbientLight in the set (taken as 0). Hemisphere direction normalised and halved (not yet
  verified). Implemented in tools/plaza_light.py; the preview lights per vertex with it and
  plaza_extract.py bakes it into the Wii vertex colours at half scale (TEV x2, WMD2 flag bit 4).
- Sky (LoungeVR) placement relative to the camera: not measured; drawn as background.

### Miis (2027-01-02)
- LoungeMii animation state table 0x80b643f4 (entries of 6 words: name, blend frames, ...): state 0
  Wait00_l (20), FallDown00_o, BlowOut00_o, Walk00_l (10), Run00-02_l, Tired00_l, Relax00_o,
  Scratch00_o, then Wait00_l..Wait16_l. The idle pose is Wait00_l frame 0 (MiiAnim.szs).
- MiiBodyMiddle has FemaleBody, FemaleBody_lod, MaleBody, MaleBody_lod (height about 13 at scale 1)
  and MiiFace (placeholder faceline/hair; real heads come from FFL). plaza_extract.py writes
  MaleBody and FemaleBody posed with Wait00_l. When the _lod models are used is not read yet.
- Body material: env set Field_LmSet_00 (like all plaza materials, which also name light maps
  Field_Diff_00 / FieldMiiDiff / LoungeSkyDiff); body albedo texture is a tiny white mask, the
  favourite colour must come from the (missing) barista shader (gsys_i_color0?). Conflict to resolve:
  the materials name Field_LmSet_00, the preview uses the "gsys_default" set.
- 12-Mii placement run (harness, /tmp/sd12 overlay, BIGMEM): about 30 minutes per 60 frames with
  12 Miis; the lookat breakpoint did not reach 100 hits by frame 200, so no placement yet.
- 12-Mii run (BIGMEM, /tmp/sd12, lookat BP, MEMFINDAT=130,250,400; MEMFINDW now scans BIGMEM memory
  with bytes.find): 12 LoungeMii actors exist early; by hit 400 (about frame 120) only 2 are active:
  spawn (328.313, 0, -499.255) -> target (292.076, 0, -166.767) and spawn (264.039, 0, -450.930)
  -> target (245.894, 0, -187.114) (the earlier single-Mii target). The spawn z seen earlier
  (-420) was mid-walk. Whether more Miis come in later (in turns, or held back) is still open.
- Later snapshot (hit 700, about frame 200+): still only those 2 Miis, both still at their spawn
  points although the targets are set: in the harness the LoungeMiis do not walk. The assigner
  (0x805b187c) is a state machine that brings in one Mii at a time (states 1/2 around 0x804e14ec /
  0x804e16f4, Mii model build); if the next Mii waits for the previous ones to arrive, the frozen
  walk explains why no more come in. Next: find why they do not move (walk update / delta time).
- Mii spawn points are random: LoungeMii init (0x80583dec) calls 0x805b5d04(holder, out, target),
  which draws sead::Random numbers (0x80854a64 on the global random at *(0x80b8a56c)) scaled by
  2^-32 (0x80aa4f9c) into [-1, 1) and combines them with constants from 0x80aa4f94..0x80aa503c
  (0, 1, -1, 2, 1.2, 420, 200, 440, 400, 520, 30, 2.5, 350, 0.5) and the camera state
  (holder+0x2e8 -> +0x300: +0xb0 compared with 1.2 and 2.5, +0x94), a count from 0x805b13c0
  (list, -13) / 30 clamped to 1. So the two measured positions are one random sample; the plaza must
  port this function (to do), not copy positions. Spawn position is written at 0x80583e0c (+0x7c).
- Spawn ported (tools/plaza_mii_spawn.py, wii/plaza/main.c mii_spawn_all). Inputs measured at
  0x805b5d04 (BIGMEM 12-Mii run): no target (r5 = 0), cam+0xb0 = 0 and cam+0x94 = 0 (branch
  c < 1.2: extra 200, k 2, base 420), count 11. Result: x in [-550, 550], z about -420 -/+ 73 - 73
  (behind the ring; the z = -74..-270 cases are |x| > 350 at the sides). The two measured spawns fit.
  sead::Random seeding (init formula) not yet read from the code; the menu seeds from the clock.
- Walk/AI: 0x8057ef9c is a large state machine with many random draws (0x80854a64) and calls
  (0x8058dbb8, 0x8058e4b0, 0x8058df84, 0x80582fa4, 0x80583414, ...); it sets the walk target
  (+0x290/+0x298 at 0x8057fa74). Not ported yet; in the harness the Miis do not walk.
- CORRECTION: +0x290/+0x298 is not a walk target. At 0x8057f944..0x8057fa78 (decoded with paired
  singles) the LoungeMii stores its previous position at +0x284/+0x288/+0x28c and the per-update
  displacement (position - previous) at +0x290/+0x294/+0x298; +0x29c/+0x2a8 and +0x2a4/+0x2b0 are
  parts of a spring/damper step. The values called "targets" above ((292.076, 0, -166.767),
  (245.894, 0, -187.114)) are such displacements from a first update, not positions. GX5 placed
  two Miis there: wrong; from aeee227 on the Miis use the ported spawn points only.
- Position update (found with paired-single decoding): 0x80587618..0x805876ac adds a move vector
  to +0x7c/+0x80/+0x84. The move vector comes from 0x80586a04 or 0x8058744c (chosen by a state
  word) plus a decaying push at +0x370/+0x378 (x 0x80aa1e84 each update); +0x428/+0x430 sum the
  moves; +0x334 is smoothed speed (distance / +0x338). In the harness none of these ran (position
  only written at spawn), so the walk is to be ported from 0x80586a04 / 0x8058744c.
- Move vector: the LoungeMii's motion object (+0x2dc; updated by 0x805a367c, mode from 0x805a3d48)
  supplies it. Mode 1 (0x8058744c): motion +0x38..+0x40 x const 0x80aa1e2c (root motion of the
  playing animation). Mode 0 (0x80586a04, ~650 instructions): motion +0x2c..+0x34 as base, then
  adjustments against another Mii (locked via +0x25c, lwarx/stwcx), one random draw, limits from
  0x80aa1c60..0x80aa1e9c. So the walking speed is the animation's root motion (Walk00_l), and the
  direction / goal is decided in the motion object (0x805a367c) - next to read.
- Motion object update 0x805a367c(obj, r4): calls 0x8058ee48(obj+0x28 owner, obj+0x60, obj+0x70,
  out, f1 = obj+0x5c, f2 = const 0x80aa3cdc) (step along a path from +0x60 towards +0x70 ?), then
  checks the owner's position (+0x7c/+0x84) against a box (consts 0x80aa3ccc..0x80aa3ce0) and
  looks up a grid cell via 0x8059efec(global 0x80b556c0 +0x5440, x-r, x+r, z-r, z+r): a navigation
  grid. Goal (+0x70) and path step (0x8058ee48) to read next.
- Correction: 0x8058ee48 is not a path step. It blends a weight +0x5c by +/-0.05 per update and
  writes the owner's position (+0x7c..) to +0x60 and a point from the Mii model (vcall +0x7c on a
  skeleton entry, e.g. a joint) to +0x70: an attention / look-at target, not navigation.
- Likely reason the Miis stand still in the harness: the position update skips when the move
  vector is (0, 0) (0x80587608..0x80587614), and the move vector is the animation's root motion;
  if the Mii animation does not advance in the harness, nothing moves. Check the animation frame
  of a LoungeMii (motion object +0x2dc) in a run; if it is stuck, fix that in the harness and
  measure the walks instead of porting the whole AI blind.
- Measured (BIGMEM 12 Miis): the LoungeMii update 0x805874a4 runs every frame, but takes the branch
  at 0x80587508 because bit 0x2 of +0x27c is set, so no move vector is computed (it stays (0, 0, 0))
  and +0x2e4 counts down (-1, -2, ...). So the Miis are held by a state flag, not by a stopped
  animation. Next: who sets / clears +0x27c bit 0x2 (writers listed by grep on the PS disassembly).
- +0x27c is rebuilt by 0x80583034..0x805831cc from state fields: bit 0x2 (in 0xab / 0x4ab) comes
  from +0x288/+0x289 bytes, +0x2e8 == 4 or 5, or +0x3b4 != 0. For the idle (empty) LoungeMiis the
  function runs with those fields 0; for the active Mii 0xae1f2280 it did not hit within ~15
  minutes (BPIF), so its +0x27c comes from elsewhere (0x80583ac0/0x80583b48 init or 0x8059e5a0
  copy). Still open.
- WATCH on the active Mii (0xae1f2280): +0x27c ends as 0x328 (bit 0x2 clear), written by
  0x805831cc via 0x8058bb4c every update; +0x2e8 and +0x3b4 stay 0. So the hold reading above was
  wrong: the update does take the move path, but neither 0x80586a04 nor 0x8058744c was called -
  the motion object's mode (0x805a3d48, out at r1+0x14) is neither 0 nor 1, so the move vector
  stays 0. Next: read 0x805a3d48 and find what mode the motion object is in and why.
- 0x805a3d48 (motion mode): mode 2 whenever motion+0x18 != 0, and 0x805a367c sets +0x18 when the
  Mii's position is outside the navigation box x, z in [-400, 400] (with radius 6). The spawn
  points have z about -420..-570, so a freshly spawned Mii is outside the grid: mode 2, no grid
  move vector. Its way in must come from the push vector +0x370/+0x378 (added at 0x805875b4..) or
  another state; in the harness that push stays 0. Next: writers of +0x370/+0x378.
- Another position writer, 0x8058afc0..0x8058b0cc (state function around 0x8058af00): moves the
  Mii along its forward vector +0xa0/+0xa8 by speed +0x2a4 (speed x 0x80aa1f5c per update, stops
  below 0x80aa1ec8), then calls the update 0x805874a4. Likely the walk-in from the spawn point
  into the navigation box. Next: which state runs it, where +0xa0 (heading) and +0x2a4 (start
  speed) come from, and why the harness Miis never enter that state.
- LoungeMii state function 0x8058a828 (runs every update): +0x2d8 is a countdown set at spawn from
  0x805b6778 = 0x4b0 (1200 updates = 20 s at 60 fps) and decremented each update (0x8058a94c);
  when +0x48c == 0 the function skips all movement (0x8058a964 -> 0x8058b228). In the harness
  (~2 updates per minute with 12 Miis) the 20 s never pass, and +0x48c stayed 0. Next: writers of
  +0x48c, and what happens when the countdown reaches 0 (walk-in 0x8058afc0?).
- +0x48c is the LoungeMii move state (0..4). 0x8058b968..: in state 0, for Mii types (+0x268) 2/3
  it asks 0x805b66a8(holder, ...); only a result >= 0 moves it to state 1. With the countdown
  shortened (harness POKE=805b6778:38600002, new run_dol POKE switch) the active Mii still stayed
  in state 0 up to frame 60: the gate is 0x805b66a8, not the countdown.
  0x805b66a8 returns holder+0x438 - 26, so a Mii leaves state 0 once the holder's counter +0x438
  reaches 26 (0x805b66b4 compares the same counter with 90). Holder in the BIGMEM run: 0xae1ecc04
  (+0x438 = 0xae1ed03c). Next: what increments it.
