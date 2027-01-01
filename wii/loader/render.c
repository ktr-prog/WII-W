/*
 * Renderer, first version: software, into a 640x480 RGBA framebuffer that goes to the TV.
 *
 * - Vertex shaders run on the CPU (a Latte microcode interpreter, the same rules as
 *   tools/r600.py), so every shader the menu uses positions its geometry exactly.
 * - Pixel shaders are reduced to a recipe: layout panes (texture * C1 + C0), texture times
 *   vertex colour, or plain texture. Post-processing passes (they sample render targets) and
 *   render targets smaller than the TV picture are skipped; the GamePad picture is not drawn.
 * - The 1280x720 picture is drawn anamorphically into 640x480 (16:9 TV).
 * Hardware rendering through GX replaces the rasterizer later; the vertex path stays.
 * Included from gx2.c.
 */

#define FBW 320                    /* TV picture, shown doubled on the 640x480 XFB */
#define FBH 240
static u32 *rfb;                  /* RGBA8888 */
static u16 *rzb;                  /* depth 0..65535 */
/* current draw target: the TV picture (rfb/rzb, FBW x FBH) or an offscreen render target */
static u32 st_tri, st_w, st_area, st_cull, st_box, st_cov, st_z, st_px;     /* harness statistics */
static u32 *cfb; static u16 *czb; static s32 cw = FBW, ch = FBH;
struct rtbuf { u32 img, ow, oh, w, h, seq; u32 *px; u16 *z; u32 zimg; };
static struct rtbuf *rt_latest(u32 img);
static struct rtbuf *rt_latest_other(u32 img);
static struct rtbuf *rt_find_z(u32 zimg);
static struct rtbuf *rt_find(u32 img, u32 ow, u32 oh);
/* depth buffers: sampled by effects (fog, ambient occlusion); here they read as "far" */
static u32 depth_img[32], depth_seq[32], rt_seq, cur_zimg; static int ndepth;
static void depth_note(u32 img)                    /* the address now holds a depth buffer */
{
	int k;
	if (!img) return;
	for (k = 0; k < ndepth && depth_img[k] != img; k++) ;
	if (k == ndepth) { if (ndepth < 32) ndepth++; else k = (int)(rt_seq & 31); }
	depth_img[k] = img; depth_seq[k] = ++rt_seq; cur_zimg = img;
}
static int is_depth(u32 img)                       /* used as depth since it was last drawn as colour */
{
	int k;
	struct rtbuf *r = rt_latest(img);
	for (k = 0; k < ndepth; k++) if (depth_img[k] == img) return !r || depth_seq[k] > r->seq;
	return 0;
}

/* ---------------------------------------------------------------- small float math */
static float fabsf_(float x) { return x < 0 ? -x : x; }
static float floorf_(float x) { s32 i = (s32)x; float f = (float)i; return (f > x) ? f - 1.0f : f; }
static float rsqrtf_(float x)
{
	float y;
	if (x <= 0) return 3.4e38f;
	__asm__("frsqrte %0,%1" : "=f"(y) : "f"(x));
	y = y * (1.5f - 0.5f * x * y * y);
	y = y * (1.5f - 0.5f * x * y * y);
	return y;
}
static float sqrtf_(float x) { return x <= 0 ? 0 : x * rsqrtf_(x); }
static float exp2f_(float x)
{
	s32 i;
	float f, p;
	union { float f; u32 u; } v;
	if (x > 127) return 3.4e38f;
	if (x < -126) return 0;
	i = (s32)floorf_(x);
	f = x - (float)i;
	p = 1.0f + f * (0.6931472f + f * (0.2402265f + f * (0.0555041f + f * 0.0096181f)));
	v.u = (u32)(i + 127) << 23;
	return p * v.f;
}
static float log2f_(float x)
{
	union { float f; u32 u; } v;
	float m, e;
	if (x <= 0) return -3.4e38f;
	v.f = x;
	e = (float)((s32)((v.u >> 23) & 255) - 127);
	v.u = (v.u & 0x007FFFFF) | 0x3F800000;
	m = v.f;
	return e + (m - 1.0f) * (1.4426950f - (m - 1.0f) * (0.7213475f - (m - 1.0f) * 0.4808983f * 0.9f));
}
static float sinf_(float t)                       /* t in turns (Latte SIN takes radians / 2pi) */
{
	float x = t - floorf_(t + 0.5f), x2;              /* -0.5..0.5 turn */
	x *= 6.2831853f;
	x2 = x * x;
	return x * (1 - x2 / 6 * (1 - x2 / 20 * (1 - x2 / 42 * (1 - x2 / 72))));
}
static float cosf_(float t) { return sinf_(t + 0.25f); }
static u32 fu(float f) { union { float f; u32 u; } v; v.f = f; return v.u; }
static float uf(u32 u) { union { float f; u32 u; } v; v.u = u; return v.f; }

/* ---------------------------------------------------------------- shader decoding */
enum { CF_ALU, CF_FETCH, CF_EXP, CF_CTRL };
struct alu {
	u8 op3, inst, dst, chan, write, clamp, omod, trans, nsrc, last, dst_rel;
	struct { u16 sel; u8 chan, neg, abs, rel; } s[3];
};
struct cfent {
	u8 type, name, eop, pop;
	u32 addr, count;
	u8 kc_bank[2], kc_mode[2];
	u16 kc_addr[2];
	u16 g0, ng;                   /* ALU groups: first index into groups[] and count */
	u8 exp_type, gpr, burst, swz[4];
	u16 base;
};
struct group { u16 first, n; u32 lit[4]; };
struct fetch { u8 inst, res, src, dst, samp, dsel[4], ssel[4]; };
struct shader {
	u32 key, sig;
	int ncf;
	struct cfent cf[64];
	struct alu *alus; int nalu;
	struct group *groups; int ngroups;
	struct fetch fe[32]; int nfe;
	u16 fe_first[64];
	/* pixel shader recipe */
	int recipe, tex_res, tex_in, col_in;
};
enum { RC_NONE, RC_TEX, RC_TEXMAD, RC_COLOR, RC_TEXCOLOR, RC_CONST };

static const u8 trans_only[0x80] = {
	[0x61] = 1, [0x62] = 1, [0x63] = 1, [0x64] = 1, [0x65] = 1, [0x66] = 1, [0x67] = 1, [0x68] = 1, [0x69] = 1,
	[0x6A] = 1, [0x6B] = 1, [0x6C] = 1, [0x6D] = 1, [0x6E] = 1, [0x6F] = 1, [0x73] = 1, [0x74] = 1, [0x75] = 1,
	[0x76] = 1, [0x77] = 1, [0x78] = 1, [0x79] = 1,
};
static int one_src(u32 inst)
{
	return inst == 0x19 || (inst >= 0x10 && inst <= 0x18) || (inst >= 0x61 && inst <= 0x6F) || inst == 0x33 ||
	       inst == 0x79 || inst == 0x77 || inst == 0x78;
}

#define MAXSH 96
static struct shader *shcache[MAXSH];
static int nsh;

static struct shader *shader_get(u32 data, u32 size)
{
	struct shader *sh;
	const u32 *w = (const u32 *)data;
	u32 nw = size / 4, i;
	int k;
	static struct alu alu_pool[24000];
	static struct group grp_pool[8000];
	static int alu_used, grp_used;
	u32 sig = size, j;                                            /* agl reuses program memory: key on contents too */
	for (j = 0; j < size / 4 && j < 64; j++) sig = (sig ^ w[j]) * 0x01000193;
	for (k = 0; k < nsh; k++) if (shcache[k]->key == data && shcache[k]->sig == sig) return shcache[k];
	if (!data || !size || nsh >= MAXSH) return 0;
	sh = (struct shader *)exph_alloc(heap_rt, sizeof *sh, 32);
	if (!sh) return 0;
	mset(sh, 0, sizeof *sh);
	sh->key = data; sh->sig = sig;
	sh->alus = &alu_pool[alu_used];
	sh->groups = &grp_pool[grp_used];
#define LE(x) __builtin_bswap32(x)
	if (sim && size == 0x20) {                                         /* harness: a stripped shader in use: add it to tools/shader_keep.txt */
		char b[120], *p = fmt_str(b, "STUBSHADER"); u32 j; for (j = 0; j < 8; j++) { p = fmt_str(p, " "); p = fmt_hex(p, w[j], 8); } LOG(b);
	}
	for (i = 0; i * 2 + 1 < nw && sh->ncf < 64; i++) {
		u32 w0 = LE(w[i * 2]), w1 = LE(w[i * 2 + 1]);
		struct cfent *e = &sh->cf[sh->ncf++];
		mset(e, 0, sizeof *e);
		if (((w1 >> 28) & 3) >= 2) {
			u32 p, end;
			e->type = CF_ALU;
			e->name = (u8)((w1 >> 26) & 0xF);
			e->addr = w0 & 0x3FFFFF;
			e->count = ((w1 >> 18) & 0x7F) + 1;
			e->kc_bank[0] = (u8)((w0 >> 22) & 0xF); e->kc_mode[0] = (u8)((w0 >> 30) & 3); e->kc_addr[0] = (u16)((w1 >> 2) & 0xFF);
			e->kc_bank[1] = (u8)((w0 >> 26) & 0xF); e->kc_mode[1] = (u8)(w1 & 3); e->kc_addr[1] = (u16)((w1 >> 10) & 0xFF);
			e->g0 = (u16)sh->ngroups;
			p = e->addr * 2; end = p + e->count * 2;
			while (p < end && p + 1 < nw && alu_used < 23990 && grp_used < 7990) {
				struct group *g = &sh->groups[sh->ngroups];
				int n = 0, uses_lit = 0, maxlit = 0, j;
				u8 used = 0;
				g->first = (u16)sh->nalu;
				for (;;) {
					u32 a0 = LE(w[p]), a1 = LE(w[p + 1]);
					struct alu *a = &sh->alus[sh->nalu++];
					mset(a, 0, sizeof *a);
					a->last = (u8)(a0 >> 31);
					a->s[0].sel = (u16)(a0 & 0x1FF); a->s[0].rel = (u8)((a0 >> 9) & 1); a->s[0].chan = (u8)((a0 >> 10) & 3); a->s[0].neg = (u8)((a0 >> 12) & 1);
					a->s[1].sel = (u16)((a0 >> 13) & 0x1FF); a->s[1].rel = (u8)((a0 >> 22) & 1); a->s[1].chan = (u8)((a0 >> 23) & 3); a->s[1].neg = (u8)((a0 >> 25) & 1);
					a->op3 = ((a1 >> 15) & 7) != 0;
					if (a->op3) {
						a->s[2].sel = (u16)(a1 & 0x1FF); a->s[2].rel = (u8)((a1 >> 9) & 1); a->s[2].chan = (u8)((a1 >> 10) & 3); a->s[2].neg = (u8)((a1 >> 12) & 1);
						a->inst = (u8)((a1 >> 13) & 0x1F);
						a->write = 1;
						a->nsrc = 3;
					} else {
						a->s[0].abs = (u8)(a1 & 1); a->s[1].abs = (u8)((a1 >> 1) & 1);
						a->write = (u8)((a1 >> 4) & 1);
						a->omod = (u8)((a1 >> 5) & 3);
						a->inst = (u8)((a1 >> 7) & 0x7F);
						a->nsrc = one_src(a->inst) ? 1 : 2;
					}
					a->dst = (u8)((a1 >> 21) & 0x7F);
					a->dst_rel = (u8)((a1 >> 28) & 1);
					a->chan = (u8)((a1 >> 29) & 3);
					a->clamp = (u8)(a1 >> 31);
					for (j = 0; j < a->nsrc; j++) if (a->s[j].sel == 253) { uses_lit = 1; if (a->s[j].chan + 1 > maxlit) maxlit = a->s[j].chan + 1; }
					p += 2; n++;
					if (a->last || n >= 5 || p + 1 >= nw) break;
				}
				g->n = (u16)n;
				for (j = 0; j < n; j++) { struct alu *a = &sh->alus[g->first + j]; if (!a->op3 && trans_only[a->inst & 0x7F]) a->trans = 1; }
				for (j = 0; j < n; j++) {
					struct alu *a = &sh->alus[g->first + j];
					if (a->trans) continue;
					if (used & (1 << a->chan)) a->trans = 1; else used |= (u8)(1 << a->chan);
				}
				if (uses_lit) {
					for (j = 0; j < 4; j++) g->lit[j] = p + (u32)j < nw ? LE(w[p + j]) : 0;
					p += maxlit <= 2 ? 2 : 4;
				}
				sh->ngroups++;
			}
			e->ng = (u16)(sh->ngroups - e->g0);
		} else {
			u32 inst = (w1 >> 23) & 0x7F;
			e->name = (u8)inst;
			e->eop = (u8)((w1 >> 21) & 1);
			if (inst == 39 || inst == 40) {
				e->type = CF_EXP;
				e->base = (u16)(w0 & 0x1FFF);
				e->exp_type = (u8)((w0 >> 13) & 3);
				e->gpr = (u8)((w0 >> 15) & 0x7F);
				for (k = 0; k < 4; k++) e->swz[k] = (u8)((w1 >> (3 * k)) & 7);
				e->burst = (u8)(((w1 >> 17) & 0xF) + 1);
			} else if (inst == 1 || inst == 2 || inst == 3) {
				u32 c, p;
				e->type = CF_FETCH;
				e->addr = w0;
				e->count = (((w1 >> 10) & 7) | (((w1 >> 19) & 1) << 3)) + 1;
				sh->fe_first[sh->ncf - 1] = (u16)sh->nfe;
				p = w0 * 2;
				for (c = 0; c < e->count && sh->nfe < 32 && p + 4 * c + 2 < nw; c++) {
					u32 f0 = LE(w[p + 4 * c]), f1 = LE(w[p + 4 * c + 1]), f2 = LE(w[p + 4 * c + 2]);
					struct fetch *f = &sh->fe[sh->nfe++];
					f->inst = (u8)(f0 & 0x1F); f->res = (u8)((f0 >> 8) & 0xFF); f->src = (u8)((f0 >> 16) & 0x7F);
					f->dst = (u8)(f1 & 0x7F); f->samp = (u8)((f2 >> 15) & 0x1F);
					for (k = 0; k < 4; k++) { f->dsel[k] = (u8)((f1 >> (9 + 3 * k)) & 7); f->ssel[k] = (u8)((f2 >> (20 + 3 * k)) & 7); }
				}
			} else {
				e->type = CF_CTRL;
				e->addr = w0;
				e->pop = (u8)(w1 & 7);
			}
		}
		if (e->eop) break;
	}
	alu_used += sh->nalu;
	grp_used += sh->ngroups;
	shcache[nsh++] = sh;
	return sh;
}

