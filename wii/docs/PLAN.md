# Wii U Menu on the Wii (homebrew DOL)

Direct port: the original `men.rpx` (Wii U Menu, EUR 5.5.5) runs natively on the Wii's Broadway CPU.
Espresso and Broadway share the PowerPC 750 instruction set including paired singles, so the menu
code is not recompiled. What changes is everything around it.

## Targets

- Output: 640×480 progressive (480p), Wiimote as GamePad.
- Only the Wii U Menu itself. Network, account, Miiverse, eShop, Friends and other `nn_*` buttons
  look and react like the original but do nothing when pressed.
- Miis: default Miis first, then the Miis from the Wii's Mii Channel data on NAND
  (`/shared2/menu/FaceLib/RFL_DB.dat`), like other Mii-supported Wii games.
- App drawer: installed Wii channels from the Wii NAND, names only for now (icons later).
- Launched as a homebrew DOL (fastest start, most memory).

## Measurements (men.rpx)

| Part | Size |
|---|---|
| Code (.text) | 6.72 MB |
| Data (.rodata/.data/.bss) | 1.54 MB |
| Converted image (MEM1 @ 0x80400000) | 8.24 MB |
| Relocations applied | 175,611 (ADDR32, ADDR16_LO/HI/HA, REL24) |
| Imported functions / data objects | 1067 / 8, from 34 system libraries |
| Menu content (layouts, textures, sounds) | 79 MB on disk, converted per screen |
| `cos.xml` limits | max_size 1 GB, max_codesize 35 MB |

## Architecture

1. `wii/tools/rpx2wii.py`: unpacks, places and relocates the RPX ahead of time. Each imported
   function becomes an 8-byte stub `li r11,<id> ; b <trampoline>`; data imports get 64-byte slots.
2. Wii runtime (`wii/loader/`): DOL with the converted image linked at its run address, the HLE
   dispatcher behind the trampoline and the replacement system libraries:
   - coreinit: memory/heaps, threads (3 Wii U cores → 1 Wii core), mutexes, time, files from the
     converted asset package.
   - gx2 → Wii GX (TEV); menu shaders mapped to TEV stages.
   - vpad/padscore → Wiimote; nn_* → offline replies.
3. Asset converter: Wii U layouts/textures (BC1/BC3, tiled) → Wii formats at 480p.

## Stages

1. Loader + call log: run the menu, log every system call (in progress).
2. coreinit until the main loop runs; measure real memory use.
3. gx2 → GX until the first picture.
4. Wiimote input, assets, remaining screens, Miis, Wii channels in the app drawer.

## Findings

- Stage 1 (PC harness): the original menu code starts, prints `### Application Start Time ###`,
  initializes ProcUI, FS, save data, creates its sead heaps and reaches GX2 setup
  (`GX2SetupContextStateEx`, `GX2CalcTVSize`).
- The menu reserves six sead heaps totalling 883 MB: GroupSys 54 MB, GroupGfx 100 MB,
  GroupRes 96 MB, GroupSnd 8 MB, GroupScene 456 MB, GroupMii 128 MB. The runtime shrinks them to
  37 MB in total (6/8/10/2/8/3 MB); actual use still has to be measured.

- Stage 2 (PC harness): GX2 setup answers, display-list recording, SD card driver (IOS sdio,
  libogc-style) with a FAT16/FAT32 reader and the Cafe FS calls mapped to `sd:/wiiu/menu/...`.
  The menu opens `Common/Package/Men.pack` and decompresses its layouts into the
  `DecompStatic` heap (inside GroupRes).
- Memory is the wall: the first 143 layout files already need 18.6 MB decompressed and the
  heap (23 MB) runs out before loading finishes. Next step: an asset shrinker that rewrites the
  packs offline (textures halved and stored in a Wii-ready format inside the same file
  structure), so the menu code loads them unchanged but they take a fraction of the memory.
- Main heap = MEM2 0x90100000-0x93300000 plus MEM1 0x80C00000-0x81600000 as a second region.

## Notes

- `wii/tools/trace_imports.py` runs the converted image in a CPU emulator on the PC to list the
  system calls in order (development aid only).
- Console files live in `wii/vanilla/` (gitignored while the repository is public).
