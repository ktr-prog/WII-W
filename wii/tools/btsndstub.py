#!/usr/bin/env python3
"""Replace the app-launch jingle (Common/Sound/Men/bootSound.btsnd) with a short silent clip.
The menu only hands it to AXSetUpTransitionAudio when an app is launched, which the Wii port
never does, but it keeps the whole file (1.8 MB) loaded in the resource heap.
usage: btsndstub.py <file>"""
import struct, sys
p = sys.argv[1]
fmt = struct.unpack(">I", open(p, "rb").read(4))[0]
open(p, "wb").write(struct.pack(">II", fmt, 0) + bytes(0x400))
print(p, "->", 8 + 0x400, "bytes")
