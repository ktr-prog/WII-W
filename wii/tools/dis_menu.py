#!/usr/bin/env python3
"""Disassemble the converted menu image with import names: dis_menu.py <addr> [count]"""
import struct, sys
from capstone import Cs, CS_ARCH_PPC, CS_MODE_32, CS_MODE_BIG_ENDIAN, CS_MODE_PS
d = open("build/menu.img", "rb").read(); base = 0x80400000
meta = open("build/menu.img.meta", "rb").read()
v = struct.unpack(">15I", meta[4:64]); nf, foff, soff, slen = v[8], v[10], v[12], v[13]
st = meta[soff:soff + slen]; s = lambda o: st[o:st.find(b"\0", o)].decode()
imp = {}
for i in range(nf):
    l, n, a = struct.unpack(">III", meta[foff + 12 * i:foff + 12 * i + 12]); imp[a] = s(n)
md = Cs(CS_ARCH_PPC, CS_MODE_32 | CS_MODE_BIG_ENDIAN | CS_MODE_PS)   # Gekko paired singles; md.skipdata = True
a0 = int(sys.argv[1], 16); n = int(sys.argv[2]) if len(sys.argv) > 2 else 40
for i in md.disasm(d[a0 - base:a0 - base + 4 * n], a0):
    t = i.op_str
    if i.mnemonic in ("bl", "b"):
        try: t += "  <" + imp.get(int(t, 16), "") + ">"
        except ValueError: pass
    print(hex(i.address), i.mnemonic, t)
