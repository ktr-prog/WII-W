#!/usr/bin/env python3
"""Offline GX2 frame renderer (prototype of the Wii-side renderer).

Reads the event dump the harness writes for one traced frame (/tmp/simdump/evNNN_*), runs the
vertex and pixel shaders with a vectorized Latte interpreter, rasterizes, blends, keeps render
targets by their image address, and writes the frame that is copied to the TV as PNG.

Usage: gx2render.py [dumpdir] [out.png]
"""
import math
import os
import struct
import sys

import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(__file__))
import r600
import gx2tex
import wiitex as wt

DUMP = sys.argv[1] if len(sys.argv) > 1 else "/tmp/simdump"
OUT = sys.argv[2] if len(sys.argv) > 2 else "/tmp/frame.png"


def rd(path):
    p = os.path.join(path)
    return open(p, "rb").read() if os.path.exists(p) else None


def be32(b, n=None):
    n = len(b) // 4 if n is None else n
    return struct.unpack(">%dI" % n, b[:4 * n])


def bef(b, n=None):
    n = len(b) // 4 if n is None else n
    return struct.unpack(">%df" % n, b[:4 * n])


# ---------------------------------------------------------------- vectorized shader interpreter
class VM:
    def __init__(self, sh, consts, blocks, kc_addrs, sampler, n):
        self.sh, self.C, self.blocks, self.sampler, self.n = sh, consts, blocks, sampler, n
        self.R = {}
        self.exports = {}

    def reg(self, i):
        if i not in self.R:
            self.R[i] = np.zeros((4, self.n), np.float32)
        return self.R[i]

    def src(self, s, lit, PV, PS, ar, kc):
        sel, rel, chan, neg, ab = s
        if sel < 128:
            v = self.reg(sel + (ar if rel else 0))[chan]
        elif sel < 192:
            bank = 0 if sel < 160 else 1
            b, mode, addr = kc[bank]
            row = addr * 16 + ((sel - 128) & 31) + (ar if rel else 0)
            blk = self.blocks.get(b)
            v = np.float32(blk[row][chan] if blk is not None and row < len(blk) else 0.0)
            v = np.full(self.n, v, np.float32)
        elif sel in (248, 249, 252):
            v = np.full(self.n, {248: 0.0, 249: 1.0, 252: 0.5}[sel], np.float32)
        elif sel == 250:
            v = np.full(self.n, r600.u2f(1), np.float32)
        elif sel == 251:
            v = np.full(self.n, r600.u2f(0xFFFFFFFF), np.float32)
        elif sel == 253:
            v = np.full(self.n, r600.u2f(lit[chan]), np.float32)
        elif sel == 254:
            v = PV[chan]
        elif sel == 255:
            v = PS
        elif sel >= 256:
            i = sel - 256 + (ar if rel else 0)
            v = np.full(self.n, self.C[i][chan] if i < len(self.C) else 0.0, np.float32)
        else:
            v = np.zeros(self.n, np.float32)
        if ab:
            v = np.abs(v)
        if neg:
            v = -v
        return v

    @staticmethod
    def asi(x):
        return x.view(np.int32)

    @staticmethod
    def asu(x):
        return x.view(np.uint32)

    @staticmethod
    def fi(x):
        return np.asarray(x, np.int32).view(np.float32)

    def op(self, a, s, dot):
        n = a.name
        x = s[0] if s else None
        y = s[1] if len(s) > 1 else None
        z = s[2] if len(s) > 2 else None
        with np.errstate(all="ignore"):
            if n == "ADD": return x + y
            if n == "MUL": return np.where((x == 0) | (y == 0), np.float32(0), x * y)
            if n == "MUL_IEEE": return x * y
            if n in ("MAX", "MAX_DX10"): return np.maximum(x, y)
            if n in ("MIN", "MIN_DX10"): return np.minimum(x, y)
            if n in ("MOV", "MOVA", "MOVA_FLOOR", "MOVA_INT", "NOP"): return x
            if n in ("DOT4", "DOT4_IEEE"): return dot
            if n.startswith("MULADD"):
                r = x * y + z
                return {"MULADD_M2": r * 2, "MULADD_M4": r * 4, "MULADD_D2": r / 2}.get(n, r)
            if n == "FRACT": return x - np.floor(x)
            if n == "FLOOR": return np.floor(x)
            if n == "CEIL": return np.ceil(x)
            if n == "TRUNC": return np.trunc(x)
            if n == "RNDNE": return np.round(x)
            if n.startswith("RECIPSQRT"): return np.where(x > 0, 1 / np.sqrt(np.maximum(x, 1e-38)), np.float32(3.4e38))
            if n.startswith("RECIP_") and n not in ("RECIP_INT", "RECIP_UINT"): return np.where(x != 0, 1 / np.where(x != 0, x, 1), np.float32(3.4e38))
            if n == "SQRT_IEEE": return np.sqrt(np.maximum(x, 0))
            if n == "EXP_IEEE": return np.exp2(x)
            if n.startswith("LOG"): return np.where(x > 0, np.log2(np.maximum(x, 1e-38)), np.float32(-3.4e38))
            if n == "SIN": return np.sin(x * 2 * np.pi).astype(np.float32)
            if n == "COS": return np.cos(x * 2 * np.pi).astype(np.float32)
            if n in ("SETGT", "SETGT_DX10"): return (x > y).astype(np.float32) if n == "SETGT" else self.fi(np.where(x > y, -1, 0))
            if n in ("SETGE", "SETGE_DX10"): return (x >= y).astype(np.float32) if n == "SETGE" else self.fi(np.where(x >= y, -1, 0))
            if n in ("SETE", "SETE_DX10"): return (x == y).astype(np.float32) if n == "SETE" else self.fi(np.where(x == y, -1, 0))
            if n in ("SETNE", "SETNE_DX10"): return (x != y).astype(np.float32) if n == "SETNE" else self.fi(np.where(x != y, -1, 0))
            if n == "CNDE": return np.where(x == 0, y, z)
            if n == "CNDGT": return np.where(x > 0, y, z)
            if n == "CNDGE": return np.where(x >= 0, y, z)
            if n == "CNDE_INT": return np.where(self.asi(x) == 0, y, z)
            if n == "CNDGT_INT": return np.where(self.asi(x) > 0, y, z)
            if n == "CNDGE_INT": return np.where(self.asi(x) >= 0, y, z)
            if n == "AND_INT": return self.fi(self.asi(x) & self.asi(y))
            if n == "OR_INT": return self.fi(self.asi(x) | self.asi(y))
            if n == "XOR_INT": return self.fi(self.asi(x) ^ self.asi(y))
            if n == "NOT_INT": return self.fi(~self.asi(x))
            if n == "ADD_INT": return self.fi(self.asi(x) + self.asi(y))
            if n == "SUB_INT": return self.fi(self.asi(x) - self.asi(y))
            if n == "LSHL_INT": return self.fi(self.asi(x) << (self.asi(y) & 31))
            if n == "LSHR_INT": return self.fi((self.asu(x) >> (self.asu(y) & 31)).view(np.int32))
            if n == "ASHR_INT": return self.fi(self.asi(x) >> (self.asi(y) & 31))
            if n == "MULLO_INT": return self.fi(self.asi(x) * self.asi(y))
            if n == "MAX_INT": return self.fi(np.maximum(self.asi(x), self.asi(y)))
            if n == "MIN_INT": return self.fi(np.minimum(self.asi(x), self.asi(y)))
            if n == "SETE_INT": return self.fi(np.where(self.asi(x) == self.asi(y), -1, 0))
            if n == "SETNE_INT": return self.fi(np.where(self.asi(x) != self.asi(y), -1, 0))
            if n == "SETGT_INT": return self.fi(np.where(self.asi(x) > self.asi(y), -1, 0))
            if n == "SETGE_INT": return self.fi(np.where(self.asi(x) >= self.asi(y), -1, 0))
            if n == "SETGT_UINT": return self.fi(np.where(self.asu(x) > self.asu(y), -1, 0))
            if n == "SETGE_UINT": return self.fi(np.where(self.asu(x) >= self.asu(y), -1, 0))
            if n == "FLT_TO_INT": return self.fi(np.nan_to_num(x).clip(-2**31, 2**31 - 1).astype(np.int32))
            if n == "FLT_TO_UINT": return self.fi(np.nan_to_num(x).clip(0, 2**32 - 1).astype(np.uint32).view(np.int32))
            if n == "INT_TO_FLT": return self.asi(x).astype(np.float32)
            if n == "UINT_TO_FLT": return self.asu(x).astype(np.float32)
            if n.startswith("PRED_SET"):
                c = {"PRED_SETE": x == y, "PRED_SETGT": x > y, "PRED_SETGE": x >= y, "PRED_SETNE": x != y,
                     "PRED_SETE_INT": self.asi(x) == self.asi(y), "PRED_SETNE_INT": self.asi(x) != self.asi(y),
                     "PRED_SETGT_INT": self.asi(x) > self.asi(y), "PRED_SETGE_INT": self.asi(x) >= self.asi(y)}.get(n, x != y)
                self.pred = bool(c[0]) if len(c) else False
                return c.astype(np.float32)
            if n.startswith("KILL"):
                c = {"KILLE": x == y, "KILLGT": x > y, "KILLGE": x >= y, "KILLNE": x != y}[n]
                self.kill = self.kill | c
                return np.zeros(self.n, np.float32)
        return np.zeros(self.n, np.float32)

    def run(self):
        """Control flow is evaluated on the first lane (branches here depend on uniforms)."""
        cf = self.sh.cf
        ar = 0
        PV = [np.zeros(self.n, np.float32)] * 4
        PS = np.zeros(self.n, np.float32)
        self.kill = np.zeros(self.n, bool)
        active = True
        stack = []
        pc = 0
        steps = 0
        while pc < len(cf) and steps < 10000:
            steps += 1
            e = cf[pc]
            name = e["name"]
            nxt = pc + 1
            if e["type"] == "ALU":
                if name == "ALU_PUSH_BEFORE":
                    stack.append(active)
                if active:
                    self.pred = None
                    for grp, lit in e["groups"]:
                        vals = {}
                        for a in grp:
                            vals[id(a)] = [self.src(x, lit, PV, PS, ar, e["kcache"]) for x in a.src[:a.nsrc]]
                        d4 = [a for a in grp if a.name in ("DOT4", "DOT4_IEEE") and not a.trans]
                        dot = sum(vals[id(a)][0] * vals[id(a)][1] for a in d4) if d4 else None
                        PVn = list(PV)
                        PSn = PS
                        writes = []
                        for a in grp:
                            r = self.op(a, vals[id(a)], dot)
                            if a.name in ("MOVA", "MOVA_FLOOR"):
                                ar = int(math.floor(float(vals[id(a)][0][0])))
                            elif a.name == "MOVA_INT":
                                ar = int(vals[id(a)][0].view(np.int32)[0])
                            if a.omod == 1: r = r * 2
                            elif a.omod == 2: r = r * 4
                            elif a.omod == 3: r = r / 2
                            if a.clamp:
                                r = np.clip(np.nan_to_num(r), 0, 1)
                            r = np.asarray(r, np.float32)
                            if a.trans:
                                PSn = r
                            else:
                                PVn[a.chan] = r
                            if a.write:
                                writes.append((a.dst + (ar if a.dst_rel else 0), a.chan, r))
                        for d, c, r in writes:
                            self.reg(d)[c] = r
                        PV, PS = PVn, PSn
                    if self.pred is not None and name in ("ALU_PUSH_BEFORE",):
                        active = self.pred
                    elif self.pred is not None:
                        active = self.pred
                if name == "ALU_POP_AFTER":
                    active = stack.pop() if stack else True
                elif name == "ALU_POP2_AFTER":
                    if stack: stack.pop()
                    active = stack.pop() if stack else True
            elif e["type"] == "EXP":
                if active:
                    for k in range(e["burst"]):
                        g = self.reg(e["gpr"] + k)
                        z, o = np.zeros(self.n, np.float32), np.ones(self.n, np.float32)
                        self.exports[(e["exp_type"], e["array_base"] + k)] = [[g[0], g[1], g[2], g[3], z, o, z, z][sw] for sw in e["swz"]]
            elif e["type"] == "FETCH":
                if active and name == "TEX":
                    for f in e["fetches"]:
                        if not f["name"].startswith("SAMPLE"):
                            continue
                        src = self.reg(f["src"])
                        z, o = np.zeros(self.n, np.float32), np.ones(self.n, np.float32)
                        coord = [[src[0], src[1], src[2], src[3], z, o, z, z][x] for x in f["ssel"]]
                        col = self.sampler(f["res"], f["samp"], coord)
                        d = self.reg(f["dst"])
                        for c in range(4):
                            sw = f["dsel"][c]
                            if sw == 7:
                                continue
                            d[c] = [col[0], col[1], col[2], col[3], z, o, z, z][sw]
            else:
                pop = e.get("pop", 0)
                if name == "JUMP":
                    if not active:
                        for _ in range(pop):
                            active = stack.pop() if stack else True
                        nxt = e["addr"]
                elif name == "ELSE":
                    parent = stack[-1] if stack else True
                    active = parent and not active
                    if not active:
                        for _ in range(pop):
                            active = stack.pop() if stack else True
                        nxt = e["addr"]
                elif name == "POP":
                    for _ in range(max(pop, 1)):
                        active = stack.pop() if stack else True
                elif name == "PUSH":
                    stack.append(active)
                elif name in ("CALL_FS", "NOP"):
                    pass
            if e.get("eop"):
                break
            pc = nxt
        return self.exports


