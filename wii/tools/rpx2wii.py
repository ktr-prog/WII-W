#!/usr/bin/env python3
"""Convert a Cafe OS RPX (e.g. the Wii U Menu men.rpx) into a ready-to-run image for the Wii.

Espresso (Wii U) and Broadway (Wii) share the PowerPC 750 instruction set, so the menu code
runs natively. This tool does the loader's work ahead of time:

  * unpacks the zlib sections,
  * places text and data at fixed Wii addresses (MEM1),
  * applies every relocation (R_PPC_ADDR32/ADDR16_LO/HI/HA/REL24),
  * replaces each imported function with an 8-byte stub  "li r11,<id> ; b HLE_TRAMPOLINE",
  * gives each imported data object a zeroed 64-byte slot the runtime fills in.

Output: a flat image (load it at --base) plus a header describing entry point, SDA bases,
BSS, stack size and the import tables (see wii/loader/rpximage.h).
"""
import argparse
import struct
import zlib

R_PPC_ADDR32, R_PPC_ADDR16_LO, R_PPC_ADDR16_HI, R_PPC_ADDR16_HA, R_PPC_REL24 = 1, 4, 5, 6, 10
SHT_NOBITS, SHT_RELA, SHT_RPL_IMPORTS = 8, 4, 0x80000002
SHF_DEFLATED = 0x08000000
MAGIC = b"WUIM"


def align(v, a):
    return (v + a - 1) & ~(a - 1)


class Rpx:
    def __init__(self, data):
        self.d = data
        if data[:4] != b"\x7fELF" or data[7:9] != b"\xca\xfe":
            raise SystemExit("not a Cafe RPX/RPL")
        self.entry = struct.unpack(">I", data[0x18:0x1C])[0]
        shoff = struct.unpack(">I", data[0x20:0x24])[0]
        shentsize, shnum, shstrndx = struct.unpack(">HHH", data[0x2E:0x34])
        self.sh = [struct.unpack(">IIIIIIIIII", data[shoff + i * shentsize:shoff + (i + 1) * shentsize])
                   for i in range(shnum)]
        self._cache = {}
        strt = self.raw(shstrndx)
        self.names = [strt[s[0]:strt.find(b"\0", s[0])].decode() for s in self.sh]

    def raw(self, i):
        if i not in self._cache:
            name, typ, flags, addr, off, size = self.sh[i][:6]
            if typ == SHT_NOBITS:
                b = bytes(size)
            else:
                b = self.d[off:off + size]
                if flags & SHF_DEFLATED:
                    b = zlib.decompress(b[4:])
            self._cache[i] = b
        return self._cache[i]

    def fileinfo(self):
        for i, s in enumerate(self.sh):
            if s[1] == 0x80000004:
                v = struct.unpack(">12I", self.raw(i)[:48])
                return {"sda": v[9], "sda2": v[10], "stack": v[11]}
        return {"sda": 0, "sda2": 0, "stack": 0x10000}


