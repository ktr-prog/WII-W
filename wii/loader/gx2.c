/*
 * GX2 (Wii U graphics) on the Wii.
 *
 * Stage A: answer every query the menu makes during setup (surface sizes, shader register counts,
 * swap status), keep display lists as recorded call lists we replay, pace frames with the real
 * vsync, and count the draw calls of each frame. Rendering through GX follows on top of this.
 * Included from rt.c.
 */

/* ---- display lists: we record calls (id + registers) and replay them ---- */
struct dlrec { u32 id, pad; u32 a[8]; double f[6]; u32 pad2[2]; };     /* 96 bytes: GX2 lists are 32-byte multiples */
static struct { u32 buf, size, used; int on; } dl;
static int dl_replaying;
static int gx2_is_recordable(u32 id);
static u64 gx2_record(u32 id, u32 *a, double *f)
{
	struct dlrec *r;
	u32 extra = 0;
	const char *n = imp_name(id);
	/* uniform data is copied into the list (the caller's buffer is usually on its stack) */
	int copy = !scmp(n, "GX2SetVertexUniformReg") || !scmp(n, "GX2SetPixelUniformReg") || !scmp(n, "GX2SetGeometryUniformReg");
	if (copy) extra = (a[1] * 4 + 31) & ~31u;
	if (dl.used + sizeof *r + extra > dl.size) return 0;
	r = (struct dlrec *)(dl.buf + dl.used);
	r->id = id;
	r->pad = extra;
	mcpy(r->a, a, 32);
	mcpy(r->f, f, 48);
	if (copy && a[2]) mcpy((u8 *)(r + 1), (void *)a[2], a[1] * 4);
	dl.used += sizeof *r + extra;
	return 0;
}

/* ---- frame statistics ---- */
static u32 gx2_frames, gx2_draws, gx2_draws_frame, gx2_clears;
static u64 gx2_frame_t0;

/* ---- surfaces ---- */
static u32 fmt_bpp(u32 fmt)
{
	switch (fmt & 0x3F) {
	case 0x01: return 8;                       /* R8 */
	case 0x02: case 0x05: case 0x07: case 0x08: case 0x0A: case 0x0B: case 0x0C: return 16;
	case 0x0D: case 0x0E: case 0x0F: case 0x10: case 0x11: case 0x16: case 0x19: case 0x1A: case 0x1B: case 0x1C: return 32;
	case 0x1D: case 0x1E: case 0x1F: return 64;
	case 0x20: case 0x22: case 0x23: return 128;
	case 0x31: case 0x34: return 4 * 16 / 4;   /* BC1/BC4: 8 bytes per 4x4 block -> handled below */
	case 0x32: case 0x33: case 0x35: return 8 * 16 / 8;
	default: return 32;
	}
}
static int fmt_block(u32 fmt) { u32 f = fmt & 0x3F; return f >= 0x31 && f <= 0x35; }
static u32 fmt_block_bytes(u32 fmt) { u32 f = fmt & 0x3F; return (f == 0x31 || f == 0x34) ? 8 : 16; }

/* GX2Surface: dim, width, height, depth, mipLevels, format, aa, use, imageSize, image, mipmapSize,
   mipmaps, tileMode, swizzle, alignment, pitch, mipLevelOffset[13].
   Sizes follow AddrLib for thin1 tiling (4 banks, 2 pipes, 256-byte groups): the menu checks them,
   and CPU-written textures must be untiled the same way before GX uses them. */
