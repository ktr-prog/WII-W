/*
 * zlib inflate (zlib125.rpl replacement), used by FFL for Mii part data.
 * Decoder after Mark Adler's puff.c, with a fast first-level table for Huffman codes.
 * Calls are expected with the whole input available (FFL does this); the stream API is kept.
 * Included from rt.c.
 */

struct zhuff { u16 count[16]; u16 sym[320]; u16 fast[512]; };   /* fast: (len << 12) | sym, 0 = slow path */
struct zst {
	const u8 *in; u32 inlen, inpos;
	u8 *out; u32 outlen, outpos;
	u32 bitbuf, bitcnt;
	int err;
};

static inline int z_bits(struct zst *s, int need)
{
	u32 v = s->bitbuf;
	while (s->bitcnt < (u32)need) {
		if (s->inpos >= s->inlen) { s->err = 1; return 0; }
		v |= (u32)s->in[s->inpos++] << s->bitcnt;
		s->bitcnt += 8;
	}
	s->bitbuf = v >> need;
	s->bitcnt -= need;
	return (int)(v & ((1u << need) - 1));
}

static int z_build(struct zhuff *h, const u16 *len, int n)
{
	u16 offs[16];
	int i, left = 1;
	for (i = 0; i < 16; i++) h->count[i] = 0;
	for (i = 0; i < n; i++) h->count[len[i]]++;
	if (h->count[0] == n) { mset(h->fast, 0, sizeof h->fast); return 0; }
	for (i = 1; i < 16; i++) { left <<= 1; left -= h->count[i]; if (left < 0) return left; }
	offs[1] = 0;
	for (i = 1; i < 15; i++) offs[i + 1] = offs[i] + h->count[i];
	for (i = 0; i < n; i++) if (len[i]) h->sym[offs[len[i]]++] = (u16)i;
	/* fast table: codes up to 9 bits, indexed by the next 9 input bits (LSB first, so reversed) */
	mset(h->fast, 0, sizeof h->fast);
	{
		int code = 0, first = 0, index = 0, l;
		for (l = 1; l <= 9; l++) {
			int c = h->count[l], k;
			for (k = 0; k < c; k++) {
				int cv = code + k, rev = 0, b, fill;
				for (b = 0; b < l; b++) rev |= ((cv >> b) & 1) << (l - 1 - b);
				for (fill = rev; fill < 512; fill += 1 << l) h->fast[fill] = (u16)((l << 12) | h->sym[index + k]);
			}
			index += c;
			first += c;
			code = (code + c) << 1;
		}
		(void)first;
	}
	return left;
}

static int z_decode(struct zst *s, const struct zhuff *h)
{
	int code = 0, first = 0, index = 0, len, count;
	/* fast path */
	while (s->bitcnt < 9 && s->inpos < s->inlen) { s->bitbuf |= (u32)s->in[s->inpos++] << s->bitcnt; s->bitcnt += 8; }
	if (s->bitcnt >= 9 || s->inpos >= s->inlen) {
		u16 e = h->fast[s->bitbuf & 511];
		if (e && (u32)(e >> 12) <= s->bitcnt) { s->bitbuf >>= e >> 12; s->bitcnt -= e >> 12; return e & 0xFFF; }
	}
	for (len = 1; len < 16; len++) {
		code |= z_bits(s, 1);
		if (s->err) return -1;
		count = h->count[len];
		if (code - count < first) return h->sym[index + (code - first)];
		index += count;
		first += count;
		first <<= 1;
		code <<= 1;
	}
	return -10;
}