def convert(rpx_path, out_path, base, trampoline_size=0x20):
    r = Rpx(open(rpx_path, "rb").read())
    sec = r.sh
    symtab_i = next(i for i, s in enumerate(sec) if s[1] == 2)
    strtab = r.raw(sec[symtab_i][6])
    symraw = r.raw(symtab_i)
    syms = []
    for k in range(0, len(symraw), 16):
        name, val, size, info, other, shndx = struct.unpack(">IIIBBH", symraw[k:k + 16])
        syms.append((strtab[name:strtab.find(b"\0", name)].decode(), val, size, info, shndx))

    # ---- layout -------------------------------------------------------------------------
    cur = base + trampoline_size
    place = {}                       # section index -> new address
    order_text = [i for i, s in enumerate(sec) if s[3] and s[3] < 0x10000000 and s[1] in (1, SHT_NOBITS)]
    for i in order_text:
        cur = align(cur, max(sec[i][8], 4))
        place[i] = cur
        cur += len(r.raw(i))

    # function imports: one stub each, data imports: one 64-byte slot each
    fimports, dimports = [], []
    import_addr = {}                 # (section, old addr) -> new addr
    cur = align(cur, 32)
    stubs_start = cur
    for si, (name, val, size, info, shndx) in enumerate(syms):
        if 0 < shndx < len(sec) and sec[shndx][1] == SHT_RPL_IMPORTS and (info & 0xF) in (1, 2) \
                and not name.startswith(".") and r.names[shndx].startswith(".fimport_"):
            lib = r.names[shndx][len(".fimport_"):].removesuffix(".rpl")
            import_addr[(shndx, val)] = cur
            fimports.append((lib, name, cur))
            cur += 8
    undef_stub = cur                  # target for branches to undefined (weak) symbols
    cur += 8
    cur = align(cur, 64)
    for si, (name, val, size, info, shndx) in enumerate(syms):
        if 0 < shndx < len(sec) and sec[shndx][1] == SHT_RPL_IMPORTS and (info & 0xF) in (1, 2) \
                and not name.startswith(".") and r.names[shndx].startswith(".dimport_"):
            lib = r.names[shndx][len(".dimport_"):].removesuffix(".rpl")
            import_addr[(shndx, val)] = cur
            dimports.append((lib, name, cur))
            cur += 64

    order_data = [i for i, s in enumerate(sec) if s[3] >= 0x10000000 and s[3] < 0xC0000000 and s[1] in (1, SHT_NOBITS)]
    # keep the original relative layout of the data area (SDA bases point into/near it)
    data_old = min(sec[i][3] for i in order_data)
    cur = align(cur, 0x10000) + (data_old & 0xFFFF)
    data_delta = cur - data_old
    for i in order_data:
        place[i] = sec[i][3] + data_delta
        cur = max(cur, place[i] + len(r.raw(i)))
    image_end = align(cur, 32)

    def translate(addr, shndx=None):
        if shndx is not None and (shndx, addr) in import_addr:
            return import_addr[(shndx, addr)]
        for i, new in place.items():
            old = sec[i][3]
            if old <= addr < old + max(len(r.raw(i)), 1) or (addr == old + len(r.raw(i))):
                return new + (addr - old)
        if 0x10000000 <= addr < 0xC0000000:
            return addr + data_delta
        raise ValueError(f"address {addr:#x} is in no placed section")

    img = bytearray(image_end - base)
    for i, new in place.items():
        if sec[i][1] != SHT_NOBITS:
            b = r.raw(i)
            img[new - base:new - base + len(b)] = b

    # stubs: li r11,id ; b trampoline
    for idx, (lib, name, addr) in enumerate(fimports):
        off = addr - base
        rel = (base - (addr + 4)) & 0x03FFFFFC
        struct.pack_into(">II", img, off, 0x39600000 | idx, 0x48000000 | rel)

    struct.pack_into(">II", img, undef_stub - base, 0x39607FFF, 0x48000000 | ((base - (undef_stub + 4)) & 0x03FFFFFC))

    # ---- relocations --------------------------------------------------------------------
    counts = {}
    for i, s in enumerate(sec):
        if s[1] != SHT_RELA:
            continue
        target = s[7]
        if target not in place:
            continue
        rel = r.raw(i)
        tbase_old = sec[target][3]
        for k in range(0, len(rel), 12):
            off, info, add = struct.unpack(">IIi", rel[k:k + 12])
            typ, symi = info & 0xFF, info >> 8
            name, sval, ssize, sinfo, sshndx = syms[symi]
            if sshndx and sec[sshndx][1] == SHT_RPL_IMPORTS:
                S = translate(sval, sshndx)
            elif sshndx and sshndx in place:
                S = place[sshndx] + (sval - sec[sshndx][3])
            elif sshndx == 0xFFF1 or sshndx == 0:     # absolute or undefined (weak)
                S = sval
            else:
                S = translate(sval)
            v = (S + add) & 0xFFFFFFFF
            P = place[target] + (off - tbase_old)
            o = P - base
            if typ == R_PPC_ADDR32:
                struct.pack_into(">I", img, o, v)
            elif typ == R_PPC_ADDR16_LO:
                struct.pack_into(">H", img, o, v & 0xFFFF)
            elif typ == R_PPC_ADDR16_HI:
                struct.pack_into(">H", img, o, v >> 16)
            elif typ == R_PPC_ADDR16_HA:
                struct.pack_into(">H", img, o, ((v + 0x8000) >> 16) & 0xFFFF)
            elif typ == R_PPC_REL24:
                if sshndx == 0 and S == 0:
                    v = undef_stub
                d = (v - P)
                if not -0x2000000 <= d < 0x2000000:
                    raise ValueError(f"REL24 out of range at {P:#x} -> {v:#x} sym {name!r} shndx {sshndx}")
                ins = struct.unpack(">I", img[o:o + 4])[0]
                struct.pack_into(">I", img, o, (ins & 0xFC000003) | (d & 0x03FFFFFC))
            else:
                raise ValueError(f"relocation type {typ} not handled")
            counts[typ] = counts.get(typ, 0) + 1

    # ---- header + string table -----------------------------------------------------------
    fi = r.fileinfo()
    bss = [(place[i], len(r.raw(i))) for i in place if sec[i][1] == SHT_NOBITS]
    bss_start, bss_size = bss[0] if bss else (0, 0)
    strings = bytearray()
    def sref(s):
        o = len(strings)
        strings.extend(s.encode() + b"\0")
        return o
    ftab = b"".join(struct.pack(">III", sref(l), sref(n), a) for l, n, a in fimports)
    dtab = b"".join(struct.pack(">III", sref(l), sref(n), a) for l, n, a in dimports)
    hdr_size = 64
    hdr = MAGIC + struct.pack(">15I", base, len(img), translate(r.entry), bss_start, bss_size,
                              translate(fi["sda"]), translate(fi["sda2"]), fi["stack"],
                              len(fimports), len(dimports),
                              hdr_size, hdr_size + len(ftab), hdr_size + len(ftab) + len(dtab),
                              len(strings), stubs_start)
    meta = hdr + ftab + dtab + strings
    with open(out_path, "wb") as f:
        f.write(img)
    with open(out_path + ".meta", "wb") as f:
        f.write(meta)
    print(f"image {base:#x}..{base + len(img):#x} ({len(img) / 1e6:.2f} MB), entry {translate(r.entry):#x}")
    print(f"sda {translate(fi['sda']):#x} sda2 {translate(fi['sda2']):#x} stack {fi['stack']:#x}")
    print(f"{len(fimports)} function imports, {len(dimports)} data imports, relocs {counts}")
    return fimports, dimports


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("rpx")
    ap.add_argument("out")
    ap.add_argument("--base", type=lambda x: int(x, 0), default=0x80400000)
    a = ap.parse_args()
    convert(a.rpx, a.out, a.base)
