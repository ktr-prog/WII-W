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
if os.environ.get("BIGMEM") or os.environ.get("SCENEBIG"):   # measuring runs: extra memory
    uc.mem_map(0x94000000, 0x38000000)
uc.mem_map(0xCC000000, 0x00010000)
uc.mem_map(0xCD000000, 0x00010000)
uc.mem_map(0xCD800000, 0x00010000)
if os.environ.get("DIRTYMEM", "1") != "0":   # real hardware: RAM holds leftovers, not zeros
    _junk = (os.urandom(4096) * 256)
    for _b, _n in ((0x80004000, 0x017FC000), (0x90000000, 0x04000000)):
        for _o in range(0, _n, len(_junk)):
            uc.mem_write(_b + _o, _junk[:min(len(_junk), _n - _o)])
elf = ELFFile(open(elf_path, "rb"))
syms = {s.name: s["st_value"] for s in elf.get_section_by_name(".symtab").iter_symbols()}
for s in elf.iter_sections():
    if s["sh_flags"] & 2 and s["sh_type"] != "SHT_NOBITS" and s["sh_size"]:
        uc.mem_write(s["sh_addr"], s.data())
    elif s["sh_flags"] & 2 and s["sh_type"] == "SHT_NOBITS" and s["sh_size"]:
        uc.mem_write(s["sh_addr"], bytes(s["sh_size"]))   # crt0 clears .bss on hardware; the harness starts at rt_main
uc.mem_write(0x80003F00, struct.pack(">I", 0x53494D55))
if os.environ.get("BIGMEM"): uc.mem_write(0x80003F04, struct.pack(">I", 0x4249474D))
if os.environ.get("TRACEFRAME"): uc.mem_write(0x80003F08, struct.pack(">I", int(os.environ["TRACEFRAME"])))
if os.environ.get("FULLCF"): uc.mem_write(0x80003F38, struct.pack(">I", 1))   # renderer: decode clauses beyond a CF-only size (experiment)
if os.environ.get("NOPLAZASTART"): uc.mem_write(0x80003F34, struct.pack(">I", 1))   # loader: no plaza start thunk (comparison)
if os.environ.get("FORCEACT"): uc.mem_write(0x80003F30, struct.pack(">I", 1))   # loader: lounge actors forced active (experiment)
if os.environ.get("KEEPOLV"): uc.mem_write(0x80003F2C, struct.pack(">I", 1))   # loader: keep the Olive/BOSS updates (experiment)
if os.environ.get("KEEPGRID"): uc.mem_write(0x80003F28, struct.pack(">I", 1))   # loader: keep the GamePad app grid (experiment)
if os.environ.get("SURFLOG"): uc.mem_write(0x80003F10, struct.pack(">I", 1))
if os.environ.get("OPENBT"): uc.mem_write(0x80003F40, os.environ["OPENBT"].encode()[:31] + b"\0")
if os.environ.get("SHADERLOG"): uc.mem_write(0x80003F18, struct.pack(">I", 1))
if os.environ.get("SCENESIZE"): uc.mem_write(0x80003F24, struct.pack(">I", int(os.environ["SCENESIZE"], 16)))
if os.environ.get("NOASSERT"): uc.mem_write(0x80003F64, struct.pack(">I", 1))
if os.environ.get("NOBLOCKWIN"): uc.mem_write(0x80003F60, struct.pack(">I", 1))
if os.environ.get("NOPLAZACAM"): uc.mem_write(0x80003F3C, struct.pack(">I", 1))
if os.environ.get("HEAPLOG"): uc.mem_write(0x80003F20, struct.pack(">I", 1))
if os.environ.get("NORENDER"): uc.mem_write(0x80003F14, struct.pack(">I", 1))
if os.environ.get("SCENEBIG"): uc.mem_write(0x80003F1C, struct.pack(">I", 0x53434E42))   # GroupScene: 64 MB at 0x94000000
uc.reg_write(UC_PPC_REG_1, syms["__stack_top"] - 64)
uc.reg_write(UC_PPC_REG_MSR, uc.reg_read(UC_PPC_REG_MSR) | 0x2000)
lines = []
def on_log(u, access, addr, size, value, ud):
    if addr == 0x80003EF0:
        b = bytes(u.mem_read(0x80003D80, 256))
        line = b[:b.index(b"\0")].decode("latin1")
        lines.append(line)
        print(f"[{len(lines):4d}] {line}", flush=True)
        if len(lines) >= max_lines:
            u.emu_stop()
