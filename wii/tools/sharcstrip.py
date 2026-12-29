"""Shrink an agl shader archive (sharcfb, 'BAHS') by cutting the code of shader binaries
that the menu never draws with. Entries stay in place (indices keep), only their code is cut."""
import struct, sys

def entries(d):
    hdr_name_len = struct.unpack_from('<I', d, 0x14)[0]
    base = 0x18 + hdr_name_len
    bin_size, count = struct.unpack_from('<II', d, base)
    o = base + 8; out = []
    for _ in range(count):
        size, kind, flags, dsize = struct.unpack_from('<4I', d, o)
        out.append((o, size, kind, dsize))
        o += size
    return base, bin_size, count, out, o

def code_fields(kind):
    return (0xd0, 0xd4) if kind == 0 else (0xa4, 0xa8)   # GX2VertexShader / GX2PixelShader: size, program

def code_hash(b):
    h = 0x811c9dc5
    for j in range(0, min(len(b) & ~3, 0x10000), 4):
        h = ((h ^ struct.unpack_from('>I', b, j)[0]) * 0x01000193) & 0xffffffff
    return h

def info(d):
    base, bs, cnt, ents, end = entries(d)
    res = []
    for o, size, kind, dsize in ents:
        fs, fo = code_fields(kind)
        cs, co = struct.unpack_from('<II', d, o + 0x10 + fs)
        res.append((o, size, kind, dsize, cs, co))
    return base, bs, cnt, res, end

if __name__ == '__main__':
    d = open(sys.argv[1], 'rb').read()
    base, bs, cnt, res, end = info(d)
    tail = sum(1 for o, size, kind, ds, cs, co in res if co + cs == ds)
    print(cnt, 'entries; code at the end of the entry:', tail, '; binary section ends', hex(end), 'of', hex(len(d)))
    print('code bytes', sum(r[4] for r in res), 'entry bytes', sum(r[1] for r in res))

STUB = 0x20      # bytes of code kept for a shader that is never drawn with
# GX2 shader struct sizes and the count fields of its tables (uniform blocks, uniform vars,
# initial values, loop vars, sampler vars, attribute vars), offsets within the entry's data
STRUCT = {0: (0x134, (0xdc, 0xe4, 0xec, 0xf4, 0xfc, 0x104)), 1: (0xe8, (0xb0, 0xb8, 0xc0, 0xc8, 0xd0))}

TABLES = True

def strip(d, keep):
    """keep: set of (code_size, code_hash). Returns the shrunk archive.
    agl uses shader code in place and asserts its alignment, so every entry keeps its original
    position modulo 256: the padding goes at the end of the entry before it. Only vertex (0) and
    pixel (1) shader code is cut; other kinds are copied unchanged."""
    base, bs, cnt, res, end = info(d)
    out = bytearray(d[:base + 8])
    last = None                                  # offset of the previous entry in out
    for o, size, kind, ds, cs, co in res:
        pad = (o - len(out)) % 0x100
        if pad:
            assert last is not None
            out += bytes(pad)
            struct.pack_into('<I', out, last, len(out) - last)
            struct.pack_into('<I', out, last + 12, len(out) - last - 0x10)
        e = bytearray(d[o:o + size])
        if kind in (0, 1) and cs > STUB and co + cs == ds:
            code = d[o + 0x10 + co:o + 0x10 + co + cs]
            if (cs, code_hash(code)) not in keep:
                fs, fo = code_fields(kind)
                ssize, counts = STRUCT[kind]
                if TABLES and ssize <= co:
                    # drop the tables too: the shader is never drawn, nothing looks its names up
                    e = e[:0x10 + ssize]
                    for c in counts: struct.pack_into('<I', e, 0x10 + c, 0)
                    pad = (-(len(out) + len(e))) % 0x100
                    e += bytes(pad)
                    struct.pack_into('<II', e, 0x10 + fs, STUB, len(e) - 0x10)
                    e += code[:STUB]
                else:
                    e = e[:0x10 + co + STUB]
                    struct.pack_into('<I', e, 0x10 + fs, STUB)
                struct.pack_into('<I', e, 0, len(e))
                struct.pack_into('<I', e, 12, len(e) - 0x10)
        last = len(out)
        out += e
    pad = (end - len(out)) % 0x100                # keep the following section's alignment
    if pad:
        out += bytes(pad)
        struct.pack_into('<I', out, last, len(out) - last)
        struct.pack_into('<I', out, last + 12, len(out) - last - 0x10)
    struct.pack_into('<I', out, base, len(out) - base)          # binary section size counts from its own size field
    out += d[end:]
    struct.pack_into('<I', out, 8, len(out))
    return bytes(out)

def load_keep(path):
    keep = set()
    for l in open(path):
        p = l.split()
        if len(p) >= 2: keep.add((int(p[0], 16), int(p[1], 16)))
    return keep