/* ---------------------------------------------------------------- interpreter */
#define NREG 128
struct tex {
	u32 key, w, h, fmt;           /* key: image address */
	u32 *px;                      /* RGBA8888, w*h */
	u32 bytes;
	u8 comp[4], sw;                /* render target views: the view's component select */
	const u16 *z;                  /* a depth buffer: sampled as float depth */
};
struct vmstate {
	float R[NREG][4];
	float PV[4], PS;
	const float *C;                   /* uniform registers (256 vec4, big-endian words already as floats) */
	const u32 *blk[16]; u32 blklen[16];
	float exp_pos[4], exp_par[16][4];
	u32 par_written;
	int ar;
	int ps;                            /* pixel shader: TEX clauses sample, pixel export */
	const struct tex *tx[16]; int twrap[16];
	float exp_col[4];
};
static u32 tex_sample(const struct tex *t, float u, float v, int wrap);

static int vm_dbg;
static float cube_out[4];
static float bswapf(u32 le) { return uf(__builtin_bswap32(le)); }

static float vm_src(struct vmstate *m, const struct alu *a, int k, const struct group *g, const struct cfent *e)
{
	u32 sel = a->s[k].sel;
	float v;
	if (sel < 128) v = m->R[(sel + (a->s[k].rel ? m->ar : 0)) & (NREG - 1)][a->s[k].chan];
	else if (sel < 192) {
		int bank = sel < 160 ? 0 : 1;
		u32 b = e->kc_bank[bank], row = e->kc_addr[bank] * 16u + ((sel - 128) & 31) + (a->s[k].rel ? (u32)m->ar : 0);
		v = (m->blk[b] && row * 4 + 3 < m->blklen[b]) ? bswapf(m->blk[b][row * 4 + a->s[k].chan]) : 0.0f;
	} else if (sel == 248) v = 0;
	else if (sel == 249) v = 1;
	else if (sel == 250) v = uf(1);
	else if (sel == 251) v = uf(0xFFFFFFFF);
	else if (sel == 252) v = 0.5f;
	else if (sel == 253) v = uf(g->lit[a->s[k].chan]);
	else if (sel == 254) v = m->PV[a->s[k].chan];
	else if (sel == 255) v = m->PS;
	else if (sel >= 256) { u32 i = sel - 256 + (a->s[k].rel ? (u32)m->ar : 0); v = i < 256 ? m->C[i * 4 + a->s[k].chan] : 0; }
	else v = 0;
	if (a->s[k].abs) v = fabsf_(v);
	if (a->s[k].neg) v = -v;
	return v;
}

static float vm_op(struct vmstate *m, const struct alu *a, const float *s, float dot, int *pred)
{
	float x = s[0], y = s[1], z = s[2];
	u32 xi = fu(x), yi = fu(y);
	if (a->op3) {
		switch (a->inst) {
		case 0x10: case 0x14: return x * y + z;
		case 0x11: return (x * y + z) * 2;
		case 0x12: return (x * y + z) * 4;
		case 0x13: return (x * y + z) * 0.5f;
		case 0x18: return x == 0 ? y : z;
		case 0x19: return x > 0 ? y : z;
		case 0x1A: return x >= 0 ? y : z;
		case 0x1C: return xi == 0 ? y : z;
		case 0x1D: return (s32)xi > 0 ? y : z;
		case 0x1E: return (s32)xi >= 0 ? y : z;
		case 0x0C: return x * y;
		}
		return 0;
	}
	switch (a->inst) {
	case 0x00: return x + y;
	case 0x01: return (x == 0 || y == 0) ? 0 : x * y;
	case 0x02: return x * y;
	case 0x03: case 0x05: return x > y ? x : y;
	case 0x04: case 0x06: return x < y ? x : y;
	case 0x08: return x == y ? 1.0f : 0.0f;
	case 0x09: return x > y ? 1.0f : 0.0f;
	case 0x0A: return x >= y ? 1.0f : 0.0f;
	case 0x0B: return x != y ? 1.0f : 0.0f;
	case 0x0C: return uf(x == y ? 0xFFFFFFFF : 0);
	case 0x0D: return uf(x > y ? 0xFFFFFFFF : 0);
	case 0x0E: return uf(x >= y ? 0xFFFFFFFF : 0);
	case 0x0F: return uf(x != y ? 0xFFFFFFFF : 0);
	case 0x10: return x - floorf_(x);
	case 0x11: return (float)(s32)x;
	case 0x12: { float f = floorf_(x); return f == x ? f : f + 1; }
	case 0x13: return floorf_(x + 0.5f);
	case 0x14: return floorf_(x);
	case 0x15: case 0x16: m->ar = (s32)floorf_(x); return x;
	case 0x18: m->ar = (s32)xi; return x;
	case 0x19: case 0x1A: return x;
	case 0x20: *pred = x == y; return *pred ? 1.0f : 0.0f;
	case 0x21: *pred = x > y; return *pred ? 1.0f : 0.0f;
	case 0x22: *pred = x >= y; return *pred ? 1.0f : 0.0f;
	case 0x23: *pred = x != y; return *pred ? 1.0f : 0.0f;
	case 0x42: *pred = xi == yi; return 0;
	case 0x43: *pred = (s32)xi > (s32)yi; return 0;
	case 0x44: *pred = (s32)xi >= (s32)yi; return 0;
	case 0x45: *pred = xi != yi; return 0;
	case 0x30: return uf(xi & yi);
	case 0x31: return uf(xi | yi);
	case 0x32: return uf(xi ^ yi);
	case 0x33: return uf(~xi);
	case 0x34: return uf(xi + yi);
	case 0x35: return uf(xi - yi);
	case 0x36: return uf((s32)xi > (s32)yi ? xi : yi);
	case 0x37: return uf((s32)xi < (s32)yi ? xi : yi);
	case 0x38: return uf(xi > yi ? xi : yi);
	case 0x39: return uf(xi < yi ? xi : yi);
	case 0x3A: return uf(xi == yi ? 0xFFFFFFFF : 0);
	case 0x3B: return uf((s32)xi > (s32)yi ? 0xFFFFFFFF : 0);
	case 0x3C: return uf((s32)xi >= (s32)yi ? 0xFFFFFFFF : 0);
	case 0x3D: return uf(xi != yi ? 0xFFFFFFFF : 0);
	case 0x3E: return uf(xi > yi ? 0xFFFFFFFF : 0);
	case 0x3F: return uf(xi >= yi ? 0xFFFFFFFF : 0);
	case 0x50: case 0x51: return dot;
	case 0x61: return exp2f_(x);
	case 0x62: case 0x63: return log2f_(x);
	case 0x64: case 0x65: case 0x66: return x != 0 ? 1.0f / x : 3.4e38f;
	case 0x67: case 0x68: case 0x69: return rsqrtf_(x);
	case 0x6A: return sqrtf_(x);
	case 0x6B: return uf((u32)(s32)x);
	case 0x6C: return (float)(s32)xi;
	case 0x6D: return (float)xi;
	case 0x6E: return sinf_(x);
	case 0x6F: return cosf_(x);
	case 0x70: return uf((u32)((s32)xi >> (yi & 31)));
	case 0x71: return uf(xi >> (yi & 31));
	case 0x72: return uf(xi << (yi & 31));
	case 0x73: case 0x75: return uf(xi * yi);
	case 0x79: return uf(x <= 0 ? 0 : (u32)x);
	}
	return 0;
}

