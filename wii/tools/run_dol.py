#!/usr/bin/env python3
"""Development aid: run the Wii runtime DOL (wii/build/wiiumenu.elf) in a CPU emulator on the PC.
The runtime sees SIM mode (no hardware) and reports its log lines; paired singles are emulated."""
import os
import struct
import sys

from elftools.elf.elffile import ELFFile
from unicorn import Uc, UC_ARCH_PPC, UC_MODE_32, UC_MODE_BIG_ENDIAN, UC_HOOK_MEM_WRITE, UcError
from unicorn.ppc_const import *

sys.path.insert(0, os.path.dirname(__file__))
from ps_emu import PairedSingles

elf_path = sys.argv[1]
max_lines = int(sys.argv[2]) if len(sys.argv) > 2 else 200
budget = int(sys.argv[3]) if len(sys.argv) > 3 else 400_000_000
uc = Uc(UC_ARCH_PPC, UC_MODE_32 | UC_MODE_BIG_ENDIAN)
uc.mem_map(0x80000000, 0x01800000)
uc.mem_map(0x90000000, 0x04000000)
uc.mem_map(0xCC000000, 0x00010000)
uc.mem_map(0xCD000000, 0x00010000)
uc.mem_map(0xCD800000, 0x00010000)
elf = ELFFile(open(elf_path, "rb"))
syms = {s.name: s["st_value"] for s in elf.get_section_by_name(".symtab").iter_symbols()}
for s in elf.iter_sections():
    if s["sh_flags"] & 2 and s["sh_type"] != "SHT_NOBITS" and s["sh_size"]:
        uc.mem_write(s["sh_addr"], s.data())
uc.mem_write(0x80003F00, struct.pack(">I", 0x53494D55))
uc.reg_write(UC_PPC_REG_1, syms["__stack_top"] - 64)
uc.reg_write(UC_PPC_REG_MSR, uc.reg_read(UC_PPC_REG_MSR) | 0x2000)
lines = []
def on_log(u, access, addr, size, value, ud):
    if addr == 0x80003EF0:
        b = bytes(u.mem_read(0x80003D00, 256))
        line = b[:b.index(b"\0")].decode("latin1")
        lines.append(line)
        print(f"[{len(lines):4d}] {line}", flush=True)
        if len(lines) >= max_lines:
            u.emu_stop()
uc.hook_add(UC_HOOK_MEM_WRITE, on_log, begin=0x80003EF0, end=0x80003EF3)
ps = PairedSingles(uc)
pc = syms["rt_main"]
uc.reg_write(UC_PPC_REG_LR, 0x80003F80)
executed = 0
while True:
    try:
        uc.emu_start(pc, 0x80003F80, count=budget)
        break
    except UcError as e:
        pc = uc.reg_read(UC_PPC_REG_PC)
        ok = False
        for cand in (pc - 4, pc):
            if 0x80000000 <= cand < 0x81800000:
                if ps.step(cand, struct.unpack(">I", uc.mem_read(cand, 4))[0]):
                    pc = uc.reg_read(UC_PPC_REG_PC); ok = True; break
        if ok:
            continue
        lr = uc.reg_read(UC_PPC_REG_LR)
        ins = struct.unpack(">I", uc.mem_read(pc, 4))[0] if 0x80000000 <= pc < 0x81800000 else 0
        print(f"!! {e} pc={pc:#x} ins={ins:08x} lr={lr:#x} r3={uc.reg_read(UC_PPC_REG_3):#x} r1={uc.reg_read(UC_PPC_REG_1):#x}")
        break
print(f"{len(lines)} log lines, {ps.count} paired-single ops")
