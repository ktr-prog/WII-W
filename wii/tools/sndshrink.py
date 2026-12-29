#!/usr/bin/env python3
"""Shrink the sound groups of a BFSAR so they fit the Wii's sound heap.
Every wave inside the given groups' wave archives is re-encoded as DSP-ADPCM, and waves above
MAXRATE are resampled down. The rebuilt group file is appended to the archive and the archive's
file table entry is pointed at it; nothing else in the archive moves.
usage: sndshrink.py in.bfsar out.bfsar [maxrate=16000]"""
import os, struct, subprocess, sys
import numpy as np
from scipy.signal import resample_poly
from math import gcd

HERE = os.path.dirname(os.path.abspath(__file__))
ENC = "/tmp/dspenc"
if not os.path.exists(ENC) or os.path.getmtime(ENC) < os.path.getmtime(f"{HERE}/dspenc.c"):
    subprocess.check_call(["gcc", "-O2", "-o", ENC, f"{HERE}/dspenc.c", "-lm"])

u16 = lambda b, o: struct.unpack_from(">H", b, o)[0]
u32 = lambda b, o: struct.unpack_from(">I", b, o)[0]
al = lambda v, a=0x20: (v + a - 1) & ~(a - 1)

def blocks(f):
    """section table of a Nintendo binary file header -> {type: (offset, size)}"""
    n = u16(f, 0x10); r = {}
    for i in range(n):
        t, o, s = struct.unpack_from(">HxxII", f, 0x14 + 12 * i); r[t] = (o, s)
    return r