uc.hook_add(UC_HOOK_MEM_WRITE, on_log, begin=0x80003EF0, end=0x80003EF3)

# file requests from the runtime's sim backend (wii/loader/fs.c): served from the dump
DUMP = os.environ.get("WIIU_DUMP", "/home/claude/dump/mlc01")
OVERLAY = os.environ.get("WIIU_SD", os.path.join(os.path.dirname(__file__), "..", "build", "sd"))
def host_path(p):
    o = os.path.join(OVERLAY, p.strip("/"))       # converted files (packshrink output) win
    if os.path.isfile(o):
        return o
    for pre, rep in (("wiiu/menu/content", DUMP + "/sys/title/00050010/10040200/content"),
                     ("wiiu/menu/code", DUMP + "/sys/title/00050010/10040200/code"),
                     ("wiiu/menu/meta", DUMP + "/sys/title/00050010/10040200/meta"),
                     ("wiiu/mlc01", DUMP)):
        if p.lower().startswith(pre):
            rest = p[len(pre):].strip("/")
            cur = rep
            for part in [x for x in rest.split("/") if x]:   # case-insensitive like FAT
                names = os.listdir(cur) if os.path.isdir(cur) else []
                m = [n for n in names if n.lower() == part.lower()]
                if not m:
                    return None
                cur = os.path.join(cur, m[0])
            return cur
    return None
def on_file(u, access, addr, size, value, ud):
    b = bytes(u.mem_read(0x80003C00, 0x110))
    op, off, ln, dst = struct.unpack(">IIII", b[:16])
    path = b[16:16 + 240].split(b"\0")[0].decode("latin1")
    if op == 3:                                   # dump: runtime writes memory to /tmp/simdump/<path>
        dp = os.path.join(os.environ.get("SIMDUMP", "/tmp/simdump"), path.strip("/"))
        os.makedirs(os.path.dirname(dp), exist_ok=True)
        with open(dp, "ab" if off else "wb") as fh:
            fh.write(bytes(u.mem_read(dst, ln)))
        u.mem_write(0x80003C00 + 16 + 240, struct.pack(">iII", ln, 0, 0))
        return
    hp = host_path(path)
    res, sz, isdir = -6, 0, 0
    if hp and os.path.exists(hp):
        isdir = int(os.path.isdir(hp)); sz = 0 if isdir else os.path.getsize(hp); res = 0
        if op == 1 and not isdir:
            with open(hp, "rb") as fh:
                fh.seek(off); data = fh.read(ln)
            u.mem_write(dst, data); res = len(data)
        elif op == 2:
            names = sorted(os.listdir(hp)) if isdir else []
            if off < len(names):
                n = names[off]; full = os.path.join(hp, n)
                isdir = int(os.path.isdir(full)); sz = 0 if isdir else os.path.getsize(full)
                u.mem_write(dst, n.encode() + b"\0"); res = 0
            else:
                res = -2
    u.mem_write(0x80003C00 + 16 + 240, struct.pack(">iII", res, sz, isdir))
uc.hook_add(UC_HOOK_MEM_WRITE, on_file, begin=0x80003EF8, end=0x80003EFB)
ps = PairedSingles(uc)
for wa in [int(x, 16) for x in os.environ.get("WATCH", "").split(",") if x]:
    def _w(u, access, addr, size, value, ud):
        print(f"WATCH write {addr:#x} size {size} value {value:#x} pc={u.reg_read(UC_PPC_REG_PC):#x} lr={u.reg_read(UC_PPC_REG_LR):#x}", flush=True)
        if os.environ.get("WATCHBT"):
            sp = u.reg_read(UC_PPC_REG_1); ch = []
            for _ in range(int(os.environ["WATCHBT"])):
                try:
                    nsp = struct.unpack(">I", u.mem_read(sp, 4))[0]
                    if not nsp: break
                    ch.append(f"{struct.unpack('>I', u.mem_read(nsp + 4, 4))[0]:#x}"); sp = nsp
                except Exception: break
            print("   bt " + " ".join(ch), flush=True)
    uc.hook_add(UC_HOOK_MEM_WRITE, _w, begin=wa, end=wa + 3)