/* run a vertex shader; fetches are not used in vertex shaders here (CALL_FS supplied inputs) */
static void vm_run(struct vmstate *m, const struct shader *sh)
{
	int pc = 0, steps = 0, sp = 0;
	u8 stack[32];
	int active = 1;
	m->par_written = 0;
	while (pc < sh->ncf && steps++ < 2000) {
		const struct cfent *e = &sh->cf[pc];
		int nxt = pc + 1, k;
		if (e->type == CF_ALU) {
			int pred = -1;
			if (e->name == 9 && sp < 32) stack[sp++] = (u8)active;        /* ALU_PUSH_BEFORE */
			if (active) {
				int gi;
				for (gi = 0; gi < e->ng; gi++) {
					const struct group *g = &sh->groups[e->g0 + gi];
					float vals[5][3], res[5], dot = 0, pv[4], ps;
					int j, n = g->n;
					for (j = 0; j < n; j++) {
						const struct alu *a = &sh->alus[g->first + j];
						for (k = 0; k < a->nsrc; k++) vals[j][k] = vm_src(m, a, k, g, e);
						for (; k < 3; k++) vals[j][k] = 0;
						if (!a->op3 && (a->inst == 0x50 || a->inst == 0x51) && !a->trans) dot += vals[j][0] * vals[j][1];
					}
					pv[0] = m->PV[0]; pv[1] = m->PV[1]; pv[2] = m->PV[2]; pv[3] = m->PV[3]; ps = m->PS;
					{	/* CUBE: the 4 slots together take (z,y) (z,x) (x,z) (y,z) of one vector */
						float X = 0, Y = 0, Z = 0; int has = 0;
						for (j = 0; j < n; j++) {
							const struct alu *a = &sh->alus[g->first + j];
							if (a->op3 || a->inst != 0x52 || a->trans) continue;
							has = 1;
							if (a->chan == 0) { Z = vals[j][0]; Y = vals[j][1]; }
							else if (a->chan == 1) X = vals[j][1];
						}
						if (has) {
							float ax = fabsf_(X), ay = fabsf_(Y), az = fabsf_(Z), ma, sc, tc, face;
							if (az >= ax && az >= ay) { ma = Z; face = Z < 0 ? 5 : 4; sc = Z < 0 ? -X : X; tc = -Y; }
							else if (ay >= ax) { ma = Y; face = Y < 0 ? 3 : 2; sc = X; tc = Y < 0 ? -Z : Z; }
							else { ma = X; face = X < 0 ? 1 : 0; sc = X < 0 ? Z : -Z; tc = -Y; }
							cube_out[0] = tc; cube_out[1] = sc; cube_out[2] = 2 * ma; cube_out[3] = face;
						}
					}
					for (j = 0; j < n; j++) {
						const struct alu *a = &sh->alus[g->first + j];
						float r = (!a->op3 && a->inst == 0x52 && !a->trans) ? cube_out[a->chan & 3] : vm_op(m, a, vals[j], dot, &pred);
						if (a->omod == 1) r *= 2; else if (a->omod == 2) r *= 4; else if (a->omod == 3) r *= 0.5f;
						if (a->clamp) r = r < 0 ? 0 : (r > 1 ? 1 : (r == r ? r : 0));
						res[j] = r;
						if (a->trans) ps = r; else pv[a->chan] = r;
					}
					for (j = 0; j < n; j++) {
						const struct alu *a = &sh->alus[g->first + j];
						if (a->write) m->R[(a->dst + (a->dst_rel ? m->ar : 0)) & (NREG - 1)][a->chan] = res[j];
					}
					m->PV[0] = pv[0]; m->PV[1] = pv[1]; m->PV[2] = pv[2]; m->PV[3] = pv[3]; m->PS = ps;
				}
				if (pred >= 0) active = pred;
			}
			if (vm_dbg) {                                                      /* harness: registers after this clause */
				int q, z; char b[220], *pp = fmt_str(b, "   alu cf"); pp = fmt_dec(pp, pc); pp = fmt_str(pp, active ? " act" : " off");
				for (q = 0; q < 6; q++) { pp = fmt_str(pp, " R"); pp = fmt_dec(pp, q); pp = fmt_str(pp, "="); for (z = 0; z < 4; z++) { pp = fmt_dec(pp, (s32)(m->R[q][z] * 1000)); if (z < 3) pp = fmt_str(pp, ","); } }
				LOG(b);
			}
			if (e->name == 10) active = sp ? stack[--sp] : 1;                /* ALU_POP_AFTER */
			else if (e->name == 11) { if (sp) sp--; active = sp ? stack[--sp] : 1; }
		} else if (e->type == CF_EXP) {
			if (active) for (k = 0; k < e->burst; k++) {
				const float *g = m->R[(e->gpr + k) & (NREG - 1)];
				float out[4];
				int c;
				for (c = 0; c < 4; c++) { u8 s = e->swz[c]; out[c] = s < 4 ? g[s] : (s == 5 ? 1.0f : 0.0f); }
				if (e->exp_type == 0 && e->base + k == 0) { m->exp_col[0] = out[0]; m->exp_col[1] = out[1]; m->exp_col[2] = out[2]; m->exp_col[3] = out[3]; }
				else if (e->exp_type == 1 && e->base + k == 60) { m->exp_pos[0] = out[0]; m->exp_pos[1] = out[1]; m->exp_pos[2] = out[2]; m->exp_pos[3] = out[3]; }
				else if (e->exp_type == 2 && e->base + k < 16) { mcpy(m->exp_par[e->base + k], out, 16); m->par_written |= 1u << (e->base + k); }
			}
		} else if (e->type == CF_FETCH) {
			if (active && m->ps) {
				u32 c;
				for (c = 0; c < e->count && sh->fe_first[pc] + c < (u32)sh->nfe; c++) {
					const struct fetch *f = &sh->fe[sh->fe_first[pc] + c];
					const float *src;
					float tc[4], *dst;
					u32 t;
					if ((f->inst < 0x10 || f->inst > 0x1F) && f->inst != 0x0F) continue;   /* 0x0F: GATHER4 (approximated below) */
					src = m->R[f->src & (NREG - 1)];
					if (m->tx[f->res & 15] && m->tx[f->res & 15]->z) {                /* depth: full precision, nearest */
						const struct tex *x = m->tx[f->res & 15];
						float u = f->ssel[0] < 4 ? src[f->ssel[0]] : 0, v = f->ssel[1] < 4 ? src[f->ssel[1]] : 0, dz;
						s32 xi = (s32)(u * (float)x->w), yi = (s32)(v * (float)x->h);
						if (xi < 0) xi = 0; if (yi < 0) yi = 0; if (xi >= (s32)x->w) xi = (s32)x->w - 1; if (yi >= (s32)x->h) yi = (s32)x->h - 1;
						dz = x->z[yi * (s32)x->w + xi] / 65535.0f;
						dst = m->R[f->dst & (NREG - 1)];
						{ float o[4]; for (k = 0; k < 4; k++) o[k] = dst[k];
						  for (k = 0; k < 4; k++) { u8 sl = f->dsel[k]; if (sl < 4) o[k] = dz; else if (sl == 4) o[k] = 0; else if (sl == 5) o[k] = 1; }
						  for (k = 0; k < 4; k++) dst[k] = o[k]; }
						continue;
					}
					t = m->tx[f->res & 15] ? tex_sample(m->tx[f->res & 15], f->ssel[0] < 4 ? src[f->ssel[0]] : 0, f->ssel[1] < 4 ? src[f->ssel[1]] : 0, m->twrap[f->res & 15]) : 0xFFFFFFFF;
					tc[0] = (t >> 24) / 255.0f; tc[1] = ((t >> 16) & 255) / 255.0f; tc[2] = ((t >> 8) & 255) / 255.0f; tc[3] = (t & 255) / 255.0f;
					if (f->inst == 0x0F) tc[1] = tc[2] = tc[3] = tc[0];                    /* GATHER4: the red of the 4 texels, here all the filtered one */
					if (vm_dbg) { char b[120], *p = fmt_str(b, "   smp res "); const struct tex *x = m->tx[f->res & 15]; p = fmt_dec(p, f->res); p = fmt_str(p, " img "); p = fmt_hex(p, x ? x->key : 0, 8);
						p = fmt_str(p, " "); p = fmt_dec(p, x ? (s32)x->w : 0); p = fmt_str(p, "x"); p = fmt_dec(p, x ? (s32)x->h : 0); p = fmt_str(p, " fmt "); p = fmt_hex(p, x ? x->fmt : 0, 3);
						p = fmt_str(p, x && !x->bytes ? " RT" : ""); p = fmt_str(p, " uv "); p = fmt_dec(p, (s32)(src[f->ssel[0] & 3] * 1000)); p = fmt_str(p, ","); p = fmt_dec(p, (s32)(src[f->ssel[1] & 3] * 1000));
						p = fmt_str(p, " -> "); p = fmt_hex(p, t, 8); LOG(b); }
					dst = m->R[f->dst & (NREG - 1)];
					{ float o[4]; for (k = 0; k < 4; k++) o[k] = dst[k];
					  for (k = 0; k < 4; k++) { u8 sl = f->dsel[k]; if (sl < 4) o[k] = tc[sl]; else if (sl == 4) o[k] = 0; else if (sl == 5) o[k] = 1; }
					  for (k = 0; k < 4; k++) dst[k] = o[k]; }
				}
			}
		} else if (e->type == CF_CTRL) {
			int pop = e->pop;
			if (vm_dbg) { char b[80], *pp = fmt_str(b, "   ctrl cf"); pp = fmt_dec(pp, pc); pp = fmt_str(pp, " name "); pp = fmt_dec(pp, e->name); pp = fmt_str(pp, active ? " act" : " off"); LOG(b); }
			switch (e->name) {
			case 10:                                                         /* JUMP */
				if (!active) { while (pop--) active = sp ? stack[--sp] : 1; nxt = (int)e->addr; }
				break;
			case 13: {                                                       /* ELSE */
				int parent = sp ? stack[sp - 1] : 1;
				active = parent && !active;
				if (!active) { while (pop--) active = sp ? stack[--sp] : 1; nxt = (int)e->addr; }
				break; }
			case 14:                                                         /* POP */
				if (!pop) pop = 1;
				while (pop--) active = sp ? stack[--sp] : 1;
				break;
			case 11: if (sp < 32) stack[sp++] = (u8)active; break;           /* PUSH */
			}
		}
		if (e->eop) break;
		pc = nxt;
	}
}

/* pixel shader recipe: look at what the export depends on */
static void ps_classify(struct shader *sh)
{
	int k;
	const struct fetch *tex = 0;
	sh->recipe = RC_CONST;
	for (k = 0; k < sh->nfe; k++) if (sh->fe[k].inst >= 0x10 && sh->fe[k].inst <= 0x1C) { tex = &sh->fe[k]; break; }
	if (tex) {
		sh->tex_res = tex->res;
		sh->tex_in = tex->src;
		sh->recipe = RC_TEX;
		/* layout panes: R1 = tex * C1 + C0 (four MULADDs on the sampled register) */
		for (k = 0; k < sh->nalu; k++) {
			const struct alu *a = &sh->alus[k];
			if (a->op3 && a->inst == 0x10 && a->s[0].sel == tex->dst && a->s[1].sel >= 256 && a->s[2].sel >= 256) { sh->recipe = RC_TEXMAD; break; }
			if (!a->op3 && a->inst == 0x01 && a->s[0].sel == tex->dst && a->s[1].sel < 16 && a->s[1].sel != tex->dst) { sh->recipe = RC_TEXCOLOR; sh->col_in = a->s[1].sel; break; }
		}
	} else {
		for (k = 0; k < sh->ncf; k++) if (sh->cf[k].type == CF_EXP && sh->cf[k].exp_type == 0) { sh->col_in = sh->cf[k].gpr; break; }
		sh->recipe = RC_COLOR;
	}
}

/* ---------------------------------------------------------------- textures */

#define MAXTEX 160
static struct tex texc[MAXTEX];
static int ntex;
static u32 tex_bytes, tex_budget = 12u << 20;

static u32 tex_gen;                  /* counts cache flushes: earlier lookups are void */
static void tex_flush_all(void)
{
	int k;
	for (k = 0; k < ntex; k++) { if (texc[k].px) exph_free(heap_rt, texc[k].px); texc[k].px = 0; }
	ntex = 0; tex_bytes = 0; tex_gen++;
}
static void tex_invalidate(u32 a, u32 n)
{
	int k;
	for (k = 0; k < ntex; k++) if (texc[k].key + 1 > a && texc[k].key < a + n) { if (texc[k].px) exph_free(heap_rt, texc[k].px); tex_bytes -= texc[k].bytes; texc[k] = texc[--ntex]; k--; }
}

static u32 rgba(u32 r, u32 g, u32 b, u32 a) { return (r << 24) | (g << 16) | (b << 8) | a; }
static u32 c565(u32 c) { u32 r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31; return rgba(r * 255 / 31, g * 255 / 63, b * 255 / 31, 255); }

/* GX tiled -> linear for the WIIT formats */
/* sh > 0: every (1 << sh)th pixel only, into a (w >> sh) x (h >> sh) picture */
static void decode_wiit(const u8 *p, u32 w, u32 h, u32 fmt, u32 flags, u32 *out, u32 sh)
{
	u32 x, y, m = (1u << sh) - 1, ow = w >> sh, oh = h >> sh;
	if (fmt == 14) {                                                         /* CMPR */
		u32 W = (w + 7) & ~7u, tx, ty, s, k;
		const u8 *b = p;
		for (ty = 0; ty < (h + 7) / 8; ty++) for (tx = 0; tx < W / 8; tx++) for (s = 0; s < 4; s++, b += 8) {
			u32 c0 = (b[0] << 8) | b[1], c1 = (b[2] << 8) | b[3], pal[4], bits = ((u32)b[4] << 24) | ((u32)b[5] << 16) | ((u32)b[6] << 8) | b[7];
			u32 p0 = c565(c0), p1 = c565(c1), ch;
			pal[0] = p0; pal[1] = p1;
			pal[2] = pal[3] = 0;
			for (ch = 0; ch < 3; ch++) {
				u32 sh = 24 - 8 * ch, a0 = (p0 >> sh) & 255, a1 = (p1 >> sh) & 255;
				if (c0 > c1) { pal[2] |= ((2 * a0 + a1) / 3) << sh; pal[3] |= ((a0 + 2 * a1) / 3) << sh; }
				else pal[2] |= ((a0 + a1) / 2) << sh;
			}
			pal[2] |= 255; if (c0 > c1) pal[3] |= 255;
			for (k = 0; k < 16; k++) {
				u32 px = tx * 8 + (s & 1) * 4 + (k & 3), py = ty * 8 + (s >> 1) * 4 + (k >> 2);
				if (!(px & m) && !(py & m) && (px >> sh) < ow && (py >> sh) < oh) out[(py >> sh) * ow + (px >> sh)] = pal[(bits >> (30 - 2 * k)) & 3];
			}
		}
		return;
	}
	{
		u32 tw = (fmt == 1 || fmt == 2) ? 8 : 4, th = 4, bpp = (fmt == 1 || fmt == 2) ? 1 : (fmt == 6 ? 4 : 2);
		u32 W = (w + tw - 1) / tw * tw;
		u32 oy, ox;
		for (oy = 0; oy < oh; oy++) for (ox = 0; ox < ow; ox++) {
			u32 tile, in, c;
			x = ox << sh; y = oy << sh;
			tile = (y / th) * (W / tw) + x / tw; in = (y % th) * tw + x % tw;
			if (fmt == 6) {                                                  /* RGBA8: AR block, GB block */
				const u8 *t = p + tile * 64;
				c = rgba(t[in * 2 + 1], t[32 + in * 2], t[32 + in * 2 + 1], t[in * 2]);
			} else if (bpp == 1) {
				u8 v = p[tile * 32 + in];
				if (fmt == 1) c = (flags & 1) ? rgba(255, 255, 255, v) : rgba(v, v, v, 255);
				else { u32 l = (v & 15) * 17, a = (v >> 4) * 17; c = rgba(l, l, l, a); }
			} else {
				const u8 *t = p + tile * 32 + in * 2;
				u32 v = (t[0] << 8) | t[1];
				if (fmt == 3) c = rgba(t[1], t[1], t[1], t[0]);
				else if (fmt == 4) c = c565(v);
				else if (v & 0x8000) c = rgba(((v >> 10) & 31) * 255 / 31, ((v >> 5) & 31) * 255 / 31, (v & 31) * 255 / 31, 255);
				else c = rgba(((v >> 8) & 15) * 17, ((v >> 4) & 15) * 17, (v & 15) * 17, ((v >> 12) & 7) * 255 / 7);
			}
			out[oy * ow + ox] = c;
		}
	}
}