static void level_layout(u32 we, u32 he, u32 bpp, u32 req, u32 *mode, u32 *pitch, u32 *ph, u32 *align)
{
	u32 m = req, pa;
	if (m == 16) {                                        /* GX2_TILE_MODE_LINEAR_SPECIAL: untouched rows */
		*pitch = we; *ph = he; *align = 0x100; *mode = 16;
		return;
	}
	if (m == 0 || m >= 4) {
		pa = 32 * ((256 / bpp / 8) > 1 ? 256 / bpp / 8 : 1);
		m = (we >= pa && he >= 16) ? 4 : 2;                 /* 2D thin1, or 1D for small levels */
	}
	if (m == 4) {
		pa = 32 * ((256 / bpp / 8) > 1 ? 256 / bpp / 8 : 1);
		*pitch = (we + pa - 1) / pa * pa; *ph = (he + 15) & ~15u; *align = 0x100;     /* real GX2 says 0x800; data placed by files is only 0x100-aligned and we never DMA it */
	} else if (m == 2 || m == 3) {
		u32 p = (we + 7) & ~7u;
		while ((p * 8 * bpp / 8) % 256) p += 8;
		*pitch = p; *ph = (he + 7) & ~7u; *align = 256; m = 2;
	} else {
		u32 al = 256 * 8 / bpp; if (al < 64) al = 64;
		*pitch = (we + al - 1) / al * al; *ph = he; *align = 256; m = 1;
	}
	*mode = m;
}
static void surface_calc(u32 *s)
{
	u32 w = s[1] ? s[1] : 1, h = s[2] ? s[2] : 1, d = s[3] ? s[3] : 1, mips = s[4] ? s[4] : 1, fmt = s[5];
	u32 blk = fmt_block(fmt) ? 4 : 1, bpp = fmt_block(fmt) ? fmt_block_bytes(fmt) * 8 : fmt_bpp(fmt);
	u32 req = s[12], lv, total = 0, mw = w, mh = h, req0 = s[12];
	if (bpp < 8) bpp = 8;
	for (lv = 0; lv < mips && lv < 14; lv++) {
		u32 mode, pitch, ph, al, size;
		level_layout((mw + blk - 1) / blk, (mh + blk - 1) / blk, bpp, req, &mode, &pitch, &ph, &al);
		size = pitch * ph * (bpp / 8) * d;
		if (lv == 0) {
			s[8] = (size + al - 1) & ~(al - 1); s[12] = mode; s[14] = al; s[15] = pitch * blk;
		} else {
			total = (total + al - 1) & ~(al - 1);
			if (lv - 1 < 13) s[16 + lv - 1] = total;
			total += size;
		}
		mw = mw > 1 ? mw / 2 : 1;
		mh = mh > 1 ? mh / 2 : 1;
	}
	s[10] = (total + 0xFF) & ~0xFFu;
	if (mips > 1) s[16] = 0;
	if (sim && *(volatile u32 *)0x80003F10) {
		char b[120], *p = fmt_str(b, "surf w "); p = fmt_dec(p, w); p = fmt_str(p, " h "); p = fmt_dec(p, h);
		p = fmt_str(p, " fmt "); p = fmt_hex(p, fmt, 3); p = fmt_str(p, " req "); p = fmt_dec(p, req0);
		p = fmt_str(p, " mode "); p = fmt_dec(p, s[12]); p = fmt_str(p, " use "); p = fmt_hex(p, s[7], 2);
		p = fmt_str(p, " size "); p = fmt_hex(p, s[8], 6); p = fmt_str(p, " al "); p = fmt_hex(p, s[14], 4);
		LOG(b);
	}
	/* Colour/depth buffers live in the Wii's EFB; when one is also sampled as a texture, the GX
	   layer copies the EFB into a texture of its own. Either way the menu's memory for it is
	   never touched, so it only gets a token allocation. */
	if ((s[7] & 6) && !bigmem) { s[8] = 0x800; s[10] = 0; }
	/* Screen-sized textures (1280x720 TV, 854x480 GamePad) are the render layers' targets: the
	   GPU draws into them and nothing on the CPU fills them, so the same goes for them. */
	else if (!bigmem && w >= 640 && h >= 360) { s[8] = 0x800; s[10] = 0; }
}

/* ---- handlers ---- */
static void render_init(void);
H(GX2Init) { UNUSED; LOG("GX2Init"); gx2_frame_t0 = tb64(); render_init(); return 0; }
H(GX2CalcTVSize)
{
	/* (renderMode, surfaceFormat, bufferingMode, *size, *scaleNeeded) */
	static const u32 dims[][2] = { { 640, 480 }, { 640, 480 }, { 854, 480 }, { 1280, 720 }, { 1280, 720 }, { 1920, 1080 }, { 1920, 1080 } };
	u32 m = a[0] < 7 ? a[0] : 3;
	UNUSED;
	/* the menu never reads its scan buffers back; we render to the Wii's own framebuffer */
	(void)dims; (void)m;
	if (a[3]) *(u32 *)a[3] = 0x1000;
	if (a[4]) *(u32 *)a[4] = 0;
	return 0;
}
H(GX2CalcDRCSize) { UNUSED; if (a[3]) *(u32 *)a[3] = 0x1000; if (a[4]) *(u32 *)a[4] = 0; return 0; }
/* agl::TextureData::initialize (0x80923b28..0x80923d00 in this men.rpx) sets up the dynamic
   textures that are render targets (screen copies, blur and bloom buffers). Large ones get a
   token size: the GX layer keeps their contents itself. */
