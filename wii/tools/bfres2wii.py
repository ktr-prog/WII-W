#!/usr/bin/env python3
"""Wii U BFRES (v3) models -> simple files for the Wii-native plaza (wii/plaza).

Usage: bfres2wii.py MODEL.szs OUTDIR [--preview out.png]

Writes OUTDIR/<name>.wmdl: header "WMD2", u32 shape count, u32 texture count, then per shape
(u32 vertex count, u32 index count, u32 texture index, f32 bbox[6], u32 material flags: bits 0-1
blend 0 none / 1 alpha / 2 additive, bit 2 z write, bit 3 translucent, bit 4 vertex colour holds baked light / 2) followed by the data:
positions f32 x3, normals s8 x3 (+pad), colour RGBA8, uv f32 x2 per vertex; u16 indices
(triangles).
Textures go to OUTDIR/<name>_<i>.wtex in the runtime's WIIT format (wiitex.py), RGB565 or
RGB5A3, at most 256x256. Only the model's own data: Nintendo content stays on the user's SD card.
"""
import os
import struct
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(__file__))
from nintendo_fmt import Sarc, yaz0_decompress  # noqa: E402
import gx2tex  # noqa: E402
import wiitex  # noqa: E402


def u32(d, o): return struct.unpack_from(">I", d, o)[0]
def s32(d, o): return struct.unpack_from(">i", d, o)[0]
def u16(d, o): return struct.unpack_from(">H", d, o)[0]
def rel(d, o):
    v = s32(d, o)
    return o + v if v else 0
def cstr(d, o):
    e = d.index(b"\0", o)
    return d[o:e].decode("ascii", "replace")


def group(d, o):
    """BFRES index group at o -> list of (name, data offset)"""
    if not o:
        return []
    n = s32(d, o + 4)
    out = []
    for i in range(1, n + 1):
        e = o + 8 + 16 * i
        out.append((cstr(d, rel(d, e + 8)), rel(d, e + 12)))
    return out


GX2_ATTR = {   # format -> (numpy dtype, count, normalise divisor)
    0x811: ("f4", 3, None), 0x80d: ("f4", 2, None), 0x813: ("f4", 4, None), 0x806: ("f4", 1, None),
    0x80f: ("f2", 4, None), 0x808: ("f2", 2, None),
    0x20a: ("i1", 4, 127.0), 0x204: ("i1", 2, 127.0), 0x00a: ("u1", 4, 255.0), 0x004: ("u1", 2, 255.0),
    0x007: ("u2", 2, 65535.0), 0x207: ("i2", 2, 32767.0), 0x100: ("u1", 1, None), 0x104: ("u1", 2, None),
}


def attr_values(d, buf_data, stride, off, fmt, n):
    if fmt == 0x20b:                                  # snorm 10_10_10_2 (normals)
        w = np.frombuffer(bytes(buf_data), ">u4", count=n, offset=off) if stride == 4 else \
            np.array([struct.unpack_from(">I", buf_data, off + i * stride)[0] for i in range(n)], np.uint32)
        def f(sh):
            v = ((w >> sh) & 0x3ff).astype(np.int32)
            v = np.where(v >= 512, v - 1024, v)
            return v / 511.0
        return np.stack([f(0), f(10), f(20)], -1)
    dt, cnt, div = GX2_ATTR[fmt]
    dt = np.dtype(">" + dt) if dt[1] != "1" else np.dtype(dt)
    out = np.zeros((n, cnt), np.float32)
    for i in range(n):
        out[i] = np.frombuffer(buf_data, dt, count=cnt, offset=off + i * stride)
    if div:
        out = np.maximum(out / div, -1.0)
    return out


def parse_fvtx(d, o):
    nattr, nbuf = d[o + 4], d[o + 5]
    nvert = u32(d, o + 8)
    aoff, boff = rel(d, o + 0x10), rel(d, o + 0x18)
    bufs = []
    for b in range(nbuf):
        e = boff + 0x18 * b
        size, stride = u32(d, e + 4), u16(d, e + 0xC)
        data = d[rel(d, e + 0x14):rel(d, e + 0x14) + size]
        bufs.append((data, stride))
    attrs = {}
    for a in range(nattr):
        e = aoff + 12 * a
        name = cstr(d, rel(d, e))
        bi, boffs, fmt = d[e + 4], u16(d, e + 6), u32(d, e + 8)
        data, stride = bufs[bi]
        try:
            attrs[name] = attr_values(d, data, stride, boffs, fmt, nvert)
        except KeyError:
            pass
    return nvert, attrs