from unicorn import UC_HOOK_CODE
for bp in [int(x, 16) for x in os.environ.get("BP", "").split(",") if x]:
    def _bp(u, a, s, d):
        n = globals().get("_bpn", 0) + 1; globals()["_bpn"] = n
        if n == 1 and os.environ.get("POKE"):       # POKE=addr:word[,addr:word]: code patches once the menu runs (measuring only)
            for pk in os.environ["POKE"].split(","):
                pa, pv = [int(x, 16) for x in pk.split(":")]
                u.mem_write(pa, struct.pack(">I", pv)); print(f"POKE {pa:#x} = {pv:#x}", flush=True)
        per = globals().setdefault("_bpper", {}); per[a] = per.get(a, 0) + 1
        if os.environ.get("MEMFINDW") and n in [int(x) for x in os.environ.get("MEMFINDAT", "1").split(",")]:   # MEMFINDW=word[,word]: where they are
            import array
            want = [int(x, 16) for x in os.environ["MEMFINDW"].split(",")]
            print(f"MEMFIND at hit {n}", flush=True)
            hi = 0xCC000000 if os.environ.get("BIGMEM") else 0x94000000     # BIGMEM heaps lie above 64 MB of MEM2
            for base in list(range(0x80000000, 0x81800000, 0x100000)) + list(range(0x90000000, hi, 0x100000)):
                try: raw = bytes(u.mem_read(base, 0x100000))
                except Exception: continue
                for w in want:
                    pat = struct.pack(">I", w); i = raw.find(pat)
                    while i >= 0:
                        if i % 4 == 0:
                            print(f"   word {w:#x} at {base + i:#x}", flush=True)
                            for spec in [x for x in os.environ.get("MEMFINDDUMP", "").split(";") if x]:   # off,nfloats
                                o, nf = [int(x, 0) for x in spec.split(",")]
                                try:
                                    fv = struct.unpack(">%df" % nf, bytes(u.mem_read(base + i + o, 4 * nf)))
                                    print(f"      +{o:#x}: " + " ".join(f"{x:.3f}" for x in fv), flush=True)
                                except Exception: pass
                        i = raw.find(pat, i + 1)
        if os.environ.get("MEMFINDF") and n == int(os.environ.get("MEMFINDAT", "1")):   # MEMFINDF=lo,hi: big-endian floats in [lo, hi]
            lo, hi = [float(x) for x in os.environ["MEMFINDF"].split(",")]
            import array
            for base in list(range(0x80000000, 0x81800000, 0x10000)) + list(range(0x90000000, 0x94000000, 0x10000)):
                try: raw = bytes(u.mem_read(base, 0x10000))
                except Exception: continue
                fl = array.array("f", raw); fa = array.array("f", raw); fa.byteswap()
                for k, f in enumerate(fa):
                    if lo <= f <= hi: print(f"   float {f:.3f} at {base + 4 * k:#x}", flush=True)
                for k, f in enumerate(fl):
                    if lo <= f <= hi: print(f"   float(le) {f:.3f} at {base + 4 * k:#x}", flush=True)
        if os.environ.get("BPONCE") and per[a] > int(os.environ["BPONCE"]): return   # BPONCE: hits shown per address
        if os.environ.get("BPSAVE") and n == int(os.environ.get("BPSAVEAT", "1")):
            ad, ln = [int(x, 16) for x in os.environ["BPSAVE"].split(",")]
            open("/tmp/bpmem.bin", "wb").write(bytes(u.mem_read(ad, ln)))
            print(f"   saved {ln:#x} bytes at {ad:#x}", flush=True)
        cond = os.environ.get("BPIF")              # e.g. r3=0x96222360
        if cond:
            r, _, v = cond.partition("=")
            if u.reg_read(UC_PPC_REG_0 + int(r[1:])) != int(v, 0): return
        ge = os.environ.get("BPGE")                # e.g. r3=0x10000
        if ge:
            r, _, v = ge.partition("=")
            if u.reg_read(UC_PPC_REG_0 + int(r[1:])) < int(v, 0): return
        regs = [u.reg_read(UC_PPC_REG_0 + i) for i in range(3, 9)]
        print(f"BP {a:#x}: " + " ".join(f"r{i+3}={v:#x}" for i, v in enumerate(regs)) + " | " +
              " ".join(f"r{i}={u.reg_read(UC_PPC_REG_0 + i):#x}" for i in range(24, 32)) +
              f" lr={u.reg_read(UC_PPC_REG_LR):#x}", flush=True)
        if os.environ.get("BPBT"):
            sp = u.reg_read(UC_PPC_REG_1); ch = []
            for _ in range(int(os.environ["BPBT"])):
                try:
                    nsp = struct.unpack(">I", u.mem_read(sp, 4))[0]
                    if not nsp: break
                    ch.append(f"{struct.unpack('>I', u.mem_read(nsp + 4, 4))[0]:#x}"); sp = nsp
                except Exception: break
            print("   bt " + " ".join(ch))
        for expr in os.environ.get("BPDUMP", "").split(","):
            if not expr: continue
            # e.g. r3+4@ : read word at r3+4 and dump there ;  r3 : dump at r3
            deref = expr.endswith("@"); e = expr.rstrip("@")
            reg, _, off = e.partition("+")
            if reg.startswith("A"): ad = int(reg[1:], 16) + (int(off, 0) if off else 0)   # absolute address
            else: ad = u.reg_read(UC_PPC_REG_0 + int(reg[1:])) + (int(off, 0) if off else 0)
            try:
                if deref: ad = struct.unpack(">I", u.mem_read(ad, 4))[0]
                raw = bytes(u.mem_read(ad, 128))
                print(f"   [{expr}={ad:#x}]: " + " ".join(f"{w:08x}" for w in struct.unpack(">32I", raw)))
            except Exception as ex:
                print("   dump failed", expr, ex)
        r4 = regs[1]
        if 0x80000000 <= r4 < 0x94000000:
            words = struct.unpack(">16I", u.mem_read(r4, 64))
            print("   [r4]: " + " ".join(f"{w:08x}" for w in words))
            for w in words:
                if 0x80000000 <= w < 0x81800000:
                    sb = bytes(u.mem_read(w, 24))
                    if sb[:1].isalpha(): print("   str:", sb.split(b"\0")[0])
    uc.hook_add(UC_HOOK_CODE, _bp, begin=bp, end=bp)
