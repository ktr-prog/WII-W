"""GX2 (Wii U) texture untiling and decoding.

Untiling follows AMD's addrlib as used by the Wii U (4 banks, 2 pipes, 256-byte pipe interleave),
for the tile modes found in the menu: 1D_TILED_THIN1 (2) and 2D_TILED_THIN1 (4). BC formats are
untiled as 4x4 blocks."""
import struct

import numpy as np

# BFLIM format byte -> (name, bits per element, block size)
FLIM_FORMATS = {
    0: ("L8", 8, 1), 1: ("A8", 8, 1), 2: ("LA4", 8, 1), 3: ("LA8", 16, 1), 4: ("HILO8", 16, 1),
    5: ("RGB565", 16, 1), 6: ("RGB8", 32, 1), 7: ("RGB5A1", 16, 1), 8: ("RGBA4", 16, 1),
    9: ("RGBA8", 32, 1), 10: ("ETC1", 64, 4), 11: ("ETC1A4", 128, 4),
    12: ("BC1", 64, 4), 13: ("BC2", 128, 4), 14: ("BC3", 128, 4), 15: ("BC4L", 64, 4), 16: ("BC4A", 64, 4),
    17: ("BC5", 128, 4), 18: ("L4", 8, 1), 19: ("A4", 8, 1), 20: ("RGBA8_SRGB", 32, 1),
    21: ("BC1_SRGB", 64, 4), 22: ("BC2_SRGB", 128, 4), 23: ("BC3_SRGB", 128, 4),
    24: ("RGB10A2", 32, 1), 25: ("RGB565_INDIRECT", 16, 1),
}

NUM_BANKS, NUM_PIPES, GROUP_BYTES = 4, 2, 256


def pixel_index_micro(x, y, bpp):
    x0, x1, x2 = x & 1, (x >> 1) & 1, (x >> 2) & 1
    y0, y1, y2 = y & 1, (y >> 1) & 1, (y >> 2) & 1
    if bpp == 8:
        b = (x0, x1, x2, y1, y0, y2)
    elif bpp == 16:
        b = (x0, x1, x2, y0, y1, y2)
    elif bpp == 64:
        b = (x0, y0, x1, x2, y1, y2)
    elif bpp == 128:
        b = (y0, x0, x1, x2, y1, y2)
    else:  # 32
        b = (x0, x1, y0, x2, y1, y2)
    return b[0] | (b[1] << 1) | (b[2] << 2) | (b[3] << 3) | (b[4] << 4) | (b[5] << 5)


