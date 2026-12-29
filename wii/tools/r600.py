#!/usr/bin/env python3
"""Latte (R7xx) shader microcode: decoder and a small interpreter for vertex and pixel shaders.

Used offline to understand the menu's shaders and to prototype the GX2 -> Wii renderer.
Only what GX2 shaders of the menu use is covered.
"""
import math
import struct

CF_NAMES = {0: "NOP", 1: "TEX", 2: "VTX", 3: "VTX_TC", 4: "LOOP_START", 5: "LOOP_END", 6: "LOOP_START_DX10",
            7: "LOOP_START_NO_AL", 8: "LOOP_CONTINUE", 9: "LOOP_BREAK", 10: "JUMP", 11: "PUSH", 12: "PUSH_ELSE",
            13: "ELSE", 14: "POP", 15: "POP_JUMP", 16: "POP_PUSH", 17: "POP_PUSH_ELSE", 18: "CALL", 19: "CALL_FS",
            20: "RETURN", 21: "EMIT_VERTEX", 22: "EMIT_CUT_VERTEX", 23: "CUT_VERTEX", 24: "KILL",
            39: "EXP", 40: "EXP_DONE"}
CF_ALU = {8: "ALU", 9: "ALU_PUSH_BEFORE", 10: "ALU_POP_AFTER", 11: "ALU_POP2_AFTER", 13: "ALU_CONTINUE",
          14: "ALU_BREAK", 15: "ALU_ELSE_AFTER"}
OP2 = {0x00: "ADD", 0x01: "MUL", 0x02: "MUL_IEEE", 0x03: "MAX", 0x04: "MIN", 0x05: "MAX_DX10", 0x06: "MIN_DX10",
       0x08: "SETE", 0x09: "SETGT", 0x0A: "SETGE", 0x0B: "SETNE", 0x0C: "SETE_DX10", 0x0D: "SETGT_DX10",
       0x0E: "SETGE_DX10", 0x0F: "SETNE_DX10", 0x10: "FRACT", 0x11: "TRUNC", 0x12: "CEIL", 0x13: "RNDNE",
       0x14: "FLOOR", 0x15: "MOVA", 0x16: "MOVA_FLOOR", 0x18: "MOVA_INT", 0x19: "MOV", 0x1A: "NOP",
       0x1E: "PRED_SETGT_UINT", 0x1F: "PRED_SETGE_UINT", 0x20: "PRED_SETE", 0x21: "PRED_SETGT",
       0x22: "PRED_SETGE", 0x23: "PRED_SETNE", 0x42: "PRED_SETE_INT", 0x43: "PRED_SETGT_INT",
       0x44: "PRED_SETGE_INT", 0x45: "PRED_SETNE_INT", 0x2C: "KILLE", 0x2D: "KILLGT", 0x2E: "KILLGE", 0x2F: "KILLNE",
       0x30: "AND_INT", 0x31: "OR_INT", 0x32: "XOR_INT", 0x33: "NOT_INT", 0x34: "ADD_INT", 0x35: "SUB_INT",
       0x36: "MAX_INT", 0x37: "MIN_INT", 0x38: "MAX_UINT", 0x39: "MIN_UINT", 0x3A: "SETE_INT",
       0x3B: "SETGT_INT", 0x3C: "SETGE_INT", 0x3D: "SETNE_INT", 0x3E: "SETGT_UINT", 0x3F: "SETGE_UINT",
       0x50: "DOT4", 0x51: "DOT4_IEEE", 0x52: "CUBE", 0x53: "MAX4", 0x60: "MOVA_GPR_INT", 0x61: "EXP_IEEE",
       0x62: "LOG_CLAMPED", 0x63: "LOG_IEEE", 0x64: "RECIP_CLAMPED", 0x65: "RECIP_FF", 0x66: "RECIP_IEEE",
       0x67: "RECIPSQRT_CLAMPED", 0x68: "RECIPSQRT_FF", 0x69: "RECIPSQRT_IEEE", 0x6A: "SQRT_IEEE",
       0x6B: "FLT_TO_INT", 0x6C: "INT_TO_FLT", 0x6D: "UINT_TO_FLT", 0x6E: "SIN", 0x6F: "COS",
       0x70: "ASHR_INT", 0x71: "LSHR_INT", 0x72: "LSHL_INT", 0x73: "MULLO_INT", 0x74: "MULHI_INT",
       0x75: "MULLO_UINT", 0x76: "MULHI_UINT", 0x77: "RECIP_INT", 0x78: "RECIP_UINT", 0x79: "FLT_TO_UINT"}