# ---------------------------------------------------------------- textures
GX2_TO_FLIM = {0x31: 12, 0x431: 21, 0x32: 13, 0x432: 22, 0x33: 14, 0x433: 23, 0x34: 15, 0x234: 15, 0x35: 17,
               0x235: 17, 0x1a: 9, 0x41a: 20, 0x01: 0, 0x07: 3, 0x08: 5, 0x0b: 8, 0x0a: 7}


def untile_gx(data, w, h, tw, th, bpp):
    """GX tiles -> linear (element arrays)."""
    W, H = (w + tw - 1) // tw * tw, (h + th - 1) // th * th
    return data, W, H


def decode_wiit(img):
    w, h, fmt, flags, _, size = struct.unpack(">HHBBHI", img[4:16])
    d = np.frombuffer(img[32:32 + size], np.uint8)
    tw, th = wt.TILE.get(fmt, (4, 4))
    W, H = (w + tw - 1) // tw * tw, (h + th - 1) // th * th
    if fmt == wt.GX_CMPR:
        W, H = (w + 7) // 8 * 8, (h + 7) // 8 * 8
        bl = d[:W * H // 2].reshape(-1, 8).astype(np.int32)
        c0 = (bl[:, 0] << 8) | bl[:, 1]
        c1 = (bl[:, 2] << 8) | bl[:, 3]
        def rgb(c): return np.stack([((c >> 11) & 31) * 255 // 31, ((c >> 5) & 63) * 255 // 63, (c & 31) * 255 // 31, np.full_like(c, 255)], -1)
        p0, p1 = rgb(c0), rgb(c1)
        four = (c0 > c1)[:, None]
        p2 = np.where(four, (2 * p0 + p1) // 3, (p0 + p1) // 2)
        p3 = np.where(four, (p0 + 2 * p1) // 3, 0)
        pal = np.stack([p0, p1, p2, p3], 1)                       # (n, 4, 4)
        bits = (bl[:, 4] << 24) | (bl[:, 5] << 16) | (bl[:, 6] << 8) | bl[:, 7]
        idx = np.stack([(bits >> (30 - 2 * k)) & 3 for k in range(16)], 1)   # (n, 16)
        px = np.take_along_axis(pal, idx[..., None].repeat(4, -1), 1)        # (n, 16, 4)
        px = px.reshape(H // 8, W // 8, 2, 2, 4, 4, 4)                       # ty tx sy sx py px c
        out = px.transpose(0, 2, 4, 1, 3, 5, 6).reshape(H, W, 4).astype(np.uint8)
        return out[:h, :w]
    if fmt in (wt.GX_I8, wt.GX_IA4):
        t = d[:W * H].reshape(H // th, W // tw, th, tw).swapaxes(1, 2).reshape(H, W)
        if fmt == wt.GX_I8:
            if flags & 1:
                out = np.stack([np.full_like(t, 255)] * 3 + [t], -1)
            else:
                out = np.stack([t, t, t, np.full_like(t, 255)], -1)
        else:
            l = (t & 15) * 17; a = (t >> 4) * 17
            out = np.stack([l, l, l, a], -1).astype(np.uint8)
        return out[:h, :w]
    if fmt == wt.GX_IA8:
        t = d[:W * H * 2].reshape(H // 4, W // 4, 4, 4, 2).swapaxes(1, 2).reshape(H, W, 2)
        out = np.stack([t[..., 1], t[..., 1], t[..., 1], t[..., 0]], -1)
        return out[:h, :w]
    if fmt in (wt.GX_RGB565, wt.GX_RGB5A3):
        v = np.frombuffer(d[:W * H * 2].tobytes(), ">u2").reshape(H // 4, W // 4, 4, 4).swapaxes(1, 2).reshape(H, W).astype(np.int32)
        if fmt == wt.GX_RGB565:
            out = np.stack([((v >> 11) & 31) * 255 // 31, ((v >> 5) & 63) * 255 // 63, (v & 31) * 255 // 31, np.full_like(v, 255)], -1)
        else:
            op = (v & 0x8000) != 0
            r = np.where(op, ((v >> 10) & 31) * 255 // 31, ((v >> 8) & 15) * 17)
            g = np.where(op, ((v >> 5) & 31) * 255 // 31, ((v >> 4) & 15) * 17)
            b = np.where(op, (v & 31) * 255 // 31, (v & 15) * 17)
            a = np.where(op, 255, ((v >> 12) & 7) * 255 // 7)
            out = np.stack([r, g, b, a], -1)
        return out.astype(np.uint8)[:h, :w]
    if fmt == wt.GX_RGBA8:
        t = d[:W * H * 4].reshape(-1, 64)
        ar, gb = t[:, :32].reshape(-1, 16, 2), t[:, 32:].reshape(-1, 16, 2)
        px = np.stack([ar[..., 1], gb[..., 0], gb[..., 1], ar[..., 0]], -1)
        out = px.reshape(H // 4, W // 4, 4, 4, 4).swapaxes(1, 2).reshape(H, W, 4)
        return out[:h, :w]
    return np.full((h, w, 4), 255, np.uint8)


class Frame:
    def __init__(self):
        self.rts = {}          # image address -> float32 HxWx4
        self.texcache = {}

    def rt(self, cb):
        s = be32(cb, 29)
        w, h, img = s[1], s[2], s[9]
        if img not in self.rts or self.rts[img].shape[:2] != (h, w):
            self.rts[img] = np.zeros((h, w, 4), np.float32)
        return img, self.rts[img]

    def texture(self, tex, img):
        s = be32(tex, 29)
        w, h, fmt, ptr, tile, swz = s[1], s[2], s[5], s[9], s[12], (s[13] >> 8) & 7
        if ptr in self.rts:
            return self.rts[ptr]
        key = (ptr, w, h, fmt)
        if key in self.texcache:
            return self.texcache[key]
        if img is not None and img[:4] == b"WIIT":
            arr = decode_wiit(img).astype(np.float32) / 255
        elif img is not None and (fmt & 0x3F) in [k & 0x3F for k in GX2_TO_FLIM] and fmt in GX2_TO_FLIM:
            try:
                arr = gx2tex.decode(img, w, h, GX2_TO_FLIM[fmt], tile, swz).astype(np.float32) / 255
            except Exception:
                arr = np.ones((max(h, 1), max(w, 1), 4), np.float32)
        else:
            arr = np.ones((max(h, 1), max(w, 1), 4), np.float32) * 0.5
        self.texcache[key] = arr
        return arr


def sample(arr, u, v, wrap=False, linear=True):
    h, w = arr.shape[:2]
    x = u * w - 0.5
    y = v * h - 0.5
    if not linear:
        xi = np.floor(x + 0.5).astype(np.int64); yi = np.floor(y + 0.5).astype(np.int64)
        xi = xi % w if wrap else np.clip(xi, 0, w - 1)
        yi = yi % h if wrap else np.clip(yi, 0, h - 1)
        return arr[yi, xi]
    x0 = np.floor(x); y0 = np.floor(y)
    fx = (x - x0)[:, None]; fy = (y - y0)[:, None]
    x0 = x0.astype(np.int64); y0 = y0.astype(np.int64)
    def fix(c, n): return c % n if wrap else np.clip(c, 0, n - 1)
    xa, xb, ya, yb = fix(x0, w), fix(x0 + 1, w), fix(y0, h), fix(y0 + 1, h)
    c = (arr[ya, xa] * (1 - fx) * (1 - fy) + arr[ya, xb] * fx * (1 - fy) + arr[yb, xa] * (1 - fx) * fy + arr[yb, xb] * fx * fy)
    return c


ATTR_FMT = {0x00: ("B", 1, True), 0x04: ("B", 2, True), 0x0a: ("B", 4, True), 0x02: ("H", 1, True), 0x07: ("H", 2, True),
            0x0e: ("H", 4, True), 0x06: ("f", 1, False), 0x0d: ("f", 2, False), 0x11: ("f", 3, False), 0x13: ("f", 4, False)}


def fetch_attr(buf, stride, offset, fmt, idx):
    base = fmt & 0xFF
    signed = fmt & 0x200
    isint = fmt & 0x100
    isfloat = fmt & 0x800
    code, n, norm = ATTR_FMT.get(base, ("f", 4, False))
    if isfloat or code == "f":
        code = "f"; norm = False
    elif signed:
        code = code.lower()
    size = struct.calcsize(">" + code)
    out = np.zeros((4, len(idx)), np.float32)
    out[3] = 1.0
    for k, i in enumerate(idx):
        o = i * stride + offset
        if o + size * n > len(buf):
            continue
        vals = struct.unpack(">" + code * n, buf[o:o + size * n])
        for c in range(n):
            v = vals[c]
            if code != "f":
                if isint:
                    v = r600.u2f(v & 0xFFFFFFFF) if False else float(v)
                elif norm:
                    v = v / (255.0 if code in "Bb" else 65535.0) if code.isupper() else max(-1.0, v / (127.0 if code == "b" else 32767.0))
            out[c, k] = v
    return out


# R600 vertex data formats: format -> (struct code, components)
R6_FMT = {1: ("B", 1), 5: ("H", 1), 7: ("B", 2), 13: ("I", 1), 14: ("f", 1), 15: ("H", 2), 16: ("e", 2),
          26: ("B", 4), 29: ("I", 2), 30: ("f", 2), 31: ("H", 4), 32: ("e", 4), 34: ("I", 4), 35: ("f", 4),
          47: ("I", 3), 48: ("f", 3), 6: ("e", 1)}


def parse_fetch(fsb):
    """-> [(semantic/location, buffer, offset, gx2 format or None, r600 format tuple or None)]"""
    out = []
    if fsb[:4] == b"WFS0":
        n = be32(fsb[4:8])[0]
        for k in range(n):
            loc, buf, off, fmt = be32(fsb[0x40 + k * 0x20:0x40 + k * 0x20 + 16])
            out.append((loc, buf, off, fmt, None))
        return out
    try:
        sh = r600.Shader(fsb)
    except Exception:
        return out
    for e in sh.cf:
        if e["type"] != "FETCH":
            continue
        p = e["addr"] * 2
        for k in range(e["count"]):
            w = sh.w[p + 4 * k:p + 4 * k + 4]
            if len(w) < 3:
                break
            buf = ((w[0] >> 8) & 0xFF) - 0xA0
            sem_id = w[1] & 0xFF
            dfmt = (w[1] >> 22) & 0x3F
            numf = (w[1] >> 28) & 3
            signed = (w[1] >> 30) & 1
            off = w[2] & 0xFFFF
            out.append((sem_id, buf, off, None, (dfmt, numf, signed)))
    return out


def fetch_r6(buf, stride, offset, f, idx):
    dfmt, numf, signed = f
    code, n = R6_FMT.get(dfmt, ("f", 4))
    if signed and code in "BHI":
        code = code.lower()
    size = struct.calcsize(">" + code)
    out = np.zeros((4, len(idx)), np.float32)
    out[3] = 1.0
    for k, i in enumerate(idx):
        o = i * stride + offset
        if o + size * n > len(buf):
            continue
        vals = struct.unpack(">" + code * n, buf[o:o + size * n])
        for c in range(n):
            v = vals[c]
            if code not in "fe":
                if numf == 0:
                    v = v / float((1 << (8 * size)) - 1) if code.isupper() else max(-1.0, v / float((1 << (8 * size - 1)) - 1))
                elif numf == 1:
                    v = r600.u2f(v & 0xFFFFFFFF)
                else:
                    v = float(v)
            out[c, k] = v
    return out


BLEND = {0: lambda s, d, sa, da: 0.0, 1: lambda s, d, sa, da: 1.0, 2: lambda s, d, sa, da: s, 3: lambda s, d, sa, da: 1 - s,
         4: lambda s, d, sa, da: sa, 5: lambda s, d, sa, da: 1 - sa, 6: lambda s, d, sa, da: da, 7: lambda s, d, sa, da: 1 - da,
         8: lambda s, d, sa, da: d, 9: lambda s, d, sa, da: 1 - d}


def draw(fr, ev):
    P = lambda n: os.path.join(ev, n)
    a = be32(rd(P("args")))
    prim, count, itype, iptr = a[0], a[1], a[2], a[3]
    stw = rd(P("st"))
    words = be32(stw)
    # struct st layout (see gx2.c)
    o = 3 + 1024 + 1024
    vub, pub = words[o:o + 16], words[o + 16:o + 32]
    o += 64
    tex_ptr, samp_ptr = words[o:o + 16], words[o + 16:o + 32]
    o += 32
    ab, absz, abstride = words[o:o + 16], words[o + 16:o + 32], words[o + 32:o + 48]
    o += 48
    blend = words[o:o + 8]; colorctl = words[o + 8:o + 12]
    vsc = np.array(bef(rd(P("vsc")))).reshape(256, 4)
    psc = np.array(bef(rd(P("psc")))).reshape(256, 4)
    vs_regs = be32(rd(P("vs")), 77)
    ps_regs = be32(rd(P("ps")), 64)
    vs = r600.Shader(rd(P("vs.bin")))
    ps = r600.Shader(rd(P("ps.bin")))
    # indices
    if iptr and os.path.exists(P("idx")):
        ib = rd(P("idx"))
        idx = list(struct.unpack(">%dH" % count, ib[:count * 2])) if itype in (0, 4) else list(struct.unpack(">%dI" % count, ib[:count * 4]))
    else:
        idx = list(range(count))
    uniq = sorted(set(idx))
    remap = {v: k for k, v in enumerate(uniq)}
    nv = len(uniq)
    # attributes -> GPRs by semantic
    nsem = vs_regs[16]
    sem = [vs_regs[17 + k] & 0xFF for k in range(min(nsem, 32))]
    fsb = rd(P("fs.bin")) or b""
    streams = parse_fetch(fsb)
    blocks = {}
    for k in range(16):
        b = rd(P("vub%02d" % k))
        if b:
            blocks[k] = np.frombuffer(b[:len(b) // 16 * 16], "<f4").astype(np.float32).reshape(-1, 4)   # GX2 keeps uniform blocks little-endian
    pblocks = {}
    for k in range(16):
        b = rd(P("pub%02d" % k))
        if b:
            pblocks[k] = np.frombuffer(b[:len(b) // 16 * 16], "<f4").astype(np.float32).reshape(-1, 4)
    vm = VM(vs, vsc, blocks, None, None, nv)
    for loc, buf, off, fmt, r6fmt in streams:
        if loc in sem:
            data = rd(P("ab%d" % buf)) or b""
            vm.reg(sem.index(loc) + 1)[:] = fetch_attr(data, abstride[buf], off, fmt, uniq) if r6fmt is None else fetch_r6(data, abstride[buf], off, r6fmt, uniq)
    vm.reg(0)[0] = np.arange(nv, dtype=np.float32)
    ex = vm.run()
    pos = ex.get((1, 60))
    if pos is None:
        return "no position"
    pos = np.array(pos)
    # varyings by semantic
    vs_out = []
    for i in range(32):
        k = vs_regs[4 + i // 4] if i // 4 < 10 else 0
        vs_out.append((k >> (8 * (i % 4))) & 0xFF)
    params = {}
    for (t, base), v in ex.items():
        if t == 2:
            params[vs_out[base]] = np.array(v)
    nin = ps_regs[4]
    ps_in = [ps_regs[5 + k] & 0xFF for k in range(min(nin, 32))]
    # target
    cbb = rd(P("cb"))
    if not cbb or be32(cbb, 3)[1] > 4096 or be32(cbb, 3)[2] > 4096:
        return "no cb"
    img_addr, target = fr.rt(cbb)
    H, W = target.shape[:2]
    # textures
    texs = {}
    for k in range(8):
        t = rd(P("tex%d" % k))
        if t:
            texs[k] = fr.texture(t, rd(P("img%d" % k)))
    def sampler(res, samp, coord):
        arr = texs.get(res)
        if arr is None:
            return [np.ones_like(coord[0])] * 4
        c = sample(arr, coord[0], coord[1])
        return [c[:, 0], c[:, 1], c[:, 2], c[:, 3]]
    # triangles
    if prim == 0x13:      # quads
        tris = []
        for q in range(0, len(idx) - 3, 4):
            tris += [(idx[q], idx[q + 1], idx[q + 2]), (idx[q], idx[q + 2], idx[q + 3])]
    elif prim == 6:
        tris = [(idx[i], idx[i + 1], idx[i + 2]) if i % 2 == 0 else (idx[i + 1], idx[i], idx[i + 2]) for i in range(len(idx) - 2)]
    elif prim == 5:
        tris = [(idx[0], idx[i], idx[i + 1]) for i in range(1, len(idx) - 1)]
    elif prim == 0x11:    # rects: 3 corners
        tris = []
        for q in range(0, len(idx) - 2, 3):
            tris += [(idx[q], idx[q + 1], idx[q + 2])]
    else:
        tris = [tuple(idx[i:i + 3]) for i in range(0, len(idx) - 2, 3)]
    vp = struct.unpack(">6f", struct.pack(">6I", *words[o + 8 + 4 + 8 + 3 + 1:o + 8 + 4 + 8 + 3 + 1 + 6])) if False else None
    X = (pos[0] / pos[3] * 0.5 + 0.5) * W
    Y = (0.5 - pos[1] / pos[3] * 0.5) * H
    iw = 1.0 / pos[3]
    blend_on = (colorctl[1] & 1) if len(colorctl) > 1 else 0
    drawn = 0
    for t in tris:
        i0, i1, i2 = remap[t[0]], remap[t[1]], remap[t[2]]
        xs, ys = np.array([X[i0], X[i1], X[i2]]), np.array([Y[i0], Y[i1], Y[i2]])
        if not np.all(np.isfinite(xs)) or not np.all(np.isfinite(ys)):
            continue
        x0, x1 = int(max(0, math.floor(xs.min()))), int(min(W - 1, math.ceil(xs.max())))
        y0, y1 = int(max(0, math.floor(ys.min()))), int(min(H - 1, math.ceil(ys.max())))
        if x1 < x0 or y1 < y0:
            continue
        gy, gx = np.mgrid[y0:y1 + 1, x0:x1 + 1]
        px, py = gx.ravel() + 0.5, gy.ravel() + 0.5
        d = (ys[1] - ys[2]) * (xs[0] - xs[2]) + (xs[2] - xs[1]) * (ys[0] - ys[2])
        if abs(d) < 1e-9:
            continue
        l0 = ((ys[1] - ys[2]) * (px - xs[2]) + (xs[2] - xs[1]) * (py - ys[2])) / d
        l1 = ((ys[2] - ys[0]) * (px - xs[2]) + (xs[0] - xs[2]) * (py - ys[2])) / d
        l2 = 1 - l0 - l1
        inside = (l0 >= 0) & (l1 >= 0) & (l2 >= 0)
        if not inside.any():
            continue
        px, py, l0, l1, l2 = px[inside], py[inside], l0[inside], l1[inside], l2[inside]
        w0, w1, w2 = l0 * iw[i0], l1 * iw[i1], l2 * iw[i2]
        ws = w0 + w1 + w2
        n = len(px)
        pm = VM(ps, psc, pblocks, None, sampler, n)
        for k, s in enumerate(ps_in):
            if s in params:
                v = params[s]
                pm.reg(k)[:] = (v[:, i0][:, None] * w0 + v[:, i1][:, None] * w1 + v[:, i2][:, None] * w2) / ws
        pex = pm.run()
        col = pex.get((0, 0))
        if col is None:
            continue
        col = np.stack(col, -1).astype(np.float32)
        keep = ~pm.kill
        yi, xi = py.astype(int)[keep], px.astype(int)[keep]
        col = col[keep]
        dst = target[yi, xi]
        if blend_on:
            sa, da = col[:, 3:4], dst[:, 3:4]
            sf = BLEND.get(blend[1], BLEND[1])(col, dst, sa, da)
            df = BLEND.get(blend[2], BLEND[0])(col, dst, sa, da)
            rgb = col[:, :3] * (sf[:, :3] if isinstance(sf, np.ndarray) else sf) + dst[:, :3] * (df[:, :3] if isinstance(df, np.ndarray) else df)
            if blend[4]:
                saf = BLEND.get(blend[5], BLEND[1])(sa, da, sa, da)
                daf = BLEND.get(blend[6], BLEND[0])(sa, da, sa, da)
            else:
                saf = BLEND.get(blend[1], BLEND[1])(sa, da, sa, da)
                daf = BLEND.get(blend[2], BLEND[0])(sa, da, sa, da)
            alpha = sa * saf + da * daf
            col = np.concatenate([rgb, alpha], 1)
        target[yi, xi] = np.clip(col, 0, 1)
        drawn += len(xi)
    return "%d px" % drawn


def main():
    fr = Frame()
    evs = sorted(os.listdir(DUMP))
    tv = None
    for ev in evs:
        path = os.path.join(DUMP, ev)
        kind = ev.split("_", 1)[1]
        if kind == "clear":
            img, t = fr.rt(rd(os.path.join(path, "cb")))
            t[:] = bef(rd(os.path.join(path, "rgba")))
            print(ev, "clear", hex(img), t.shape)
        elif kind == "draw":
            try:
                r = draw(fr, path)
            except Exception as e:
                import traceback
                r = "error %r" % e
                traceback.print_exc(limit=2)
            print(ev, r)
        elif kind in ("scantv", "scandrc"):
            img, t = fr.rt(rd(os.path.join(path, "cb")))
            if kind == "scantv":
                tv = t.copy()
            else:
                Image.fromarray((np.clip(t, 0, 1) * 255).astype(np.uint8), "RGBA").convert("RGB").save(OUT.replace(".png", "_drc.png"))
            print(ev, kind, "<-", hex(img))
    if tv is None:
        tv = list(fr.rts.values())[0]
    Image.fromarray((np.clip(tv, 0, 1) * 255).astype(np.uint8), "RGBA").convert("RGB").save(OUT)
    for k, (img, t) in enumerate(fr.rts.items()):
        Image.fromarray((np.clip(t, 0, 1) * 255).astype(np.uint8), "RGBA").convert("RGB").save("/tmp/rt_%08x.png" % img)
    print("wrote", OUT)


if __name__ == "__main__":
    main()
