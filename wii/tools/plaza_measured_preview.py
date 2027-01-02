"""PC preview from the measured original camera, lit with the original light map values
(env.baglenv / env.bagllmap, see docs/plans/wii-native-plaza.md)."""
import sys
sys.path.insert(0, '/home/claude/wii-w/wii/tools')
import numpy as np
import plaza_preview as P
from PIL import Image
P.W, P.H = 640, 360
models = {n: P.convert('/tmp/origmodel/%s.szs' % n, '/tmp/wplaza') for n in ("LoungeVR", "LoungeFloor", "Cube00")}
# Mii body: LoungeMii state 0 = Wait00_l (state table 0x80b643f4), frame-0 pose; MaleBody (test Mii)
import bfres2wii as BW
BW.ANIM, BW.ANIM_FILE, BW.ONLY_MODELS = "Wait00_l", "/tmp/origmodel/MiiAnim.szs", {"MaleBody"}
models["MaleBody"] = P.convert('/tmp/origmodel/MiiBodyMiddle.szs', '/tmp/wplaza')
BW.ANIM = BW.ANIM_FILE = BW.ONLY_MODELS = None
# LoungeMii positions measured in the harness (vtable 0x80aa20cc, position at +4), scale 1.
# Facing: not measured yet (drawn facing +z).
# 12-Mii run (hit 400, about frame 120): 2 of 12 LoungeMiis active, spawn -> walk target (+0x290):
# (328.313, 0, -499.255) -> (292.076, 0, -166.767); (264.039, 0, -450.930) -> (245.894, 0, -187.114).
# Drawn at their walk targets; the other 10 had not come in by then.
MIIS = [(292.076, 0, -166.767), (245.894, 0, -187.114)]
# camera zoom levels: menu table 0x80aa3680, 5 entries of (target z offset, target y, pitch deg,
# yaw per target x, distance, fovy); camera = target + rotX(-pitch) rotY(-k*x) (0, 0, distance)
# (0x8059b5f0..0x8059b630, sead Quat::setRPY). Pan centre (0,0,0) as measured for the final level.
LEVELS = [(0, 438.9, -19.2, 0, 1560, 15), (40, 14, 30, 0, 1950, 10), (-10, 7, 23, 0.025, 1400, 10),
          (0, 18, 22.5, 0.02, 600, 10), (0, 16.8, 20, 0.03, 230, 10)]
lvl = int(sys.argv[2]) if len(sys.argv) > 2 else 4
dz, ty, pitch, _, dist, fovy = LEVELS[lvl if lvl < 5 else 4]
import math
tgt = (0, ty, dz)
if lvl == 9:   # inspection view (not an original camera): level-4 angle, distance 60, aimed at the first Mii
    dz, ty, pitch, dist, fovy = 0, 7, 20, 60, 30
    tgt = (268.985, ty, -176.94)
    eye = (tgt[0], ty + dist * math.sin(math.radians(pitch)), tgt[2] + dist * math.cos(math.radians(pitch)))
if lvl != 9:
    eye = (0, ty + dist * math.sin(math.radians(pitch)), dz + dist * math.cos(math.radians(pitch)))
view = P.look_at(eye, tgt, (0, 1, 0))
proj = P.perspective(float(fovy), 16 / 9, 10, 100000)

def matkw(s):
    """draw options from the shape's FMAT (bfres2wii.material_info): render state and shader params.
    Only the render state and the texture SRT are applied. Colours (albedo_tex_color, emission_color *
    emission_intensity) and transparency wait for the shader binary: applying them by name guess
    overexposed the floor, so they stay off until the combination is read from the shader."""
    m = s.get("mat")
    if not m: return {}
    p = m["params"]
    kw = {"zwrite": m["zwrite"], "alpha_blend": m["blend"] == "alpha", "additive": m["blend"] == "add",
          "uvrot": p.get("tex_mtx0", (0,) * 6)[3]}
    return kw

import plaza_light as PL

def lit(s, model=np.eye(4)):
    """vertex colour x the original gsys_default lighting (plaza_light.py) for world normals"""
    s = dict(s)
    n = s["nrm"] @ model[:3, :3].T
    s["col"] = np.c_[s["col"][:, :3] * PL.light(n), s["col"][:, 3]]
    return s

r = P.Raster((0.5, 0.5, 0.5))
for name in ("LoungeVR", "LoungeFloor"):
    shapes, texs = models[name]
    for s in shapes:
        tex = texs[s["tex"]][1] if s["tex"] >= 0 else None
        kw = matkw(s)
        if name == "LoungeVR": kw["zwrite"] = False     # sky as background: its placement is not measured yet
        r.draw(lit(s), tex, proj @ view, np.eye(4), unlit=True, **kw)
# cube: skeleton rest pose from Cube00.szs (locator1 at y 54.2: the cube floats), rigid bones baked
# cube slots: diorama controller +0x330, 11 x vec3, read by 0x805ac668 for LoungeCube (measured)
SLOTS = [(0, 0, 0), (-45.965, 0, 174.651), (-129.570, 0, 131.634), (-189.733, 0, -9.420),
         (-129.570, 0, -131.634), (-45.965, 0, -174.651), (45.965, 0, -174.651), (129.570, 0, -131.634),
         (189.733, 0, -9.420), (129.570, 0, 131.634), (45.965, 0, 174.651)]
shapes, texs = models["Cube00"]
for x, y, z in SLOTS:                      # rotation and float height: not measured yet (identity, y as measured)
    m = P.model_mtx(x, y, z, 0.0, 1.0)
    # opaque first, then translucent by gsys_priority (FMAT render info); decals on the floor first
    for s in sorted(shapes, key=lambda s: (s["mat"]["mode"] == 3, not s["name"].startswith(("shadow", "caustics")))):
        tex = texs[s["tex"]][1] if s["tex"] >= 0 else None
        r.draw(lit(s, m), tex, proj @ view @ m, m, unlit=True, **matkw(s))
shapes, texs = models["MaleBody"]
for x, y, z in MIIS:
    m = np.eye(4); m[:3, 3] = (x, y, z)
    for s in shapes:
        tex = texs[s["tex"]][1] if s["tex"] >= 0 else None
        r.draw(lit(s, m), tex, proj @ view @ m, m, unlit=True, **matkw(s))

# fog: Env Fog_00 / zoom-level table 0x80aa3604: linear, start 2160, end 2610 (level 0: -1000..2060), white
fs, fe = (-1000, 2060) if lvl == 0 else (2160, 2610)
A, B = proj[2, 2], proj[2, 3]
dpt = np.where(np.isfinite(r.z), B / (r.z + A), 1e9)
f = np.clip((dpt - fs) / (fe - fs), 0, 1)[..., None]
r.col = r.col * (1 - f) + f
Image.fromarray((np.clip(r.col, 0, 1) * 255).astype(np.uint8)).save(sys.argv[1])