#define AGL_TEXINIT_START 0x80923b28u
#define AGL_TEXINIT_END 0x80923d00u
H(GX2CalcSurfaceSizeAndAlignment)
{
	u32 *sf = (u32 *)a[0], lr = stk[-1];
	UNUSED;
	surface_calc(sf);
	if (sim && *(volatile u32 *)0x80003F10) logf_("   surf lr", 0, 0, lr, 1);
	/* big agl textures are render targets the CPU never fills: no memory for them. Not below
	   512x512: the sensor bar picture (600x200) is a TGA the CPU decodes into its texture. */
	if (!bigmem && lr >= AGL_TEXINIT_START && lr < AGL_TEXINIT_END && sf[1] * sf[2] >= 512 * 512) { sf[8] = 0x800; sf[10] = 0; }
	/* FFL draws each Mii's face, mask and icon (RGBA8 at 0x807ee590) on the GPU: render targets
	   as well (12 Miis took 3.3 MB of the dynamic texture pool) */
	else if (!bigmem && lr == 0x807EE590 && (sf[5] & 0xff) == 0x1a) { sf[8] = 0x800; sf[10] = 0; }
	/* the render layers' light probe cube maps (128x128x6, formats 0x2b/0x33, 1.5-2 MB each) are
	   GPU-only as well. Not the 0x1d ones: their sizes size a buffer the CPU fills. */
	else if (!bigmem && lr >= AGL_TEXINIT_START && lr < AGL_TEXINIT_END && sf[3] > 1 &&
	         ((sf[5] & 0xff) == 0x2b || (sf[5] & 0xff) == 0x33)) { sf[8] = 0x800; sf[10] = 0; }
	return 0;
}
H(GX2CalcColorBufferAuxInfo) { UNUSED; if (a[1]) *(u32 *)a[1] = 0; if (a[2]) *(u32 *)a[2] = 0x800; return 0; }
H(GX2CalcDepthBufferHiZInfo) { UNUSED; if (a[1]) *(u32 *)a[1] = 0; if (a[2]) *(u32 *)a[2] = 0x800; return 0; }
/* our fetch "program": 'WFS0', count, then the GX2AttribStream entries (0x20 bytes each) */
H(GX2CalcFetchShaderSizeEx) { UNUSED; return R(a[0] * 0x20 + 0x40); }
H(GX2InitFetchShaderEx)
{
	/* (fs, buffer, count, attribs, type, tess). GX2FetchShader is 0x20 bytes: type, regs, size,
	   data, attribCount, numDivisors, divisors[2]. The attribute streams are copied into the
	   program buffer, so the fetch shader stays valid after the caller's array is gone. */
	u32 *fs = (u32 *)a[0], *prog = (u32 *)a[1];
	UNUSED;
	if (!fs) return 0;
	mset(fs, 0, 0x20);
	fs[0] = a[4];
	fs[2] = a[2] * 0x20 + 0x40;
	fs[3] = a[1];
	fs[4] = a[2];
	if (prog) {
		prog[0] = 0x57465330;                  /* "WFS0" */
		prog[1] = a[2];
		if (a[3]) mcpy(prog + 16, (void *)a[3], a[2] * 0x20);
		flush_range((u32)prog, a[2] * 0x20 + 0x40);
	}
	return 0;
}
/* geometry shader ring buffers are GPU-only (agl put 2.25 MB of them in MEM1); the Wii has no
   geometry shaders, so a token size */
