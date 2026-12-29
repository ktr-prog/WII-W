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


def choose_format_model(fmt_name, img):
    """3D model textures: compact formats (they are small on screen and filtered anyway)"""
    a = img[..., 3]
    if fmt_name in ("L8", "BC4L", "A8", "BC4A", "LA8", "BC5", "LA4"):
        return choose_format(fmt_name, img)
    if bool(((a < 8) | (a >= 250)).all()) and img.shape[0] >= 8 and img.shape[1] >= 8:
        return wt.GX_CMPR, False
    return wt.GX_RGB5A3, False


def choose_format(fmt_name, img):
    a = img[..., 3]
    opaque = bool((a >= 250).all())
    binary_alpha = bool(((a < 8) | (a >= 250)).all())
    if fmt_name in ("L8", "BC4L"):
        return wt.GX_I8, False
    if fmt_name in ("A8", "BC4A"):
        return wt.GX_I8, True                   # alpha mask: 8-bit intensity read as alpha
    if fmt_name in ("LA8", "BC5"):
        return wt.GX_IA8, False
    if fmt_name == "LA4":
        return wt.GX_IA4, False
    if fmt_name == "RGB565":
        return wt.GX_RGB565, False
    if fmt_name in ("BC1", "BC1_SRGB") and binary_alpha:
        return wt.GX_CMPR, False
    if fmt_name in ("RGBA8", "RGBA8_SRGB", "RGB8"):
        # 32-bit textures cost too much of the Wii's memory: 4-bit CMPR where alpha allows,
        # else 16-bit RGB5A3
        if (opaque or binary_alpha) and img.shape[0] >= 8 and img.shape[1] >= 8:
            return wt.GX_CMPR, False
        return wt.GX_RGB5A3, False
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
    data = wt.header(nw, nh, gxfmt, len(texels), wt.WIIT_ALPHA_MASK if (white and gxfmt == wt.GX_I8) else 0) + texels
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


# GX2 surface format -> BFLIM format code understood by gx2tex.decode
GX2_TO_FLIM = {0x31: 12, 0x431: 21, 0x32: 13, 0x432: 22, 0x33: 14, 0x433: 23, 0x34: 15, 0x234: 15, 0x35: 17,
               0x235: 17, 0x1a: 9, 0x41a: 20, 0x01: 0, 0x07: 3, 0x08: 5, 0x0b: 8, 0x0a: 7}
MODEL_MAX = 256


def pot_below(v):
    p = 1
    while p * 2 <= v:
        p *= 2
    return p


