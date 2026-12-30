#!/usr/bin/env python3
"""Make a stub of a message archive (AllMessage.szs): same SARC tree and file names, but every MSBT
holds no messages. The runtime serves it for the languages that are not selected, so only one
language's text (about 1.7 MB) sits in memory instead of eight (14 MB).

Usage: msgstub.py <AllMessage.szs> <out.szs>
"""
import struct
import sys
import os

sys.path.insert(0, os.path.dirname(__file__))
from nintendo_fmt import Sarc, yaz0_decompress, yaz0_compress


def section(magic, data):
    out = magic + struct.pack(">I", len(data)) + bytes(8) + data
    return out + b"\xab" * ((-len(out)) % 16)


def empty_msbt(orig):
    enc_ver = orig[0x0c:0x0e]
    body = section(b"LBL1", struct.pack(">III", 1, 0, 0x0c)) + section(b"ATR1", struct.pack(">II", 0, 0)) + \
        section(b"TXT2", struct.pack(">I", 0))
    hdr = b"MsgStdBn" + b"\xfe\xff" + b"\0\0" + enc_ver + struct.pack(">HHI", 3, 0, 0x20 + len(body)) + bytes(10)
    return hdr + body


def stub(data):
    s = Sarc(data)
    for f in s.files:
        d = f[1]
        if d[:4] == b"SARC":
            f[1] = stub(d)
        elif d[:8] == b"MsgStdBn":
            f[1] = empty_msbt(d)
    # empty files need no large alignment: the original's (up to 8 KB per file) made the
    # stub 585 KB unpacked, loaded once per unused language
    s.align = {h: min(v, 0x80) for h, v in s.align.items()}
    return s.build()


def main():
    d = open(sys.argv[1], "rb").read()
    al = struct.unpack(">I", d[8:12])[0]
    out = yaz0_compress(stub(yaz0_decompress(d)), align=al)
    open(sys.argv[2], "wb").write(out)
    print(f"{sys.argv[1]}: stub {len(out)} bytes, {len(yaz0_decompress(out))} unpacked")


if __name__ == "__main__":
    main()