/* GX2 tiling (AddrLib, thin1): element address */
static u32 gx2_pix_index(u32 x, u32 y, u32 bpp)
{
	u32 x0 = x & 1, x1 = (x >> 1) & 1, x2 = (x >> 2) & 1, y0 = y & 1, y1 = (y >> 1) & 1, y2 = (y >> 2) & 1, b[6];
	if (bpp == 8) { b[0] = x0; b[1] = x1; b[2] = x2; b[3] = y1; b[4] = y0; b[5] = y2; }
	else if (bpp == 16) { b[0] = x0; b[1] = x1; b[2] = x2; b[3] = y0; b[4] = y1; b[5] = y2; }
	else if (bpp == 64) { b[0] = x0; b[1] = y0; b[2] = x1; b[3] = x2; b[4] = y1; b[5] = y2; }
	else if (bpp == 128) { b[0] = y0; b[1] = x0; b[2] = x1; b[3] = x2; b[4] = y1; b[5] = y2; }
	else { b[0] = x0; b[1] = x1; b[2] = y0; b[3] = x2; b[4] = y1; b[5] = y2; }
	return b[0] | (b[1] << 1) | (b[2] << 2) | (b[3] << 3) | (b[4] << 4) | (b[5] << 5);
}
static u32 gx2_addr(u32 x, u32 y, u32 bpp, u32 pitch, u32 tile, u32 swz)
{
	if (tile == 4) {
		u32 elem = (bpp * gx2_pix_index(x, y, bpp)) >> 3, pipe = ((y >> 3) ^ (x >> 3)) & 1;
		u32 bank = (((y >> 5) ^ (x >> 3)) & 1) | ((((y >> 4) ^ (x >> 4)) & 1) << 1);
		u32 bp = ((pipe + 2 * bank) ^ ((swz & 1) + 2 * ((swz >> 1) & 3))) & 7, mtb, moff, total;
		pipe = bp & 1; bank = bp >> 1;
		mtb = (bpp * 16 * 32 + 7) >> 3;
		moff = ((x / 32) + (pitch / 32) * (y / 16)) * mtb;
		total = elem + (moff >> 3);
		return (bank << 9) | (pipe << 8) | (total & 255) | ((total & ~255u) << 3);
	}
	if (tile == 2 || tile == 3) return (64 * bpp / 8) * ((x / 8) + (y / 8) * (pitch / 8)) + ((bpp * gx2_pix_index(x, y, bpp)) >> 3);
	return (y * pitch + x) * (bpp / 8);
}

static void bc_block(const u8 *b, u32 kind, u32 *out16)       /* kind: 1 BC1, 3 BC3, 4 BC4, 5 BC5 (little-endian GPU data) */
{
	u32 k;
	if (kind == 4 || kind == 5) {
		u32 j;
		for (j = 0; j < (kind == 5 ? 2u : 1u); j++) {
			const u8 *c = b + 8 * j;
			u32 a0 = c[0], a1 = c[1], pal[8], bits_lo = c[2] | (c[3] << 8) | (c[4] << 16), bits_hi = c[5] | (c[6] << 8) | (c[7] << 16);
			pal[0] = a0; pal[1] = a1;
			if (a0 > a1) for (k = 0; k < 6; k++) pal[2 + k] = ((6 - k) * a0 + (k + 1) * a1) / 7;
			else { for (k = 0; k < 4; k++) pal[2 + k] = ((4 - k) * a0 + (k + 1) * a1) / 5; pal[6] = 0; pal[7] = 255; }
			for (k = 0; k < 16; k++) {
				u32 idx = k < 8 ? (bits_lo >> (3 * k)) & 7 : (bits_hi >> (3 * (k - 8))) & 7, v = pal[idx];
				if (kind == 4) out16[k] = rgba(v, v, v, 255);
				else if (j == 0) out16[k] = rgba(v, v, v, 255);
				else out16[k] = (out16[k] & 0xFFFFFF00) | v;
			}
		}
		return;
	}
	{
		const u8 *c = b + (kind == 3 ? 8 : 0);
		u32 c0 = c[0] | (c[1] << 8), c1 = c[2] | (c[3] << 8), bits = c[4] | (c[5] << 8) | (c[6] << 16) | ((u32)c[7] << 24), pal[4], p0 = c565(c0), p1 = c565(c1), ch;
		pal[0] = p0; pal[1] = p1; pal[2] = pal[3] = 0;
		for (ch = 0; ch < 3; ch++) {
			u32 sh = 24 - 8 * ch, a0 = (p0 >> sh) & 255, a1 = (p1 >> sh) & 255;
			if (c0 > c1 || kind == 3) { pal[2] |= ((2 * a0 + a1) / 3) << sh; pal[3] |= ((a0 + 2 * a1) / 3) << sh; }
			else pal[2] |= ((a0 + a1) / 2) << sh;
		}
		pal[2] |= 255; if (c0 > c1 || kind == 3) pal[3] |= 255;
		for (k = 0; k < 16; k++) out16[k] = pal[(bits >> (2 * k)) & 3];
		if (kind == 3) {
			u32 a0 = b[0], a1 = b[1], apal[8], lo = b[2] | (b[3] << 8) | (b[4] << 16), hi = b[5] | (b[6] << 8) | (b[7] << 16);
			apal[0] = a0; apal[1] = a1;
			if (a0 > a1) for (ch = 0; ch < 6; ch++) apal[2 + ch] = ((6 - ch) * a0 + (ch + 1) * a1) / 7;
			else { for (ch = 0; ch < 4; ch++) apal[2 + ch] = ((4 - ch) * a0 + (ch + 1) * a1) / 5; apal[6] = 0; apal[7] = 255; }
			for (k = 0; k < 16; k++) out16[k] = (out16[k] & 0xFFFFFF00) | apal[k < 8 ? (lo >> (3 * k)) & 7 : (hi >> (3 * (k - 8))) & 7];
		}
	}
}

/* GX2Texture: surface (dim, w, h, depth, mips, format, aa, use, imageSize, image, mipSize, mipmaps,
   tileMode, swizzle, alignment, pitch, ...) @0, compSel @0x84 */
static struct tex *tex_get(u32 t)
{
	u32 *s = (u32 *)t, w, h, fmt, img, k, wsh = 0;
	struct tex *e;
	if (!t) return 0;
	w = s[1]; h = s[2]; fmt = s[5]; img = s[9];
	if (!img || !w || !h || w > 4096 || h > 4096) return 0;
	if (is_depth(img)) {                               /* a depth buffer as texture: our depth of that pass, else far */
		static u32 far = 0xFFFFFFFF; static struct tex dts[4]; static int nd;
		struct tex *dt = &dts[nd++ & 3];
		struct rtbuf *zr = rt_find_z(img);
		dt->key = img; dt->fmt = fmt; dt->bytes = 0; dt->sw = 0; dt->px = &far;
		if (zr) { dt->w = zr->w; dt->h = zr->h; dt->z = zr->z; } else { dt->w = dt->h = 1; dt->z = 0; }
		return dt;
	}
	{
		struct rtbuf *r = rt_find(img, w, h);          /* the target of this size at this address */
		if (!r) r = rt_latest_other(img);              /* else the last one drawn, not the one being drawn */
		if (r) {                                       /* a render target: its live picture */
			static struct tex rtt[8]; static int nx;
			struct tex *x = &rtt[nx++ & 7];
			x->key = img; x->w = r->w; x->h = r->h; x->fmt = fmt; x->px = r->px; x->bytes = 0; x->z = 0;
			x->comp[0] = *(u8 *)(t + 0x84); x->comp[1] = *(u8 *)(t + 0x85); x->comp[2] = *(u8 *)(t + 0x86); x->comp[3] = *(u8 *)(t + 0x87);
			x->sw = !(x->comp[0] == 0 && x->comp[1] == 1 && x->comp[2] == 2 && x->comp[3] == 3);
			return x;
		}
	}
	for (k = 0; k < (u32)ntex; k++) if (texc[k].key == img && texc[k].fmt == fmt) return &texc[k];
	if (ntex >= MAXTEX) tex_flush_all();
	if (*(u32 *)img == 0x57494954) {                                         /* "WIIT": our converted data */
		u32 cap = (sim && (scene_big || bigmem)) ? 1024 * 1024 : 64 * 64;      /* Wii: at most 16 KB a texture (the picture is 160 wide) */
		w = *(u16 *)(img + 4); h = *(u16 *)(img + 6);
		while ((w >> wsh) * (h >> wsh) > cap && (w >> wsh) > 1 && (h >> wsh) > 1) wsh++;
	}
	else {                                                                   /* big GPU textures: sample a reduced copy */
		u32 cap = (sim && (scene_big || bigmem)) ? 512 * 512 : 64 * 64;        /* Wii: the picture is 160 wide */
		while (w * h > cap) { w = (w + 1) / 2; h = (h + 1) / 2; }
	}
	if (!(sim && (scene_big || bigmem)) && tex_budget > (512u << 10)) tex_budget = 512u << 10;
	if (*(u32 *)img == 0x57494954) { w >>= wsh; h >>= wsh; }
	if (tex_bytes + w * h * 4 > tex_budget) tex_flush_all();
	e = &texc[ntex];
	e->px = (u32 *)exph_alloc(heap_rt, w * h * 4, 32);
	if (!e->px) { tex_flush_all(); e = &texc[0]; e->px = (u32 *)exph_alloc(heap_rt, w * h * 4, 32); if (!e->px) return 0; }
	ntex++;
	e->key = img; e->w = w; e->h = h; e->fmt = fmt; e->bytes = w * h * 4; tex_bytes += e->bytes; e->z = 0; e->sw = 0;
	if (*(u32 *)img == 0x57494954) {
		decode_wiit((const u8 *)img + 32, *(u16 *)(img + 4), *(u16 *)(img + 6), *(u8 *)(img + 8), *(u8 *)(img + 9), e->px, wsh);
	} else {
		u32 f = fmt & 0x3F, tile = s[12], swz = (s[13] >> 8) & 7, pitch = s[15], sw = s[1], sh = s[2], x, y;
		u32 block = (f >= 0x31 && f <= 0x35), bpp;
		u8 comp[4];
		const u8 *d = (const u8 *)img;
		comp[0] = *(u8 *)(t + 0x84); comp[1] = *(u8 *)(t + 0x85); comp[2] = *(u8 *)(t + 0x86); comp[3] = *(u8 *)(t + 0x87);
		bpp = block ? ((f == 0x31 || f == 0x34) ? 64 : 128) : (f == 0x01 ? 8 : (f == 0x07 || f == 0x08 || f == 0x05 ? 16 : 32));
		for (y = 0; y < h; y++) for (x = 0; x < w; x++) {
			u32 sx = x * sw / w, sy = y * sh / h, c, v[4], i;
			if (block) {
				u32 blk[16];
				bc_block(d + gx2_addr(sx / 4, sy / 4, bpp, pitch, tile, swz), f == 0x31 ? 1 : (f == 0x33 || f == 0x32 ? 3 : (f == 0x34 ? 4 : 5)), blk);
				c = blk[(sy & 3) * 4 + (sx & 3)];
			} else {
				const u8 *q = d + gx2_addr(sx, sy, bpp, pitch, tile, swz);
				if (bpp == 8) c = rgba(q[0], 0, 0, 255);
				else if (f == 0x07) c = rgba(q[0], q[1], 0, 255);
				else if (f == 0x08) c = c565(q[0] | (q[1] << 8));
				else if (bpp == 16) c = rgba(q[0], q[1], 0, 255);
				else c = rgba(q[0], q[1], q[2], q[3]);                       /* RGBA8, byte order R G B A */
			}
			v[0] = c >> 24; v[1] = (c >> 16) & 255; v[2] = (c >> 8) & 255; v[3] = c & 255;
			{
				u32 o[4];
				for (i = 0; i < 4; i++) o[i] = comp[i] < 4 ? v[comp[i]] : (comp[i] == 5 ? 255 : 0);
				e->px[y * w + x] = rgba(o[0], o[1], o[2], o[3]);
			}
		}
	}
	return e;
}

static u32 tex_sample(const struct tex *t, float u, float v, int wrap)
{
	if (!t->px) return 0xFFFFFFFF;
	float fx = u * (float)t->w - 0.5f, fy = v * (float)t->h - 0.5f;
	s32 x0 = (s32)floorf_(fx), y0 = (s32)floorf_(fy), x1, y1, k;
	u32 ax = (u32)((fx - (float)x0) * 256), ay = (u32)((fy - (float)y0) * 256), c00, c01, c10, c11, out = 0;
	s32 W = (s32)t->w, Hh = (s32)t->h;
	if (wrap) { x0 %= W; if (x0 < 0) x0 += W; y0 %= Hh; if (y0 < 0) y0 += Hh; x1 = (x0 + 1) % W; y1 = (y0 + 1) % Hh; }
	else { x1 = x0 + 1; y1 = y0 + 1; if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 >= W) x1 = W - 1; if (y1 >= Hh) y1 = Hh - 1; if (x0 >= W) x0 = W - 1; if (y0 >= Hh) y0 = Hh - 1; if (x1 < 0) x1 = 0; if (y1 < 0) y1 = 0; }
	c00 = t->px[y0 * W + x0]; c01 = t->px[y0 * W + x1]; c10 = t->px[y1 * W + x0]; c11 = t->px[y1 * W + x1];
	for (k = 0; k < 32; k += 8) {
		u32 a = (c00 >> k) & 255, b = (c01 >> k) & 255, c = (c10 >> k) & 255, d = (c11 >> k) & 255;
		u32 top = a * (256 - ax) + b * ax, bot = c * (256 - ax) + d * ax;
		out |= (((top * (256 - ay) + bot * ay) >> 16) & 255) << k;
	}
	if (t->sw) {
		u32 v4[4], o[4];
		for (k = 0; k < 4; k++) v4[k] = (out >> (24 - 8 * k)) & 255;
		for (k = 0; k < 4; k++) o[k] = t->comp[k] < 4 ? v4[t->comp[k]] : (t->comp[k] == 5 ? 255 : 0);
		out = rgba(o[0], o[1], o[2], o[3]);
	}
	return out;
}

