#!/usr/bin/env python3
"""PC preview of the Wii-native plaza scene: renders the converted models (bfres2wii.py) with the
same camera and scene layout as wii/plaza, to a PNG. A progress picture, not the Wii's output.

Usage: plaza_preview.py SRCDIR OUTDIR out.png   (SRCDIR: the original Common/Model *.szs)"""
import os
import sys

import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(__file__))
import bfres2wii  # noqa: E402
from bfres2wii import convert  # noqa: E402

W, H = 640, 480
NMII = 44                          # Miis on the plaza at once
# the Wii U plaza: a ring of title cubes, Miis gathered around each one
CUBES = [(float(260 * np.sin(a)), float(260 * np.cos(a) - 40), float(a + np.pi))
         for a in np.linspace(0, 2 * np.pi, 11)[:-1] + 0.3]


def look_at(p, t, u):
    p, t, u = map(np.asarray, (p, t, u))
    z = p - t; z = z / np.linalg.norm(z)
    x = np.cross(u, z); x = x / np.linalg.norm(x)
    y = np.cross(z, x)
    m = np.eye(4); m[0, :3], m[1, :3], m[2, :3] = x, y, z
    m[:3, 3] = -m[:3, :3] @ p
    return m


def perspective(fovy, aspect, n, f):
    c = 1 / np.tan(np.radians(fovy) / 2)
    m = np.zeros((4, 4)); m[0, 0] = c / aspect; m[1, 1] = c
    m[2, 2] = (f + n) / (n - f); m[2, 3] = 2 * f * n / (n - f); m[3, 2] = -1
    return m


def model_mtx(tx=0, ty=0, tz=0, ry=0, s=1.0):
    c, si = np.cos(ry), np.sin(ry)
    m = np.eye(4); m[0, 0], m[0, 2], m[2, 0], m[2, 2] = c * s, si * s, -si * s, c * s; m[1, 1] = s
    m[:3, 3] = (tx, ty, tz)
    return m


