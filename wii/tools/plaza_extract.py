#!/usr/bin/env python3
"""Models for the Wii-native plaza, from your own Wii U Menu dump.

Usage: plaza_extract.py MENU_CONTENT_DIR SD_ROOT
  MENU_CONTENT_DIR: .../mlc01/sys/title/00050010/10040x00/content (Common/Package/Men2.pack)
  SD_ROOT: the SD card (or a folder to copy to it); files go to SD_ROOT/wiiu/plaza/
"""
import os
import sys
import tempfile

sys.path.insert(0, os.path.dirname(__file__))
from nintendo_fmt import Sarc, yaz0_decompress  # noqa: E402
import bfres2wii  # noqa: E402
from bfres2wii import convert  # noqa: E402
import plaza_light  # noqa: E402
bfres2wii.LIGHT = plaza_light.light   # the original gsys_default lighting, baked per vertex

MODELS = ("LoungeFloor", "LoungeVR", "Cube00", "Cube01")


def main(content, sd):
    pack = os.path.join(content, "Common", "Package", "Men2.pack")
    raw = open(pack, "rb").read()
    arc = Sarc(yaz0_decompress(raw) if raw[:4] == b"Yaz0" else raw)
    out = os.path.join(sd, "wiiu", "plaza")
    with tempfile.TemporaryDirectory() as tmp:
        for name, data, _ in arc.files:
            base = os.path.splitext(os.path.basename(name or ""))[0]
            if name and name.startswith("Common/Model/") and base in MODELS:
                p = os.path.join(tmp, base + ".szs")
                open(p, "wb").write(data)
                print(base)
                convert(p, out)
    print("written to", out)


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2])