def parse_fshp(d, o):
    name = cstr(d, rel(d, o + 4))
    mat = u16(d, o + 0xE)
    fvtx = rel(d, o + 0x20)
    lod = rel(d, o + 0x24)
    prim, ifmt, npt = u32(d, lod), u32(d, lod + 4), u32(d, lod + 8)
    ib = rel(d, lod + 0x14)
    first = u32(d, lod + 0x18)
    isize = u32(d, ib + 4)
    idata = d[rel(d, ib + 0x14):rel(d, ib + 0x14) + isize]
    dt = {0: "<u2", 1: "<u4", 4: ">u2", 9: ">u4"}[ifmt]   # GX2_INDEX_FORMAT_U16_LE/U32_LE/U16/U32
    idx = np.frombuffer(idata, dt, count=npt).astype(np.int64)
    idx = idx + first
    if prim == 0x06:           # triangle strip -> list
        tri = []
        for i in range(len(idx) - 2):
            a, b, c = idx[i], idx[i + 1], idx[i + 2]
            tri += [a, b, c] if i % 2 == 0 else [b, a, c]
        idx = np.array(tri)
    return name, mat, fvtx, idx



POSE = {}          # bone name -> extra rotation about z (radians), e.g. arms down
ANIM = None        # FSKA name whose base values (frame 0 pose) replace the bones' rest transforms
ANIM_FILE = None   # .szs/.bfres holding that FSKA (default: the model's own file)
ONLY_MODELS = None  # optional set of FMDL names to convert (e.g. {"MaleBody"})
_ANIM_BASE = {}


def fska_base(d, name):
    """base (frame 0) scale, rotation (euler), translation per bone of skeletal animation `name`.
    FSKA v3: +0x10 u16 frames, u16 bone anim count; +0x20 bone anim array (0x18 bytes each:
    flags, name, ..., +0x14 base data: scale x3, rotation x4, translation x3)."""
    anims = dict(group(d, rel(d, 0x28)))
    if name not in anims:
        return {}
    o = anims[name]
    n = u16(d, o + 0x12)
    ba = rel(d, o + 0x20)
    out = {}
    for i in range(n):
        e = ba + 0x18 * i
        v = struct.unpack_from(">10f", d, rel(d, e + 0x14))
        out[cstr(d, rel(d, e + 4))] = (v[0:3], v[3:7], v[7:10])
    return out