class Raster:
    def __init__(self, bg):
        self.col = np.zeros((H, W, 3), np.float32); self.col[:] = bg
        self.z = np.full((H, W), np.inf, np.float32)

    def draw(self, shape, tex, mvp, model, light=(0.3, 0.8, 0.5), unlit=False, zwrite=True, alpha_blend=False, tint=(1, 1, 1), additive=False, alpha_mul=1.0, add=(0, 0, 0), uvrot=0.0):
        p = np.c_[shape["pos"], np.ones(len(shape["pos"]))] @ mvp.T
        nrm = shape["nrm"] @ model[:3, :3].T
        ln = np.asarray(light) / np.linalg.norm(light)
        shade = np.clip(nrm @ ln, 0, 1) * 0.6 + 0.5 if not unlit else np.ones(len(p))
        uv = shape["uv"]
        if uvrot:                                  # texture SRT rotation about the texture centre
            cr, sr = np.cos(uvrot), np.sin(uvrot)
            q = uv - 0.5; uv = np.c_[q[:, 0] * cr - q[:, 1] * sr, q[:, 0] * sr + q[:, 1] * cr] + 0.5
        idx = shape["idx"].reshape(-1, 3)
        th, tw = (tex.shape[:2] if tex is not None else (1, 1))
        for tri in idx:
            v = p[tri]
            if (v[:, 3] <= 1e-3).any():
                continue
            ndc = v[:, :3] / v[:, 3:4]
            sx = (ndc[:, 0] * 0.5 + 0.5) * W; sy = (0.5 - ndc[:, 1] * 0.5) * H
            x0, x1 = int(max(0, np.floor(sx.min()))), int(min(W - 1, np.ceil(sx.max())))
            y0, y1 = int(max(0, np.floor(sy.min()))), int(min(H - 1, np.ceil(sy.max())))
            if x0 > x1 or y0 > y1:
                continue
            xs, ys = np.meshgrid(np.arange(x0, x1 + 1) + 0.5, np.arange(y0, y1 + 1) + 0.5)
            d = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (sy[1] - sy[0])
            if abs(d) < 1e-9:
                continue
            w1 = ((xs - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (ys - sy[0])) / d
            w2 = ((sx[1] - sx[0]) * (ys - sy[0]) - (xs - sx[0]) * (sy[1] - sy[0])) / d
            w0 = 1 - w1 - w2
            m = (w0 >= 0) & (w1 >= 0) & (w2 >= 0)
            if not m.any():
                continue
            iw = 1 / v[:, 3]
            den = w0 * iw[0] + w1 * iw[1] + w2 * iw[2]
            z = (w0 * ndc[0, 2] + w1 * ndc[1, 2] + w2 * ndc[2, 2])
            zb = self.z[y0:y1 + 1, x0:x1 + 1]
            m &= z < zb
            if not m.any():
                continue
            def interp(a):
                return (w0[..., None] * a[0] * iw[0] + w1[..., None] * a[1] * iw[1] + w2[..., None] * a[2] * iw[2]) / den[..., None]
            if tex is not None:
                t = interp(uv[tri])
                tu = (np.mod(t[..., 0], 1) * tw).astype(int).clip(0, tw - 1)
                tv = (np.mod(t[..., 1], 1) * th).astype(int).clip(0, th - 1)
                c = tex[tv, tu].astype(np.float32) / 255
            else:
                c = np.ones(m.shape + (4,), np.float32)
            s = interp(shade[tri][:, None])[..., 0]
            vc = interp(shape["col"][tri])
            c = c * vc
            rgb = np.clip(c[..., :3] * s[..., None] * np.asarray(tint, np.float32) + np.asarray(add, np.float32), 0, 1)
            cb = self.col[y0:y1 + 1, x0:x1 + 1]
            if additive:
                a = c[..., 3:4] * alpha_mul
                cb[m] = np.clip(cb + rgb * a, 0, 1)[m]
            elif alpha_blend:
                a = c[..., 3:4] * alpha_mul
                m &= a[..., 0] > 0.02
                cb[m] = (rgb * a + cb * (1 - a))[m]
            else:
                m &= c[..., 3] > 0.5
                cb[m] = rgb[m]
            if zwrite:
                zb[m] = z[m]


def main(src, outdir, png):
    models = {}
    bfres2wii.POSE.update({"arm_l1": -1.25, "arm_r1": 1.25, "arm_l2": -0.15, "arm_r2": 0.15})   # arms down
    for n in ("LoungeVR", "LoungeFloor", "Cube00", "Cube01", "MiiBodyMiddle"):
        models[n] = convert(os.path.join(src, n + ".szs"), outdir)
    view = look_at((0, 520, 760), (0, 0, -40), (0, 1, 0))
    proj = perspective(45, W / H, 10, 5000)
    r = Raster((0.88, 0.84, 0.92))

    def draw(name, model, only=None, **kw):
        shapes, texs = models[name]
        for s in shapes:
            if only and s["model"] not in only:
                continue
            if s["name"].startswith(("shadow", "caustics")):
                continue
            tex = texs[s["tex"]][1] if s["tex"] >= 0 else None
            r.draw(s, tex, proj @ view @ model, model, **kw)

    draw("LoungeVR", model_mtx(s=1.0), unlit=True, zwrite=False)
    draw("LoungeFloor", model_mtx(), tint=(1.9, 1.95, 2.0))
    for i, (x, z, ry) in enumerate(CUBES):
        draw("Cube01" if i % 3 == 0 else "Cube00", model_mtx(x, 40, z, ry, 1.6), alpha_blend=True, tint=(1.2, 1.25, 1.3))
    # Miis: as many as the Wii U plaza shows (NMII), scattered over the floor without overlapping.
    # Body: MiiBodyMiddle (near: full body, far: the _lod body), stand-in head MiiFace.
    rng = np.random.default_rng(7)
    colours = [(0.85, 0.15, 0.15), (1.0, 0.45, 0.1), (0.95, 0.85, 0.2), (0.55, 0.85, 0.2), (0.1, 0.6, 0.2),
               (0.15, 0.35, 0.85), (0.35, 0.75, 0.95), (1.0, 0.5, 0.7), (0.55, 0.25, 0.75), (0.45, 0.3, 0.15),
               (0.95, 0.95, 0.95), (0.15, 0.15, 0.15)]
    spots = []
    tries = 0
    while len(spots) < NMII and tries < 20000:
        tries += 1
        cx, cz, _ = CUBES[len(spots) % len(CUBES)]
        ang, dist = rng.uniform(0, 2 * np.pi), rng.uniform(45, 95)
        x, z = cx + dist * np.sin(ang), cz + dist * np.cos(ang)
        if x * x + (z + 40) ** 2 > 420 ** 2 or any((x - a) ** 2 + (z - b) ** 2 < 30 ** 2 for a, b, _, _ in spots):
            continue
        if any((x - qx) ** 2 + (z - qz) ** 2 < 45 ** 2 for qx, qz, _ in CUBES):
            continue
        spots.append((x, z, cx, cz))
    for i, (x, z, cx, cz) in enumerate(sorted(spots, key=lambda p: p[1])):
        ry = float(np.arctan2(cx - x, cz - z)) + rng.uniform(-0.5, 0.5)   # facing their cube
        far = z < -100
        body = ("MaleBody" if i % 2 == 0 else "FemaleBody") + ("_lod" if far else "")
        draw("MiiBodyMiddle", model_mtx(x, 0, z, ry, 3.2), only=(body,), tint=colours[i % len(colours)])
        draw("MiiBodyMiddle", model_mtx(x, 10.6 * 3.2, z, ry, 3.2 * 1.15), only=("MiiFace",), tint=(1.35, 1.15, 1.0))
    # soft lilac fog towards the back, like the Wii U plaza (the floor's edge fades out)
    n, f = 10.0, 5000.0
    zl = np.where(np.isinf(r.z), f, 2 * f * n / (f + n - r.z * (f - n)))
    fog = np.clip((zl - 700) / 700, 0, 1)[..., None] ** 1.2
    lil = np.array([0.88, 0.84, 0.92], np.float32)
    r.col = r.col * (1 - fog) + lil * fog
    img = Image.fromarray((np.clip(r.col, 0, 1) * 255).astype(np.uint8))
    img.save(png)
    print("wrote", png)


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2], sys.argv[3])
