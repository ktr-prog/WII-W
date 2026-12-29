"""Shrink the Mii resource (FFLResMiddleLG.dat) so FFL fits into the Wii's memory.

FFL expands every part of the resource into one buffer (9.3 MB for the middle resource). Mii part
textures are scaled down by SCALE (box filter), keep one mip level, and are stored in the layout
GX2 picks for their new size (same rules as wii/loader/gx2.c level_layout). Shapes stay as they are.
Usage: ffshrink.py <in FFLResMiddleLG.dat> <out>"""
import os, struct, sys, zlib

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gx2tex

SCALE = 4
TEX_COUNTS = [3, 132, 62, 24, 12, 12, 9, 2, 37, 6, 18]
SHAPE_COUNTS = [4, 132, 132, 12, 1, 12, 18, 18, 132, 132, 132, 132]
FMT = {0: (0, 1), 1: (3, 2), 2: (9, 4)}       # FFL texture format -> (gx2tex format, bytes per texel)


def mode_for(we, he, bpp):
    pa = 32 * max(256 // bpp // 8, 1)
    return 4 if (we >= pa and he >= 16) else 2


def tile_addr(we, he, bpp, tile, pitch):
    y, x = np.mgrid[0:he, 0:we].astype(np.int64)
    if tile == 4:
        elem = (bpp * gx2tex._pix_index_np(x, y, bpp)) >> 3
        pipe = ((y >> 3) ^ (x >> 3)) & 1
        bank = (((y >> 5) ^ (x >> 3)) & 1) | ((((y >> 4) ^ (x >> 4)) & 1) << 1)
        bp = (pipe + 2 * bank) % 8
        pipe, bank = bp % 2, bp // 2
        mtb = (bpp * 16 * 32 + 7) >> 3
        moff = ((x // 32) + (pitch // 32) * (y // 16)) * mtb
        total = elem + (moff >> 3)
        return (bank << 9) | (pipe << 8) | (total & 255) | ((total & ~255) << 3)
    return (64 * bpp // 8) * ((x // 8) + (y // 8) * (pitch // 8)) + ((bpp * gx2tex._pix_index_np(x, y, bpp)) >> 3)


def shrink_texture(raw):
    mip_off, w, h, mips, fmt = struct.unpack(">IHHBB", raw[-12:-2])
    if fmt not in FMT or w < 16 or h < 16:
        return raw
    gfmt, bytes_el = FMT[fmt]
    bpp = bytes_el * 8
    tile = mode_for(w, h, bpp)
    lin, we, he = gx2tex.untile(raw[:mip_off if mips > 1 else len(raw) - 12], w, h, gfmt, tile, 0)
    img = np.frombuffer(lin, np.uint8).reshape(he, we, bytes_el).astype(np.uint32)
    nw, nh = max(8, w // SCALE), max(8, h // SCALE)
    fy, fx = h // nh, w // nw
    img = img[:nh * fy, :nw * fx].reshape(nh, fy, nw, fx, bytes_el).mean(axis=(1, 3)).round().astype(np.uint8)
    ntile = mode_for(nw, nh, bpp)
    pitch, ph = gx2tex.surface_pitch(nw, nh, bpp, ntile)
    size = pitch * ph * bytes_el
    size = (size + 0xFF) & ~0xFF
    out = np.zeros(size, np.uint8)
    addr = tile_addr(nw, nh, bpp, ntile, pitch)
    idx = addr[..., None] + np.arange(bytes_el)
    out[idx.reshape(-1)] = img.reshape(-1)
    return out.tobytes() + struct.pack(">IHHBB", size, nw, nh, 1, fmt) + raw[-2:]


def main():
    d = open(sys.argv[1], "rb").read()
    o = 0x14
    tmax_off = o
    o += 44
    tex = []
    for k, c in enumerate(TEX_COUNTS):
        for i in range(c):
            tex.append((k, o) + struct.unpack_from(">IIIBBBB", d, o)); o += 16
    smax_off = o
    o += 48
    shp = []
    for k, c in enumerate(SHAPE_COUNTS):
        for i in range(c):
            shp.append((k, o) + struct.unpack_from(">IIIBBBB", d, o)); o += 16
    hdr_end = o
    out = bytearray(d[:hdr_end])
    tmax = [0] * len(TEX_COUNTS)
    smax = list(struct.unpack_from(">12I", d, smax_off))
    old_sum = new_sum = 0

    def put(entry, data, csize_data, level):
        pos = (len(out) + 3) & ~3
        out.extend(bytes(pos - len(out)))
        out.extend(csize_data)
        struct.pack_into(">III", out, entry[1], pos, len(data), len(csize_data))

    for e in tex:
        k, eo, pos, size, csize, lvl, wb, ml, st = e
        old_sum += (size + 511) & ~511
        if size == 0:
            continue
        comp = d[pos:pos + csize]
        raw = zlib.decompress(comp) if csize != size else comp
        new = shrink_texture(raw)
        c = zlib.compress(new, 9) if csize != size else new
        put(e, new, c, lvl)
        tmax[k] = max(tmax[k], len(new))
        new_sum += (len(new) + 511) & ~511
    for e in shp:
        k, eo, pos, size, csize, lvl, wb, ml, st = e
        old_sum += (size + 511) & ~511
        new_sum += (size + 511) & ~511
        if size == 0:
            continue
        out_pos = (len(out) + 3) & ~3
        out.extend(bytes(out_pos - len(out)))
        out.extend(d[pos:pos + csize])
        struct.pack_into(">I", out, eo, out_pos)
    struct.pack_into(">11I", out, tmax_off, *tmax)
    old_buf = struct.unpack_from(">I", d, 0xC)[0]
    new_buf = old_buf - (old_sum - new_sum) + 0x10000
    struct.pack_into(">I", out, 0xC, new_buf)
    open(sys.argv[2], "wb").write(out)
    print(f"{sys.argv[1]}: file {len(d)} -> {len(out)}, FFL buffer {old_buf / 1e6:.2f} MB -> {new_buf / 1e6:.2f} MB")


if __name__ == "__main__":
    main()