OP3 = {0x0C: "MUL_LIT", 0x0D: "MUL_LIT_M2", 0x0E: "MUL_LIT_M4", 0x0F: "MUL_LIT_D2", 0x10: "MULADD",
       0x11: "MULADD_M2", 0x12: "MULADD_M4", 0x13: "MULADD_D2", 0x14: "MULADD_IEEE", 0x18: "CNDE",
       0x19: "CNDGT", 0x1A: "CNDGE", 0x1C: "CNDE_INT", 0x1D: "CNDGT_INT", 0x1E: "CNDGE_INT"}
TRANS_ONLY = {"EXP_IEEE", "LOG_CLAMPED", "LOG_IEEE", "RECIP_CLAMPED", "RECIP_FF", "RECIP_IEEE",
              "RECIPSQRT_CLAMPED", "RECIPSQRT_FF", "RECIPSQRT_IEEE", "SQRT_IEEE", "FLT_TO_INT", "INT_TO_FLT",
              "UINT_TO_FLT", "SIN", "COS", "MULLO_INT", "MULHI_INT", "MULLO_UINT", "MULHI_UINT", "RECIP_INT",
              "RECIP_UINT", "FLT_TO_UINT"}
TEX_NAMES = {0x00: "VTX_FETCH", 0x03: "GET_TEXTURE_RESINFO", 0x07: "GET_GRADIENTS_H", 0x08: "GET_GRADIENTS_V",
             0x10: "SAMPLE", 0x11: "SAMPLE_L", 0x12: "SAMPLE_LB", 0x13: "SAMPLE_LZ", 0x14: "SAMPLE_G",
             0x18: "SAMPLE_C", 0x1C: "SAMPLE_C_LZ"}


def f2u(x):
    return struct.unpack("<I", struct.pack("<f", x))[0]


def u2f(u):
    return struct.unpack("<f", struct.pack("<I", u & 0xFFFFFFFF))[0]


class ALU:
    def __init__(self, w0, w1):
        self.w0, self.w1 = w0, w1
        self.last = w0 >> 31
        self.src = []
        self.op3 = ((w1 >> 15) & 7) != 0
        for k, (sel, rel, chan, neg) in enumerate([((w0 >> 0) & 0x1FF, (w0 >> 9) & 1, (w0 >> 10) & 3, (w0 >> 12) & 1),
                                                    ((w0 >> 13) & 0x1FF, (w0 >> 22) & 1, (w0 >> 23) & 3, (w0 >> 25) & 1)]):
            self.src.append([sel, rel, chan, neg, 0])
        self.index_mode = (w0 >> 26) & 7
        self.pred_sel = (w0 >> 29) & 3
        if self.op3:
            self.src.append([w1 & 0x1FF, (w1 >> 9) & 1, (w1 >> 10) & 3, (w1 >> 12) & 1, 0])
            self.inst = (w1 >> 13) & 0x1F
            self.name = OP3.get(self.inst, "OP3_%x" % self.inst)
            self.write = 1
            self.omod = 0
        else:
            self.src[0][4] = w1 & 1
            self.src[1][4] = (w1 >> 1) & 1
            self.write = (w1 >> 4) & 1
            self.omod = (w1 >> 5) & 3
            self.inst = (w1 >> 7) & 0x7FF
            self.name = OP2.get(self.inst, "OP2_%x" % self.inst)
            self.update_pred = (w1 >> 3) & 1
            self.update_exec = (w1 >> 2) & 1
        self.bank_swizzle = (w1 >> 18) & 7
        self.dst = (w1 >> 21) & 0x7F
        self.dst_rel = (w1 >> 28) & 1
        self.chan = (w1 >> 29) & 3
        self.clamp = w1 >> 31
        self.nsrc = 3 if self.op3 else (1 if self.name in ("MOV", "FRACT", "TRUNC", "CEIL", "RNDNE", "FLOOR",
            "MOVA", "MOVA_FLOOR", "MOVA_INT", "EXP_IEEE", "LOG_CLAMPED", "LOG_IEEE", "RECIP_CLAMPED", "RECIP_FF",
            "RECIP_IEEE", "RECIPSQRT_CLAMPED", "RECIPSQRT_FF", "RECIPSQRT_IEEE", "SQRT_IEEE", "FLT_TO_INT",
            "INT_TO_FLT", "UINT_TO_FLT", "SIN", "COS", "NOT_INT", "FLT_TO_UINT", "RECIP_INT", "RECIP_UINT") else 2)
        self.trans = False

    def uses_literal(self):
        return any(s[0] == 253 for s in self.src[:self.nsrc])


