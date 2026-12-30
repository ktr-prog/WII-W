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