H(GX2CalcGeometryShaderInputRingBufferSize) { UNUSED; return R(bigmem ? a[0] << 14 : 0x100); }
H(GX2CalcGeometryShaderOutputRingBufferSize) { UNUSED; return R(bigmem ? a[0] << 14 : 0x100); }
H(GX2GetVertexShaderGPRs) { UNUSED; return R(64); }
H(GX2GetPixelShaderGPRs) { UNUSED; return R(64); }
H(GX2GetGeometryShaderGPRs) { UNUSED; return R(32); }
H(GX2GetVertexShaderStackEntries) { UNUSED; return R(32); }
H(GX2GetPixelShaderStackEntries) { UNUSED; return R(32); }
H(GX2GetGeometryShaderStackEntries) { UNUSED; return R(16); }
H(GX2GetSystemDRCMode) { UNUSED; return R(1); }
H(GX2TempGetGPUVersion) { UNUSED; return R(2); }
H(GX2GetLastFrame) { UNUSED; return R(0); }
H(GX2GetSwapStatus)
{
	/* (*swapCount, *flipCount, *lastFlip(u64), *lastVsync(u64)) */
	u64 t = tb64();
	UNUSED;
	if (a[0]) *(u32 *)a[0] = gx2_frames;
	if (a[1]) *(u32 *)a[1] = gx2_frames;
	if (a[2]) *(u64 *)a[2] = t;
	if (a[3]) *(u64 *)a[3] = t;
	return 0;
}
H(GX2CPUTimeToGPUTime) { UNUSED; return ((u64)a[0] << 32) | a[1]; }
H(GX2GPUTimeToCPUTime) { UNUSED; return ((u64)a[0] << 32) | a[1]; }

static void dump_threads(void)
{
	int i, k;
	LOG("-- threads at frame 200:");
	for (i = 0; i < MAXTHR; i++) if (thr[i].state != T_FREE) {
		char b[200], *p = fmt_str(b, "   st ");
		u32 sp = thr[i].c.r1;
		p = fmt_dec(p, thr[i].state); p = fmt_str(p, " prio "); p = fmt_dec(p, thr[i].prio);
		p = fmt_str(p, " wait "); p = fmt_hex(p, thr[i].waitobj, 8);
		p = fmt_str(p, " bt");
		for (k = 0; k < 10 && sp > 0x80000000 && sp < 0xCC000000; k++) {
			u32 nsp = *(u32 *)sp;
			if (nsp <= sp || nsp >= 0xCC000000) break;
			*p++ = ' '; p = fmt_hex(p, *(u32 *)(nsp + 4), 8);
			sp = nsp;
		}
		*p = 0;
		LOG(b);
	}
}

/* frame pacing: one menu frame per TV frame */
/* Wait for the next TV frame. The thread sleeps until shortly before it, so the menu's other
   threads (loading, workers) run meanwhile - on the Wii U they had their own cores. */
static u64 next_vsync;
static void wait_vsync(void)
{
	u64 now = tb64(), frame = TICKS_PER_SEC / 60;
	if (!next_vsync || now > next_vsync + frame) next_vsync = now + frame;
	if (cur && now + TICKS_PER_SEC / 1000 < next_vsync) {
		cur->state = T_SLEEP;
		cur->wake = next_vsync - (sim ? 0 : TICKS_PER_SEC / 1000);
		schedule();
	}
	if (!sim) {                                /* line up with the real retrace */
		u16 prev = vi_r16(0x2c) & 0x7FF, v;
		u32 t0 = mftb();
		for (;;) {
			v = vi_r16(0x2c) & 0x7FF;
			if (v < prev) break;
			prev = v;
			if (mftb() - t0 > 3u * TB_PER_MS) break;
		}
	}
	now = tb64();
	next_vsync = (now > next_vsync + frame / 2 ? now : next_vsync) + frame;
}
static void gx2_present(void);
H(GX2WaitForVsync) { UNUSED; wait_vsync(); idle_poll(); return 0; }
H(GX2SwapScanBuffers)
{
	UNUSED;
	gx2_present();
	gx2_frames++;
	gx2_trace = sim && *(volatile u32 *)0x80003F08 == gx2_frames;
	if (gx2_trace) LOG("-- frame trace on");
	if (sim && gx2_frames == 200) dump_threads();
	if (gx2_frames <= 3 || gx2_frames % 60 == 0) {
		char b[96], *p = fmt_str(b, "frame ");
		p = fmt_dec(p, (s32)gx2_frames); p = fmt_str(p, ": draws "); p = fmt_dec(p, (s32)gx2_draws_frame);
		p = fmt_str(p, " clears "); p = fmt_dec(p, (s32)gx2_clears);
		p = fmt_str(p, " rt free "); p = fmt_dec(p, (s32)exph_free_total(heap_rt, 0));
		LOG(b);
	}
	gx2_draws_frame = 0;
	gx2_clears = 0;
	return 0;
}
H(GX2DrawDone) { UNUSED; return R(1); }
H(GX2Flush) { UNUSED; return 0; }

