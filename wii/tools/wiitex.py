"""Wii (GX) texture encoders with GX tiling. Input: RGBA uint8 numpy arrays."""
import struct

import numpy as np

GX_I4, GX_I8, GX_IA4, GX_IA8, GX_RGB565, GX_RGB5A3, GX_RGBA8, GX_CMPR = 0, 1, 2, 3, 4, 5, 6, 14
TILE = {GX_I8: (8, 4), GX_IA4: (8, 4), GX_IA8: (4, 4), GX_RGB565: (4, 4), GX_RGB5A3: (4, 4), GX_RGBA8: (4, 4), GX_CMPR: (8, 8)}


def _pad(img, tw, th):
    h, w = img.shape[:2]
    H, W = (h + th - 1) // th * th, (w + tw - 1) // tw * tw
    if (H, W) == (h, w):
        return img
    out = np.zeros((H, W) + img.shape[2:], img.dtype)
    out[:h, :w] = img
    out[h:, :w] = img[h - 1:h, :]            # repeat edge (no bleeding of black into filtering)
    out[:, w:] = out[:, w - 1:w]
    return out


def _tiles(arr, tw, th):
    """(H, W, ...) -> tiles in GX order: (ty, tx, th, tw, ...) flattened"""
    H, W = arr.shape[:2]
    rest = arr.shape[2:]
    t = arr.reshape((H // th, th, W // tw, tw) + rest).swapaxes(1, 2)
    return t.reshape((-1,) + (th * tw,) + rest)


def enc_i8(img, from_alpha=False):
    l = img[..., 3] if from_alpha else np.round(img[..., 0] * 0.299 + img[..., 1] * 0.587 + img[..., 2] * 0.114).astype(np.uint8)
    return _tiles(_pad(l, 8, 4), 8, 4).tobytes()


def enc_ia8(img, white=False):
    l = np.full(img.shape[:2], 255, np.uint8) if white else np.round(img[..., 0] * 0.299 + img[..., 1] * 0.587 + img[..., 2] * 0.114).astype(np.uint8)
    pair = np.stack([img[..., 3], l], -1)    # GX IA8: alpha byte first, then intensity
    return _tiles(_pad(pair, 4, 4), 4, 4).tobytes()


def enc_ia4(img):
    l = (img[..., 0].astype(np.uint16) * 15 + 127) // 255
    a = (img[..., 3].astype(np.uint16) * 15 + 127) // 255
    v = ((a << 4) | l).astype(np.uint8)
    return _tiles(_pad(v, 8, 4), 8, 4).tobytes()


def enc_rgb565(img):
    r, g, b = (img[..., i].astype(np.uint16) for i in range(3))
    v = ((r * 31 + 127) // 255 << 11) | ((g * 63 + 127) // 255 << 5) | ((b * 31 + 127) // 255)
    return _tiles(_pad(v.astype(">u2"), 4, 4), 4, 4).tobytes()


def enc_rgb5a3(img):
    r, g, b, a = (img[..., i].astype(np.uint16) for i in range(4))
    opaque = a >= 0xF8
    v1 = 0x8000 | ((r * 31 + 127) // 255 << 10) | ((g * 31 + 127) // 255 << 5) | ((b * 31 + 127) // 255)
    v0 = ((a * 7 + 127) // 255 << 12) | ((r * 15 + 127) // 255 << 8) | ((g * 15 + 127) // 255 << 4) | ((b * 15 + 127) // 255)
    v = np.where(opaque, v1, v0).astype(">u2")
    return _tiles(_pad(v, 4, 4), 4, 4).tobytes()


def enc_rgba8(img):
    t = _tiles(_pad(img, 4, 4), 4, 4)            # (n, 16, 4)
    ar = np.stack([t[..., 3], t[..., 0]], -1).reshape(len(t), 32)
    gb = np.stack([t[..., 1], t[..., 2]], -1).reshape(len(t), 32)
    return np.concatenate([ar, gb], 1).tobytes()


def _dxt1_blocks(blocks):
    """blocks: (n, 16, 4) uint8 -> (n, 8) big-endian GX CMPR sub-blocks"""
    n = len(blocks)
    rgb = blocks[..., :3].astype(np.float32)
    trans = blocks[..., 3] < 128
    has_t = trans.any(1)
    w = (~trans).astype(np.float32)[..., None]
    cnt = np.maximum(w.sum(1), 1)
    mean = (rgb * w).sum(1) / cnt
    d = (rgb - mean[:, None]) * w
    cov = np.einsum("nki,nkj->nij", d, d)
    axis = np.ones((n, 3), np.float32)
    for _ in range(8):
        axis = np.einsum("nij,nj->ni", cov, axis)
        axis /= np.maximum(np.linalg.norm(axis, axis=1, keepdims=True), 1e-6)
    proj = np.einsum("nki,ni->nk", rgb - mean[:, None], axis)
    proj_v = np.where(trans, np.nan, proj)
    lo = np.nan_to_num(np.nanmin(proj_v, 1)); hi = np.nan_to_num(np.nanmax(proj_v, 1))
    e0 = np.clip(mean + axis * hi[:, None], 0, 255)
    e1 = np.clip(mean + axis * lo[:, None], 0, 255)
    def to565(c):
        c = c.astype(np.int32)
        return ((c[:, 0] * 31 + 127) // 255 << 11) | ((c[:, 1] * 63 + 127) // 255 << 5) | ((c[:, 2] * 31 + 127) // 255)
    c0, c1 = to565(e0), to565(e1)
    # 4-colour mode needs c0 > c1, 3-colour + transparent needs c0 <= c1
    swap4 = (~has_t) & (c0 < c1)
    swap3 = has_t & (c0 > c1)
    sw = swap4 | swap3
    c0, c1 = np.where(sw, c1, c0), np.where(sw, c0, c1)
    eq = (~has_t) & (c0 == c1)
    def from565(c):
        return np.stack([((c >> 11) & 31) * 255 // 31, ((c >> 5) & 63) * 255 // 63, (c & 31) * 255 // 31], -1).astype(np.float32)
    p0, p1 = from565(c0), from565(c1)
    pal4 = np.stack([p0, p1, (2 * p0 + p1) / 3, (p0 + 2 * p1) / 3], 1)
    pal3 = np.stack([p0, p1, (p0 + p1) / 2, np.full_like(p0, 1e6)], 1)
    pal = np.where(has_t[:, None, None], pal3, pal4)
    dist = ((rgb[:, :, None, :] - pal[:, None, :, :]) ** 2).sum(-1)
    idx = dist.argmin(-1)
    idx = np.where(trans & has_t[:, None], 3, idx)
    idx = np.where(eq[:, None], 0, idx)
    bits = np.zeros(n, np.uint32)
    for k in range(16):
        bits |= (idx[:, k].astype(np.uint32) << (30 - 2 * k))
    out = np.zeros((n, 8), np.uint8)
    out[:, 0], out[:, 1] = c0 >> 8, c0 & 255
    out[:, 2], out[:, 3] = c1 >> 8, c1 & 255
    for k in range(4):
        out[:, 4 + k] = (bits >> (24 - 8 * k)) & 255
    return out


def enc_cmpr(img):
    p = _pad(img, 8, 8)
    H, W = p.shape[:2]
    # 8x8 tiles, each with four 4x4 DXT1 blocks in Z order
    t = p.reshape(H // 8, 8, W // 8, 8, 4).swapaxes(1, 2)          # ty, tx, 8, 8, 4
    sub = t.reshape(H // 8, W // 8, 2, 4, 2, 4, 4).swapaxes(3, 4)    # ty, tx, sy, sx, 4, 4, 4
    blocks = sub.reshape(-1, 16, 4)
    return _dxt1_blocks(blocks).tobytes()


ENC = {GX_I8: enc_i8, GX_IA4: enc_ia4, GX_RGB565: enc_rgb565, GX_RGB5A3: enc_rgb5a3, GX_RGBA8: enc_rgba8, GX_CMPR: enc_cmpr}


def encode(img, gxfmt, white_ia=False):
    if gxfmt == GX_IA8:
        return enc_ia8(img, white_ia)
    if gxfmt == GX_I8 and white_ia:
        return enc_i8(img, from_alpha=True)
    return ENC[gxfmt](img)


WIIT_ALPHA_MASK = 1      # I8 texture holds alpha only; colour is white (Wii U A8 / BC4 alpha formats)


def header(w, h, gxfmt, size, flags=0):
    """32-byte header the runtime recognizes in place of the Wii U texel data:
    'WIIT', u16 width, u16 height, u8 GX format, u8 flags, u16 pad, u32 texel bytes, 16 pad."""
    return b"WIIT" + struct.pack(">HHBBHI", w, h, gxfmt, flags, 0, size) + bytes(16)