def sel_str(s, lit):
    sel, rel, chan, neg, ab = s
    c = "xyzw"[chan]
    if sel < 128:
        t = "R%d" % sel
    elif sel < 160:
        t = "KC0[%d]" % (sel - 128)
    elif sel < 192:
        t = "KC1[%d]" % (sel - 160)
    elif sel == 248:
        return ("-" if neg else "") + "0"
    elif sel == 249:
        return ("-" if neg else "") + "1"
    elif sel == 250:
        return "1i"
    elif sel == 251:
        return "-1i"
    elif sel == 252:
        return ("-" if neg else "") + "0.5"
    elif sel == 253:
        v = lit[chan] if lit else 0
        return ("-" if neg else "") + "%g(0x%08x)" % (u2f(v), v)
    elif sel == 254:
        t = "PV"
    elif sel == 255:
        t = "PS"
    elif sel >= 256:
        t = "C%d" % (sel - 256)
    else:
        t = "?%d" % sel
    if rel:
        t += "[AR]"
    t = t + "." + c if sel != 255 else t
    if ab:
        t = "|%s|" % t
    return ("-" if neg else "") + t


class Shader:
    """Decoded program: CF list with ALU groups and TEX/VTX clauses."""

    def __init__(self, code):
        self.code = code
        self.w = struct.unpack("<%dI" % (len(code) // 4), code[:len(code) // 4 * 4])
        # GX2 shader binaries are little-endian 32-bit words? they are stored big-endian on Cafe
        self.cf = []
        self.decode()

    @classmethod
    def from_be(cls, code):
        words = struct.unpack(">%dI" % (len(code) // 4), code[:len(code) // 4 * 4])
        s = cls.__new__(cls)
        s.code = code
        s.w = words
        s.cf = []
        s.decode()
        return s

    def word(self, i):
        return self.w[i]

    def decode(self):
        i = 0
        while i * 2 + 1 < len(self.w):
            w0, w1 = self.w[i * 2], self.w[i * 2 + 1]
            alu_inst = (w1 >> 26) & 0xF
            inst = (w1 >> 23) & 0x7F
            if (w1 >> 29) & 1 == 0 and alu_inst in CF_ALU and ((w1 >> 28) & 3) in (2, 3):
                pass
            ent = {"idx": i, "w0": w0, "w1": w1}
            # ALU CF instructions have CF_INST in bits 26..29 with bit 29..? On R7xx: ALU when bits[29:28]=2 or 3
            if ((w1 >> 28) & 3) >= 2:
                ent["type"] = "ALU"
                ent["name"] = CF_ALU.get((w1 >> 26) & 0xF, "ALU?%d" % ((w1 >> 26) & 0xF))
                ent["addr"] = w0 & 0x3FFFFF
                ent["count"] = ((w1 >> 18) & 0x7F) + 1
                ent["kcache"] = [((w0 >> 22) & 0xF, (w0 >> 30) & 3, (w1 >> 2) & 0xFF),
                                 ((w0 >> 26) & 0xF, w1 & 3, (w1 >> 10) & 0xFF)]
                ent["groups"] = self.alu_groups(ent["addr"], ent["count"])
                ent["eop"] = 0
            else:
                ent["name"] = CF_NAMES.get(inst, "CF?%d" % inst)
                ent["eop"] = (w1 >> 21) & 1
                if inst in (39, 40):
                    ent["type"] = "EXP"
                    ent["array_base"] = w0 & 0x1FFF
                    ent["exp_type"] = (w0 >> 13) & 3
                    ent["gpr"] = (w0 >> 15) & 0x7F
                    ent["swz"] = [(w1 >> (3 * k)) & 7 for k in range(4)]
                    ent["burst"] = ((w1 >> 17) & 0xF) + 1
                elif inst in (1, 2, 3):
                    ent["type"] = "FETCH"
                    ent["addr"] = w0
                    ent["count"] = (((w1 >> 10) & 7) | (((w1 >> 19) & 1) << 3)) + 1
                    ent["fetches"] = self.fetches(w0, ent["count"])
                else:
                    ent["type"] = "CTRL"
                    ent["addr"] = w0
                    ent["pop"] = w1 & 7
                    ent["cond"] = (w1 >> 8) & 3
            self.cf.append(ent)
            i += 1
            if ent.get("eop"):
                break

    def alu_groups(self, addr, count):
        groups = []
        p = addr * 2
        end = p + count * 2
        while p < end and p + 1 < len(self.w):
            grp = []
            while True:
                a = ALU(self.w[p], self.w[p + 1])
                grp.append(a)
                p += 2
                if a.last or len(grp) >= 5:
                    break
            lit = None
            if any(a.uses_literal() for a in grp):
                lit = self.w[p:p + 4]
                n = max([s[2] for a in grp for s in a.src[:a.nsrc] if s[0] == 253]) + 1
                p += 2 if n <= 2 else 4
            # slot assignment: transcendental-only ops go to the trans unit, then the first
            # instruction per channel takes its vector slot and a repeated channel goes to trans
            used = set()
            for a in grp:
                if a.name in TRANS_ONLY:
                    a.trans = True
            for a in grp:
                if a.trans:
                    continue
                if a.chan in used:
                    a.trans = True
                else:
                    used.add(a.chan)
            groups.append((grp, lit))
        return groups

    def fetches(self, addr, count):
        out = []
        p = addr * 2
        for k in range(count):
            w = self.w[p + 4 * k:p + 4 * k + 4]
            if len(w) < 4:
                break
            f = {"inst": w[0] & 0x1F, "res": (w[0] >> 8) & 0xFF, "src": (w[0] >> 16) & 0x7F,
                 "dst": w[1] & 0x7F, "dsel": [(w[1] >> (9 + 3 * c)) & 7 for c in range(4)],
                 "samp": (w[2] >> 15) & 0x1F, "ssel": [(w[2] >> (20 + 3 * c)) & 7 for c in range(4)],
                 "w": w}
            f["name"] = TEX_NAMES.get(f["inst"], "TEX?%x" % f["inst"])
            out.append(f)
        return out

    def dis(self):
        lines = []
        for e in self.cf:
            if e["type"] == "ALU":
                lines.append("%02d %s addr %d count %d kcache %s" % (e["idx"], e["name"], e["addr"], e["count"], e["kcache"]))
                for g, lit in e["groups"]:
                    for a in g:
                        slot = "t" if a.trans else "xyzw"[a.chan]
                        srcs = ", ".join(sel_str(s, lit) for s in a.src[:a.nsrc])
                        dst = ("R%d.%s" % (a.dst, "xyzw"[a.chan])) if a.write else "____"
                        lines.append("     %s: %-14s %s%s, %s" % (slot, a.name, dst, " (clamp)" if a.clamp else "", srcs))
            elif e["type"] == "EXP":
                lines.append("%02d %s %s%d R%d.%s burst %d" % (e["idx"], e["name"], ["PIX", "POS", "PARAM", "?"][e["exp_type"]],
                             e["array_base"], e["gpr"], "".join("xyzw01?_"[k] for k in e["swz"]), e["burst"]))
            elif e["type"] == "FETCH":
                lines.append("%02d %s addr %d count %d" % (e["idx"], e["name"], e["addr"], e["count"]))
                for f in e["fetches"]:
                    lines.append("     %s R%d.%s, R%d.%s res %d samp %d" % (f["name"], f["dst"], "".join("xyzw01?_"[k] for k in f["dsel"]),
                                 f["src"], "".join("xyzw01?_"[k] for k in f["ssel"]), f["res"], f["samp"]))
            else:
                lines.append("%02d %s addr %d" % (e["idx"], e["name"], e["addr"]))
        return "\n".join(lines)


class Machine:
    """Run a shader for one vertex/pixel. Registers are lists of 4 floats."""

    def __init__(self, sh, consts, kcache=None, sampler=None):
        self.sh = sh
        self.C = consts            # list of [x,y,z,w] (uniform registers)
        self.kc = kcache or {}     # uniform blocks: bank -> list of vec4
        self.sampler = sampler     # fn(res, samp, (u,v,..)) -> [r,g,b,a]
        self.exports = {}

    def src(self, s, lit, R, PV, PS, ar, kc):
        sel, rel, chan, neg, ab = s
        if sel < 128:
            v = R[sel + (ar if rel else 0)][chan]
        elif sel < 192:
            bank = 0 if sel < 160 else 1
            idx = (sel - 128) & 31
            b, mode, addr = kc[bank]
            v = self.kc.get(b, [])
            row = addr * 16 + idx + (ar if rel else 0)
            v = v[row][chan] if row < len(v) else 0.0
        elif sel == 248:
            v = 0.0
        elif sel == 249:
            v = 1.0
        elif sel == 250:
            v = u2f(1)
        elif sel == 251:
            v = u2f(0xFFFFFFFF)
        elif sel == 252:
            v = 0.5
        elif sel == 253:
            v = u2f(lit[chan])
        elif sel == 254:
            v = PV[chan]
        elif sel == 255:
            v = PS
        elif sel >= 256:
            i = sel - 256 + (ar if rel else 0)
            v = self.C[i][chan] if i < len(self.C) else 0.0
        else:
            v = 0.0
        if ab:
            v = abs(v)
        if neg:
            v = -v
        return v

    def run(self, R):
        ar = 0
        for e in self.sh.cf:
            if e["type"] == "ALU":
                for grp, lit in e["groups"]:
                    PVn = [0.0] * 4
                    PSn = 0.0
                    writes = []
                    dot = None
                    vals = {}
                    for a in grp:
                        s = [self.src(x, lit, R, self.PV, self.PS, ar, e["kcache"]) for x in a.src[:a.nsrc]]
                        vals[id(a)] = s
                    # DOT4 across the vector slots
                    d4 = [a for a in grp if a.name in ("DOT4", "DOT4_IEEE") and not a.trans]
                    if d4:
                        dot = sum(vals[id(a)][0] * vals[id(a)][1] for a in d4)
                    for a in grp:
                        s = vals[id(a)]
                        r = self.op(a, s, dot)
                        if a.name in ("MOVA", "MOVA_FLOOR", "MOVA_INT"):
                            ar = int(math.floor(s[0])) if a.name != "MOVA_INT" else f2u(s[0])
                        if a.omod == 1: r *= 2
                        elif a.omod == 2: r *= 4
                        elif a.omod == 3: r /= 2
                        if a.clamp:
                            r = min(1.0, max(0.0, r)) if not math.isnan(r) else 0.0
                        if a.trans:
                            PSn = r
                        else:
                            PVn[a.chan] = r
                        if a.write:
                            writes.append((a.dst + (ar if a.dst_rel else 0), a.chan, r))
                    for d, c, r in writes:
                        R[d][c] = r
                    self.PV, self.PS = PVn, PSn
            elif e["type"] == "EXP":
                for k in range(e["burst"]):
                    g = R[e["gpr"] + k]
                    v = [([g[0], g[1], g[2], g[3], 0.0, 1.0, 0.0, 0.0][sw]) for sw in e["swz"]]
                    self.exports[(e["exp_type"], e["array_base"] + k)] = v
            elif e["type"] == "FETCH":
                for f in e["fetches"]:
                    if f["name"].startswith("SAMPLE") and self.sampler:
                        src = R[f["src"]]
                        coord = [([src[0], src[1], src[2], src[3], 0, 1, 0, 0][x]) for x in f["ssel"]]
                        col = self.sampler(f["res"], f["samp"], coord)
                        for c in range(4):
                            sw = f["dsel"][c]
                            if sw == 7:
                                continue
                            R[f["dst"]][c] = [col[0], col[1], col[2], col[3], 0.0, 1.0, 0, 0][sw]
            if e.get("eop"):
                break
        return self.exports

    PV = [0.0] * 4
    PS = 0.0

    def op(self, a, s, dot):
        n = a.name
        x = s[0] if s else 0.0
        y = s[1] if len(s) > 1 else 0.0
        z = s[2] if len(s) > 2 else 0.0
        try:
            if n in ("ADD",): return x + y
            if n in ("MUL", "MUL_IEEE"): return (x * y) if (x and y) or n == "MUL_IEEE" else 0.0
            if n in ("MAX", "MAX_DX10"): return max(x, y)
            if n in ("MIN", "MIN_DX10"): return min(x, y)
            if n == "MOV": return x
            if n in ("DOT4", "DOT4_IEEE"): return dot
            if n.startswith("MULADD"):
                r = x * y + z
                return {"MULADD_M2": r * 2, "MULADD_M4": r * 4, "MULADD_D2": r / 2}.get(n, r)
            if n == "FRACT": return x - math.floor(x)
            if n == "FLOOR": return float(math.floor(x))
            if n == "CEIL": return float(math.ceil(x))
            if n == "TRUNC": return float(math.trunc(x))
            if n == "RNDNE": return float(round(x))
            if n in ("RECIP_IEEE", "RECIP_CLAMPED", "RECIP_FF"): return 1.0 / x if x else (math.inf if n == "RECIP_IEEE" else 3.4e38)
            if n in ("RECIPSQRT_IEEE", "RECIPSQRT_CLAMPED", "RECIPSQRT_FF"): return 1.0 / math.sqrt(x) if x > 0 else 3.4e38
            if n == "SQRT_IEEE": return math.sqrt(x) if x > 0 else 0.0
            if n == "EXP_IEEE": return 2.0 ** x
            if n in ("LOG_IEEE", "LOG_CLAMPED"): return math.log2(x) if x > 0 else -3.4e38
            if n == "SIN": return math.sin(x * 2 * math.pi) if abs(x) < 1e6 else 0.0
            if n == "COS": return math.cos(x * 2 * math.pi) if abs(x) < 1e6 else 0.0
            if n == "SETGT" or n == "SETGT_DX10": return 1.0 if x > y else 0.0
            if n == "SETGE" or n == "SETGE_DX10": return 1.0 if x >= y else 0.0
            if n == "SETE" or n == "SETE_DX10": return 1.0 if x == y else 0.0
            if n == "SETNE" or n == "SETNE_DX10": return 1.0 if x != y else 0.0
            if n == "CNDE": return y if x == 0 else z
            if n == "CNDGT": return y if x > 0 else z
            if n == "CNDGE": return y if x >= 0 else z
            if n in ("MOVA", "MOVA_FLOOR", "MOVA_INT", "NOP"): return x
            if n == "FLT_TO_INT": return u2f(int(x) & 0xFFFFFFFF)
            if n == "INT_TO_FLT": return float(struct.unpack("<i", struct.pack("<f", x))[0])
            if n == "UINT_TO_FLT": return float(f2u(x))
            if n.startswith("KILL"): return 0.0
        except (OverflowError, ValueError, ZeroDivisionError):
            return 0.0
        return 0.0


if __name__ == "__main__":
    import sys
    data = open(sys.argv[1], "rb").read()
    print(Shader(data).dis())
