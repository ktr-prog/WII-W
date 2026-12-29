"""Paired-single (Gekko/Broadway/Espresso) instructions for the Unicorn-based tracer.

Unicorn's PowerPC core has no paired singles; the tracer calls `step()` when the CPU raises an
exception on one of them. ps0 lives in the normal FPR, ps1 in `self.ps1`. GQRs are kept here too
(mtspr/mfspr 912-919 are emulated as well). Development aid only, not part of the Wii build."""
import math
import struct

from unicorn.ppc_const import UC_PPC_REG_CR, UC_PPC_REG_PC, UC_PPC_REG_0, UC_PPC_REG_FPR0


def _f2d(x):
    return struct.unpack(">Q", struct.pack(">d", x))[0]


def _d2f(b):
    return struct.unpack(">d", struct.pack(">Q", b & 0xFFFFFFFFFFFFFFFF))[0]


def _single(x):
    try:
        return struct.unpack(">f", struct.pack(">f", x))[0]
    except OverflowError:
        return math.copysign(math.inf, x)


class _PS1View:
    def __init__(self, p):
        self.p = p

    def __getitem__(self, n):
        return self.p.get_ps1(n)


class PairedSingles:
    def __init__(self, uc):
        self.uc = uc
        self._ps1 = [0.0] * 32
        self.shadow = [None] * 32        # FPR bits as we last wrote them
        self.gqr = [0] * 8
        self.count = 0

    # register helpers
    def gpr(self, n):
        return self.uc.reg_read(UC_PPC_REG_0 + n)

    def set_gpr(self, n, v):
        self.uc.reg_write(UC_PPC_REG_0 + n, v & 0xFFFFFFFF)

    @property
    def ps1(self):
        return _PS1View(self)

    def get_ps1(self, n):
        """Broadway writes ps1 too for lfs and single-precision arithmetic (ps1 = ps0). Unicorn does
        not, so when the register changed behind our back, take ps1 from ps0."""
        bits = self.uc.reg_read(UC_PPC_REG_FPR0 + n)
        if bits != self.shadow[n]:
            self._ps1[n] = _single(_d2f(bits))
            self.shadow[n] = bits
        return self._ps1[n]

    def ps0(self, n):
        return _d2f(self.uc.reg_read(UC_PPC_REG_FPR0 + n))

    def set_ps(self, n, a, b):
        bits = _f2d(_single(a))
        self.uc.reg_write(UC_PPC_REG_FPR0 + n, bits)
        self._ps1[n] = _single(b)
        self.shadow[n] = bits

    # quantized memory access
    def _load(self, addr, typ, scale):
        size = {0: 4, 4: 1, 5: 2, 6: 1, 7: 2}.get(typ, 4)
        raw = bytes(self.uc.mem_read(addr, size))
        if typ in (4, 5, 6, 7):
            fmt = {4: ">B", 5: ">H", 6: ">b", 7: ">h"}[typ]
            return struct.unpack(fmt, raw)[0] * (2.0 ** -scale), size
        return struct.unpack(">f", raw)[0], 4

    def _store(self, addr, val, typ, scale):
        if typ in (4, 5, 6, 7):
            lo, hi, fmt = {4: (0, 255, ">B"), 5: (0, 65535, ">H"), 6: (-128, 127, ">b"), 7: (-32768, 32767, ">h")}[typ]
            v = val * (2.0 ** scale) if not math.isnan(val) else 0
            v = int(max(lo, min(hi, round(v) if abs(v) < 1e18 else (hi if v > 0 else lo))))
            b = struct.pack(fmt, v)
        else:
            b = struct.pack(">f", _single(val)) if not math.isinf(val) or True else b""
        self.uc.mem_write(addr, b)
        return len(b)

    def _qld(self, ea, d, w, i):
        g = self.gqr[i]
        typ, scale = (g >> 16) & 7, (g >> 24) & 0x3F
        scale = scale - 64 if scale & 0x20 else scale
        a, n = self._load(ea, typ, scale)
        b = 1.0 if w else self._load(ea + n, typ, scale)[0]
        self.set_ps(d, a, b)

    def _qst(self, ea, s, w, i):
        g = self.gqr[i]
        typ, scale = g & 7, (g >> 8) & 0x3F
        scale = scale - 64 if scale & 0x20 else scale
        n = self._store(ea, self.ps0(s), typ, scale)
        if not w:
            self._store(ea + n, self.ps1[s], typ, scale)

    def _cmp(self, crf, a, b):
        if math.isnan(a) or math.isnan(b):
            bits = 1
        elif a < b:
            bits = 8
        elif a > b:
            bits = 4
        else:
            bits = 2
        cr = self.uc.reg_read(UC_PPC_REG_CR)
        sh = 28 - 4 * crf
        self.uc.reg_write(UC_PPC_REG_CR, (cr & ~(0xF << sh)) | (bits << sh))

    def step(self, pc, ins):
        """Emulate one instruction; returns True if handled (PC advanced)."""
        op = ins >> 26
        D, A, B, C = (ins >> 21) & 31, (ins >> 16) & 31, (ins >> 11) & 31, (ins >> 6) & 31
        if op in (56, 57, 60, 61):                  # psq_l / psq_lu / psq_st / psq_stu
            w, i = (ins >> 15) & 1, (ins >> 12) & 7
            disp = ins & 0xFFF
            disp = disp - 0x1000 if disp & 0x800 else disp
            ea = ((self.gpr(A) if A or op in (57, 61) else 0) + disp) & 0xFFFFFFFF
            (self._qld if op in (56, 57) else self._qst)(ea, D, w, i)
            if op in (57, 61):
                self.set_gpr(A, ea)
        elif op == 31 and ((ins >> 1) & 0x3FF) in (467, 339):   # mtspr / mfspr
            spr = ((ins >> 16) & 31) | (((ins >> 11) & 31) << 5)
            if not 912 <= spr <= 919:
                return False
            if (ins >> 1) & 0x3FF == 467:
                self.gqr[spr - 912] = self.gpr(D)
            else:
                self.set_gpr(D, self.gqr[spr - 912])
        elif op == 4:
            xo6 = (ins >> 1) & 0x3F
            xo5 = (ins >> 1) & 0x1F
            xo10 = (ins >> 1) & 0x3FF
            if xo6 in (6, 7, 38, 39):                # psq_lx / psq_stx / psq_lux / psq_stux
                w, i = (ins >> 10) & 1, (ins >> 7) & 7
                ea = ((self.gpr(A) if A or xo6 in (38, 39) else 0) + self.gpr(B)) & 0xFFFFFFFF
                (self._qld if xo6 in (6, 38) else self._qst)(ea, D, w, i)
                if xo6 in (38, 39):
                    self.set_gpr(A, ea)
            elif xo10 in (0, 32, 64, 96):            # ps_cmpu0/o0/u1/o1
                crf = D >> 2
                if xo10 in (0, 32):
                    self._cmp(crf, self.ps0(A), self.ps0(B))
                else:
                    self._cmp(crf, self.ps1[A], self.ps1[B])
            elif xo10 in (40, 72, 136, 264):         # neg, mr, nabs, abs
                f = {40: lambda x: -x, 72: lambda x: x, 136: lambda x: -abs(x), 264: abs}[xo10]
                self.set_ps(D, f(self.ps0(B)), f(self.ps1[B]))
            elif xo10 in (528, 560, 592, 624):       # merge00/01/10/11
                a = self.ps0(A) if xo10 in (528, 560) else self.ps1[A]
                b = self.ps0(B) if xo10 in (528, 592) else self.ps1[B]
                self.set_ps(D, a, b)
            elif xo10 == 1014:                       # dcbz_l
                ea = ((self.gpr(A) if A else 0) + self.gpr(B)) & 0xFFFFFFE0
                self.uc.mem_write(ea, bytes(32))
            else:
                a0, a1, b0, b1 = self.ps0(A), self.ps1[A], self.ps0(B), self.ps1[B]
                c0, c1 = self.ps0(C), self.ps1[C]
                def div(x, y):
                    return x / y if y else math.copysign(math.inf, x) if x else math.nan
                ops = {
                    18: lambda: (div(a0, b0), div(a1, b1)),
                    20: lambda: (a0 - b0, a1 - b1),
                    21: lambda: (a0 + b0, a1 + b1),
                    23: lambda: (c0 if a0 >= 0 else b0, c1 if a1 >= 0 else b1),
                    24: lambda: (div(1.0, b0), div(1.0, b1)),
                    25: lambda: (a0 * c0, a1 * c1),
                    26: lambda: (div(1.0, math.sqrt(b0)) if b0 > 0 else math.inf,
                                 div(1.0, math.sqrt(b1)) if b1 > 0 else math.inf),
                    28: lambda: (a0 * c0 - b0, a1 * c1 - b1),
                    29: lambda: (a0 * c0 + b0, a1 * c1 + b1),
                    30: lambda: (-(a0 * c0 - b0), -(a1 * c1 - b1)),
                    31: lambda: (-(a0 * c0 + b0), -(a1 * c1 + b1)),
                    10: lambda: (a0 + b1, c1),
                    11: lambda: (c0, a0 + b1),
                    12: lambda: (a0 * c0, a1 * c0),
                    13: lambda: (a0 * c1, a1 * c1),
                    14: lambda: (a0 * c0 + b0, a1 * c0 + b1),
                    15: lambda: (a0 * c1 + b0, a1 * c1 + b1),
                }
                if xo5 not in ops:
                    return False
                try:
                    r0, r1 = ops[xo5]()
                except (OverflowError, ValueError):
                    r0 = r1 = math.nan
                self.set_ps(D, r0, r1)
        else:
            return False
        self.uc.reg_write(UC_PPC_REG_PC, pc + 4)
        self.count += 1
        return True