def fres_texture(raw, do):
    """-> new WIIT blob for the FTEX at do"""
    sur = list(struct.unpack(">39I", raw[do + 4:do + 0xa0]))
    w, h, fmt, tile, swz = sur[1], sur[2], sur[5], sur[12], (sur[13] >> 8) & 7
    no = do + 0xa8 + struct.unpack(">i", raw[do + 0xa8:do + 0xac])[0]
    name = raw[no:raw.index(b"\0", no)].decode("latin1")
    dd = do + 0xb0 + struct.unpack(">i", raw[do + 0xb0:do + 0xb4])[0]
    data = raw[dd:dd + sur[8]]
    tiny = name.endswith(("_Nom", "_Spm", "_Nrm", "_Spc")) or (fmt & 0x200)
    if fmt in GX2_TO_FLIM:
        img = gx2tex.decode(data, w, h, GX2_TO_FLIM[fmt], tile, swz)
    else:
        img = np.full((h, w, 4), 128, np.uint8)
        print("   unknown GX2 format", hex(fmt), name)
    if tiny:
        nw = nh = 4
    else:
        nw = min(pot_below(max(1, w // 2)) if w > MODEL_MAX else pot_below(w), MODEL_MAX)
        nh = min(pot_below(max(1, h // 2)) if h > MODEL_MAX else pot_below(h), MODEL_MAX)
    img = resize(img, nw, nh)
    gxfmt, white = choose_format_model(gx2tex.FLIM_FORMATS[GX2_TO_FLIM.get(fmt, 9)][0], img)
    texels = wt.encode(img, gxfmt, white)
    out = wt.header(nw, nh, gxfmt, len(texels), wt.WIIT_ALPHA_MASK if (white and gxfmt == wt.GX_I8) else 0) + texels
    stats["tex"] += 1
    stats["in"] += sur[8] + sur[10]
    stats["out"] += len(out)
    return out + b"\0" * ((-len(out)) % 64)


def shrink_fres(raw):
    """Replace FTEX data by WIIT blobs and pack the data area again. Everything at or after the first
    texture is moved: textures, vertex/index buffers and embedded files, with their offsets fixed.
    Files whose data area holds anything else are left unchanged."""
    raw = bytearray(raw)
    rd = lambda o: struct.unpack(">i", raw[o:o + 4])[0]
    rel = lambda o: o + rd(o) if rd(o) else 0
    g = rel(0x24)
    if not g:
        return bytes(raw)
    cnt = rd(g + 4)
    ftex = [rel(g + 8 + 16 * i + 12) for i in range(1, cnt + 1)]
    blobs = []                                   # (start, end, kind, field offset)
    for do in ftex:
        sur = struct.unpack(">39I", raw[do + 4:do + 0xa0])
        dd, md = rel(do + 0xb0), rel(do + 0xb4)
        blobs.append((dd, dd + sur[8], "tex", do))
        if md and sur[10]:
            blobs.append((md, md + sur[10], "mip", do))
    start = min(b[0] for b in blobs)
    for o in range(0, start - 0x18, 4):          # GX2 buffer structs (vertex and index data)
        w = struct.unpack(">6I", raw[o:o + 0x18])
        if w[0] == 0 and w[2] == 0 and w[4] == 0 and w[1] and (w[3] & 0xFFFF) == 1:
            t = o + 0x14 + rd(o + 0x14)
            if start <= t and t + w[1] <= len(raw):
                blobs.append((t, t + w[1], "buf", o + 0x14))
    eg = rel(0x4c)                               # embedded files: {offset, size}
    if eg:
        for k in range(1, rd(eg + 4) + 1):
            do = rel(eg + 8 + 16 * k + 12)
            t = rel(do)
            if t >= start:
                blobs.append((t, t + struct.unpack(">I", raw[do + 4:do + 8])[0], "emb", do))
    covered = bytearray(len(raw) - start)
    for a, b, _, _ in blobs:
        covered[a - start:b - start] = b"\1" * (b - a)
    stray = sum(1 for i, c in enumerate(covered) if not c and raw[start + i])
    if stray:
        print(f"   FRES left unchanged: {stray} bytes of unknown data in the data area")
        return bytes(raw)
    out = bytearray(raw[:start])
    for a, b, kind, fo in sorted(blobs):
        if kind == "mip":
            struct.pack_into(">i", out, fo + 0xb4, 0)
            struct.pack_into(">I", out, fo + 4 + 40, 0)            # mipSize
            continue
        # keep each blob's original alignment (GX2 buffers and embedded shader archives need it)
        al = 64 if kind == "tex" else max(0x100, min((a & -a) if a else 0x2000, 0x2000))
        out += b"\0" * ((-len(out)) % al)
        pos = len(out)
        if kind == "tex":
            blob = fres_texture(raw, fo)
            struct.pack_into(">I", out, fo + 4 + 32, len(blob))     # imageSize
            struct.pack_into(">i", out, fo + 0xb0, pos - (fo + 0xb0))
        else:
            blob = bytes(raw[a:b])
            struct.pack_into(">i", out, fo, pos - fo)
        out += blob
    out += b"\0" * ((-len(out)) % 0x100)
    struct.pack_into(">I", out, 0x0c, len(out))
    return bytes(out)


import os, sharcstrip
_keep = os.path.join(os.path.dirname(os.path.abspath(__file__)), "shader_keep.txt")
KEEP_SHADERS = sharcstrip.load_keep(_keep) if os.path.exists(_keep) else None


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
    if raw[:4] == b"FRES" and raw[4:6] == b"\x03\x00":
        out = shrink_fres(raw)
        if len(out) == len(raw) and out == raw:
            return data
        return yaz0_compress(out, align=yalign) if comp else out
    if raw[:4] == b"BAHS" and KEEP_SHADERS:
        out = sharcstrip.strip(raw, KEEP_SHADERS)
        stats["shader_in"] = stats.get("shader_in", 0) + len(raw); stats["shader_out"] = stats.get("shader_out", 0) + len(out)
        return yaz0_compress(out, align=yalign) if comp else out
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
          f"{stats['in'] / 1e6:.2f} MB -> {stats['out'] / 1e6:.2f} MB, {time.time() - t:.0f} s, shaders {stats.get('shader_in', 0) / 1e6:.2f} MB -> {stats.get('shader_out', 0) / 1e6:.2f} MB")


if __name__ == "__main__":
    main()
