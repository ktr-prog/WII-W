"""Keep the menu's packs small: files the menu loads on demand move out of Men.pack/Men2.pack
into the content folder (the menu finds them there), so the packs no longer sit in memory.
Files the menu expects to be preloaded from a pack (tools/pack_keep.txt) stay inside.
Usage: packsplit.py <content dir with converted packs>"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import nintendo_fmt as n

content = sys.argv[1]
keep = {}
for l in open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "pack_keep.txt")):
    p = l.split(None, 1)
    if len(p) == 2: keep.setdefault(p[0], set()).add(p[1].strip())
for pack in ("Men", "Men2"):
    path = os.path.join(content, "Common", "Package", pack + ".pack")
    d = open(path, "rb").read()
    raw = n.yaz0_decompress(d) if d[:4] == b"Yaz0" else d
    s = n.Sarc(raw)
    stay, moved = [], 0
    for f in s.files:
        if f[0] in keep.get(pack, ()): stay.append(f); continue
        out = os.path.join(content, f[0])
        os.makedirs(os.path.dirname(out), exist_ok=True)
        open(out, "wb").write(f[1]); moved += len(f[1])
    if len(stay) == len(s.files): continue
    s.files = stay
    open(path, "wb").write(s.build())
    print(f"{pack}.pack: {len(stay)} files stay ({sum(len(f[1]) for f in stay) >> 10} KB), {moved >> 10} KB moved out")
