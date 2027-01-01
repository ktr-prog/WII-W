"""PC preview from the measured original camera, lit with the original light map values
(env.baglenv / env.bagllmap, see docs/plans/wii-native-plaza.md)."""
import sys
sys.path.insert(0, '/home/claude/wii-w/wii/tools')
import numpy as np
import plaza_preview as P
from PIL import Image
P.W, P.H = 640, 360
models = {n: P.convert('/tmp/origmodel/%s.szs' % n, '/tmp/wplaza') for n in ("LoungeVR", "LoungeFloor", "Cube00")}
# camera zoom levels: menu table 0x80aa3680, 5 entries of (target z offset, target y, pitch deg,
# yaw per target x, distance, fovy); camera = target + rotX(-pitch) rotY(-k*x) (0, 0, distance)
# (0x8059b5f0..0x8059b630, sead Quat::setRPY). Pan centre (0,0,0) as measured for the final level.
LEVELS = [(0, 438.9, -19.2, 0, 1560, 15), (40, 14, 30, 0, 1950, 10), (-10, 7, 23, 0.025, 1400, 10),
          (0, 18, 22.5, 0.02, 600, 10), (0, 16.8, 20, 0.03, 230, 10)]
lvl = int(sys.argv[2]) if len(sys.argv) > 2 else 4
dz, ty, pitch, _, dist, fovy = LEVELS[lvl]
import math
tgt = (0, ty, dz)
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

def nrm(v): v = np.asarray(v, float); return v / np.linalg.norm(v)
# light map Field_Diff_00 (floor): (light colour * intensity, effect, pow, lut)
FIELD = [((1.0, 1.0, 1.0), 1.0, nrm((0.5, -0.7071, -0.5)), 1.15, 0.344, "Lambert"),          # Field_DirLgt_00
         ((0.5922, 0.8314, 1.0), 1.0, nrm((-0.6765, 0.291, 0.6765)), 1.0, 2.156, "Half"),     # Field_DirLgt_01
         ((0.5294, 0.7451, 0.6706), 1.272, nrm((-0.8386, 0.4873, 0.2436)), 1.0, 1.0, "Lambert")]  # Field_DilLgt_02
HEMI0 = ((0.6392,) * 3, (0.3843, 0.4392, 0.4745), nrm((0.04, 0.286, -0.272)), 0.962)          # HemisphereLight0

def lightmap(n):
    c = np.zeros((len(n), 3))
    for col, inten, d, eff, pw, lut in FIELD:
        x = n @ (-d)                                   # light travels along Direction
        x = np.clip(x, 0, 1) if lut == "Lambert" else np.clip(x * 0.5 + 0.5, 0, 1)
        c += np.outer(np.power(x, pw) * inten * eff, col)   # LUT curves in env.bagllmap are y = x
    sky, gnd, d, eff = HEMI0
    t = np.clip(n @ d * 0.5 + 0.5, 0, 1)[:, None]
    c += (np.asarray(gnd) * (1 - t) + np.asarray(sky) * t) * eff
    return c

r = P.Raster((0.5, 0.5, 0.5))
for name, lit in (("LoungeVR", False), ("LoungeFloor", True)):
    shapes, texs = models[name]
    for s in shapes:
        s = dict(s)
        if lit:
            n = s["nrm"] / np.maximum(np.linalg.norm(s["nrm"], axis=1, keepdims=True), 1e-6)
            s["col"] = np.c_[lightmap(n), np.ones(len(n))]
        tex = texs[s["tex"]][1] if s["tex"] >= 0 else None
        kw = matkw(s) if lit else {"zwrite": False}
        r.draw(s, tex, proj @ view, np.eye(4), unlit=True, **kw)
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
        r.draw(s, tex, proj @ view @ m, m, **matkw(s))
# fog: Env Fog_00 / zoom-level table 0x80aa3604: linear, start 2160, end 2610 (level 0: -1000..2060), white
fs, fe = (-1000, 2060) if lvl == 0 else (2160, 2610)
A, B = proj[2, 2], proj[2, 3]
dpt = np.where(np.isfinite(r.z), B / (r.z + A), 1e9)
f = np.clip((dpt - fs) / (fe - fs), 0, 1)[..., None]
r.col = r.col * (1 - f) + f
Image.fromarray((np.clip(r.col, 0, 1) * 255).astype(np.uint8)).save(sys.argv[1])
