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
	if (dl.used + sizeof *r > dl.size) return 0;
	r = (struct dlrec *)(dl.buf + dl.used);
	r->id = id;
	mcpy(r->a, a, 32);
	mcpy(r->f, f, 48);
	dl.used += sizeof *r;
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
	if (m == 0 || m >= 4) {
		pa = 32 * ((256 / bpp / 8) > 1 ? 256 / bpp / 8 : 1);
		m = (we >= pa && he >= 16) ? 4 : 2;                 /* 2D thin1, or 1D for small levels */
	}
	if (m == 4) {
		pa = 32 * ((256 / bpp / 8) > 1 ? 256 / bpp / 8 : 1);
		*pitch = (we + pa - 1) / pa * pa; *ph = (he + 15) & ~15u; *align = 0x800 * (bpp >= 64 ? 2 : 1);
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
	u32 req = s[12], lv, total = 0, mw = w, mh = h;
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
	/* Colour/depth buffers live in the Wii's EFB; when one is also sampled as a texture, the GX
	   layer copies the EFB into a texture of its own. Either way the menu's memory for it is
	   never touched, so it only gets a token allocation. */
	if (s[7] & 6) { s[8] = 0x800; s[10] = 0; }
}

/* ---- handlers ---- */
H(GX2Init) { UNUSED; LOG("GX2Init"); gx2_frame_t0 = tb64(); return 0; }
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
	if (lr >= AGL_TEXINIT_START && lr < AGL_TEXINIT_END && sf[1] * sf[2] >= 256 * 256) { sf[8] = 0x800; sf[10] = 0; }
	return 0;
}
H(GX2CalcColorBufferAuxInfo) { UNUSED; if (a[1]) *(u32 *)a[1] = 0; if (a[2]) *(u32 *)a[2] = 0x800; return 0; }
H(GX2CalcDepthBufferHiZInfo) { UNUSED; if (a[1]) *(u32 *)a[1] = 0; if (a[2]) *(u32 *)a[2] = 0x800; return 0; }
H(GX2CalcFetchShaderSizeEx) { UNUSED; return R(a[0] * 16 + 64); }
H(GX2InitFetchShaderEx)
{
	/* (fs, buffer, count, attribs, type, tess). GX2FetchShader is 0x20 bytes: type, regs, size,
	   data, attribCount, numDivisors, divisors[2]. regs holds our pointer to the attribute table. */
	u32 *fs = (u32 *)a[0];
	UNUSED;
	if (!fs) return 0;
	mset(fs, 0, 0x20);
	fs[0] = a[4];
	fs[1] = a[3];
	fs[2] = a[2] * 16 + 64;
	fs[3] = a[1];
	fs[4] = a[2];
	return 0;
}
H(GX2CalcGeometryShaderInputRingBufferSize) { UNUSED; return R(a[0] << 14); }
H(GX2CalcGeometryShaderOutputRingBufferSize) { UNUSED; return R(a[0] << 14); }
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

/* frame pacing: one menu frame per TV frame */
static void wait_vsync(void)
{
	u16 prev, v;
	u32 t0 = mftb();
	if (sim) return;
	prev = vi_r16(0x2c) & 0x7FF;
	for (;;) {
		v = vi_r16(0x2c) & 0x7FF;
		if (v < prev) break;
		prev = v;
		if (mftb() - t0 > 40u * TB_PER_MS) break;
	}
}
static void gx2_present(void);
H(GX2WaitForVsync) { UNUSED; wait_vsync(); idle_poll(); return 0; }
H(GX2SwapScanBuffers)
{
	UNUSED;
	gx2_present();
	gx2_frames++;
	if (gx2_frames <= 3 || gx2_frames % 60 == 0) {
		char b[96], *p = fmt_str(b, "frame ");
		p = fmt_dec(p, (s32)gx2_frames); p = fmt_str(p, ": draws "); p = fmt_dec(p, (s32)gx2_draws_frame);
		p = fmt_str(p, " clears "); p = fmt_dec(p, (s32)gx2_clears);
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
	for (o = 0; o + sizeof(struct dlrec) <= size; o += sizeof(struct dlrec)) {
		struct dlrec *r = (struct dlrec *)(buf + o);
		u32 aa[8];
		double ff[8];
		mcpy(aa, r->a, 32);
		mcpy(ff, r->f, 48);
		ff[6] = ff[7] = 0;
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

/* draws and clears: counted for now */
H(GX2DrawEx) { UNUSED; gx2_draws++; gx2_draws_frame++; return 0; }
H(GX2DrawIndexedEx) { UNUSED; gx2_draws++; gx2_draws_frame++; return 0; }
H(GX2ClearColor) { UNUSED; gx2_clears++; return 0; }
H(GX2ClearBuffersEx) { UNUSED; gx2_clears++; return 0; }
H(GX2ClearDepthStencilEx) { UNUSED; return 0; }

static void gx2_present(void) { }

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
