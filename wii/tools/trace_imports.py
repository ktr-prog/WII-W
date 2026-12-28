#!/usr/bin/env python3
"""Development aid: run a converted image (rpx2wii.py) in a CPU emulator and log every call into
the Cafe OS libraries, in order. Every import returns 0 unless a handler below says otherwise.
Shows which system functions the port has to provide first. Not part of the Wii build."""
import struct
import sys

from unicorn import Uc, UC_ARCH_PPC, UC_MODE_32, UC_MODE_BIG_ENDIAN, UC_HOOK_CODE, UcError
from unicorn.ppc_const import *

img_path = sys.argv[1]
limit = int(sys.argv[2]) if len(sys.argv) > 2 else 400
img = open(img_path, "rb").read()
meta = open(img_path + ".meta", "rb").read()
(base, size, entry, bss, bss_size, sda, sda2, stack, nf, nd, foff, doff, soff, slen, stubs) = \
    struct.unpack(">15I", meta[4:64])
strings = meta[soff:soff + slen]
s = lambda o: strings[o:strings.find(b"\0", o)].decode()
fimp = [(s(l), s(n), a) for l, n, a in (struct.unpack(">III", meta[foff + 12 * i:foff + 12 * i + 12]) for i in range(nf))]
dimp = [(s(l), s(n), a) for l, n, a in (struct.unpack(">III", meta[doff + 12 * i:doff + 12 * i + 12]) for i in range(nd))]

uc = Uc(UC_ARCH_PPC, UC_MODE_32 | UC_MODE_BIG_ENDIAN)
uc.mem_map(0x80000000, 0x01800000)
uc.mem_map(0x90000000, 0x04000000)
uc.mem_write(base, img)
uc.mem_write(base, struct.pack(">I", 0x4E800020))   # trampoline: never executed (hooked)
heap = [0x90100000]
def alloc(n, a=32):
    p = (heap[0] + a - 1) & ~(a - 1)
    heap[0] = p + n
    return p

STACK_TOP = 0x93000000
uc.reg_write(UC_PPC_REG_1, STACK_TOP - 0x100)
uc.reg_write(UC_PPC_REG_2, sda2)
uc.reg_write(UC_PPC_REG_13, sda)
EXIT = 0x80001000
uc.mem_write(EXIT, struct.pack(">I", 0x48000000))   # b .
uc.reg_write(UC_PPC_REG_LR, EXIT)

for lib, name, addr in dimp:
    print(f"data import {lib}:{name} @ {addr:#x}")

calls = []
def r(n): return uc.reg_read(getattr(__import__("unicorn.ppc_const", fromlist=["x"]), f"UC_PPC_REG_{n}"))
def hook(uc_, address, sz, ud):
    if address == EXIT:
        print("== returned from entry"); uc_.emu_stop(); return
    if address != base:
        return
    idx = uc_.reg_read(UC_PPC_REG_11)
    lib, name = fimp[idx][:2] if idx < len(fimp) else ("?", "UNDEFINED")
    args = [r(i) for i in range(3, 8)]
    ret = 0
    if name in ("OSAllocFromSystem", "MEMAllocFromDefaultHeapEx"):
        ret = alloc(args[0])
    elif name in ("OSGetCoreId", "OSGetMainCoreId"):
        ret = 1
    calls.append(f"{lib}:{name}({', '.join(hex(a) for a in args[:4])}) -> {ret:#x}")
    print(f"[{len(calls):4d}] {calls[-1]}")
    uc_.reg_write(UC_PPC_REG_3, ret)
    uc_.reg_write(UC_PPC_REG_PC, uc_.reg_read(UC_PPC_REG_LR))
    if len(calls) >= limit:
        uc_.emu_stop()

uc.hook_add(UC_HOOK_CODE, hook, begin=base, end=base + 4)
uc.hook_add(UC_HOOK_CODE, hook, begin=EXIT, end=EXIT + 4)
uc.reg_write(UC_PPC_REG_MSR, uc.reg_read(UC_PPC_REG_MSR) | 0x2000)   # FPU an
uc.reg_write(UC_PPC_REG_3, 1)
argv = alloc(16)
uc.mem_write(argv, struct.pack(">II", argv + 8, 0) + b"men.rpx\0")
uc.reg_write(UC_PPC_REG_4, argv)
import collections, os
last = collections.deque(maxlen=12)
if os.environ.get("TRACE_LAST"):
    uc.hook_add(UC_HOOK_CODE, lambda u, a, z, d: last.append(a), begin=0x80000000, end=0x81800000)
sys.path.insert(0, __import__("os").path.dirname(__file__))
from ps_emu import PairedSingles
ps = PairedSingles(uc)
pc = entry
stopped = [False]
_orig_stop = uc.emu_stop
def _stop():
    stopped[0] = True
    _orig_stop()
uc.emu_stop = _stop
while not stopped[0]:
    try:
        uc.emu_start(pc, 0xFFFFFFFF, count=200_000_000)
        break
    except UcError as e:
        pc = uc.reg_read(UC_PPC_REG_PC)
        handled = False
        for cand in (pc - 4, pc):
            if 0x80000000 <= cand < 0x81800000:
                ins = struct.unpack(">I", uc.mem_read(cand, 4))[0]
                if ps.step(cand, ins):
                    pc = uc.reg_read(UC_PPC_REG_PC)
                    handled = True
                    break
        if handled:
            continue
        ins = struct.unpack(">I", uc.mem_read(pc, 4))[0] if 0x80000000 <= pc < 0x81800000 else 0
        print(f"!! {e} at pc={pc:#x} ins={ins:08x} lr={uc.reg_read(UC_PPC_REG_LR):#x}")
        from capstone import Cs, CS_ARCH_PPC, CS_MODE_32, CS_MODE_BIG_ENDIAN
        md = Cs(CS_ARCH_PPC, CS_MODE_32 | CS_MODE_BIG_ENDIAN)
        for a in last:
            bb = bytes(uc.mem_read(a, 4)); dis = list(md.disasm(bb, a))
            print(f"   {a:#x} {bb.hex()} {dis[0].mnemonic + ' ' + dis[0].op_str if dis else '??'}")
        break
print(f"paired-single instructions emulated: {ps.count}")
print(f"{len(calls)} calls")