/* ---------------------------------------------------------------- render targets */
static u32 rt_img[128];
static int nrt;
static u32 drc_img;               /* image of the GamePad scan source (not drawn) */
static void rt_note(u32 cb)
{
	int k;
	u32 img;
	if (!cb) return;
	img = *(u32 *)(cb + 0x24);
	for (k = 0; k < nrt; k++) if (rt_img[k] == img) return;
	if (nrt < 128) rt_img[nrt++] = img;
}
static int is_rt(u32 img) { int k; for (k = 0; k < nrt; k++) if (rt_img[k] == img) return 1; return 0; }

/* Offscreen render targets (the 3D plaza draws its layers into them and composites them).
   Each gets a picture of its own at most FBW wide; in the harness they live in its extra memory,
   on hardware the GX layer will keep them in the EFB/texture copies. */
static struct rtbuf rtbs[64];
static int nrtb;
static u32 rt_bump = 0xB0000000u;
/* keyed by image and size: agl reuses pool memory for targets of different sizes */
static struct rtbuf *rt_find(u32 img, u32 ow, u32 oh)
{
	int k;
	for (k = 0; k < nrtb; k++) if (rtbs[k].img == img && rtbs[k].ow == ow && rtbs[k].oh == oh) return &rtbs[k];
	return 0;
}
static struct rtbuf *cur_rt;
static int rt_evict(void)                                                    /* free the target drawn longest ago */
{
	int k, o = -1;
	for (k = 0; k < nrtb; k++) if (&rtbs[k] != cur_rt && rtbs[k].px != cfb && (o < 0 || rtbs[k].seq < rtbs[o].seq)) o = k;
	if (o < 0) return 0;
	exph_free(heap_rt, rtbs[o].px); if (rtbs[o].z) exph_free(heap_rt, rtbs[o].z);
	if (cur_rt == &rtbs[nrtb - 1]) cur_rt = &rtbs[o];
	rtbs[o] = rtbs[--nrtb];
	return 1;
}
static void *rt_alloc(u32 n)                                                 /* runtime heap; makes room if it must */
{
	void *p = exph_alloc(heap_rt, n, 32);
	if (!p) { tex_flush_all(); p = exph_alloc(heap_rt, n, 32); }
	while (!p && rt_evict()) p = exph_alloc(heap_rt, n, 32);
	return p;
}
static struct rtbuf *rt_buf(u32 cb)
{
	u32 img, w, h, maxw;
	struct rtbuf *r;
	u32 *px;
	if (!cb) return 0;
	img = *(u32 *)(cb + 0x24);
	w = *(u32 *)(cb + 4); h = *(u32 *)(cb + 8);
	if ((r = rt_find(img, w, h))) return r;
	if (!w || !h || w > 4096 || h > 4096) return 0;
	maxw = (sim && (scene_big || bigmem)) ? 160 : 80;                       /* Wii: offscreen passes 80 wide at most */
	if (w >= 1280) { u32 fw = (sim && (scene_big || bigmem)) ? FBW : 160; h = h * fw / w; w = fw; }   /* full-screen layers: 160 wide on the Wii (memory) */
	else while (w > maxw) { w = (w + 1) / 2; h = (h + 1) / 2; }
	if (nrtb >= 64 && !rt_evict()) return 0;
	if (sim && (scene_big || bigmem)) { px = (u32 *)rt_bump; rt_bump += (w * h * 4 + 31) & ~31u; }   /* harness: its extra memory */
	else if (!(px = (u32 *)rt_alloc(w * h * 4))) return 0;                 /* Wii: the runtime render heap */
	r = &rtbs[nrtb++];
	r->img = img; r->ow = *(u32 *)(cb + 4); r->oh = *(u32 *)(cb + 8); r->w = w; r->h = h; r->seq = 0;
	r->px = px; r->z = 0; r->zimg = 0;                                                    /* depth only for passes that test it */
	mset(r->px, 0, w * h * 4);
	return r;
}
static u16 *rt_depth(void)                                                  /* the current target's depth, made on first use */
{
	u16 *z;
	u32 n;
	if (!cur_rt) return 0;
	if (cur_rt->z) return cur_rt->z;
	n = cur_rt->w * cur_rt->h * 2;
	if (sim && (scene_big || bigmem)) { z = (u16 *)rt_bump; rt_bump += (n + 31) & ~31u; }
	else z = (u16 *)rt_alloc(n);                                             /* may move cur_rt in the table */
	if (!z || !cur_rt) return 0;
	mset(z, 0xFF, n);
	cur_rt->z = z;
	return z;
}
/* the picture last drawn at an image address: agl aliases pool memory, and samples targets
   through views of other sizes (e.g. a 1280x720 target read as 640x360) */
static struct rtbuf *rt_latest(u32 img)
{
	int k; struct rtbuf *b = 0;
	for (k = 0; k < nrtb; k++) if (rtbs[k].img == img && (!b || rtbs[k].seq > b->seq)) b = &rtbs[k];
	return b;
}
/* the target whose depth was last kept in the depth buffer at zimg */
static struct rtbuf *rt_find_z(u32 zimg)
{
	int k; struct rtbuf *b = 0;
	for (k = 0; k < nrtb; k++) if (rtbs[k].zimg == zimg && rtbs[k].z && (!b || rtbs[k].seq > b->seq)) b = &rtbs[k];
	return b;
}
/* agl's pools alias addresses: a texture view of another size, never the target now drawn */
static struct rtbuf *rt_latest_other(u32 img)
{
	int k; struct rtbuf *b = 0;
	for (k = 0; k < nrtb; k++) if (rtbs[k].img == img && rtbs[k].px != cfb && (!b || rtbs[k].seq > b->seq)) b = &rtbs[k];
	return b;
}
/* GX2CopyColorBufferToScanBuffer(TV): the colour buffer becomes the TV picture */
static void rt_to_tv(u32 cb)
{
	struct rtbuf *r;
	u32 x, y;
	if (!cb || !rfb) return;
	if (!(r = rt_latest(*(u32 *)(cb + 0x24)))) {
		static int nl;
		if (sim && nl++ < 3) { logf_("rt_to_tv: no target for image", 0, 0, *(u32 *)(cb + 0x24), 1); logf_("  size", 0, 0, *(u32 *)(cb + 4), 2); logf_("  targets", 0, 0, (u32)nrtb, 2); }
		return;
	}
	for (y = 0; y < FBH; y++) {
		const u32 *s = r->px + (y * r->h / FBH) * r->w;
		for (x = 0; x < FBW; x++) rfb[y * FBW + x] = s[x * r->w / FBW];
	}
}
/* select the draw target of a colour buffer; 0: not drawn */
static int target_select(u32 cb)
{
	u32 w, h, img;
	struct rtbuf *r;
	if (!cb || !rfb) return 0;
	w = *(u32 *)(cb + 4); h = *(u32 *)(cb + 8); img = *(u32 *)(cb + 0x24);
	if (img == drc_img || (w == 854 && h == 480)) return 0;                  /* GamePad picture: not shown */
	if (!(r = rt_buf(cb))) return 0;
	cfb = r->px; czb = r->z; cw = (s32)r->w; ch = (s32)r->h; cur_rt = r;
	r->seq = ++rt_seq;
	return 1;
}

/* draws that go to the picture: full-size colour targets, not the GamePad's */
static int target_drawn(u32 cb)
{
	u32 w, h, img;
	if (!cb || !rfb) return 0;
	w = *(u32 *)(cb + 4); h = *(u32 *)(cb + 8); img = *(u32 *)(cb + 0x24);
	if (img == drc_img) return 0;
	return w >= 1280 && h >= 720 && w <= 1920 && h <= 1080;
}

static void render_init(void)
{
	if (rfb) return;
	rfb = (u32 *)exph_alloc(heap_rt, FBW * FBH * 4, 32);
	rzb = (u16 *)exph_alloc(heap_rt, FBW * FBH * 2, 32);
	if (rfb) mset(rfb, 0, FBW * FBH * 4);
	if (rzb) mset(rzb, 0xFF, FBW * FBH * 2);
}
static void render_clear(u32 cb, double *f, int color, int depth, float z)
{
	u32 k, c;
	if (!target_select(cb)) return;
	if (color) {
		float v[4];
		for (k = 0; k < 4; k++) { v[k] = (float)f[k]; if (v[k] < 0) v[k] = 0; if (v[k] > 1) v[k] = 1; }
		c = rgba((u32)(v[0] * 255), (u32)(v[1] * 255), (u32)(v[2] * 255), (u32)(v[3] * 255));
		for (k = 0; k < (u32)(cw * ch); k++) cfb[k] = c;
	}
	if (depth && !czb && cur_rt) czb = rt_depth();
	if (depth && cur_rt) cur_rt->zimg = cur_zimg;
	if (depth && czb) { u16 zz = (u16)(z <= 0 ? 0 : (z >= 1 ? 65535 : z * 65535)); for (k = 0; k < (u32)(cw * ch); k++) czb[k] = zz; }
}

/* ---------------------------------------------------------------- vertex fetch */
static float fetch_comp(const u8 *p, u32 code, u32 size, int norm, int sgn, int isint)
{
	u32 v = size == 1 ? p[0] : (size == 2 ? ((u32)p[0] << 8) | p[1] : ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3]);
	(void)code;
	if (code == 'f') return uf(v);
	if (code == 'h') {                                                      /* half float */
		u32 s = (v >> 15) & 1, e = (v >> 10) & 31, m = v & 1023;
		if (!e) return s ? -(float)m / 16777216.0f : (float)m / 16777216.0f;
		return uf((s << 31) | ((e + 112) << 23) | (m << 13));
	}
	if (isint) return uf(sgn ? (u32)(size == 1 ? (s32)(s8)v : (size == 2 ? (s32)(short)v : (s32)v)) : v);
	if (sgn) {
		s32 sv = size == 1 ? (s8)v : (size == 2 ? (short)v : (s32)v);
		float mx = size == 1 ? 127.0f : (size == 2 ? 32767.0f : 2147483647.0f);
		return norm ? (sv / mx < -1 ? -1 : sv / mx) : (float)sv;
	}
	{
		float mx = size == 1 ? 255.0f : (size == 2 ? 65535.0f : 4294967295.0f);
		return norm ? (float)v / mx : (float)v;
	}
}

/* GX2 attribute format -> components; returns count */
static int gx2_attr(u32 fmt, u32 *code, u32 *size, int *norm, int *sgn, int *isint)
{
	u32 b = fmt & 0xFF;
	*sgn = (fmt & 0x200) != 0; *isint = (fmt & 0x100) != 0; *norm = !(fmt & 0x800) && !*isint && !(fmt & 0x400);
	*code = 'i';
	switch (b) {
	case 0x00: *size = 1; return 1;
	case 0x04: *size = 1; return 2;
	case 0x0a: *size = 1; return 4;
	case 0x02: *size = 2; return 1;
	case 0x07: *size = 2; return 2;
	case 0x0e: *size = 2; return 4;
	case 0x03: *size = 2; *code = 'h'; return 1;
	case 0x08: *size = 2; *code = 'h'; return 2;
	case 0x0f: *size = 2; *code = 'h'; return 4;
	case 0x06: *size = 4; if (fmt & 0x800) *code = 'f'; return 1;
	case 0x0d: *size = 4; if (fmt & 0x800) *code = 'f'; return 2;
	case 0x11: *size = 4; if (fmt & 0x800) *code = 'f'; return 3;
	case 0x13: *size = 4; if (fmt & 0x800) *code = 'f'; return 4;
	}
	*size = 4; *code = 'f'; return 4;
}

/* R600 fetch formats (fetch shaders that are real microcode) */
static int r6_attr(u32 dfmt, u32 numf, u32 sgnf, u32 *code, u32 *size, int *norm, int *sgn, int *isint)
{
	*sgn = (int)sgnf; *norm = numf == 0; *isint = numf == 1; *code = 'i';
	switch (dfmt) {
	case 1: *size = 1; return 1;
	case 5: *size = 2; return 1;
	case 6: *size = 2; *code = 'h'; return 1;
	case 7: *size = 1; return 2;
	case 13: *size = 4; return 1;
	case 14: *size = 4; *code = 'f'; return 1;
	case 15: *size = 2; return 2;
	case 16: *size = 2; *code = 'h'; return 2;
	case 26: *size = 1; return 4;
	case 29: *size = 4; return 2;
	case 30: *size = 4; *code = 'f'; return 2;
	case 31: *size = 2; return 4;
	case 32: *size = 2; *code = 'h'; return 4;
	case 34: *size = 4; return 4;
	case 35: *size = 4; *code = 'f'; return 4;
	case 47: *size = 4; return 3;
	case 48: *size = 4; *code = 'f'; return 3;
	}
	*size = 4; *code = 'f'; return 4;
}