if os.environ.get("TRACEALL"):              # start,end: log every HLE call between these menu PCs
    _ta, _tb = [int(x, 16) for x in os.environ["TRACEALL"].split(",")]
    uc.hook_add(UC_HOOK_CODE, lambda u, a, s, d: u.mem_write(0x80003F0C, b"\0\0\0\1"), begin=_ta, end=_ta)
    uc.hook_add(UC_HOOK_CODE, lambda u, a, s, d: u.mem_write(0x80003F0C, b"\0\0\0\0"), begin=_tb, end=_tb)
# HEAPSTAT: peak use of every sead heap (sead::ExpHeap free list: sentinel @0x94, node offset @0xa0,
# block size @+8; heap start @0x18, size @0x1c). Heaps are created by 0x80848850(size, ...).
heaps = {}                    # heap -> [size, lr, min free]
if os.environ.get("HEAPSTAT"):
    _pend = {}; _hooked = set()
    def _ret(u, a, s_, d):
        if _pend.get(a):
            size = _pend[a].pop(0); h = u.reg_read(UC_PPC_REG_3)
            if h: heaps[h] = [size, a, None]
    def _create(u, a, s_, d):
        lr = u.reg_read(UC_PPC_REG_LR); _pend.setdefault(lr, []).append(u.reg_read(UC_PPC_REG_3))
        if lr not in _hooked:
            _hooked.add(lr); u.hook_add(UC_HOOK_CODE, _ret, begin=lr, end=lr)
    uc.hook_add(UC_HOOK_CODE, _create, begin=0x80848850, end=0x80848850)