static const u16 z_lbase[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
static const u8 z_lext[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
static const u16 z_dbase[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
static const u8 z_dext[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };

static int z_codes(struct zst *s, const struct zhuff *lc, const struct zhuff *dc)
{
	for (;;) {
		int sym = z_decode(s, lc);
		if (sym < 0) return sym;
		if (sym < 256) {
			if (s->outpos >= s->outlen) return 1;
			s->out[s->outpos++] = (u8)sym;
		} else if (sym == 256) return 0;
		else {
			u32 len, dist;
			u8 *o, *q;
			sym -= 257;
			if (sym >= 29) return -10;
			len = z_lbase[sym] + z_bits(s, z_lext[sym]);
			sym = z_decode(s, dc);
			if (sym < 0 || sym >= 30) return -10;
			dist = z_dbase[sym] + z_bits(s, z_dext[sym]);
			if (s->err) return -1;
			if (dist > s->outpos) return -11;
			if (s->outpos + len > s->outlen) return 1;
			o = s->out + s->outpos; q = o - dist;
			s->outpos += len;
			while (len--) *o++ = *q++;
		}
	}
}

static struct zhuff z_lc, z_dc;     /* one decoder at a time (cooperative threads) */
static int z_fixed_built;
static struct zhuff z_flc, z_fdc;

static int z_inflate_raw(struct zst *s)
{
	int last, type, r;
	do {
		last = z_bits(s, 1);
		type = z_bits(s, 2);
		if (s->err) return -1;
		if (type == 0) {
			u32 len;
			s->bitbuf = 0; s->bitcnt = 0;
			if (s->inpos + 4 > s->inlen) return -1;
			len = s->in[s->inpos] | (s->in[s->inpos + 1] << 8);
			s->inpos += 4;
			if (s->inpos + len > s->inlen || s->outpos + len > s->outlen) return 1;
			mcpy(s->out + s->outpos, s->in + s->inpos, len);
			s->inpos += len; s->outpos += len;
		} else if (type == 1) {
			if (!z_fixed_built) {
				u16 l[288];
				int i;
				for (i = 0; i < 144; i++) l[i] = 8;
				for (; i < 256; i++) l[i] = 9;
				for (; i < 280; i++) l[i] = 7;
				for (; i < 288; i++) l[i] = 8;
				z_build(&z_flc, l, 288);
				for (i = 0; i < 30; i++) l[i] = 5;
				z_build(&z_fdc, l, 30);
				z_fixed_built = 1;
			}
			r = z_codes(s, &z_flc, &z_fdc);
			if (r) return r;
		} else if (type == 2) {
			static const u8 ord[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
			u16 lens[320];
			int nlen = z_bits(s, 5) + 257, ndist = z_bits(s, 5) + 1, ncode = z_bits(s, 4) + 4, i;
			if (nlen > 286 || ndist > 30) return -3;
			for (i = 0; i < 19; i++) lens[i] = 0;
			for (i = 0; i < ncode; i++) lens[ord[i]] = (u16)z_bits(s, 3);
			if (z_build(&z_lc, lens, 19) != 0) return -4;
			for (i = 0; i < nlen + ndist;) {
				int sym = z_decode(s, &z_lc), len = 0, rep;
				if (sym < 0) return sym;
				if (sym < 16) { lens[i++] = (u16)sym; continue; }
				if (sym == 16) { if (!i) return -5; len = lens[i - 1]; rep = 3 + z_bits(s, 2); }
				else if (sym == 17) rep = 3 + z_bits(s, 3);
				else rep = 11 + z_bits(s, 7);
				if (i + rep > nlen + ndist) return -6;
				while (rep--) lens[i++] = (u16)len;
			}
			if (lens[256] == 0) return -9;
			if (z_build(&z_lc, lens, nlen) < 0) return -7;
			if (z_build(&z_dc, lens + nlen, ndist) < 0) return -8;
			r = z_codes(s, &z_lc, &z_dc);
			if (r) return r;
		} else return -2;
	} while (!last);
	return 0;
}

/* z_stream (32-bit): next_in, avail_in, total_in, next_out, avail_out, total_out, msg, state,
   zalloc, zfree, opaque, data_type, adler, reserved. state holds windowBits here. */
H(inflateInit2_) { u32 *z = (u32 *)a[0]; UNUSED; z[2] = z[5] = 0; z[6] = 0; z[7] = a[1]; z[12] = 1; return R(0); }
H(inflateInit_) { u32 *z = (u32 *)a[0]; UNUSED; z[2] = z[5] = 0; z[6] = 0; z[7] = 15; z[12] = 1; return R(0); }
H(inflateReset) { u32 *z = (u32 *)a[0]; UNUSED; z[2] = z[5] = 0; return R(0); }
H(inflateEnd) { UNUSED; return R(0); }
H(inflate)
{
	u32 *z = (u32 *)a[0];
	s32 wb = (s32)z[7];
	struct zst s;
	int r;
	UNUSED;
	s.in = (const u8 *)z[0]; s.inlen = z[1]; s.inpos = 0;
	s.out = (u8 *)z[3]; s.outlen = z[4]; s.outpos = 0;
	s.bitbuf = 0; s.bitcnt = 0; s.err = 0;
	if (wb > 0 && wb < 16) s.inpos = 2;                        /* zlib header */
	else if (wb > 16) {                                        /* gzip header */
		u8 fl = s.inlen > 3 ? s.in[3] : 0;
		s.inpos = 10;
		if (fl & 4) s.inpos += 2 + (s.in[s.inpos] | (s.in[s.inpos + 1] << 8));
		if (fl & 8) { while (s.inpos < s.inlen && s.in[s.inpos]) s.inpos++; s.inpos++; }
		if (fl & 16) { while (s.inpos < s.inlen && s.in[s.inpos]) s.inpos++; s.inpos++; }
		if (fl & 2) s.inpos += 2;
	}
	r = z_inflate_raw(&s);
	if (wb > 0 && r == 0) { if (s.bitcnt >= 8) s.inpos -= s.bitcnt / 8; s.inpos += wb > 16 ? 8 : 4; if (s.inpos > s.inlen) s.inpos = s.inlen; }
	z[0] += s.inpos; z[1] -= s.inpos; z[2] += s.inpos;
	z[3] += s.outpos; z[4] -= s.outpos; z[5] += s.outpos;
	if (r == 0) return R(1);                                   /* Z_STREAM_END */
	if (r == 1) return R(-5);                                  /* Z_BUF_ERROR: output full */
	logf_("!! inflate error", 0, 0, (u32)r, 2);
	return R(-3);                                              /* Z_DATA_ERROR */
}

static const struct hentry zlib_table[] = {
	E(inflateInit2_), E(inflateInit_), E(inflateReset), E(inflateEnd), E(inflate),
};