struct stream { u8 loc, buf, gpr, n; u32 off, code, size; int norm, sgn, isint; };
static int streams_for(u32 fs, const u32 *vsr, struct stream *out)
{
	u32 nsem = vsr[16], k, n = 0;
	u32 *prog;
	if (!fs) return 0;
	prog = *(u32 **)(fs + 12);
	if (!prog) return 0;
	if (nsem > 32) nsem = 32;
	if (prog[0] == 0x57465330) {                                            /* our fetch shader */
		u32 cnt = prog[1];
		for (k = 0; k < cnt && n < 16; k++) {
			u32 *a = prog + 16 + k * 8, g;
			for (g = 0; g < nsem; g++) if ((vsr[17 + g] & 0xFF) == a[0]) break;
			if (g == nsem) continue;
			out[n].loc = (u8)a[0]; out[n].buf = (u8)a[1]; out[n].off = a[2]; out[n].gpr = (u8)(g + 1);
			out[n].n = (u8)gx2_attr(a[3], &out[n].code, &out[n].size, &out[n].norm, &out[n].sgn, &out[n].isint);
			n++;
		}
		return (int)n;
	}
	{
		struct shader *fsh = shader_get((u32)prog, *(u32 *)(fs + 8));
		int c;
		u32 *w = prog;
		if (!fsh) return 0;
		for (c = 0; c < fsh->ncf; c++) {
			const struct cfent *e = &fsh->cf[c];
			u32 i, p;
			if (e->type != CF_FETCH) continue;
			p = e->addr * 2;
			for (i = 0; i < e->count && n < 16; i++) {
				u32 w0 = __builtin_bswap32(w[p + 4 * i]), w1 = __builtin_bswap32(w[p + 4 * i + 1]), w2 = __builtin_bswap32(w[p + 4 * i + 2]), g;
				u32 sem = w1 & 0xFF;
				for (g = 0; g < nsem; g++) if ((vsr[17 + g] & 0xFF) == sem) break;
				if (g == nsem) continue;
				out[n].loc = (u8)sem; out[n].buf = (u8)(((w0 >> 8) & 0xFF) - 0xA0); out[n].off = w2 & 0xFFFF; out[n].gpr = (u8)(g + 1);
				out[n].n = (u8)r6_attr((w1 >> 22) & 0x3F, (w1 >> 28) & 3, (w1 >> 30) & 1, &out[n].code, &out[n].size, &out[n].norm, &out[n].sgn, &out[n].isint);
				n++;
			}
		}
	}
	return (int)n;
}

/* ---------------------------------------------------------------- vertices and triangles */
struct vout { float x, y, z, iw; float in[4][4]; u8 ok; };
#define VCACHE 2048
static struct vout vcache_v[VCACHE];
static u32 vcache_tag[VCACHE];
static u32 vcache_gen;

struct drawctx {
	struct shader *vs, *ps;
	const u32 *vsr, *psr;
	struct stream str[16]; int nstr;
	int ps_from_vs[4];                       /* ps input k -> vs param index, -1 none */
	float sx, sy, ox, oy;                    /* viewport mapping to the framebuffer */
	struct tex *tex; int wrap;
	const struct tex *tx[16]; int twrap[16];      /* pixel shader textures by resource */
	float c0[4], c1[4];                      /* RC_TEXMAD constants */
	int blend, bsrc, bdst, asrc, adst, sep, ztest, zwrite, zfunc, cull_front, cull_back, atest, afunc;
	float aref;
};

static float vsC[256 * 4];
static int vert_dbg;
static void vertex(struct drawctx *d, u32 idx, struct vout *o)
{
	static struct vmstate m;
	int k, c;
	mset(m.R, 0, 16 * 16);
	for (k = 0; k < d->nstr; k++) {
		const struct stream *s = &d->str[k];
		const u8 *b = (const u8 *)st.ab[s->buf];
		float *r = m.R[s->gpr];
		r[0] = r[1] = r[2] = 0; r[3] = 1;
		if (!b) continue;
		b += idx * st.abstride[s->buf] + s->off;
		for (c = 0; c < s->n; c++) r[c] = fetch_comp(b + c * s->size, s->code, s->size, s->norm, s->sgn, s->isint);
	}
	m.R[0][0] = uf(idx); m.R[0][1] = 0; m.R[0][2] = 0; m.R[0][3] = 0;
	m.C = vsC;
	for (k = 0; k < 16; k++) { m.blk[k] = (const u32 *)st.vub[k]; m.blklen[k] = st.vubsz[k] / 4; }
	m.exp_pos[3] = 1;
	if (vert_dbg) {                                                      /* harness: first vertices of a traced draw */
		static const char *nm[5] = { "  vR1", "  vR2", "  vR3", "  vR4", "  pos" };
		float R4s[4][4]; int q, z;
		for (q = 0; q < 4; q++) for (z = 0; z < 4; z++) R4s[q][z] = m.R[q + 1][z];
		vm_run(&m, d->vs);
		if (vert_dbg == 3) for (k = 0; k < d->nstr; k++) { char b[120], *p = fmt_str(b, "  str loc "); p = fmt_dec(p, d->str[k].loc); p = fmt_str(p, " buf "); p = fmt_dec(p, d->str[k].buf);
			p = fmt_str(p, " gpr "); p = fmt_dec(p, d->str[k].gpr); p = fmt_str(p, " n "); p = fmt_dec(p, d->str[k].n); p = fmt_str(p, " off "); p = fmt_dec(p, (s32)d->str[k].off);
			p = fmt_str(p, " code "); p = fmt_dec(p, (s32)d->str[k].code); p = fmt_str(p, " size "); p = fmt_dec(p, (s32)d->str[k].size); p = fmt_str(p, " stride "); p = fmt_dec(p, (s32)st.abstride[d->str[k].buf]); LOG(b); }
		for (q = 0; q < 5; q++) { char b[140], *p = fmt_str(b, nm[q]); p = fmt_str(p, " #"); p = fmt_dec(p, (s32)idx);
			for (z = 0; z < 4; z++) { p = fmt_str(p, " "); p = fmt_dec(p, (s32)((q < 4 ? R4s[q][z] : m.exp_pos[z]) * 1000)); } LOG(b); }
		vert_dbg--;
	} else
	vm_run(&m, d->vs);
	o->ok = m.exp_pos[3] > 1e-6f;
	if (!o->ok) return;
	o->iw = 1.0f / m.exp_pos[3];
	o->x = (m.exp_pos[0] * o->iw * 0.5f + 0.5f) * d->sx + d->ox;
	o->y = (0.5f - m.exp_pos[1] * o->iw * 0.5f) * d->sy + d->oy;
	o->z = m.exp_pos[2] * o->iw * 0.5f + 0.5f;
	for (k = 0; k < 4; k++) {
		int p = d->ps_from_vs[k];
		if (p >= 0) for (c = 0; c < 4; c++) o->in[k][c] = m.exp_par[p][c] * o->iw;
		else o->in[k][0] = o->in[k][1] = o->in[k][2] = o->in[k][3] = 0;
	}
}
static struct vout *vget(struct drawctx *d, u32 idx)
{
	u32 slot = idx & (VCACHE - 1);
	if (vcache_tag[slot] != (idx ^ vcache_gen)) { vertex(d, idx, &vcache_v[slot]); vcache_tag[slot] = idx ^ vcache_gen; }
	return &vcache_v[slot];
}

static float bf(int f, float s, float sa, float dd, float da)
{
	switch (f) {
	case 0: return 0; case 1: return 1; case 2: return s; case 3: return 1 - s; case 4: return sa; case 5: return 1 - sa;
	case 6: return da; case 7: return 1 - da; case 8: return dd; case 9: return 1 - dd;
	}
	return 1;
}

static float psC[256 * 4];
static int frag_dbg;
static u32 frag(struct drawctx *d, const float in[4][4])
{
	float c[4];
	int k;
	const struct shader *ps = d->ps;
	{	/* run the pixel shader: inputs in R0..R3, textures by resource, colour export 0 */
		static struct vmstate m;
		for (k = 0; k < 4; k++) { m.R[k][0] = in[k][0]; m.R[k][1] = in[k][1]; m.R[k][2] = in[k][2]; m.R[k][3] = in[k][3]; }
		m.ps = 1; m.C = psC;
		for (k = 0; k < 16; k++) { m.blk[k] = (const u32 *)st.pub[k]; m.blklen[k] = st.pubsz[k] / 4; m.tx[k] = d->tx[k]; m.twrap[k] = d->twrap[k]; }
		m.exp_col[0] = m.exp_col[1] = m.exp_col[2] = 0; m.exp_col[3] = 1;
		vm_dbg = frag_dbg && frag_dbg++ > 1;
		vm_run(&m, ps);
		vm_dbg = 0;
		if (frag_dbg > 2) {                                                  /* harness: first pixel of a traced draw */
			static const char *nm[6] = { "  R0", "  R1", "  R2", "  out", "  fe0", "  tx0" };
			const float *v[4] = { in[0], in[1], in[2], m.exp_col };
			int q;
			frag_dbg = 0;
			for (q = 0; q < 4; q++) { char b[120], *p = fmt_str(b, nm[q]); int z; for (z = 0; z < 4; z++) { p = fmt_str(p, " "); p = fmt_dec(p, (s32)(v[q][z] * 1000)); } LOG(b); }
			if (ps->nfe) { const struct fetch *f = &ps->fe[0]; char b[120], *p = fmt_str(b, "  fe0 inst "); p = fmt_dec(p, f->inst); p = fmt_str(p, " res "); p = fmt_dec(p, f->res);
				p = fmt_str(p, " src "); p = fmt_dec(p, f->src); p = fmt_str(p, " dst "); p = fmt_dec(p, f->dst); p = fmt_str(p, " ssel "); p = fmt_dec(p, f->ssel[0]); p = fmt_dec(p, f->ssel[1]);
				p = fmt_str(p, " dsel "); p = fmt_dec(p, f->dsel[0]); p = fmt_dec(p, f->dsel[1]); p = fmt_dec(p, f->dsel[2]); p = fmt_dec(p, f->dsel[3]);
				p = fmt_str(p, d->tx[f->res & 15] ? " tex" : " NOTEX"); p = fmt_str(p, " ncf "); p = fmt_dec(p, ps->ncf); p = fmt_str(p, " nfe "); p = fmt_dec(p, ps->nfe); LOG(b); }
		}
		for (k = 0; k < 4; k++) { c[k] = m.exp_col[k]; if (!(c[k] > 0)) c[k] = 0; if (c[k] > 1) c[k] = 1; }
		return rgba((u32)(c[0] * 255 + 0.5f), (u32)(c[1] * 255 + 0.5f), (u32)(c[2] * 255 + 0.5f), (u32)(c[3] * 255 + 0.5f));
	}
	switch (ps->recipe) {
	case RC_TEX: case RC_TEXMAD: case RC_TEXCOLOR: {
		u32 t = d->tex ? tex_sample(d->tex, in[ps->tex_in & 3][0], in[ps->tex_in & 3][1], d->wrap) : 0xFFFFFFFF;
		c[0] = (t >> 24) / 255.0f; c[1] = ((t >> 16) & 255) / 255.0f; c[2] = ((t >> 8) & 255) / 255.0f; c[3] = (t & 255) / 255.0f;
		if (ps->recipe == RC_TEXMAD) for (k = 0; k < 4; k++) c[k] = c[k] * d->c1[k] + d->c0[k];
		else if (ps->recipe == RC_TEXCOLOR) for (k = 0; k < 4; k++) c[k] *= in[ps->col_in & 3][k];
		break; }
	case RC_COLOR:
		for (k = 0; k < 4; k++) c[k] = in[ps->col_in & 3][k];
		break;
	default:
		c[0] = c[1] = c[2] = c[3] = 1;
	}
	for (k = 0; k < 4; k++) { if (!(c[k] > 0)) c[k] = 0; if (c[k] > 1) c[k] = 1; }
	return rgba((u32)(c[0] * 255 + 0.5f), (u32)(c[1] * 255 + 0.5f), (u32)(c[2] * 255 + 0.5f), (u32)(c[3] * 255 + 0.5f));
}