/* display lists */
H(GX2BeginDisplayListEx) { UNUSED; dl.buf = a[0]; dl.size = a[1]; dl.used = 0; dl.on = 1; return 0; }
H(GX2EndDisplayList) { u32 n = dl.used; UNUSED; dl.on = 0; return R(n); }
H(GX2GetCurrentDisplayList) { UNUSED; if (a[0]) *(u32 *)a[0] = dl.on ? dl.buf : 0; if (a[1]) *(u32 *)a[1] = dl.on ? dl.size : 0; return R(dl.on); }
H(GX2GetDisplayListWriteStatus) { UNUSED; return R(dl.on); }
static u64 gx2_replay(u32 buf, u32 size)
{
	u32 o;
	dl_replaying++;
	for (o = 0; o + sizeof(struct dlrec) <= size; o += sizeof(struct dlrec) + ((struct dlrec *)(buf + o))->pad) {
		struct dlrec *r = (struct dlrec *)(buf + o);
		u32 aa[8];
		double ff[8];
		if (r->id == 0xFFFFFFFF) continue;
		mcpy(aa, r->a, 32);
		mcpy(ff, r->f, 48);
		if (r->pad) aa[2] = (u32)(r + 1);
		ff[6] = ff[7] = 0;
		if (gx2_trace && r->id < H->nf) {
			char b[160], *p = fmt_str(b, "    > ");
			int k;
			p = fmt_str(p, imp_name(r->id));
			for (k = 0; k < 6; k++) { *p++ = ' '; p = fmt_hex(p, aa[k], 8); }
			LOG(b);
		}
		if (r->id < H->nf && handler[r->id]) handler[r->id](aa, ff, aa);
	}
	dl_replaying--;
	return 0;
}
H(GX2CallDisplayList) { UNUSED; return gx2_replay(a[0], a[1]); }
H(GX2DirectCallDisplayList) { UNUSED; return gx2_replay(a[0], a[1]); }

/* context states: the shadow display list is a short list of no-op records in our format */
static void ctx_dl_init(u32 st)
{
	u32 *w = (u32 *)(st + 0x9900), k;
	for (k = 0; k < 0x100 / 4; k++) w[k] = 0xFFFFFFFF;
	*(u32 *)(st + 0x9800) = 0x100;
}
H(GX2SetupContextStateEx) { UNUSED; if (a[0]) ctx_dl_init(a[0]); return 0; }
H(GX2SetupContextState) { UNUSED; if (a[0]) ctx_dl_init(a[0]); return 0; }
H(GX2GetContextStateDisplayList)
{
	UNUSED;
	if (a[0] && *(u32 *)(a[0] + 0x9800) != 0x100) ctx_dl_init(a[0]);
	if (a[1]) *(u32 *)a[1] = a[0] + 0x9900;
	if (a[2]) *(u32 *)a[2] = 0x100;
	return 0;
}
H(GX2SetContextState) { UNUSED; return 0; }

static u32 f2bits(double d) { float x = (float)d; u32 u; mcpy(&u, &x, 4); return u; }

/* ---- render state ---- */
static struct {
	u32 fs, vs, ps;
	u32 vsc[256 * 4], psc[256 * 4];            /* uniform registers (floats as words) */
	u32 vub[16], pub[16];                      /* uniform blocks: buffer pointers */
	u32 vubsz[16], pubsz[16];
	u32 tex[16], samp[16];
	u32 ab[16], absz[16], abstride[16];        /* attribute buffers */
	u32 blend[8], colorctl[4], depth[8], alphatest[3];
	u32 cb, viewport[6], scissor[4];
	u32 polyctl[8];
} st;
H(GX2SetFetchShader) { UNUSED; st.fs = a[0]; return 0; }
/* shaders too are latched at bind time (agl refills its shader structs for the next pass) */
static u32 vs_snap[0x140 / 4] __attribute__((aligned(32))), ps_snap[0xF0 / 4] __attribute__((aligned(32)));
H(GX2SetVertexShader) { UNUSED; if (a[0]) { mcpy(vs_snap, (void *)a[0], 0x134); st.vs = (u32)vs_snap; } else st.vs = 0; return 0; }
H(GX2SetPixelShader) { UNUSED; if (a[0]) { mcpy(ps_snap, (void *)a[0], 0xE8); st.ps = (u32)ps_snap; } else st.ps = 0; return 0; }
H(GX2SetVertexUniformReg) { UNUSED; if (a[0] + a[1] <= 1024 && a[2]) mcpy(&st.vsc[a[0]], (void *)a[2], a[1] * 4); return 0; }
H(GX2SetPixelUniformReg) { UNUSED; if (a[0] + a[1] <= 1024 && a[2]) mcpy(&st.psc[a[0]], (void *)a[2], a[1] * 4); return 0; }
H(GX2SetVertexUniformBlock) { UNUSED; if (a[0] < 16) { st.vub[a[0]] = a[2]; st.vubsz[a[0]] = a[1]; } return 0; }
H(GX2SetPixelUniformBlock) { UNUSED; if (a[0] < 16) { st.pub[a[0]] = a[2]; st.pubsz[a[0]] = a[1]; } return 0; }
/* GX2 takes surface fields at bind time; agl changes its structs after binding (render buffers
   are re-pointed per pass), so keep a copy of what was bound */