# ALLOCLOG: bytes allocated per caller (sead::ExpHeap::alloc 0x808497a8, first frame outside the
# sead allocator wrappers), with the group heap the block landed in -> /tmp/alloclog.txt
allocs = {}
byfile = {}
live = {}
_sc = [0, 0, '', 0]   # Scene region: live bytes, peak, phase and site at the peak
_ph = [None]
_pendal = []
_alret = set()
resnames = set()
_lo = [0, "(start)"]
if os.environ.get("ALLOCLOG"):
    def _al(u, a, s_, d):
        size = u.reg_read(UC_PPC_REG_4); lr = u.reg_read(UC_PPC_REG_LR); sp = u.reg_read(UC_PPC_REG_1)
        ch = [lr]
        try:
            for _ in range(6):
                sp, = struct.unpack(">I", u.mem_read(sp, 4))
                if not sp: break
                ch.append(struct.unpack(">I", u.mem_read(sp + 4, 4))[0])
        except Exception: pass
        site = next((c for c in ch if not (0x8082cc00 <= c < 0x8082d600 or 0x80848000 <= c < 0x8084c000)), lr)
        e = allocs.setdefault((u.reg_read(UC_PPC_REG_3), site), [0, 0]); e[0] += size; e[1] += 1
        while _lo[0] < len(lines):
            l = lines[_lo[0]]; _lo[0] += 1
            if "FS: open " in l: _lo[1] = l.split("FS: open ")[1].split()[0].rsplit("/", 1)[-1]
        e = byfile.setdefault((u.reg_read(UC_PPC_REG_3), _lo[1], site), [0, 0]); e[0] += size; e[1] += 1
        _pendal.append((u.reg_read(UC_PPC_REG_3), site, _ph[0] or _lo[1], size))
    def _alr(u, a, s_, d):
        if _pendal:
            info = _pendal.pop(); p = u.reg_read(UC_PPC_REG_3)
            if p:
                live[p] = info
                if 0x94000000 <= p < 0x98000000:
                    _sc[0] += info[3]
                    if _sc[0] > _sc[1]: _sc[1] = _sc[0]; _sc[2] = info[2]; _sc[3] = info[1]
    uc.hook_add(UC_HOOK_CODE, _alr, begin=0x808499b4, end=0x808499b4)
    def _fr(u, a, s_, d):
        e = live.pop(u.reg_read(UC_PPC_REG_4), None)
        if e and 0x94000000 <= u.reg_read(UC_PPC_REG_4) < 0x98000000: _sc[0] -= e[3]
    uc.hook_add(UC_HOOK_CODE, _fr, begin=0x80849ae0, end=0x80849ae0)
    # PHASES=addr=name,...: from that address on, live allocations are attributed to name
    for _pe in [x for x in os.environ.get("PHASES", "").split(",") if x]:
        _pa, _pn = _pe.split("=")
        uc.hook_add(UC_HOOK_CODE, (lambda n: lambda u, a, s_, d: _ph.__setitem__(0, n))(_pn), begin=int(_pa, 16), end=int(_pa, 16))
    if 0:
        pass
    uc.hook_add(UC_HOOK_CODE, _al, begin=0x808497a8, end=0x808497a8)
    def _rname(u, a, s_, d):
        reg = UC_PPC_REG_3 if a == 0x8048d6d8 else UC_PPC_REG_4
        try:
            p, = struct.unpack(">I", u.mem_read(u.reg_read(reg), 4))
            nm = bytes(u.mem_read(p, 64)).split(b"\0")[0].decode("latin1")
            if nm and nm.isprintable(): _lo[1] = nm; resnames.add(nm)
        except Exception: pass
    for _ra in (0x8048d6d8, 0x8048d83c): uc.hook_add(UC_HOOK_CODE, _rname, begin=_ra, end=_ra)
