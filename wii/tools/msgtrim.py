#!/usr/bin/env python3
"""Empty the texts the Mii Plaza never shows in a message archive (AllMessage.szs).

Every MSBT keeps its labels and attributes, so lookups by label still succeed (the layouts of the
app grid, accounts and dialogs are built at start-up and fetch their texts); only the strings of
the scenes and layouts the plaza does not show become empty. The names follow texstub.py.

Usage: msgtrim.py <AllMessage.szs> <out.szs>
"""
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from nintendo_fmt import Sarc, yaz0_decompress, yaz0_compress
from texstub import STUB, KEEP

# scene message files of scenes the plaza does not use
SCENES = re.compile(r"^(MsgScene|AcsScene|Eula|SetScene|ParentalScene|HbmScene|FrdScene|NimScene|"
                    r"BossScene|EshopScene|MiiverseScene|UpdateScene|DataScene|DrcScene)/")

stats = {"files": 0, "in": 0, "out": 0}


def empty_texts(d):
    """same MSBT, every TXT2 string empty"""
    e = ">" if d[8:10] == b"\xfe\xff" else "<"
    nsec = struct.unpack(e + "H", d[0x0e:0x10])[0]
    out = bytearray(d[:0x20])
    o = 0x20
    for _ in range(nsec):
        magic = d[o:o + 4]
        size = struct.unpack(e + "I", d[o + 4:o + 8])[0]
        body = d[o + 0x10:o + 0x10 + size]
        if magic == b"TXT2":
            n = struct.unpack(e + "I", body[:4])[0]
            first = 4 + 4 * n
            body = struct.pack(e + "I", n) + struct.pack(e + "I", first) * n + b"\0\0"
        sec = magic + struct.pack(e + "I", len(body)) + bytes(8) + body
        sec += b"\xab" * ((-len(sec)) % 16)
        out += sec
        o += 0x10 + size
        o += (-o) % 16
    struct.pack_into(e + "I", out, 0x12, len(out))       # file size
    return bytes(out)


def walk(data, path):
    s = Sarc(data)
    for f in s.files:
        name = path + (f[0] or "")
        if f[1][:4] == b"SARC":
            f[1] = walk(f[1], name + "/")
        elif f[1][:8] == b"MsgStdBn":
            rel = name.split("/", 1)[1] if "/" in name else name
            layout = name.startswith("LayoutMessage")
            drop = SCENES.search(rel) if not layout else (STUB.search(rel) and not KEEP.search(rel))
            if drop:
                new = empty_texts(f[1])
                stats["files"] += 1
                stats["in"] += len(f[1])
                stats["out"] += len(new)
                f[1] = new
    # MSBTs need no large alignment (the original's is up to 8 KB per file)
    s.align = {h: min(v, 0x80) for h, v in s.align.items()}
    return s.build()


def main():
    d = open(sys.argv[1], "rb").read()
    al = struct.unpack(">I", d[8:12])[0]
    raw = yaz0_decompress(d)
    out = walk(raw, "")
    open(sys.argv[2], "wb").write(yaz0_compress(out, align=al))
    print(f"{stats['files']} files {stats['in'] / 1e6:.2f} -> {stats['out'] / 1e6:.2f} MB; archive "
          f"{len(raw) / 1e6:.2f} -> {len(out) / 1e6:.2f} MB unpacked")


if __name__ == "__main__":
    main()