static u32 tex_snap[16][0xA0 / 4] __attribute__((aligned(32))), cb_snap[0xA0 / 4] __attribute__((aligned(32)));
H(GX2SetPixelTexture) { UNUSED; if (a[1] < 16) { if (a[0]) { mcpy(tex_snap[a[1]], (void *)a[0], 0x9C); st.tex[a[1]] = (u32)tex_snap[a[1]]; } else st.tex[a[1]] = 0; } return 0; }
H(GX2SetPixelSampler) { UNUSED; if (a[1] < 16) st.samp[a[1]] = a[0]; return 0; }
H(GX2SetAttribBuffer) { UNUSED; if (a[0] < 16) { st.absz[a[0]] = a[1]; st.abstride[a[0]] = a[2]; st.ab[a[0]] = a[3]; } return 0; }
H(GX2SetBlendControl) { UNUSED; mcpy(st.blend, a, 32); return 0; }
H(GX2SetColorControl) { UNUSED; mcpy(st.colorctl, a, 16); return 0; }
H(GX2SetDepthStencilControl) { UNUSED; mcpy(st.depth, a, 32); return 0; }
H(GX2SetAlphaTest) { UNUSED; st.alphatest[0] = a[0]; st.alphatest[1] = a[1]; st.alphatest[2] = f2bits(f[0]); return 0; }
H(GX2SetPolygonControl) { UNUSED; mcpy(st.polyctl, a, 32); return 0; }
static void rt_note(u32 cb);
static void depth_note(u32 img);
H(GX2SetDepthBuffer) { UNUSED; if (a[0]) depth_note(*(u32 *)(a[0] + 0x24)); return 0; }
H(GX2SetColorBuffer) { UNUSED; if (a[1] == 0) { if (a[0]) { mcpy(cb_snap, (void *)a[0], 0x9C); st.cb = (u32)cb_snap; } else st.cb = 0; } rt_note(a[0]); return 0; }
H(GX2SetViewport) { u32 k; UNUSED; for (k = 0; k < 6; k++) st.viewport[k] = f2bits(f[k]); return 0; }
H(GX2SetScissor) { UNUSED; mcpy(st.scissor, a, 16); return 0; }