def alloc_write():
    if not allocs: return
    hc = {0x8083c65c, 0x8083d60c, 0x8083d6a8, 0x8083d740, 0x80839758, 0x8002b2ec, 0x8047dc64}
    def region(h):
        try: st = struct.unpack(">I", uc.mem_read(h + 0x18, 4))[0]
        except Exception: return "?"
        for lo, hi, nm in ((0x94000000, 0x98000000, "Scene"), (0x98000000, 0x9C000000, "Res"),
                           (0x80000000, 0x81800000, "MEM1"), (0x90000000, 0x94000000, "MEM2")):
            if lo <= st < hi: return nm
        return "?"
    tot = {}
    for (h, site), (b, n) in allocs.items():
        if site in hc: continue
        k = (region(h), site); t = tot.setdefault(k, [0, 0]); t[0] += b; t[1] += n
    tf = {}
    for (h, fn, site), (b, n) in byfile.items():
        if site in hc: continue
        k = (region(h), fn, site); t = tf.setdefault(k, [0, 0]); t[0] += b; t[1] += n
    lv = {}
    for p_, (h, site, fn, b) in live.items():
        if site in hc: continue
        k = (region(h), site); t = lv.setdefault(k, [0, 0, {}]); t[0] += b; t[1] += 1; t[2][fn] = t[2].get(fn, 0) + b
    lf = {}
    for p_, (h, site, fn, b) in live.items():
        if site in hc: continue
        k = (region(h), fn); lf[k] = lf.get(k, 0) + b
    with open("/tmp/alloclivefile.txt", "w") as f:
        for (g, fn), b in sorted(lf.items(), key=lambda kv: -kv[1]):
            if b >= 8192: f.write(f"{b/1048576:8.3f} MB {g:5s} {fn}\n")
    with open("/tmp/scenepeak.txt", "w") as f:
        f.write(f"scene live {_sc[0]/1048576:.2f} MB peak {_sc[1]/1048576:.2f} MB at {_sc[2]} site {_sc[3]:#x}\n")
    with open("/tmp/alloclive.txt", "w") as f:
        for (g, site), (b, n, fns) in sorted(lv.items(), key=lambda kv: -kv[1][0]):
            if b < 16384: continue
            top = sorted(fns.items(), key=lambda x: -x[1])[:3]
            f.write(f"{b/1048576:8.2f} MB {n:6d}x {g:5s} {site:#x}  " + ", ".join(f"{k} {v/1048576:.2f}" for k, v in top) + "\n")
    with open("/tmp/resnames.txt", "w") as f:
        f.write("\n".join(sorted(resnames)) + "\n")
    with open("/tmp/allocfile.txt", "w") as f:
        for (g, fn, site), (b, n) in sorted(tf.items(), key=lambda kv: -kv[1][0]):
            if b >= 16384: f.write(f"{b/1048576:8.2f} MB {n:6d}x {g:5s} {site:#x} after {fn}\n")
    with open("/tmp/alloclog.txt", "w") as f:
        for (g, site), (b, n) in sorted(tot.items(), key=lambda kv: -kv[1][0]):
            if b < 16384: continue
            f.write(f"{b/1048576:8.2f} MB {n:6d}x {g:5s} site {site:#x}\n")
def heap_scan():
    for h, v in heaps.items():
        try:
            off, = struct.unpack(">I", uc.mem_read(h + 0xa0, 4)); sent = h + 0x94
            node, = struct.unpack(">I", uc.mem_read(h + 0x98, 4)); free = 0; n = 0
            while node != sent and n < 100000:
                blk = node - off
                free += struct.unpack(">I", uc.mem_read(blk + 8, 4))[0]
                node, = struct.unpack(">I", uc.mem_read(node + 4, 4)); n += 1
            if v[0] == 0: v[0] = struct.unpack(">I", uc.mem_read(h + 0x1c, 4))[0]
            if v[2] is None or free < v[2]: v[2] = free
            if len(v) < 4: v.append(free)
            else: v[3] = free
        except Exception:
            pass
    heap_write()
def heap_write():
    rows = sorted(heaps.items(), key=lambda kv: -kv[1][0])
    with open("/tmp/heapstat.txt", "w") as f:
        for h, (size, lr, mf, *_r) in rows:
            sz = struct.unpack(">I", uc.mem_read(h + 0x1c, 4))[0]
            used = sz - (mf if mf is not None else sz)
            vt = struct.unpack(">I", uc.mem_read(h + 0xc, 4))[0]
            f.write(f"{h:#x} lr {lr:#x} size {sz / 1048576:8.2f} MB peak used {used / 1048576:8.2f} MB now {(sz - (heaps[h][3] if len(heaps[h]) > 3 else 0)) / 1048576:8.2f} MB vt {vt:#x} req {size:#x}\n")

