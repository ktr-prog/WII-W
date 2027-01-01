#!/usr/bin/env python3
"""Reader for AAMP v1 parameter files (agl environment: .baglenv, .bagldof, .baglblm, .bgenv ...).

Records are packed without alignment: u32 size, u32 type, u32 name hash (CRC32), data. Objects
and lists are records too; this reader walks the file and lists every parameter record with the
values decoded, grouped under the last "name" string seen, so light/fog colours can be read
straight from the menu's own data.

Usage: aamp1.py FILE.baglenv"""
import struct
import sys
import zlib

# parameter types (AAMP): 0 bool, 1 f32, 2 int, 3 vec2, 4 vec3, 5 vec4, 6 color, 7 string32,
# 8 string64, 20 string256 ...
SIZES = {0: 4, 1: 4, 2: 4, 3: 8, 4: 12, 5: 16, 6: 16, 7: 32, 8: 64, 20: 256}
NAMES = ["name", "group", "color", "intensity", "enable", "direction", "dir", "pos", "position", "type",
         "sky_color", "ground_color", "fog_color", "start", "end", "near", "far", "density", "range",
         "hemi_color", "amb_color", "ambient", "diffuse", "specular", "power", "lut_name", "rotate",
         "scale", "rim_color", "rim_width", "rim_power", "angle", "radius", "distance", "y_start", "y_end",
         "color0", "color1", "color2", "sky", "ground", "priority", "calc_type", "view_coord", "dir_rad",
         "Color", "Intensity", "DiffuseColor", "SpecularColor", "Direction", "SkyColor", "GroundColor",
         "Start", "End", "BacksideColor", "BackColor"]
HASH = {zlib.crc32(n.encode()) & 0xFFFFFFFF: n for n in NAMES}


def records(d):
    o = 0
    n = len(d)
    while o + 12 <= n:
        size, typ, h = struct.unpack_from("<III", d, o)
        if typ in SIZES and size == 12 + SIZES[typ] and o + size <= n:
            yield o, typ, h, d[o + 12:o + size]
            o += size
        else:
            o += 1


def value(typ, b):
    if typ == 0:
        return bool(struct.unpack("<I", b)[0])
    if typ == 1:
        return round(struct.unpack("<f", b)[0], 4)
    if typ == 2:
        return struct.unpack("<i", b)[0]
    if typ in (3, 4, 5, 6):
        return tuple(round(x, 4) for x in struct.unpack("<%df" % (len(b) // 4), b))
    return b.split(b"\0")[0].decode("ascii", "replace")


def dump(d):
    group = "-"
    out = []
    for o, typ, h, b in records(d):
        v = value(typ, b)
        name = HASH.get(h, "%08x" % h)
        if typ in (7, 8, 20) and name in ("name", "5e237e06") and v:
            group = v
        out.append((group, name, v))
    return out


if __name__ == "__main__":
    for g, n, v in dump(open(sys.argv[1], "rb").read()):
        print("%-28s %-14s %s" % (g, n, v))
