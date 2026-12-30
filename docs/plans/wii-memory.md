# Wii U Menu on the Wii: memory budget

Measured in the harness (BIGMEM, NORENDER, frame loop reached, ~1500 frames).
The Wii has about 50 MB of MEM2 and 11 MB of MEM1 for the menu.

## Done
- GPU work buffer (triple-buffered, 0x808ea5b4): 24 MB -> 3 MB, frame loop still fine.
- Keyboard (swkbd) work memory: 26 MB -> 64 KB.
- Error viewer and download-app heaps must keep their sizes (the menu measures
  the error viewer heap; the download-app heap is used for other things).
- Mii slot count (0xd5 = 213) cannot be lowered: 0xd5 is hard-coded in the plaza code.

## Big allocations still in the way (sead allocator 0x8082d3a4, size >= 32 KB)
| MB | Caller | What |
|---:|---|---|
| 32.2 | 0x8047bcc8 (112x) | resource files loaded/decompressed (Res group) |
| 32.0 | 0x808ea480 | DynamicTextureAllocator MEM2 part (already 4 MB outside BIGMEM) |
| 11.4 | 0x80833b50 (10x) | packs Men.pack/Men2.pack, resident |
| 7.5 | 0x804e3004 (12x) | scene |
| 6.4 | 0x808616b8 | ? |
| 5.7 | 0x8047bcc8 (8x) | more resource files |
| 4.6 | 0x8066bab8 | ? |
| 4.0+3.0+3.0 | 0x809474xx-0x8094786c | agl/gsys init |

Largest resource files: agl_technique.sharcfb (7.0 MB), gsys_system.sharcfb (4.2 MB).

## Next
1. Strip unused shader programs from agl_technique / gsys_system (log used programs in the harness).
2. Replace bootSound.btsnd (1.7 MB) with a short silent one.
3. Find what 0x808616b8, 0x8066bab8 and 0x804e3004 allocate.
4. Retry the real memory layout (no BIGMEM) and fix failures one by one.

## Real memory, status (Dec 29, evening)
- Real-memory harness run (NORENDER=1, no BIGMEM) reaches the first frame.
- Current blocker: MenNimMgr (title download manager, global 0x80b65c00), one 4.86 MB object
  (0x4a3008, new at 0x8066ba78 / 0x8066b610). Required (asserts at 0x80641518, ~45 uses).
- Its layout after start-up (harness dump, SAVEEND): 64 entries of 0x12000 bytes from +0x13000;
  only the first 4 KB of each entry is touched, the other 68 KB (download buffers) stay zero.
- Options: shrink the entry stride/count in the class code (stride built with lis 1 + 0x2000
  around 0x8066a7e8..0x8066ecd0), or alias the unused buffer pages with the MMU (page table:
  64 header pages + one shared page for all buffers) and place the object in that virtual range.

## Real-memory budget (measured 2026-12-30, SCENEBIG mode, first draw)

| group | need | Wii |
|---|---|---|
| Scene | 37.4 MB | 8.4 MB (MEM1) |
| Res | 24.5 MB | 13.6 MB |
| Gfx | 17 MB (ParticleMgr takes the rest, needs > 2 MB) | 17 MB |
| Sys | 6.6 MB | 7 MB |
| Snd | 4.1 MB | 4.1 MB |
| Mii | 1.1 MB | 1.1 MB |

Nothing in Scene or Res is transient (current use == peak at first draw). Per part (scene, >= 1 KB
allocations): app grid + GamePad layers ~10 MB, Mii Plaza + TV layers ~10 MB, shared ~14 MB.
Skipping the plaza model preload (0x806199e8) saves only 1.8 MB.

### Mii Plaza only test (2026-12-30)
- App grid scene (0x8061bdbc `bl 0x80433908`) cannot be skipped: the plaza Mii manager 0x805a8c78
  needs its object (fatal 0x5f). Icons cut to 2 slots per set instead: scene 37.4 -> 33.3 MB.
- Scene 5/6 (0x8061bf48, account settings, AccountSettingMaskLA): skipping saves ~6 MB but
  0x8061d124 -> 0x806352ac then fails an operator new (the scene sets the current heap).
- MiiNamePlate is built 30 times (0x805b7214 loop, via 0x805f9ab8).

## Real memory, status (Dec 30, night)

Measured in SCENEBIG mode (live bytes at the frame loop) and with the real layout:

| group | need | real layout |
|---|---|---|
| Scene | 20.95 MB | 10.9 MB (MEM1 0x80C80000 .. XFB) |
| Res | 16.6 MB | 17 MB |
| Gfx | 16 MB | 16 MB |
| Sys | 6.6 MB | 7 MB |
| Snd | 4.1 MB | 4.1 MB |
| Mii | 0.9 MB | 1.06 MB |

Done today: GamePad parts (second LoungeVR, launcher 3D scene, DRC 3D layer attach), dynamic
textures and FFL render targets as tokens, light map cubes 16 texels, geometry shader ring
buffers as tokens, MEM1 frame heap moved below the menu image (Scene MEM1 8.4 -> 10.9 MB),
texstub.py (8x8 textures for 99 non-plaza layouts), msgtrim.py (empty non-plaza texts),
'Remain' heap given to Res, dynamic texture pool 512 KB, agl work heap 2.5 MB.

Tried and reverted: TextureCreator pools 64/192 KB (needed in the frame loop), Mii slots 12 -> 4
(no change in Scene).

Only GroupScene is short (~10 MB). The largest removable part is the GamePad app grid scene
(scene object `Men+0x444`, built at 0x8061bdbc into layers 3D:DRC/2D:DRC: LauncherIcon,
BtnAccountSelect, PageIndicator, Command*, Folder*, Balloon parts, ...). Skipping its build
crashes in the plaza Mii manager (0x805a8c78): it keeps `appgrid+0x54` (the GamePad plaza
"Mii buttons") at +0x1c and uses it in ~40 places (0x805a8cbc .. 0x805b130c). Next: remove those
uses (the Mii buttons are GamePad touch targets) so the app grid scene can go.

Harness: ALLOCLOG=1 writes /tmp/alloclive.txt (live bytes per site) and /tmp/alloclivefile.txt
(live bytes per preceding resource name); HEAPLOG=1 logs group heap creators.

### Plaza-only rewrite: where the Scene memory goes (live, per call in Men init 0x806195fc)
- 0x806199bc -> 0x8061b820 (3D scenes + layers + **app grid scene build 0x8061bdbc**): 9.5 MB.
  App grid part 4.4 MB: launcher +0x50 (0x8060aefc) 2.0, GamePad Mii buttons +0x54 (0x805b82b8,
  built with DRC layer descriptors only) 1.8, +0x48-object 0.45, +0x4c (0x805fd5f0) 0.14.
- 0x806198ec -> 0x8056a55c (start: TexHeap for app grid title icons, ...): 4.7 MB.
- 0x80619658 -> 0x80664d40: 1.5 MB; 0x8061971c: 0.8; 0x80619994 (lounge background): 0.8;
  0x80619668 (MenNimMgr 0x8066ba78): 0.56; 0x80619630: 0.56; 0x80619644: 0.45.
- The plaza Mii manager (0x805a8c78) keeps the GamePad Mii buttons at +0x1c and uses their
  sub-objects +4/+8/+0xc in ~30 methods (0x805a8d74 .. 0x805b130c): these uses go, then the app
  grid scene build and its frame-loop calls (0x80619e54, 0x8061a128, 0x8061a1e0, 0x8061a720,
  0x8061a748, 0x8061a81c, 0x8061aa14, 0x8061aba8, 0x8061aec8, 0x80619af0) go too.
