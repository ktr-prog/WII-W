#!/usr/bin/env python3
"""Check a Wii U Mii (FFLStoreData, 0x60 bytes) against the value ranges of version 3 store data.

Usage: ffl_check.py act_mii.bin   (the harness writes /tmp/simdump/act_mii.bin)
Development aid for the account Mii that act.c converts from the Wii's RFL_DB.dat.
"""
import sys


def bits(data, off, nbytes, lsb, n):
    v = int.from_bytes(data[off:off + nbytes], "little")
    return (v >> lsb) & ((1 << n) - 1)


def crc16(data):
    c = 0
    for b in data:
        c ^= b << 8
        for _ in range(8):
            c = ((c << 1) ^ 0x1021) if c & 0x8000 else c << 1
            c &= 0xFFFF
    return c


# name, offset, bytes, lsb, bits, highest valid value
FIELDS = [
    ("gender", 0x18, 2, 0, 1, 1), ("birth_month", 0x18, 2, 1, 4, 12), ("birth_day", 0x18, 2, 5, 5, 31),
    ("fav_color", 0x18, 2, 10, 4, 11),
    ("height", 0x2E, 1, 0, 8, 127), ("build", 0x2F, 1, 0, 8, 127),
    ("face_type", 0x30, 1, 1, 4, 11), ("skin_color", 0x30, 1, 5, 3, 6),
    ("wrinkles", 0x31, 1, 0, 4, 11), ("makeup", 0x31, 1, 4, 4, 11),
    ("hair_type", 0x32, 1, 0, 8, 131), ("hair_color", 0x33, 1, 0, 3, 7),
    ("eye_type", 0x34, 4, 0, 6, 59), ("eye_color", 0x34, 4, 6, 3, 5), ("eye_scale", 0x34, 4, 9, 4, 7),
    ("eye_aspect", 0x34, 4, 13, 3, 6), ("eye_rotate", 0x34, 4, 16, 5, 7), ("eye_x", 0x34, 4, 21, 4, 12),
    ("eye_y", 0x34, 4, 25, 5, 18),
    ("brow_type", 0x38, 4, 0, 5, 24), ("brow_color", 0x38, 4, 5, 3, 7), ("brow_scale", 0x38, 4, 8, 4, 8),
    ("brow_aspect", 0x38, 4, 12, 3, 6), ("brow_rotate", 0x38, 4, 16, 4, 11), ("brow_x", 0x38, 4, 21, 4, 12),
    ("brow_y", 0x38, 4, 25, 5, 18),
    ("nose_type", 0x3C, 2, 0, 5, 17), ("nose_scale", 0x3C, 2, 5, 4, 8), ("nose_y", 0x3C, 2, 9, 5, 18),
    ("mouth_type", 0x3E, 2, 0, 6, 35), ("mouth_color", 0x3E, 2, 6, 3, 4), ("mouth_scale", 0x3E, 2, 9, 4, 8),
    ("mouth_aspect", 0x3E, 2, 13, 3, 6), ("mouth_y", 0x40, 2, 0, 5, 18), ("mustache_type", 0x40, 2, 5, 3, 5),
    ("beard_type", 0x42, 2, 0, 3, 5), ("beard_color", 0x42, 2, 3, 3, 7), ("mustache_scale", 0x42, 2, 6, 4, 8),
    ("mustache_y", 0x42, 2, 10, 5, 16),
    ("glass_type", 0x44, 2, 0, 4, 8), ("glass_color", 0x44, 2, 4, 3, 5), ("glass_scale", 0x44, 2, 7, 4, 7),
    ("glass_y", 0x44, 2, 11, 5, 20),
    ("mole", 0x46, 2, 0, 1, 1), ("mole_scale", 0x46, 2, 1, 4, 8), ("mole_x", 0x46, 2, 5, 5, 16),
    ("mole_y", 0x46, 2, 10, 5, 30),
]


def main():
    d = open(sys.argv[1], "rb").read()
    ok = True
    if len(d) != 0x60:
        print("size", len(d), "!= 0x60")
        return 1
    if d[0] != 3:
        print("version", d[0], "!= 3"); ok = False
    want = crc16(d[:0x5E])
    have = int.from_bytes(d[0x5E:0x60], "big")
    print(f"crc {have:04x} (computed {want:04x})")
    ok &= want == have
    name = d[0x1A:0x2E].decode("utf-16-le").rstrip("\0")
    print("name", repr(name))
    if not name:
        ok = False
    if not d[0x0C] & 0x80:
        print("Mii id: special flag set (normal Miis have the top bit set)")
    for f in FIELDS:
        v = bits(d, f[1], f[2], f[3], f[4])
        bad = v > f[5] or (f[0] in ("birth_month", "birth_day") and v == 0 and bits(d, 0x18, 2, 1, 4) + bits(d, 0x18, 2, 5, 5))
        print(f"{f[0]:15s}{v:4d}{'  OUT OF RANGE' if bad else ''}")
        ok &= not bad
    print("OK" if ok else "INVALID")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