def parse_fskl(d, o):
    """-> (bone world matrices 4x4 list, rigid/smooth matrix index -> bone list)"""
    flags = u32(d, o + 4)
    nb = u16(d, o + 8)
    ba, il = rel(d, o + 0x14), rel(d, o + 0x18)
    nidx = u16(d, o + 0xA) + u16(d, o + 0xC)
    local, parent = [], []
    for b in range(nb):
        e = ba + 0x70 * b
        par = struct.unpack_from(">h", d, e + 6)[0]
        sc = struct.unpack_from(">3f", d, e + 0x14)
        r = struct.unpack_from(">4f", d, e + 0x20)
        t = struct.unpack_from(">3f", d, e + 0x30)
        bname = cstr(d, rel(d, e))
        if bname in _ANIM_BASE:
            sc, r, t = _ANIM_BASE[bname]
        if flags & 0x1000:                      # euler XYZ (radians)
            cx, sx, cy, sy, cz, sz = np.cos(r[0]), np.sin(r[0]), np.cos(r[1]), np.sin(r[1]), np.cos(r[2]), np.sin(r[2])
            rx = np.array([[1, 0, 0], [0, cx, -sx], [0, sx, cx]])
            ry = np.array([[cy, 0, sy], [0, 1, 0], [-sy, 0, cy]])
            rz = np.array([[cz, -sz, 0], [sz, cz, 0], [0, 0, 1]])
            rm = rz @ ry @ rx
        else:                                   # quaternion x, y, z, w
            x, y, z, w = r
            rm = np.array([[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
                           [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
                           [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]])
        pz = POSE.get(cstr(d, rel(d, e)), 0.0)
        if pz:
            c_, s_ = np.cos(pz), np.sin(pz)
            rm = rm @ np.array([[c_, -s_, 0], [s_, c_, 0], [0, 0, 1]])
        m = np.eye(4); m[:3, :3] = rm * np.asarray(sc); m[:3, 3] = t
        local.append(m); parent.append(par)
    world = []
    for b in range(nb):
        m = local[b]
        p_ = parent[b]
        while 0 <= p_ < nb:
            m = local[p_] @ m
            p_ = parent[p_]
        world.append(m)
    idx = [u16(d, il + 2 * i) for i in range(nidx)] if il else []
    return world, idx

GX2_TEX = {0x1a: 9, 0x41a: 9, 0x31: 12, 0x431: 12, 0x32: 13, 0x432: 13, 0x33: 14, 0x433: 14,
           0x34: 15, 0x234: 15, 0x35: 17, 0x235: 17, 0x01: 0, 0x07: 3, 0x08: 5}


def parse_ftex(d, o):
    w, h, fmt = u32(d, o + 8), u32(d, o + 12), u32(d, o + 0x18)
    size, tile, swz = u32(d, o + 0x24), u32(d, o + 0x34), u32(d, o + 0x38)
    name = cstr(d, rel(d, o + 0xA8))
    data = d[rel(d, o + 0xB0):rel(d, o + 0xB0) + size]
    if fmt not in GX2_TEX:
        return name, None
    if w <= 16 and h <= 16:        # tiny material masks: a flat white texture
        return name, np.full((4, 4, 4), 255, np.uint8)
    img = gx2tex.decode(bytes(data), w, h, GX2_TEX[fmt], tile, swz)
    if fmt in (0x235,):        # BC5 snorm normal map: not used here
        return name, None
    return name, img


def material_albedo(d, mat_off, _unused):
    """texture bound to the material's albedo sampler (_a0), else its first texture.
    FMAT v3: +0x10 u8 texture ref count, +0x28 texture refs (name, FTEX), +0x30 sampler group"""
    nref = d[mat_off + 0x10]
    refs = rel(d, mat_off + 0x28)
    names = [cstr(d, rel(d, refs + 8 * i)) for i in range(nref)]
    order = [n for n, _ in group(d, rel(d, mat_off + 0x30))]
    if "_a0" in order and order.index("_a0") < len(names):
        return names[order.index("_a0")]
    return names[0] if names else None


LIGHT = None   # optional: normals (N x 3) -> light factor (N x 3), baked into the vertex colours at half scale


PARAM_SIZE = {4: 4, 12: 4, 13: 8, 14: 12, 15: 16, 30: 24}


def material_info(d, fm):
    """FMAT v3 render state (+0x20) and shader params (+0x38 dict, +0x3c data).
    Render state: +0 mode (1 opaque, 3 translucent), +8 GX2 DB_DEPTH_CONTROL (bit 2 z write),
    +0x14 CB_COLOR_CONTROL (bit 8 blend on), +0x1c CB_BLEND_CONTROL (src bits 0-4, dst bits 8-12;
    GX2 blend 1 = one, 4 = src alpha, 5 = 1 - src alpha). Param entry: u8 type, u8, u16 data offset."""
    rs = rel(d, fm + 0x20)
    mode, depth, cctl, bctl = u32(d, rs), u32(d, rs + 8), u32(d, rs + 0x14), u32(d, rs + 0x1c)
    src, dst = bctl & 0x1f, (bctl >> 8) & 0x1f
    blend = None
    if cctl & 0x100:
        blend = "add" if (src, dst) == (4, 1) else "alpha" if (src, dst) == (4, 5) else "gx2:%d,%d" % (src, dst)
    params, pdata = {}, rel(d, fm + 0x3c)
    for pn, po in group(d, rel(d, fm + 0x38)):
        typ, off = d[po], u16(d, po + 2)
        n = PARAM_SIZE.get(typ, 4)
        params[pn] = struct.unpack_from(">i" if typ == 4 else ">%df" % (n // 4), d, pdata + off)
    return {"mode": mode, "zwrite": bool(depth & 4), "ztest": bool(depth & 2), "blend": blend, "params": params}


def convert(path, outdir, preview=None):
    raw = open(path, "rb").read()
    d = yaz0_decompress(raw) if raw[:4] == b"Yaz0" else raw
    if d[:4] == b"SARC":
        d = next(f[1] for f in Sarc(d).files if f[0] and f[0].endswith(".bfres"))
    d = bytes(d)
    base = os.path.splitext(os.path.basename(path))[0]
    os.makedirs(outdir, exist_ok=True)
    models = group(d, rel(d, 0x20))
    textures = group(d, rel(d, 0x24))
    _ANIM_BASE.clear()
    if ANIM:
        ad = d
        if ANIM_FILE:
            ad = open(ANIM_FILE, "rb").read()
            ad = yaz0_decompress(ad) if ad[:4] == b"Yaz0" else ad
            if ad[:4] == b"SARC":
                ad = next(f[1] for f in Sarc(ad).files if f[0] and f[0].endswith(".bfres"))
            ad = bytes(ad)
        _ANIM_BASE.update(fska_base(ad, ANIM))
    tex_imgs, tex_index = [], {}
    for name, off in textures:
        n, img = parse_ftex(d, off)
        if img is None:
            continue
        tex_index[n] = len(tex_imgs)
        tex_imgs.append((n, img))
    shapes = []
    for mname, mo in models:
        if ONLY_MODELS and mname not in ONLY_MODELS:
            continue
        fvtx_arr = rel(d, mo + 0x10)
        mats = group(d, rel(d, mo + 0x18))
        for sname, so in group(d, rel(d, mo + 0x14)):
            _, mat, fvtx, idx = parse_fshp(d, so)
            nvert, attrs = parse_fvtx(d, fvtx)
            if "_p0" not in attrs:
                continue
            tname = material_albedo(d, mats[mat][1], None) if mat < len(mats) else None
            world, midx = parse_fskl(d, rel(d, mo + 0xC))
            skin_count, skin_bone = d[so + 0x16], u16(d, so + 0x10)   # FSHP +0x10: bone of a non-skinned shape
            pos, nrm = attrs["_p0"][:, :3].astype(np.float64), attrs.get("_n0", np.zeros((nvert, 3)))[:, :3]
            if skin_count == 1 and "_i0" in attrs:              # rigid skinning: vertices in bone space
                bi = attrs["_i0"][:, 0].astype(int)
                for v in range(nvert):
                    m = world[midx[bi[v]]] if bi[v] < len(midx) else np.eye(4)
                    pos[v] = m[:3, :3] @ pos[v] + m[:3, 3]
                    nrm[v] = m[:3, :3] @ nrm[v]
            elif skin_count == 0 and skin_bone < len(world):    # whole shape on one bone
                m = world[skin_bone]
                pos = pos @ m[:3, :3].T + m[:3, 3]
                nrm = nrm @ m[:3, :3].T
            attrs["_p0"], attrs["_n0"] = pos, nrm
            shapes.append({
                "model": mname, "name": sname, "pos": attrs["_p0"][:, :3], "nrm": attrs.get("_n0", np.zeros((nvert, 3)))[:, :3],
                "uv": attrs.get("_u0", np.zeros((nvert, 2)))[:, :2], "idx": idx, "tex": tex_index.get(tname, -1),
                "col": attrs.get("_c0", np.ones((nvert, 4)))[:, :4],
                "texname": tname,
                "mat": material_info(d, mats[mat][1]) if mat < len(mats) else None,
            })
    out = [b"WMD2", struct.pack(">II", len(shapes), len(tex_imgs))]
    for s in shapes:
        p = s["pos"].astype(">f4")
        bb = list(p.min(0)) + list(p.max(0))
        m, flags, uv = s["mat"], 4, s["uv"]
        if m:
            flags = {"alpha": 1, "add": 2}.get(m["blend"], 0) | (4 if m["zwrite"] else 0) | (8 if m["mode"] == 3 else 0)
            rot = m["params"].get("tex_mtx0", (0,) * 6)[3]
            if rot:                                  # texture SRT rotation, baked about the texture centre
                c, si = np.cos(rot), np.sin(rot); q = uv - 0.5
                uv = np.c_[q[:, 0] * c - q[:, 1] * si, q[:, 0] * si + q[:, 1] * c] + 0.5
        out.append(struct.pack(">IIi6fI", len(p), len(s["idx"]), s["tex"], *bb, flags))
        n = np.clip(np.round(s["nrm"] * 64), -64, 64).astype(np.int8)        # GX S8 normals: 6 fraction bits
        n4 = np.zeros((len(p), 4), np.int8); n4[:, :3] = n
        c = np.array(s["col"], float)
        if LIGHT is not None:                          # baked light at half scale: the runtime doubles it
            c[:, :3] = c[:, :3] * LIGHT(s["nrm"]) * 0.5
            flags |= 16
            out[-1] = struct.pack(">IIi6fI", len(p), len(s["idx"]), s["tex"], *bb, flags)
        col = np.clip(np.round(c * 255), 0, 255).astype(np.uint8)
        out += [p.tobytes(), n4.tobytes(), col.tobytes(), uv.astype(">f4").tobytes(), s["idx"].astype(">u2").tobytes()]
        pad = (-sum(len(x) for x in out)) & 31
        out.append(bytes(pad))
    open(os.path.join(outdir, base + ".wmdl"), "wb").write(b"".join(out))
    for i, (n, img) in enumerate(tex_imgs):
        h, w = img.shape[:2]
        while w * h > 256 * 256:
            img = img[::2, ::2]; h, w = img.shape[:2]
        fmt = wiitex.GX_RGB5A3 if (img[..., 3] < 250).any() else wiitex.GX_RGB565
        data = wiitex.encode(img, fmt)
        open(os.path.join(outdir, "%s_%d.wtex" % (base, i)), "wb").write(wiitex.header(w, h, fmt, len(data)) + data)
    for s in shapes:
        print("  shape %-24s %5d verts %5d tris tex %-12s bbox %s" % (
            s["name"], len(s["pos"]), len(s["idx"]) // 3, s["texname"],
            " ".join("%.0f" % v for v in list(s["pos"].min(0)) + list(s["pos"].max(0)))))
    return shapes, tex_imgs


if __name__ == "__main__":
    convert(sys.argv[1], sys.argv[2])