def surface_pitch(width_el, height_el, bpp, tile):
    """Element pitch and padded height as addrlib computes them (thin1, 1 sample)."""
    if tile == 4:
        pitch_align = max(32, 32 * (GROUP_BYTES // bpp // 8))
        height_align = 16
        pitch = (width_el + pitch_align - 1) // pitch_align * pitch_align
        height = (height_el + height_align - 1) // height_align * height_align
        return pitch, height
    if tile == 2:
        pitch_align = max(8, GROUP_BYTES * 8 // (bpp * 8))   # micro tile alignment to group size
        pitch_align = max(8, pitch_align)
        pitch = (width_el + 7) // 8 * 8
        # addrlib: pitch aligned so a row of micro tiles is a multiple of the group size
        while (pitch * 8 * bpp // 8) % GROUP_BYTES:
            pitch += 8
        height = (height_el + 7) // 8 * 8
        return pitch, height
    pitch = (width_el + 63) // 64 * 64
    return pitch, height_el


def addr_macro(x, y, bpp, pitch, height, pipe_swizzle, bank_swizzle):
    micro_bits = bpp * 64
    pixel_index = pixel_index_micro(x, y, bpp)
    elem_offset = (bpp * pixel_index) >> 3
    pipe = ((y >> 3) ^ (x >> 3)) & 1
    bank = (((y >> 5) ^ (x >> 3)) & 1) | ((((y >> 4) ^ (x >> 4)) & 1) << 1)
    bank_pipe = pipe + NUM_PIPES * bank
    rotation = NUM_PIPES * ((NUM_BANKS >> 1) - 1)
    swizzle = pipe_swizzle + NUM_PIPES * bank_swizzle
    bank_pipe ^= (swizzle + 0 * rotation)
    bank_pipe %= NUM_PIPES * NUM_BANKS
    pipe = bank_pipe % NUM_PIPES
    bank = bank_pipe // NUM_PIPES
    macro_pitch, macro_height = 8 * NUM_BANKS, 8 * NUM_PIPES
    macro_tiles_per_row = pitch // macro_pitch
    macro_tile_bytes = (bpp * macro_height * macro_pitch + 7) >> 3
    macro_offset = ((x // macro_pitch) + macro_tiles_per_row * (y // macro_height)) * macro_tile_bytes
    num_swizzle_bits = 3
    group_mask = GROUP_BYTES - 1
    total = elem_offset + (macro_offset >> num_swizzle_bits)
    offset_high = (total & ~group_mask) << num_swizzle_bits
    offset_low = group_mask & total
    return (bank << 9) | (pipe << 8) | offset_low | offset_high


def addr_micro(x, y, bpp, pitch):
    micro_bytes = 64 * bpp // 8
    per_row = pitch // 8
    off = micro_bytes * ((x // 8) + (y // 8) * per_row)
    return off + ((bpp * pixel_index_micro(x, y, bpp)) >> 3)


def _pix_index_np(x, y, bpp):
    x0, x1, x2 = x & 1, (x >> 1) & 1, (x >> 2) & 1
    y0, y1, y2 = y & 1, (y >> 1) & 1, (y >> 2) & 1
    b = {8: (x0, x1, x2, y1, y0, y2), 16: (x0, x1, x2, y0, y1, y2), 64: (x0, y0, x1, x2, y1, y2),
         128: (y0, x0, x1, x2, y1, y2)}.get(bpp, (x0, x1, y0, x2, y1, y2))
    return b[0] | (b[1] << 1) | (b[2] << 2) | (b[3] << 3) | (b[4] << 4) | (b[5] << 5)


def untile(data, width, height, fmt, tile, swizzle):
    """Vectorized: compute the tiled address of every element at once."""
    name, bpp, blk = FLIM_FORMATS[fmt]
    we, he = (width + blk - 1) // blk, (height + blk - 1) // blk
    bytes_el = bpp // 8
    pitch, ph = surface_pitch(we, he, bpp, tile)
    y, x = np.mgrid[0:he, 0:we].astype(np.int64)
    if tile == 4:
        pipe_sw, bank_sw = swizzle & 1, (swizzle >> 1) & 3
        elem = (bpp * _pix_index_np(x, y, bpp)) >> 3
        pipe = ((y >> 3) ^ (x >> 3)) & 1
        bank = (((y >> 5) ^ (x >> 3)) & 1) | ((((y >> 4) ^ (x >> 4)) & 1) << 1)
        bp = (pipe + 2 * bank) ^ (pipe_sw + 2 * bank_sw)
        bp %= 8
        pipe, bank = bp % 2, bp // 2
        mtb = (bpp * 16 * 32 + 7) >> 3
        moff = ((x // 32) + (pitch // 32) * (y // 16)) * mtb
        total = elem + (moff >> 3)
        addr = (bank << 9) | (pipe << 8) | (total & 255) | ((total & ~255) << 3)
    elif tile == 2:
        addr = (64 * bpp // 8) * ((x // 8) + (y // 8) * (pitch // 8)) + ((bpp * _pix_index_np(x, y, bpp)) >> 3)
    else:
        addr = (y * pitch + x) * bytes_el
    src = np.frombuffer(data, np.uint8)
    idx = addr[..., None] + np.arange(bytes_el)
    idx = np.clip(idx, 0, len(src) - 1)
    return src[idx].reshape(-1).tobytes(), we, he


def untile_slow(data, width, height, fmt, tile, swizzle):
    name, bpp, blk = FLIM_FORMATS[fmt]
    we, he = (width + blk - 1) // blk, (height + blk - 1) // blk
    bytes_el = bpp // 8
    pitch, ph = surface_pitch(we, he, bpp, tile)
    out = bytearray(we * he * bytes_el)
    pipe_sw, bank_sw = swizzle & 1, (swizzle >> 1) & 3
    for y in range(he):
        for x in range(we):
            if tile == 4:
                a = addr_macro(x, y, bpp, pitch, ph, pipe_sw, bank_sw)
            elif tile == 2:
                a = addr_micro(x, y, bpp, pitch)
            else:
                a = (y * pitch + x) * bytes_el
            if a + bytes_el <= len(data):
                o = (y * we + x) * bytes_el
                out[o:o + bytes_el] = data[a:a + bytes_el]
    return bytes(out), we, he


# ---- block decoders (little-endian GPU formats) ----
def _c565(c):
    return np.stack([((c >> 11) & 31) * 255 // 31, ((c >> 5) & 63) * 255 // 63, (c & 31) * 255 // 31], -1)


def decode_bc1(blocks, we, he, alpha_mode=True):
    b = np.frombuffer(blocks, dtype="<u2").reshape(he, we, 4)
    c0, c1 = b[..., 0].astype(np.int32), b[..., 1].astype(np.int32)
    idx = (b[..., 2].astype(np.uint32) | (b[..., 3].astype(np.uint32) << 16))
    p0, p1 = _c565(c0), _c565(c1)
    gt = (c0 > c1)[..., None]
    p2 = np.where(gt, (2 * p0 + p1) // 3, (p0 + p1) // 2)
    p3 = np.where(gt, (p0 + 2 * p1) // 3, 0)
    pal = np.stack([p0, p1, p2, p3], 2)                       # he, we, 4, 3
    a3 = np.where(c0 > c1, 255, 0) if alpha_mode else np.full(c0.shape, 255)
    apal = np.stack([np.full(c0.shape, 255)] * 3 + [a3], 2)
    out = np.zeros((he * 4, we * 4, 4), np.uint8)
    for py in range(4):
        for px in range(4):
            sel = (idx >> (2 * (py * 4 + px))) & 3
            rgb = np.take_along_axis(pal, sel[..., None, None].repeat(3, -1), 2)[..., 0, :]
            a = np.take_along_axis(apal, sel[..., None], 2)[..., 0]
            out[py::4, px::4, :3] = rgb
            out[py::4, px::4, 3] = a
    return out


def decode_bc4_channel(blocks8):
    """blocks8: (he, we, 8) uint8 -> (he*4, we*4) uint8"""
    he, we = blocks8.shape[:2]
    r0, r1 = blocks8[..., 0].astype(np.int32), blocks8[..., 1].astype(np.int32)
    bits = np.zeros((he, we), np.uint64)
    for k in range(6):
        bits |= blocks8[..., 2 + k].astype(np.uint64) << np.uint64(8 * k)
    pal = [r0, r1]
    gt = r0 > r1
    for i in range(1, 7):
        pal.append(np.where(gt, ((7 - i) * r0 + i * r1) // 7, 0))
    for i in range(1, 5):
        pal[1 + i] = np.where(gt, pal[1 + i], ((5 - i) * r0 + i * r1) // 5)
    pal[6] = np.where(gt, pal[6], 0)
    pal[7] = np.where(gt, pal[7], 255)
    pal = np.stack(pal, -1)
    out = np.zeros((he * 4, we * 4), np.uint8)
    for py in range(4):
        for px in range(4):
            sel = ((bits >> np.uint64(3 * (py * 4 + px))) & np.uint64(7)).astype(np.int64)
            out[py::4, px::4] = np.take_along_axis(pal, sel[..., None], -1)[..., 0]
    return out


def decode(data, width, height, fmt, tile, swizzle):
    """-> RGBA uint8 array (height, width, 4)"""
    name = FLIM_FORMATS[fmt][0]
    lin, we, he = untile(data, width, height, fmt, tile, swizzle)
    a = np.frombuffer(lin, np.uint8)
    if name in ("BC1", "BC1_SRGB"):
        img = decode_bc1(lin, we, he)
    elif name in ("BC2", "BC2_SRGB", "BC3", "BC3_SRGB"):
        blk = a.reshape(he, we, 16)
        img = decode_bc1(blk[..., 8:].copy().tobytes(), we, he, alpha_mode=False)
        if name.startswith("BC3"):
            img[..., 3] = decode_bc4_channel(blk[..., :8])
        else:
            nib = np.zeros((he * 4, we * 4), np.uint8)
            for py in range(4):
                for px in range(4):
                    k = py * 4 + px
                    v = (blk[..., k // 2] >> (4 * (k & 1))) & 15
                    nib[py::4, px::4] = v * 17
            img[..., 3] = nib
    elif name in ("BC4L", "BC4A"):
        ch = decode_bc4_channel(a.reshape(he, we, 8))
        img = np.zeros((he * 4, we * 4, 4), np.uint8)
        if name == "BC4L":
            img[..., 0] = img[..., 1] = img[..., 2] = ch; img[..., 3] = 255
        else:
            img[..., 0] = img[..., 1] = img[..., 2] = 255; img[..., 3] = ch
    elif name == "BC5":
        blk = a.reshape(he, we, 16)
        l, al = decode_bc4_channel(blk[..., :8]), decode_bc4_channel(blk[..., 8:])
        img = np.stack([l, l, l, al], -1)
    elif name in ("RGBA8", "RGBA8_SRGB"):
        img = a.reshape(he, we, 4).copy()
    elif name == "RGB8":
        img = a.reshape(he, we, 4).copy(); img[..., 3] = 255
    elif name == "L8":
        v = a.reshape(he, we); img = np.stack([v, v, v, np.full_like(v, 255)], -1)
    elif name == "A8":
        v = a.reshape(he, we); img = np.stack([np.full_like(v, 255)] * 3 + [v], -1)
    elif name == "LA8":
        v = a.reshape(he, we, 2); img = np.stack([v[..., 0], v[..., 0], v[..., 0], v[..., 1]], -1)
    elif name == "LA4":
        v = a.reshape(he, we); l = (v & 15) * 17; al = (v >> 4) * 17
        img = np.stack([l, l, l, al], -1).astype(np.uint8)
    elif name == "RGB565":
        v = np.frombuffer(lin, "<u2").reshape(he, we).astype(np.int32)
        img = np.concatenate([_c565(v), np.full((he, we, 1), 255)], -1).astype(np.uint8)
    elif name == "RGBA4":
        v = np.frombuffer(lin, "<u2").reshape(he, we).astype(np.int32)
        img = np.stack([((v >> s) & 15) * 17 for s in (12, 8, 4, 0)], -1).astype(np.uint8)
    elif name == "RGB5A1":
        v = np.frombuffer(lin, "<u2").reshape(he, we).astype(np.int32)
        img = np.stack([((v >> 11) & 31) * 255 // 31, ((v >> 6) & 31) * 255 // 31, ((v >> 1) & 31) * 255 // 31, (v & 1) * 255], -1).astype(np.uint8)
    else:
        raise NotImplementedError(name)
    return img[:height, :width]