static void tri(struct drawctx *d, const struct vout *a, const struct vout *b, const struct vout *c)
{
	float area, minx, maxx, miny, maxy;
	s32 x0, x1, y0, y1, x, y;
	int k, j;
	st_tri++;
	if (!a->ok || !b->ok || !c->ok) { st_w++; return; }
	area = (b->x - a->x) * (c->y - a->y) - (c->x - a->x) * (b->y - a->y);
	if (area == 0 || area != area) { st_area++; return; }
	if (area > 0 ? d->cull_back : d->cull_front) { st_cull++; return; }                    /* screen y down: area>0 = clockwise = back for CCW front */
	minx = a->x < b->x ? a->x : b->x; if (c->x < minx) minx = c->x;
	maxx = a->x > b->x ? a->x : b->x; if (c->x > maxx) maxx = c->x;
	miny = a->y < b->y ? a->y : b->y; if (c->y < miny) miny = c->y;
	maxy = a->y > b->y ? a->y : b->y; if (c->y > maxy) maxy = c->y;
	x0 = (s32)floorf_(minx); x1 = (s32)floorf_(maxx) + 1; y0 = (s32)floorf_(miny); y1 = (s32)floorf_(maxy) + 1;
	if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 > cw) x1 = cw; if (y1 > ch) y1 = ch;
	if (x0 >= x1 || y0 >= y1) {
		st_box++;
		if (frag_dbg == 1) {
			char ln[160], *p = fmt_str(ln, "  box-rej ");
			const struct vout *u[3]; int q;
			u[0] = a; u[1] = b; u[2] = c;
			for (q = 0; q < 3; q++) { p = fmt_dec(p, (s32)u[q]->x); p = fmt_str(p, ","); p = fmt_dec(p, (s32)u[q]->y); p = fmt_str(p, " iw "); p = fmt_dec(p, (s32)(u[q]->iw * 1000)); p = fmt_str(p, "  "); }
			LOG(ln); frag_dbg = 5;
		}
		return;
	}
	for (y = y0; y < y1; y++) {
		float py = (float)y + 0.5f;
		for (x = x0; x < x1; x++) {
			float px = (float)x + 0.5f, w0, w1, w2, iw, z, in[4][4];
			u32 o, dst;
			w0 = ((b->x - px) * (c->y - py) - (c->x - px) * (b->y - py)) / area;
			w1 = ((c->x - px) * (a->y - py) - (a->x - px) * (c->y - py)) / area;
			w2 = 1 - w0 - w1;
			if (w0 < 0 || w1 < 0 || w2 < 0) continue;
			st_cov++;
			z = w0 * a->z + w1 * b->z + w2 * c->z;
			if (d->ztest && czb) {
				u16 zz = (u16)(z <= 0 ? 0 : (z >= 1 ? 65535 : z * 65535)), cur = czb[y * cw + x];
				int pass;
				switch (d->zfunc) { case 0: pass = 0; break; case 1: pass = zz < cur; break; case 2: pass = zz == cur; break; case 3: pass = zz <= cur; break;
				case 4: pass = zz > cur; break; case 5: pass = zz != cur; break; case 6: pass = zz >= cur; break; default: pass = 1; }
				if (!pass) { st_z++; continue; }
				if (d->zwrite) czb[y * cw + x] = zz;
			}
			iw = w0 * a->iw + w1 * b->iw + w2 * c->iw;
			iw = iw != 0 ? 1.0f / iw : 0;
			for (k = 0; k < 4; k++) for (j = 0; j < 4; j++) in[k][j] = (w0 * a->in[k][j] + w1 * b->in[k][j] + w2 * c->in[k][j]) * iw;
			o = frag(d, in);
			if (d->atest) {
				float av = (o & 255) / 255.0f;
				int pass;
				switch (d->afunc) { case 0: pass = 0; break; case 1: pass = av < d->aref; break; case 2: pass = av == d->aref; break; case 3: pass = av <= d->aref; break;
				case 4: pass = av > d->aref; break; case 5: pass = av != d->aref; break; case 6: pass = av >= d->aref; break; default: pass = 1; }
				if (!pass) continue;
			}
			if (d->blend) {
				float s[4], dd[4], r[4], sa, da;
				dst = cfb[y * cw + x];
				for (k = 0; k < 4; k++) { s[k] = ((o >> (24 - 8 * k)) & 255) / 255.0f; dd[k] = ((dst >> (24 - 8 * k)) & 255) / 255.0f; }
				sa = s[3]; da = dd[3];
				for (k = 0; k < 3; k++) r[k] = s[k] * bf(d->bsrc, s[k], sa, dd[k], da) + dd[k] * bf(d->bdst, s[k], sa, dd[k], da);
				r[3] = d->sep ? sa * bf(d->asrc, sa, sa, da, da) + da * bf(d->adst, sa, sa, da, da) : sa * bf(d->bsrc, sa, sa, da, da) + da * bf(d->bdst, sa, sa, da, da);
				for (k = 0; k < 4; k++) { if (r[k] > 1) r[k] = 1; if (!(r[k] > 0)) r[k] = 0; }
				o = rgba((u32)(r[0] * 255 + 0.5f), (u32)(r[1] * 255 + 0.5f), (u32)(r[2] * 255 + 0.5f), (u32)(r[3] * 255 + 0.5f));
			}
			cfb[y * cw + x] = o; st_px++;
		}
	}
}