/* harness: dump everything one draw uses, for offline work on the renderer */
static u32 trace_ev;
static void ev_name(char *d, const char *kind)
{
	char *p = fmt_str(d, "ev");
	trace_ev++;
	if (trace_ev < 100) *p++ = '0';
	if (trace_ev < 10) *p++ = '0';
	p = fmt_dec(p, (s32)trace_ev);
	*p++ = '_'; p = fmt_str(p, kind); *p = 0;
}
static void sim_dump(const char *name, u32 addr, u32 len)
{
	u32 o;
	if (!sim || !addr || !len) return;
	for (o = 0; o < len; o += 0x8000) {
		u32 n = len - o > 0x8000 ? 0x8000 : len - o;
		sim_call(3, name, o, n, addr + o, 0, 0);
	}
}
static void dump_draw(u32 n, u32 *a)
{
	char d[64], b[96];
	int k;
	(void)n;
	ev_name(d, "draw");
#define DN(x) (fmt_str(fmt_str(fmt_str(b, d), "/"), x), b)
	sim_dump(DN("args"), (u32)a, 32);
	sim_dump(DN("vs"), st.vs, 0x134);
	if (st.vs) sim_dump(DN("vs.bin"), *(u32 *)(st.vs + 0xD4), *(u32 *)(st.vs + 0xD0));
	sim_dump(DN("ps"), st.ps, 0x100);
	if (st.ps) sim_dump(DN("ps.bin"), *(u32 *)(st.ps + 0xA8), *(u32 *)(st.ps + 0xA4));
	sim_dump(DN("fs"), st.fs, 0x20);
	if (st.fs) sim_dump(DN("fs.bin"), *(u32 *)(st.fs + 12), *(u32 *)(st.fs + 8));
	sim_dump(DN("vsc"), (u32)st.vsc, sizeof st.vsc);
	sim_dump(DN("psc"), (u32)st.psc, sizeof st.psc);
	for (k = 0; k < 4; k++) if (st.ab[k]) { char nm[8] = "ab0"; nm[2] = (char)('0' + k); sim_dump(DN(nm), st.ab[k], st.absz[k]); }
	sim_dump(DN("st"), (u32)&st, sizeof st);
	for (k = 0; k < 2; k++) if (st.tex[k]) {
		char nm[8] = "tex0"; nm[3] = (char)('0' + k);
		sim_dump(DN(nm), st.tex[k], 0x9C);
		nm[0] = 'i'; nm[1] = 'm'; nm[2] = 'g';
		sim_dump(DN(nm), *(u32 *)(st.tex[k] + 0x24), *(u32 *)(st.tex[k] + 0x20));
	}
	if (a[3] && a[1]) sim_dump(DN("idx"), a[3], a[1] * 4);
	sim_dump(DN("cb"), st.cb, 0x9C);
	for (k = 0; k < 8; k++) if (st.samp[k]) { char nm[8] = "samp0"; nm[4] = (char)('0' + k); sim_dump(DN(nm), st.samp[k], 12); }
	for (k = 2; k < 8; k++) if (st.tex[k]) {
		char nm[8] = "tex0"; nm[3] = (char)('0' + k);
		sim_dump(DN(nm), st.tex[k], 0x9C);
		nm[0] = 'i'; nm[1] = 'm'; nm[2] = 'g';
		sim_dump(DN(nm), *(u32 *)(st.tex[k] + 0x24), *(u32 *)(st.tex[k] + 0x20));
	}
	for (k = 0; k < 16; k++) if (st.vub[k] && st.vubsz[k]) { char nm[8] = "vub00"; nm[3] = (char)('0' + k / 10); nm[4] = (char)('0' + k % 10); sim_dump(DN(nm), st.vub[k], st.vubsz[k]); }
	for (k = 0; k < 16; k++) if (st.pub[k] && st.pubsz[k]) { char nm[8] = "pub00"; nm[3] = (char)('0' + k / 10); nm[4] = (char)('0' + k % 10); sim_dump(DN(nm), st.pub[k], st.pubsz[k]); }
#undef DN
}

#include "render.c"

/* draws and clears */
H(GX2DrawEx) { UNUSED; gx2_draws++; gx2_draws_frame++; if (gx2_trace) dump_draw(gx2_draws_frame, a); render_draw(a[0], a[1], 0, 0, a[2]); return 0; }
H(GX2DrawIndexedEx) { UNUSED; gx2_draws++; gx2_draws_frame++; if (gx2_trace) dump_draw(gx2_draws_frame, a); render_draw(a[0], a[1], a[2], a[3], 0); return 0; }
static void dump_clear(u32 cb, double *f)
{
	char d[64], b[96];
	u32 c[4], k;
	if (!gx2_trace) return;
	ev_name(d, "clear");
	for (k = 0; k < 4; k++) c[k] = f2bits(f[k]);
	sim_dump(fmt_str(fmt_str(fmt_str(b, d), "/"), "rgba") - 4 ? b : b, (u32)c, 16);
	sim_dump(fmt_str(fmt_str(fmt_str(b, d), "/"), "cb") - 2 ? b : b, cb, 0x9C);
}
H(GX2ClearColor) { UNUSED; gx2_clears++; dump_clear(a[0], f); render_clear(a[0], f, 1, 0, 0); return 0; }
H(GX2ClearBuffersEx) { UNUSED; gx2_clears++; dump_clear(a[0], f); render_clear(a[0], f, 1, 1, (float)f[4]); return 0; }
H(GX2CopyColorBufferToScanBuffer)
{
	char d[64], b[96];
	UNUSED;
	if (a[1] == 4 && a[0]) drc_img = *(u32 *)(a[0] + 0x24);
	if (a[1] == 1 && a[0]) rt_to_tv(a[0]);
	if (gx2_trace) {
		ev_name(d, a[1] == 1 ? "scantv" : "scandrc");
		sim_dump(fmt_str(fmt_str(fmt_str(b, d), "/"), "cb") - 2 ? b : b, a[0], 0x9C);
	}
	return 0;
}
H(GX2ClearDepthStencilEx)
{
	UNUSED;
	if (target_select(st.cb) && czb) {                    /* depth of the colour target in use */
		u16 zz = (u16)(f[0] <= 0 ? 0 : (f[0] >= 1 ? 65535 : f[0] * 65535)); u32 k;
		for (k = 0; k < (u32)(cw * ch); k++) czb[k] = zz;
	}
	return 0;
}
H(GX2Invalidate) { UNUSED; if (a[1] && a[2]) tex_invalidate(a[1], a[2]); return 0; }

