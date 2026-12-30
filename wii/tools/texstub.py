#!/usr/bin/env python3
"""Replace the textures of layouts the Mii Plaza never shows by 8x8 transparent WIIT textures.

The menu still builds these layouts at start-up (app grid, accounts, dialogs, settings, boot
screens), so the archives stay complete: only the image data of every BFLIM in them shrinks. The
BFLIM footer keeps its size fields in step (imag.imageSize, FLIM.fileSize); width and height stay,
so pane sizes and texture coordinates do not change. The runtime's GX2 layer reads 'WIIT'.

Archives are matched by name (inner archive names in packs, file names for loose archives).

Usage: texstub.py <in> <out> [<in> <out> ...]
"""
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from nintendo_fmt import Sarc, yaz0_decompress, yaz0_compress
import wiitex as wt

# layouts the plaza does not show (GamePad app grid, accounts, dialogs, settings, boot screens)
STUB = re.compile(r"Launcher|Command|Folder|Account|Dialog|DTitle|BtnCorner|BtnSwap|BtnScrollBar|"
                  r"OverlayApp|WiiBootAttention|WiiUSplash|DiscWii|AppLaunch|AppChange|WiiDirectToMenu|"
                  r"WiiMode|Config|PageIndicator|HBM|Eula|Pcon|Frd|Download|Update|Compat|"
                  r"BtnAppJump|BtnArrow|BtnTextFlat|DText")
# never stubbed, even if a pattern above matches
KEEP = re.compile(r"Lounge|Balloon|NamePlate|Cursor|Font|Loading|FloatIcon|Cube|Seal|MiiWindow")

stats = {"tex": 0, "in": 0, "out": 0, "arc": 0}


def stub_bflim(d):
    e = ">" if d[-0x28 + 4:-0x28 + 6] == b"\xfe\xff" else "<"
    texels = bytes(8 * 8 * 2)                           # RGB5A3, all 0: alpha 0 (transparent)
    data = wt.header(8, 8, wt.GX_RGB5A3, len(texels)) + texels
    data += b"\0" * ((-len(data)) % 32)
    footer = bytearray(d[-0x28:])
    struct.pack_into(e + "I", footer, 0x14 + 0x10, len(data))      # imag.imageSize
    struct.pack_into(e + "I", footer, 0x0C, len(data) + 0x28)      # FLIM.fileSize
    stats["tex"] += 1
    stats["in"] += len(d)
    out = data + bytes(footer)
    stats["out"] += len(out)
    return out


def process(name, data, stub):
    comp = data[:4] == b"Yaz0"
    yalign = struct.unpack(">I", data[8:12])[0] if comp else 0
    raw = yaz0_decompress(data) if comp else data
    if raw[:4] == b"SARC":
        here = stub or (bool(STUB.search(name or "")) and not KEEP.search(name or ""))
        if here and not stub:
            stats["arc"] += 1
        s = Sarc(raw)
        changed = False
        for f in s.files:
            new = process(f[0], f[1], here)
            if new is not f[1]:
                f[1] = new
                changed = True
        if not changed:
            return data
        raw = s.build()
        return yaz0_compress(raw, align=yalign) if comp else raw
    if stub and (name or "").endswith(".bflim") and raw[-0x28:-0x24] == b"FLIM" and len(raw) > 0x200:
        out = stub_bflim(raw)
        return yaz0_compress(out, align=yalign) if comp else out
    return data


def main():
    args = sys.argv[1:]
    for src, dst in zip(args[::2], args[1::2]):
        d = open(src, "rb").read()
        out = process(os.path.basename(src), d, False)
        open(dst, "wb").write(out)
        print(f"{os.path.basename(src)}: {len(d) / 1e6:.2f} -> {len(out) / 1e6:.2f} MB")
    print(f"{stats['arc']} layouts, {stats['tex']} textures {stats['in'] / 1e6:.2f} MB -> {stats['out'] / 1e6:.2f} MB")


if __name__ == "__main__":
    main()
