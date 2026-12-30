#!/usr/bin/env python3
"""Strip unused shader code (sharcstrip, shader_keep.txt) from the shader archives inside a
SARC .szs (e.g. SeadResource/AglRoot/agl_resource_cafe.szs).
usage: szsshader.py in.szs out.szs"""
import os, struct, sys
sys.path.insert(0, os.path.dirname(__file__))
import sharcstrip
from nintendo_fmt import Sarc, yaz0_decompress, yaz0_compress
keep = sharcstrip.load_keep(os.path.join(os.path.dirname(__file__), "shader_keep.txt"))
raw = open(sys.argv[1], "rb").read()
s = Sarc(yaz0_decompress(raw))
for f in s.files:
    if f[1][:4] == b"BAHS":
        n = len(f[1]); f[1] = sharcstrip.strip(f[1], keep); print(f[0], n, "->", len(f[1]))
out = s.build()
open(sys.argv[2], "wb").write(yaz0_compress(out, align=struct.unpack(">I", raw[8:12])[0]))
print(len(yaz0_decompress(raw)), "->", len(out))