static u32 st_tri0, st_cov0, st_px0, st_w0, st_area0, st_cull0, st_box0, st_z0;
static u32 rdraws, rskipped;
static void render_draw(u32 mode, u32 count, u32 itype, u32 indices, u32 first)
{
	struct drawctx d;
	u32 *vsr, *psr, i, k, cbw, cbh;
	u32 idx[4];
	float *vp;
	if (gx2_trace) { st_tri0 = st_tri; st_cov0 = st_cov; st_px0 = st_px; st_w0 = st_w; st_area0 = st_area; st_cull0 = st_cull; st_box0 = st_box; st_z0 = st_z; }
	if (gx2_trace) {
		char b[120], *p = fmt_str(b, "rdraw cb ");
		p = fmt_hex(p, st.cb ? *(u32 *)(st.cb + 0x24) : 0, 8); p = fmt_str(p, " ");
		p = fmt_dec(p, st.cb ? (s32)*(u32 *)(st.cb + 4) : 0); p = fmt_str(p, "x"); p = fmt_dec(p, st.cb ? (s32)*(u32 *)(st.cb + 8) : 0);
		p = fmt_str(p, target_drawn(st.cb) ? " drawn-target" : " other");
		LOG(b);
	}
	if (sim && *(volatile u32 *)0x80003F18 && st.vs && st.ps) {         /* harness: log shaders that draw */
		static u32 seen[1024]; static int nseen;
		u32 pr[2], sz[2], j, h, w;
		pr[0] = ((u32 *)st.vs)[53]; sz[0] = ((u32 *)st.vs)[52];
		pr[1] = ((u32 *)st.ps)[42]; sz[1] = ((u32 *)st.ps)[41];
		for (k = 0; k < 2; k++) {
			for (j = 0; j < (u32)nseen && seen[j] != pr[k]; j++) ;
			if (j < (u32)nseen || nseen >= 1024 || !pr[k]) continue;
			seen[nseen++] = pr[k];
			for (h = 0x811c9dc5, j = 0; j + 4 <= sz[k] && j < 0x10000; j += 4) { w = *(u32 *)(pr[k] + j); h = (h ^ w) * 0x01000193; }
			{ char b[96], *q = fmt_str(b, k ? "SHADER ps " : "SHADER vs "); q = fmt_hex(q, sz[k], 8); q = fmt_str(q, " "); q = fmt_hex(q, h, 8); LOG(b); }
			{                                       /* harness: shader struct + program for tools/shaderdump */
				char nm[48], *q = fmt_str(nm, k ? "shaders/ps_" : "shaders/vs_");
				q = fmt_hex(q, h, 8); fmt_str(q, ".struct");
				sim_dump(nm, k ? st.ps : st.vs, k ? 0xE8 : 0x134);
				q = fmt_str(nm, k ? "shaders/ps_" : "shaders/vs_"); q = fmt_hex(q, h, 8); fmt_str(q, ".code");
				sim_dump(nm, pr[k], sz[k]);
			}
		}
	}
	if (sim && *(volatile u32 *)0x80003F18 && st.vs && st.ps) {         /* harness: shader pairs that draw */
		static u32 pairs[512][2]; static int np;
		u32 a0 = ((u32 *)st.vs)[53], b0 = ((u32 *)st.ps)[42]; int j;
		for (j = 0; j < np && !(pairs[j][0] == a0 && pairs[j][1] == b0); j++) ;
		if (j == np && np < 512) {
			u32 hv = 0x811c9dc5, hp = 0x811c9dc5, z;
			for (z = 0; z + 4 <= ((u32 *)st.vs)[52] && z < 0x10000; z += 4) hv = (hv ^ *(u32 *)(a0 + z)) * 0x01000193;
			for (z = 0; z + 4 <= ((u32 *)st.ps)[41] && z < 0x10000; z += 4) hp = (hp ^ *(u32 *)(b0 + z)) * 0x01000193;
			pairs[np][0] = a0; pairs[np][1] = b0; np++;
			{ char b[64], *q = fmt_str(b, "PAIR "); q = fmt_hex(q, hv, 8); q = fmt_str(q, " "); fmt_hex(q, hp, 8); LOG(b); }
		}
	}
	if (sim && gx2_trace && st.vs && st.ps) {                            /* harness: a traced draw's shaders and uniforms */
		static u32 nd; char nm[48], *q; int j;
		u32 vp = ((u32 *)st.vs)[53], vz = ((u32 *)st.vs)[52], pp = ((u32 *)st.ps)[42], pz = ((u32 *)st.ps)[41];
#define DN(sfx) (q = fmt_str(nm, "draw/d"), q = fmt_dec(q, (s32)nd), fmt_str(q, sfx), nm)
		sim_dump(DN("_vs.code"), vp, vz); sim_dump(DN("_ps.code"), pp, pz < 0x600 ? 0x600 : pz);
		sim_dump(DN("_vs.struct"), st.vs, 0x134); sim_dump(DN("_ps.struct"), st.ps, 0xE8);
		sim_dump(DN("_vsc.bin"), (u32)st.vsc, 256 * 16); sim_dump(DN("_psc.bin"), (u32)st.psc, 256 * 16);
		for (j = 0; j < 16; j++) {
			if (st.vub[j]) { q = fmt_str(nm, "draw/d"); q = fmt_dec(q, (s32)nd); q = fmt_str(q, "_vub"); q = fmt_dec(q, j); fmt_str(q, ".bin"); sim_dump(nm, st.vub[j], st.vubsz[j]); }
			if (st.pub[j]) { q = fmt_str(nm, "draw/d"); q = fmt_dec(q, (s32)nd); q = fmt_str(q, "_pub"); q = fmt_dec(q, j); fmt_str(q, ".bin"); sim_dump(nm, st.pub[j], st.pubsz[j]); }
		}
#undef DN
		{ char b[48], *z = fmt_str(b, "  dump d"); fmt_dec(z, (s32)nd); LOG(b); }
		for (j = -1; j < 16; j++) {                                     /* surfaces: colour buffer, then textures */
			u32 t = j < 0 ? st.cb : st.tex[j]; const u32 *w; char b[160], *z;
			if (!t) continue;
			w = (const u32 *)t;
			z = fmt_str(b, j < 0 ? "  surf cb" : "  surf t"); if (j >= 0) z = fmt_dec(z, j);
			z = fmt_str(z, " "); z = fmt_dec(z, (s32)w[1]); z = fmt_str(z, "x"); z = fmt_dec(z, (s32)w[2]); z = fmt_str(z, " mips "); z = fmt_dec(z, (s32)w[4]);
			z = fmt_str(z, " fmt "); z = fmt_hex(z, w[5], 3); z = fmt_str(z, " img "); z = fmt_hex(z, w[9], 8); z = fmt_str(z, " mip "); z = fmt_hex(z, w[11], 8);
			z = fmt_str(z, " tile "); z = fmt_dec(z, (s32)w[12]); z = fmt_str(z, " view "); z = fmt_hex(z, w[0x80 / 4], 8); z = fmt_str(z, " "); z = fmt_hex(z, w[0x84 / 4], 8); z = fmt_str(z, " "); z = fmt_hex(z, w[0x88 / 4], 8);
			LOG(b);
		}
		nd++;
	}
	if (sim && *(volatile u32 *)0x80003F14) return;                      /* harness: rendering off */
	if (!st.vs || !st.ps || !target_select(st.cb)) { rskipped++; if (gx2_trace) LOG(!st.vs || !st.ps ? "  -> no shader" : "  -> no target"); return; }
	mset(&d, 0, sizeof d);
	vsr = (u32 *)st.vs; psr = (u32 *)st.ps;
	d.vs = shader_get(vsr[53], vsr[52]);
	d.ps = shader_get(psr[42], psr[41]);
	if (!d.vs || !d.ps) { rskipped++; if (gx2_trace) LOG("  -> shader not decoded"); return; }
	if (!d.ps->recipe) ps_classify(d.ps);
	if (d.ps->recipe >= RC_TEX && d.ps->recipe <= RC_TEXCOLOR) {             /* post-processing pass: reads a render target */
		u32 t = st.tex[d.ps->tex_res & 15];
		if (0 && t && is_rt(*(u32 *)(t + 0x24)) && !rt_latest(*(u32 *)(t + 0x24))) { rskipped++; if (gx2_trace) { LOG("  -> skipped: samples a render target not drawn"); logf_("     tex image", 0, 0, *(u32 *)(t + 0x24), 1); logf_("     w", 0, 0, *(u32 *)(t + 4), 2); logf_("     h", 0, 0, *(u32 *)(t + 8), 2); } return; }
	}
	if (!d.ps->recipe) ps_classify(d.ps);
	d.vsr = vsr; d.psr = psr;
	d.nstr = streams_for(st.fs, vsr, d.str);
	/* ps inputs by semantic: VS param export i has semantic spi_vs_out_id[i/4] byte i%4 */
	for (k = 0; k < 4; k++) {
		u32 sem = psr[5 + k] & 0xFF, p;
		d.ps_from_vs[k] = -1;
		if (k >= psr[4]) continue;
		for (p = 0; p < 16; p++) if (((vsr[4 + p / 4] >> (8 * (p % 4))) & 0xFF) == sem) { d.ps_from_vs[k] = (int)p; break; }
	}
	/* viewport -> framebuffer */
	cbw = *(u32 *)(st.cb + 4); cbh = *(u32 *)(st.cb + 8);
	vp = (float *)st.viewport;
	if (vp[2] != 0 && vp[3] != 0 && vp[2] == vp[2] && vp[3] == vp[3]) {      /* a negative height flips y (offscreen passes) */
		d.sx = vp[2] * cw / cbw; d.sy = vp[3] * ch / cbh; d.ox = vp[0] * cw / cbw; d.oy = vp[1] * ch / cbh;
	} else { d.sx = (float)cw; d.sy = (float)ch; }
	/* pixel side */
	if (d.ps->recipe >= RC_TEX && d.ps->recipe <= RC_TEXCOLOR && d.ps->recipe != RC_COLOR) {
		u32 t = st.tex[d.ps->tex_res & 15];
		d.tex = tex_get(t);
		if (st.samp[d.ps->tex_res & 15]) d.wrap = (*(u32 *)st.samp[d.ps->tex_res & 15] & 7) == 0;
	}
	if (d.ps->recipe == RC_TEXMAD) {
		const struct alu *a = 0;
		for (k = 0; k < (u32)d.ps->nalu; k++) if (d.ps->alus[k].op3 && d.ps->alus[k].inst == 0x10 && d.ps->alus[k].s[1].sel >= 256) { a = &d.ps->alus[k]; break; }
		if (a) for (k = 0; k < 4; k++) { d.c1[k] = uf(st.psc[(a->s[1].sel - 256) * 4 + k]); d.c0[k] = uf(st.psc[(a->s[2].sel - 256) * 4 + k]); }
	}
	{ int pass; for (pass = 0; pass < 2; pass++) {                           /* again if the cache was flushed meanwhile */
	u32 g0 = tex_gen;
	for (k = 0; k < 16; k++) d.tx[k] = 0;
	for (k = 0; k < (u32)d.ps->nfe; k++) {
		const struct fetch *f = &d.ps->fe[k];
		u32 r = f->res & 15, t = st.tex[r];
		if (((f->inst < 0x10 || f->inst > 0x1F) && f->inst != 0x0F) || d.tx[r] || !t) continue;
		if (is_rt(*(u32 *)(t + 0x24)) && !rt_latest(*(u32 *)(t + 0x24))) continue;   /* a target never drawn: white */
		d.tx[r] = tex_get(t);
		if (d.tx[r] && !d.tx[r]->px) d.tx[r] = 0;
		if (st.samp[r]) d.twrap[r] = (*(u32 *)st.samp[r] & 7) == 0;
	}
	if (tex_gen == g0) break;
	} if (tex_gen) for (k = 0; k < 16; k++) if (d.tx[k] && !d.tx[k]->px) d.tx[k] = 0; }
	{	/* depth-based screen effects (fog, depth of field) composite over the scene; our depth and
		   aliased pool targets make them cover it, so they are left out for now */
		int dz = 0;
		for (k = 0; k < 16; k++) if (st.tex[k] && is_depth(*(u32 *)(st.tex[k] + 0x24))) dz = 1;
		if (dz && (st.colorctl[1] & 1)) { rskipped++; if (gx2_trace) LOG("  -> skipped: depth effect"); return; }
		for (k = 0; k < (u32)d.ps->nfe; k++) {                                 /* reads its own target: feedback pass */
			u32 t = st.tex[d.ps->fe[k].res & 15];
			if (d.ps->fe[k].inst < 0x10 || d.ps->fe[k].inst > 0x1F || !t) continue;
			if (*(u32 *)(t + 0x24) == *(u32 *)(st.cb + 0x24) && *(u32 *)(t + 4) == *(u32 *)(st.cb + 4) && *(u32 *)(t + 8) == *(u32 *)(st.cb + 8)) {
				rskipped++; if (gx2_trace) LOG("  -> skipped: samples its own target"); return;
			}
		}
	}
	for (k = 0; k < 256 * 4; k++) psC[k] = uf(st.psc[k]);
	frag_dbg = gx2_trace; vert_dbg = gx2_trace ? 3 : 0;
	d.blend = (st.colorctl[1] & 1) != 0;
	d.bsrc = (int)st.blend[1]; d.bdst = (int)st.blend[2]; d.sep = (int)st.blend[4]; d.asrc = (int)st.blend[5]; d.adst = (int)st.blend[6];
	d.ztest = (int)st.depth[0]; d.zwrite = (int)st.depth[1]; d.zfunc = (int)st.depth[2];
	if (d.ztest && !czb && cur_rt) { czb = rt_depth(); cfb = cur_rt->px; }
	if ((d.ztest || d.zwrite) && cur_rt) cur_rt->zimg = cur_zimg;
	d.cull_front = (int)st.polyctl[1]; d.cull_back = (int)st.polyctl[2];
	if (st.polyctl[0]) { int t = d.cull_front; d.cull_front = d.cull_back; d.cull_back = t; }
	d.cull_front = d.cull_back = 0;                                          /* winding of the offscreen passes is not settled: draw both sides, the z test hides the back */
	d.atest = (int)st.alphatest[0]; d.afunc = (int)st.alphatest[1]; d.aref = uf(st.alphatest[2]);
	for (k = 0; k < 256 * 4; k++) vsC[k] = uf(st.vsc[k]);
	vcache_gen += 0x01000000;
	if (!vcache_gen) vcache_gen = 0x01000000;
	rdraws++;
	/* primitives */
#define IDX(n) (indices ? (itype == 9 || itype == 1 ? ((u32 *)indices)[(n)] : ((u16 *)indices)[(n)]) : first + (n))
	switch (mode) {
	case 4:                                                                  /* triangles */
		for (i = 0; i + 2 < count; i += 3) tri(&d, vget(&d, IDX(i)), vget(&d, IDX(i + 1)), vget(&d, IDX(i + 2)));
		break;
	case 5:                                                                  /* fan */
		for (i = 1; i + 1 < count; i++) tri(&d, vget(&d, IDX(0)), vget(&d, IDX(i)), vget(&d, IDX(i + 1)));
		break;
	case 6:                                                                  /* strip */
		for (i = 0; i + 2 < count; i++) {
			if (i & 1) tri(&d, vget(&d, IDX(i + 1)), vget(&d, IDX(i)), vget(&d, IDX(i + 2)));
			else tri(&d, vget(&d, IDX(i)), vget(&d, IDX(i + 1)), vget(&d, IDX(i + 2)));
		}
		break;
	case 0x13:                                                               /* quads */
		for (i = 0; i + 3 < count; i += 4) {
			for (k = 0; k < 4; k++) idx[k] = IDX(i + k);
			tri(&d, vget(&d, idx[0]), vget(&d, idx[1]), vget(&d, idx[2]));
			tri(&d, vget(&d, idx[0]), vget(&d, idx[2]), vget(&d, idx[3]));
		}
		break;
	case 0x11: {                                                             /* rects: 3 corners, the 4th is implied */
		for (i = 0; i + 2 < count; i += 3) {
			struct vout *a = vget(&d, IDX(i)), *b = vget(&d, IDX(i + 1)), *c = vget(&d, IDX(i + 2)), e;
			tri(&d, a, b, c);
			e = *b;
			e.x = c->x + b->x - a->x; e.y = c->y + b->y - a->y;
			for (k = 0; k < 16; k++) ((float *)e.in)[k] = ((float *)c->in)[k] + ((float *)b->in)[k] - ((float *)a->in)[k];
			tri(&d, b, &e, c);
		}
		break; }
	}
#undef IDX
	if (gx2_trace) {
		static u32 lt, lc, lp, lw, la, lcu, lb, lz, first = 1;
		if (first) { first = 0; lt = st_tri0; lc = st_cov0; lp = st_px0; lw = st_w0; la = st_area0; lcu = st_cull0; lb = st_box0; lz = st_z0; }
		char b[160], *p = fmt_str(b, "  stats tri "); p = fmt_dec(p, (s32)(st_tri - lt)); p = fmt_str(p, " w "); p = fmt_dec(p, (s32)(st_w - lw));
		p = fmt_str(p, " area "); p = fmt_dec(p, (s32)(st_area - la)); p = fmt_str(p, " cull "); p = fmt_dec(p, (s32)(st_cull - lcu)); p = fmt_str(p, " box "); p = fmt_dec(p, (s32)(st_box - lb));
		p = fmt_str(p, " cov "); p = fmt_dec(p, (s32)(st_cov - lc)); p = fmt_str(p, " z "); p = fmt_dec(p, (s32)(st_z - lz)); p = fmt_str(p, " px "); p = fmt_dec(p, (s32)(st_px - lp));
		{ float *v = (float *)st.viewport; p = fmt_str(p, " vp "); p = fmt_dec(p, (s32)v[0]); p = fmt_str(p, ","); p = fmt_dec(p, (s32)v[1]); p = fmt_str(p, ","); p = fmt_dec(p, (s32)v[2]); p = fmt_str(p, ","); p = fmt_dec(p, (s32)v[3]);
		  p = fmt_str(p, " pc "); p = fmt_dec(p, (s32)st.polyctl[0]); p = fmt_dec(p, (s32)st.polyctl[1]); p = fmt_dec(p, (s32)st.polyctl[2]); }
		LOG(b); lt = st_tri; lc = st_cov; lp = st_px; lw = st_w; la = st_area; lcu = st_cull; lb = st_box; lz = st_z;
	}
	if (gx2_trace) {
		static u32 nd;
		char nm[40], *p = fmt_str(nm, "snap");
		p = fmt_dec(p, (s32)(1000 + nd++)); p = fmt_str(p, "_"); p = fmt_dec(p, cw); p = fmt_str(p, "x"); p = fmt_dec(p, ch);
		p = fmt_str(p, "_"); p = fmt_hex(p, st.cb ? *(u32 *)(st.cb + 0x24) : 0, 8); fmt_str(p, ".rgba");
		sim_dump(nm, (u32)cfb, cw * ch * 4);                               /* the target after this draw */
	}
}

/* framebuffer -> TV */
static void render_present(void)
{
	u32 x, y;
	if (!rfb) return;
	if (sim) {
		static u32 n;
		if (n == 59 || n == 300) {
			logf_("render: drawn", 0, 0, rdraws, 2); logf_("render: skipped", 0, 0, rskipped, 2);
			logf_("render: targets", 0, 0, (u32)nrt, 2); logf_("render: drc", 0, 0, drc_img, 1);
		}
		if (n == 59 || n == 5) {                          /* harness: dump the offscreen targets */
			int k;
			logf_("tri", 0, 0, st_tri, 2); logf_(" rej w<=0", 0, 0, st_w, 2); logf_(" rej area", 0, 0, st_area, 2); logf_(" rej cull", 0, 0, st_cull, 2);
			logf_(" rej box", 0, 0, st_box, 2); logf_(" px covered", 0, 0, st_cov, 2); logf_(" px z-fail", 0, 0, st_z, 2); logf_(" px written", 0, 0, st_px, 2);
			for (k = 0; k < nrtb; k++) {
				char nm[48], *p = fmt_str(nm, "rt");
				p = fmt_dec(p, k); p = fmt_str(p, "_"); p = fmt_dec(p, (s32)rtbs[k].w); p = fmt_str(p, "x"); p = fmt_dec(p, (s32)rtbs[k].h);
				p = fmt_str(p, "_"); p = fmt_hex(p, rtbs[k].img, 8); fmt_str(p, ".rgba");
				sim_dump(nm, (u32)rtbs[k].px, rtbs[k].w * rtbs[k].h * 4);
			}
		}
		if ((++n % 60) == 0 || n <= 8 || (n < 60 && n % 6 == 0)) {
			char nm[32], *p = fmt_str(nm, "frame");
			p = fmt_dec(p, (s32)n); fmt_str(p, ".rgba");
			sim_dump(nm, (u32)rfb, FBW * FBH * 4);
		}
		return;
	}
	fb_picture = 1;
	for (y = 0; y < FBH; y++) {
		const u32 *s = rfb + y * FBW;
		u32 *d0 = fb + (2 * y) * (FB_W / 2), *d1 = d0 + FB_W / 2;
		for (x = 0; x < FBW; x++) {                                       /* one pixel -> 2x2 on the XFB */
			u32 a = s[x], r = a >> 24, g = (a >> 16) & 255, bl = (a >> 8) & 255;
			u32 yy = 16 + ((299 * r + 587 * g + 114 * bl) / 1000) * 219 / 255;
			s32 cb = (-169 * (s32)r - 331 * (s32)g + 500 * (s32)bl) / 1000 + 128;
			s32 cr = (500 * (s32)r - 419 * (s32)g - 81 * (s32)bl) / 1000 + 128;
			u32 v = (yy << 24) | ((u32)cb << 16) | (yy << 8) | (u32)cr;
			if (2 * y < fb_h) d0[x] = v;
			if (2 * y + 1 < fb_h) d1[x] = v;
		}
	}
	fb_flush();
}
