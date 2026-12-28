"""Readers/writers for the Wii U container formats the menu uses: Yaz0, SARC, BFLIM."""
import struct


def yaz0_decompress(d):
    if d[:4] != b"Yaz0":
        return d
    size = struct.unpack(">I", d[4:8])[0]
    out = bytearray(size)
    src, dst = 16, 0
    while dst < size:
        code = d[src]; src += 1
        for bit in range(8):
            if dst >= size:
                break
            if code & (0x80 >> bit):
                out[dst] = d[src]; src += 1; dst += 1
            else:
                b1, b2 = d[src], d[src + 1]; src += 2
                dist = ((b1 & 0x0F) << 8 | b2) + 1
                n = b1 >> 4
                if n == 0:
                    n = d[src] + 0x12; src += 1
                else:
                    n += 2
                for _ in range(n):
                    out[dst] = out[dst - dist]; dst += 1
    return bytes(out)


def yaz0_compress(d, level=1, align=0):
    """Greedy LZ with a hash table of recent positions (fast, good enough).
    align: the header's alignment field (the Wii U uses it for the decompression buffer)."""
    out = bytearray(b"Yaz0" + struct.pack(">II", len(d), align) + bytes(4))
    n = len(d)
    table = {}
    pos = 0
    while pos < n:
        code_at = len(out); out.append(0); code = 0
        for bit in range(8):
            if pos >= n:
                break
            best_len, best_dist = 0, 0
            if pos + 3 <= n:
                key = d[pos:pos + 3]
                cands = table.get(key)
                if cands:
                    for c in reversed(cands[-16:]):
                        dist = pos - c
                        if dist > 0x1000:
                            continue
                        l = 3
                        mx = min(0x111, n - pos)
                        while l < mx and d[c + l] == d[pos + l]:
                            l += 1
                        if l > best_len:
                            best_len, best_dist = l, dist
                            if l == mx:
                                break
            if best_len >= 3:
                dd = best_dist - 1
                if best_len >= 0x12:
                    out += bytes([dd >> 8, dd & 0xFF, best_len - 0x12])
                else:
                    out += bytes([((best_len - 2) << 4) | (dd >> 8), dd & 0xFF])
                for k in range(best_len):
                    if pos + k + 3 <= n:
                        table.setdefault(d[pos + k:pos + k + 3], []).append(pos + k)
                pos += best_len
            else:
                code |= 0x80 >> bit
                out.append(d[pos])
                if pos + 3 <= n:
                    table.setdefault(d[pos:pos + 3], []).append(pos)
                pos += 1
        out[code_at] = code
    return bytes(out)


class Sarc:
    def __init__(self, d):
        assert d[:4] == b"SARC", d[:4]
        self.bom = d[6:8]
        e = ">" if self.bom == b"\xfe\xff" else "<"
        self.e = e
        hlen, bom, size, doff, ver = struct.unpack(e + "HHIIH", d[4:18])
        cnt, self.hashkey = struct.unpack(e + "HI", d[0x14 + 6:0x14 + 12])
        ents = [struct.unpack(e + "IIII", d[0x20 + 16 * i:0x30 + 16 * i]) for i in range(cnt)]
        no = 0x20 + 16 * cnt + 8
        self.files = []
        self.doff = doff
        self.align = {}          # per file: alignment of its original absolute offset (kept on rebuild)
        for h, attr, s, en in ents:
            a = doff + s
            self.align[h] = max(4, min((a & -a) if a else 0x2000, 0x2000))
            name = None
            if attr & 0x01000000:
                o = no + (attr & 0xFFFF) * 4
                name = d[o:d.index(b"\0", o)].decode()
            self.files.append([name, d[doff + s:doff + en], h])

    @staticmethod
    def _align_for(name, data):
        if data[:4] in (b"Yaz0",):
            return 0x80
        ext = (name or "").rsplit(".", 1)[-1].lower()
        return {"bflim": 0x2000, "gtx": 0x2000, "bfres": 0x2000, "gsh": 0x2000, "bflan": 0x4, "bflyt": 0x4,
                "szs": 0x80, "sarc": 0x80, "bffnt": 0x2000, "bntx": 0x1000}.get(ext, 0x80)

    def build(self):
        e = self.e
        files = sorted(self.files, key=lambda f: f[2])
        names = b""
        name_off = []
        for n, data, h in files:
            name_off.append(len(names) // 4)
            nb = n.encode() + b"\0"
            nb += b"\0" * ((-len(nb)) % 4)
            names += nb
        sfat = b"SFAT" + struct.pack(e + "HHI", 12, len(files), self.hashkey)
        datas = b""
        entries = b""
        hdr_len = 0x14 + 12 + 16 * len(files) + 8 + len(names)
        al_of = lambda f: self.align.get(f[2]) or self._align_for(f[0], f[1])
        doff = getattr(self, "doff", 0)
        if doff < hdr_len:
            first = al_of(files[0]) if files else 0x80
            doff = (hdr_len + first - 1) // first * first
        for i, (n, data, h) in enumerate(files):
            al = al_of((n, data, h))
            pad = (-(doff + len(datas))) % al
            datas += b"\0" * pad
            s = len(datas)
            datas += data
            entries += struct.pack(e + "IIII", h, 0x01000000 | name_off[i], s, len(datas))
        sfnt = b"SFNT" + struct.pack(e + "HH", 8, 0) + names
        head_rest = sfat + entries + sfnt
        hdr = b"SARC" + struct.pack(e + "HHIIHH", 0x14, 0xFEFF, doff + len(datas), doff, 0x100, 0)
        blob = hdr + head_rest
        blob += b"\0" * (doff - len(blob))
        return blob + datas


def bflim_info(d):
    """BFLIM: image data, then FLIM header + imag block at the end."""
    e = ">" if d[-0x28 + 4:-0x28 + 6] == b"\xfe\xff" else "<"
    flim = d[-0x28:]
    assert flim[:4] == b"FLIM", flim[:4]
    imag = flim[0x14:]
    assert imag[:4] == b"imag"
    w, h, align, fmt, tilemode_swz, size = struct.unpack(e + "HHHBBI", imag[8:20])
    return {"w": w, "h": h, "align": align, "fmt": fmt, "tile": tilemode_swz & 0x1F, "swz": tilemode_swz >> 5,
            "size": size, "endian": e}