def adpcm_decode(data, n, coefs, ps0, yn1=0, yn2=0):
    out = np.zeros(n, np.int32); h1, h2 = yn1, yn2; j = 0
    for f in range(0, len(data), 8):
        hdr = data[f]; sc = hdr & 15; c1, c2 = coefs[(hdr >> 4) * 2], coefs[(hdr >> 4) * 2 + 1]
        for i in range(14):
            if j >= n: return out.astype(np.int16)
            b = data[f + 1 + i // 2]; q = (b >> 4) if i % 2 == 0 else (b & 15)
            if q >= 8: q -= 16
            v = (((q << sc) << 11) + 1024 + c1 * h1 + c2 * h2) >> 11
            v = max(-32768, min(32767, v)); out[j] = v; h2, h1 = h1, v; j += 1
    return out.astype(np.int16)

def encode(pcm, loop_start):
    inp = struct.pack("<II", len(pcm), loop_start if loop_start is not None else 0xFFFFFFFF) + pcm.astype("<i2").tobytes()
    r = subprocess.run([ENC], input=inp, capture_output=True, check=True).stdout
    h = struct.unpack("<16hHHhh", r[:40])
    return list(h[:16]), h[16], h[17], h[18], h[19], r[40:]

def shrink_fwav(w, maxrate):
    b = blocks(w); io, _ = b[0x7000]; do, _ = b[0x7001]
    info = io + 8
    enc, loop = w[info], w[info + 1]
    rate, ls, le = struct.unpack_from(">III", w, info + 4)
    tab = info + 0x14; nch = u32(w, tab)
    chans = []
    for c in range(nch):
        ci = tab + u32(w, tab + 4 + 8 * c + 4)
        soff = u32(w, ci + 4); aref_t, aoff = u16(w, ci + 8), struct.unpack_from(">i", w, ci + 12)[0]
        sd = do + 8 + soff
        if enc == 1:
            pcm = np.frombuffer(w, ">i2", le, sd).astype(np.int16)
        elif enc == 0:
            pcm = (np.frombuffer(w, "i1", le, sd).astype(np.int16) << 8)
        elif enc == 2:
            a = ci + aoff; co = list(struct.unpack_from(">16h", w, a)); ps, y1, y2 = struct.unpack_from(">Hhh", w, a + 32)
            nb = (le + 13) // 14 * 8
            pcm = adpcm_decode(w[sd:sd + nb], le, co, ps, y1, y2)
        else:
            return None
        chans.append(pcm)
    nrate = rate
    if rate > maxrate:
        g = gcd(maxrate, rate); up, dn = maxrate // g, rate // g
        chans = [np.clip(np.round(resample_poly(p.astype(np.float64), up, dn)), -32768, 32767).astype(np.int16) for p in chans]
        nrate = maxrate
        nls = int(round(ls * maxrate / rate)); nle = min(len(chans[0]), int(round(le * maxrate / rate)))
    else:
        nls, nle = ls, le
    chans = [p[:nle] for p in chans]
    encs = [encode(p, nls if loop else None) for p in chans]
    # build: header 0x40, INFO, DATA
    ninfo = 0x1c + 8 * nch + nch * (0x14 + 0x30)
    ninfo = al(ninfo, 0x20)
    data_off = 0x40 + ninfo
    body = b""; soffs = []
    pos = 0x18                                   # sample data 32-byte aligned (DATA body starts 8 bytes in)
    body = bytes(pos)
    for e in encs:
        soffs.append(len(body)); body += e[5]; body += bytes(al(len(body)) - len(body))
    data = b"DATA" + struct.pack(">I", 8 + len(body)) + body
    inf = bytearray(ninfo)
    inf[0:4] = b"INFO"; struct.pack_into(">I", inf, 4, ninfo)
    struct.pack_into(">BBxxIIII", inf, 8, 2, loop, nrate, nls, nle, 0)
    t = 0x1c; struct.pack_into(">I", inf, t, nch)
    cbase = t + 4 + 8 * nch
    for c, e in enumerate(encs):
        ci = cbase + c * (0x14 + 0x30)
        struct.pack_into(">HxxI", inf, t + 4 + 8 * c, 0x7100, ci - t)
        struct.pack_into(">HxxIHxxiI", inf, ci, 0x1F00, soffs[c], 0x0300, 0x14, 0)
        coefs, ps, lps, ly1, ly2, _ = e
        struct.pack_into(">16hHhhHhh", inf, ci + 0x14, *coefs, ps, 0, 0, lps, ly1, ly2)
    total = data_off + len(data)
    hdr = bytearray(0x40)
    hdr[0:4] = b"FWAV"; struct.pack_into(">HHIIHH", hdr, 4, 0xFEFF, 0x40, u32(w, 8), total, 2, 0)
    struct.pack_into(">HxxII", hdr, 0x14, 0x7000, 0x40, ninfo)
    struct.pack_into(">HxxII", hdr, 0x20, 0x7001, data_off, len(data))
    return bytes(hdr) + bytes(inf) + data

def shrink_fwar(a, maxrate, stats):
    b = blocks(a); io, isz = b[0x6800]; fo, _ = b[0x6801]
    n = u32(a, io + 8); waves = []
    for i in range(n):
        t, off, sz = struct.unpack_from(">HxxiI", a, io + 12 + 12 * i)
        w = a[fo + 8 + off: fo + 8 + off + sz]
        nw = shrink_fwav(w, maxrate) or w
        stats[0] += sz; stats[1] += len(nw); waves.append(nw)
    body = bytes(0x18); offs = []
    for w in waves:
        offs.append(len(body)); body += w; body += bytes(al(len(body)) - len(body))
    fblk = b"FILE" + struct.pack(">I", 8 + len(body)) + body
    inf = bytearray(a[io:io + isz])
    for i in range(n): struct.pack_into(">HxxiI", inf, 12 + 12 * i, 0x1F00, offs[i], len(waves[i]))
    hdr = bytearray(a[:0x40])
    fo2 = 0x40 + len(inf); fo2a = al(fo2)
    out = bytes(hdr) + bytes(inf) + bytes(fo2a - fo2) + fblk
    out = bytearray(out)
    struct.pack_into(">I", out, 0xc, len(out))
    struct.pack_into(">HxxII", out, 0x20, 0x6801, fo2a, len(fblk))
    return bytes(out)

def shrink_fgrp(g, maxrate, stats):
    b = blocks(g); io, isz = b[0x7800]; fo, _ = b[0x7801]; xo, xsz = b.get(0x7802, (0, 0))
    n = u32(g, io + 8); items = []
    for i in range(n):
        ref = u32(g, io + 12 + 8 * i + 4); e = io + 8 + ref
        fid, t, off, sz = struct.unpack_from(">IHxxiI", g, e)
        f = g[fo + 8 + off: fo + 8 + off + sz] if t == 0x1F00 and off >= 0 else b""
        if f[:4] == b"FWAR": f = shrink_fwar(f, maxrate, stats)
        items.append((e, t, f))
    body = bytes(0x18); offs = []
    for e, t, f in items:
        offs.append(len(body)); body += f; body += bytes(al(len(body)) - len(body))
    fblk = b"FILE" + struct.pack(">I", 8 + len(body)) + body
    inf = bytearray(g[io:io + isz])
    for (e, t, f), o in zip(items, offs):
        if t == 0x1F00: struct.pack_into(">iI", inf, e - io + 8, o, len(f))
    out = bytearray(g[:0x40]) + inf
    out += bytes(al(len(out)) - len(out)); fpos = len(out); out += fblk
    out += bytes(al(len(out)) - len(out)); xpos = len(out); out += g[xo:xo + xsz]
    struct.pack_into(">I", out, 0xc, len(out))
    struct.pack_into(">HxxII", out, 0x20, 0x7801, fpos, len(fblk))
    if xsz: struct.pack_into(">HxxII", out, 0x2c, 0x7802, xpos, xsz)
    return bytes(out)

def main():
    src, dst = sys.argv[1], sys.argv[2]; maxrate = int(sys.argv[3]) if len(sys.argv) > 3 else 16000
    s = bytearray(open(src, "rb").read())
    b = blocks(s); fo, fsz = b[0x2002]; io, isz = b[0x2001]
    fbody = fo + 8
    # every FGRP inside the FILE block, and the archive INFO entries (0x1F00, offset, size) that point at it
    pos = s.find(b"FGRP", fbody); groups = []
    while 0 <= pos < fo + fsz:
        groups.append((pos, u32(s, pos + 12))); pos = s.find(b"FGRP", pos + 4)
    tail = bytearray(); base = al(len(s))
    for gpos, gsz in groups:
        rel = gpos - fbody
        # internal file location: (offset from the FILE body, size); the size there may be a bit
        # smaller than the group header's (padding)
        hits = [i - 4 for i in range(io, io + isz - 8, 4)
                if u32(s, i) == rel and abs(u32(s, i + 4) - gsz) < 0x40]
        if len(hits) != 1: print("group at", hex(gpos), "table entries", hits); continue
        stats = [0, 0]
        ng = shrink_fgrp(bytes(s[gpos:gpos + gsz]), maxrate, stats)
        npos = base + len(tail); tail += ng; tail += bytes(al(len(tail)) - len(tail))
        struct.pack_into(">iI", s, hits[0] + 4, npos - fbody, len(ng))
        print(f"group {gpos:#x}: {gsz} -> {len(ng)} bytes (waves {stats[0]} -> {stats[1]})")
    s += bytes(base - len(s)); s += tail
    # the FILE block is last: grow it over the appended groups
    struct.pack_into(">I", s, fo + 4, len(s) - fo)
    for i in range(u16(s, 0x10)):
        if u16(s, 0x14 + 12 * i) == 0x2002: struct.pack_into(">I", s, 0x14 + 12 * i + 8, len(s) - fo)
    struct.pack_into(">I", s, 0xc, len(s))
    open(dst, "wb").write(s)

if __name__ == "__main__":
    main()
