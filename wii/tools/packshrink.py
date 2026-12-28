#!/usr/bin/env python3
"""Rewrite the Wii U Menu's packs (Men.pack, Men2.pack, ...) for the Wii.

Every BFLIM texture is untiled, decoded, resized exactly to its 480p size (x 1/2, y 2/3: the
1280x720 layout drawn anamorphically on a 640x480 16:9 screen) and stored in a native Wii GX
format behind a 'WIIT' header. The file structure (SARC/Yaz0/BFLIM headers) stays the same, so
the original menu code loads the files unchanged; the runtime's GX2 layer recognizes 'WIIT'.

Usage: packshrink.py <in.pack> <out.pack>
"""
import struct
import sys
import time

import numpy as np
from PIL import Image

sys.path.insert(0, __import__("os").path.dirname(__file__))
from nintendo_fmt import Sarc, yaz0_decompress, yaz0_compress, bflim_info
import gx2tex
import wiitex as wt

SX, SY = 0.5, 2.0 / 3.0
stats = {"tex": 0, "in": 0, "out": 0}
cache = {}


def choose_format(fmt_name, img):
    a = img[..., 3]
    opaque = bool((a >= 250).all())
    binary_alpha = bool(((a < 8) | (a >= 250)).all())
    if fmt_name in ("L8", "BC4L"):
        return wt.GX_I8, False
    if fmt_name in ("A8", "BC4A"):
        return wt.GX_IA8, True
    if fmt_name in ("LA8", "BC5"):
        return wt.GX_IA8, False
    if fmt_name == "LA4":
        return wt.GX_IA4, False
    if fmt_name == "RGB565":
        return wt.GX_RGB565, False
    if fmt_name in ("BC1", "BC1_SRGB") and binary_alpha:
        return wt.GX_CMPR, False
    if fmt_name in ("RGBA8", "RGBA8_SRGB", "RGB8"):
        return wt.GX_RGBA8, False
    return wt.GX_RGB5A3, False


def resize(img, w, h):
    if img.shape[1] == w and img.shape[0] == h:
        return img
    im = Image.fromarray(img, "RGBA").convert("RGBa")       # premultiplied: no dark fringes
    im = im.resize((w, h), Image.LANCZOS, reducing_gap=3.0).convert("RGBA")
    return np.asarray(im)


def shrink_bflim(d):
    key = hash(d)
    if key in cache:
        return cache[key]
    i = bflim_info(d)
    fmt_name = gx2tex.FLIM_FORMATS[i["fmt"]][0]
    img = gx2tex.decode(d, i["w"], i["h"], i["fmt"], i["tile"], i["swz"])
    nw, nh = max(1, round(i["w"] * SX)), max(1, round(i["h"] * SY))
    img = resize(img, nw, nh)
    gxfmt, white = choose_format(fmt_name, img)
    texels = wt.encode(img, gxfmt, white)
    data = wt.header(nw, nh, gxfmt, len(texels)) + texels
    data += b"\0" * ((-len(data)) % 32)
    footer = bytearray(d[-0x28:])
    e = i["endian"]
    struct.pack_into(e + "I", footer, 0x14 + 0x10, len(data))          # imag.imageSize
    struct.pack_into(e + "I", footer, 0x0C, len(data) + 0x28)           # FLIM.fileSize
    out = data + bytes(footer)
    stats["tex"] += 1
    stats["in"] += len(d)
    stats["out"] += len(out)
    cache[key] = out
    return out


def process(name, data):
    comp = data[:4] == b"Yaz0"
    yalign = struct.unpack(">I", data[8:12])[0] if comp else 0
    raw = yaz0_decompress(data)
    if raw[:4] == b"SARC":
        s = Sarc(raw)
        changed = False
        for f in s.files:
            new = process(f[0], f[1])
            if new is not f[1]:
                f[1] = new
                changed = True
        if not changed:
            return data
        raw = s.build()
        return yaz0_compress(raw, align=yalign) if comp else raw
    if (name or "").endswith(".bflim") and raw[-0x28:-0x24] == b"FLIM":
        out = shrink_bflim(raw)
        return yaz0_compress(out, align=yalign) if comp else out
    return data


def main():
    src, dst = sys.argv[1], sys.argv[2]
    t = time.time()
    d = open(src, "rb").read()
    out = process(src, d)
    open(dst, "wb").write(out)
    print(f"{src}: {len(d) / 1e6:.2f} MB -> {len(out) / 1e6:.2f} MB, {stats['tex']} textures "
          f"{stats['in'] / 1e6:.2f} MB -> {stats['out'] / 1e6:.2f} MB, {time.time() - t:.0f} s")


if __name__ == "__main__":
    main()
