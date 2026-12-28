#!/usr/bin/env python3
"""ELF to DOL (sections must lie in 0x80003400..0x81330000)."""
import sys, struct
from elftools.elf.elffile import ELFFile
f = ELFFile(open(sys.argv[1],'rb'))
T, D = [], []; bss = None
for s in f.iter_sections():
    if not (s['sh_flags'] & 2) or not s['sh_size']: continue      # SHF_ALLOC
    if s['sh_addr'] < 0x80003400 or s['sh_addr'] + s['sh_size'] > 0x81330000:
        raise SystemExit(f'section {s.name} outside the allowed range: {hex(s["sh_addr"])}')
    if s['sh_type'] == 'SHT_NOBITS':
        bss = (s['sh_addr'], s['sh_size']); continue
    (T if s['sh_flags'] & 4 else D).append((s['sh_addr'], s.data()))
off = [0]*18; addr = [0]*18; size = [0]*18
body = b''; pos = 0x100
for idx, (a, data) in [(i, x) for i, x in enumerate(T)] + [(7+i, x) for i, x in enumerate(D)]:
    data += b'\0' * ((-len(data)) % 4)
    off[idx], addr[idx], size[idx] = pos, a, len(data)
    pad = (-len(data)) % 32
    body += data + b'\0' * pad; pos += len(data) + pad
hdr = struct.pack('>18I18I18I3I', *off, *addr, *size, bss[0] if bss else 0, bss[1] if bss else 0, f.header['e_entry'])
hdr += b'\0' * (0x100 - len(hdr))
open(sys.argv[2], 'wb').write(hdr + body)
