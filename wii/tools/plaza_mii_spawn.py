"""LoungeMii spawn point, ported from the menu (0x805b5d04, called by the LoungeMii init at
0x80583dec; see docs/plans/wii-native-plaza.md "Miis").

    a = 2*r() - 1 ; b = 2*r() - 1            r(): sead::Random (xorshift128, 0x80854a64) * 2^-32
    camera zoom c = cam+0xb0 (measured 0 in the plaza):
      c < 1.2 : extra = 200, k = 2, base = 420
      c < 2.5 : extra = 0,   k = 0, base = 440
      else    : extra = 0,   k = 0, base = 520 if holder+0x3a0 else 400
    f = min(count / 30, 1)   count = 0x805b13c0(list, -13) (measured 11 with 12 Miis queued)
    spread = 200 * f ; zb = cam+0x94 (measured 0) - base
    no target: x = a * (350 + extra) ; z = b * sqrt(r()) * spread + zb   (exp(0.5*log(r*0.9999+0.0001)))
    zb <= 0: z -= spread, and if |x| > 350: z += k * (|x| - 350)
    zb > 0 : z += spread, and if |x| > 350: z -= k * (|x| - 350)
    y = 0
"""
import math


class SeadRandom:
    """sead::Random: xorshift128 (0x80854a64). Seeding: the menu seeds from the clock; any seed
    gives the same distribution."""
    def __init__(self, seed=0x12345678):
        s = [0] * 4
        v = seed & 0xffffffff
        for i in range(4):                      # sead::Random::init: x_i = 0x6C078965 * (v ^ v >> 30) + i + 1
            v = (0x6C078965 * (v ^ (v >> 30)) + i + 1) & 0xffffffff
            s[i] = v
        self.s = s

    def u32(self):
        x, y, z, w = self.s
        t = (x ^ (x << 11)) & 0xffffffff
        w2 = (w ^ (w >> 19)) ^ (t ^ (t >> 8))
        self.s = [y, z, w, w2 & 0xffffffff]
        return self.s[3]

    def f(self):
        return self.u32() * 2.0 ** -32


def spawn(rnd, count=11, zoom=0.0, cam94=0.0, flag3a0=False):
    a = rnd.f() * 2 - 1
    b = rnd.f() * 2 - 1
    if zoom < 1.2:
        extra, k, base = 200.0, 2.0, 420.0
    elif zoom < 2.5:
        extra, k, base = 0.0, 0.0, 440.0
    else:
        extra, k, base = 0.0, 0.0, 520.0 if flag3a0 else 400.0
    f = min(count / 30.0, 1.0)
    spread = 200.0 * f
    zb = cam94 - base
    h = math.exp(0.5 * math.log(rnd.f() * 0.9999 + 0.0001))
    z = b * h * spread + zb
    x = a * (350.0 + extra)
    over = abs(x) - 350.0
    if zb > 0:
        z += spread
        if over > 0: z -= k * over
    else:
        z -= spread
        if over > 0: z += k * over
    return (x, 0.0, z)