pc = syms["rt_main"]
uc.reg_write(UC_PPC_REG_LR, 0x80003F80)
executed = 0
CHUNK = 20_000_000
prof = {}
import time as _t
t_start = _t.time()
while True:
    try:
        uc.emu_start(pc, 0x80003F80, count=CHUNK)
        pc = uc.reg_read(UC_PPC_REG_PC)
        executed += CHUNK
        prof[pc & ~0xFF] = prof.get(pc & ~0xFF, 0) + 1
        if heaps and executed % (CHUNK * 5) == 0: heap_scan(); alloc_write()
        if any("OSPanic" in l for l in lines[-20:]) and len(lines) and lines[-1].startswith("  bt"):
            stuck = globals().get("stuck", 0) + 1; globals()["stuck"] = stuck
            if stuck > 3: break
        if len(lines) >= max_lines or executed >= budget or pc == 0x80003F80:
            break
        if os.environ.get("PROF") and executed % (CHUNK * 25) == 0:
            top = sorted(prof.items(), key=lambda kv: -kv[1])[:6]
            nc = struct.unpack(">I", uc.mem_read(syms["ncalls"], 4))[0] if "ncalls" in syms else 0
            if nc == globals().get("_lastnc") and not globals().get("_btdone"):
                globals()["_btdone"] = 1
                sp = uc.reg_read(UC_PPC_REG_1); ch = [f"{uc.reg_read(UC_PPC_REG_LR):#x}"]
                for _ in range(16):
                    try:
                        nsp = struct.unpack(">I", uc.mem_read(sp, 4))[0]
                        if not nsp: break
                        ch.append(f"{struct.unpack('>I', uc.mem_read(nsp + 4, 4))[0]:#x}"); sp = nsp
                    except Exception: break
                print("   stuck, bt " + " ".join(ch) + " regs " + " ".join(f"r{i}={uc.reg_read(UC_PPC_REG_0 + i):#x}" for i in (3,4,26,27,28,29,30,31)), flush=True)
            globals()["_lastnc"] = nc
            print(f"   [{executed / 1e9:.1f}G instr, {_t.time() - t_start:.0f}s] hle calls {nc} pc={pc:#x} hot: " + " ".join(f"{a:#x}:{n}" for a, n in top), flush=True)
        continue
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
        print("   " + " ".join(f"r{i}={uc.reg_read(UC_PPC_REG_0 + i):#x}" for i in range(32)))
        sp = uc.reg_read(UC_PPC_REG_1)            # stack back chain
        chain = []
        for _ in range(16):
            try:
                nsp, lr2 = struct.unpack(">II", uc.mem_read(sp, 8))
                lr2 = struct.unpack(">I", uc.mem_read(nsp + 4, 4))[0] if nsp else 0
            except Exception:
                break
            if not nsp: break
            chain.append(f"{lr2:#x}"); sp = nsp
        print("   bt " + " ".join(chain))
        break
print(f"{len(lines)} log lines, {ps.count} paired-single ops")
if os.environ.get("SAVEEND"):
    ad, ln = [int(x, 16) for x in os.environ["SAVEEND"].split(",")]
    open("/tmp/endmem.bin", "wb").write(bytes(uc.mem_read(ad, ln))); print(f"saved {ln:#x} bytes at {ad:#x} to /tmp/endmem.bin")
if heaps:
    heap_scan()
    alloc_write()
    rows = sorted(heaps.items(), key=lambda kv: -kv[1][0])
    with open("/tmp/heapstat.txt", "w") as f:
        for h, (size, lr, mf, *_r) in rows:
            sz = struct.unpack(">I", uc.mem_read(h + 0x1c, 4))[0]
            used = sz - (mf if mf is not None else sz)
            vt = struct.unpack(">I", uc.mem_read(h + 0xc, 4))[0]
            f.write(f"{h:#x} lr {lr:#x} size {sz / 1048576:8.2f} MB peak used {used / 1048576:8.2f} MB now {(sz - (heaps[h][3] if len(heaps[h]) > 3 else 0)) / 1048576:8.2f} MB vt {vt:#x} req {size:#x}\n")
    print("heapstat written")
if os.environ.get("MEMMAP") and os.environ.get("BIGMEM"):
    import numpy as _np
    out = []
    for base in range(0x94000000, 0xCC000000, 0x100000):
        blk = _np.frombuffer(bytes(uc.mem_read(base, 0x100000)), _np.uint32).reshape(256, 1024)
        out.append(int((blk != 0).any(1).sum()))      # touched 4 KB pages per MB
    open("/tmp/memmap.txt", "w").write("\n".join(f"{0x94000000 + i * 0x100000:#x} {n}" for i, n in enumerate(out)))
    print("memmap written")