static void gx2_present(void) { render_present(); }

#define GE(n) { #n, h_##n }
static const struct hentry gx2_table[] = {
	GE(GX2Init), GE(GX2CalcTVSize), GE(GX2CalcDRCSize), GE(GX2CalcSurfaceSizeAndAlignment),
	GE(GX2CalcColorBufferAuxInfo), GE(GX2CalcDepthBufferHiZInfo), GE(GX2CalcFetchShaderSizeEx),
	GE(GX2InitFetchShaderEx), GE(GX2CalcGeometryShaderInputRingBufferSize), GE(GX2CalcGeometryShaderOutputRingBufferSize),
	GE(GX2GetVertexShaderGPRs), GE(GX2GetPixelShaderGPRs), GE(GX2GetGeometryShaderGPRs),
	GE(GX2GetVertexShaderStackEntries), GE(GX2GetPixelShaderStackEntries), GE(GX2GetGeometryShaderStackEntries),
	GE(GX2GetSystemDRCMode), GE(GX2TempGetGPUVersion), GE(GX2GetLastFrame), GE(GX2GetSwapStatus),
	GE(GX2CPUTimeToGPUTime), GE(GX2GPUTimeToCPUTime), GE(GX2WaitForVsync), GE(GX2SwapScanBuffers),
	GE(GX2DrawDone), GE(GX2Flush), GE(GX2BeginDisplayListEx), GE(GX2EndDisplayList), GE(GX2GetCurrentDisplayList),
	GE(GX2GetDisplayListWriteStatus), GE(GX2CallDisplayList), GE(GX2DirectCallDisplayList),
	GE(GX2SetFetchShader), GE(GX2SetVertexShader), GE(GX2SetPixelShader), GE(GX2SetVertexUniformReg),
	GE(GX2SetPixelUniformReg), GE(GX2SetVertexUniformBlock), GE(GX2SetPixelUniformBlock), GE(GX2SetPixelTexture),
	GE(GX2SetPixelSampler), GE(GX2SetAttribBuffer), GE(GX2SetBlendControl), GE(GX2SetColorControl),
	GE(GX2SetDepthStencilControl), GE(GX2SetAlphaTest), GE(GX2SetPolygonControl), GE(GX2Invalidate), GE(GX2SetColorBuffer), GE(GX2SetDepthBuffer), GE(GX2SetViewport), GE(GX2SetScissor),
	GE(GX2CopyColorBufferToScanBuffer),
	GE(GX2SetupContextStateEx), GE(GX2SetupContextState), GE(GX2GetContextStateDisplayList), GE(GX2SetContextState),
	GE(GX2DrawEx), GE(GX2DrawIndexedEx), GE(GX2ClearColor), GE(GX2ClearBuffersEx), GE(GX2ClearDepthStencilEx),
};

/* calls made while a display list is open get recorded instead of executed */
static int gx2_is_recordable(u32 id)
{
	const char *n = imp_name(id);
	if (n[0] != 'G' || n[1] != 'X' || n[2] != '2') return 0;
	if (!scmp(n, "GX2EndDisplayList") || !scmp(n, "GX2GetCurrentDisplayList") || !scmp(n, "GX2GetDisplayListWriteStatus")) return 0;
	if (n[3] == 'C' && n[4] == 'a' && n[5] == 'l' && n[6] == 'c') return 0;      /* GX2Calc* */
	if (n[3] == 'G' && n[4] == 'e' && n[5] == 't') return 0;                     /* GX2Get* */
	if (!scmp(n, "GX2SetupContextStateEx") || !scmp(n, "GX2SetupContextState")) return 0;
	if (n[3] == 'I' && n[4] == 'n' && n[5] == 'i' && n[6] == 't') return 0;      /* GX2Init* */
	return 1;
}
