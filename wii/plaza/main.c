/*
 * Wii-native Mii Plaza (docs/plans/wii-native-plaza.md).
 *
 * Milestone 1: the GPU draws. GX is libogc's gx.c (ogc/, zlib licence) with small shims (shim/):
 * no interrupts and no threads here, so frame sync polls the pixel engine's finish flag.
 */
#include <gctypes.h>
#include "gx.h"
#include "video_types.h"

void plat_video_init(void);
u32 plat_xfb(void);
u32 plat_fb_h(void);
int plat_vi_mode(void);
u32 plat_keys(void);
void plat_dcflush(void *p, u32 n);
u32 plat_ticks(void);
float sinf(float x);
float cosf(float x);
float tanf(float x);
float sqrtf(float x);
int plat_sd_init(void);
int plat_read(const char *path, void *dst, u32 max);

/* ------------------------------------------------------------------------------------------ */
/* video mode for GX's copy setup (libogc's TVNtsc480IntDf / TVNtsc480Prog / TVPal576IntDfScale) */
/* ------------------------------------------------------------------------------------------ */
static GXRModeObj rmode = {
	VI_TVMODE_NTSC_INT, 640, 480, 480, (VI_MAX_WIDTH_NTSC - 640) / 2, (VI_MAX_HEIGHT_NTSC - 480) / 2,
	640, 480, VI_XFBMODE_DF, GX_FALSE, GX_FALSE,
	{ {6,6},{6,6},{6,6}, {6,6},{6,6},{6,6}, {6,6},{6,6},{6,6}, {6,6},{6,6},{6,6} },
	{ 8, 8, 10, 12, 10, 8, 8 }
};
GXRModeObj *VIDEO_GetPreferredMode(GXRModeObj *m) { (void)m; return &rmode; }

static void mode_setup(void)
{
	int vm = plat_vi_mode();
	if (vm == 1) {                                  /* 480p */
		rmode.viTVMode = VI_TVMODE_NTSC_PROG; rmode.xfbMode = VI_XFBMODE_SF;
		rmode.vfilter[0] = 0; rmode.vfilter[1] = 0; rmode.vfilter[2] = 21; rmode.vfilter[3] = 22;
		rmode.vfilter[4] = 21; rmode.vfilter[5] = 0; rmode.vfilter[6] = 0;
	} else if (vm == 2) {                           /* PAL 576i: 480 EFB lines scaled to the XFB */
		rmode.viTVMode = VI_TVMODE_PAL_INT;
		rmode.xfbHeight = (u16)plat_fb_h(); rmode.viHeight = (u16)plat_fb_h();
		rmode.viXOrigin = (VI_MAX_WIDTH_PAL - 640) / 2; rmode.viYOrigin = (VI_MAX_HEIGHT_PAL - 576) / 2;
	}
}

/* ------------------------------------------------------------------------------------------ */
/* frame sync: wait until the GPU has drawn and copied the frame                              */
/* ------------------------------------------------------------------------------------------ */
static volatile u16 *const PE = (volatile u16 *)0xCC001000;
static void gpu_finish(void)
{
	u32 t0 = plat_ticks();
	GX_SetDrawDone();
	while (!(PE[5] & 0x08)) if (plat_ticks() - t0 > 60750u * 100) break;   /* PE_INTSR: finish */
	PE[5] = PE[5] | 0x08;                                                  /* clear */
}
static volatile u16 *const VI = (volatile u16 *)0xCC002000;
static void wait_vsync(void)
{
	u16 v0 = VI[0x2c / 2] & 0x7ff, v;                                      /* VCT: current line */
	u32 t0 = plat_ticks();
	do { v = VI[0x2c / 2] & 0x7ff; } while (v >= v0 && plat_ticks() - t0 < 60750u * 40);
}

/* ------------------------------------------------------------------------------------------ */
/* matrices (row-major 3x4 / 4x4 as GX expects)                                               */
/* ------------------------------------------------------------------------------------------ */
static void mtx_lookat(Mtx m, const f32 *p, const f32 *t, const f32 *u)
{
	f32 z[3] = { p[0] - t[0], p[1] - t[1], p[2] - t[2] }, x[3], y[3], l;
	int i;
	l = 1.0f / sqrtf(z[0] * z[0] + z[1] * z[1] + z[2] * z[2]); z[0] *= l; z[1] *= l; z[2] *= l;
	x[0] = u[1] * z[2] - u[2] * z[1]; x[1] = u[2] * z[0] - u[0] * z[2]; x[2] = u[0] * z[1] - u[1] * z[0];
	l = 1.0f / sqrtf(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]); x[0] *= l; x[1] *= l; x[2] *= l;
	y[0] = z[1] * x[2] - z[2] * x[1]; y[1] = z[2] * x[0] - z[0] * x[2]; y[2] = z[0] * x[1] - z[1] * x[0];
	for (i = 0; i < 3; i++) { m[0][i] = x[i]; m[1][i] = y[i]; m[2][i] = z[i]; }
	m[0][3] = -(x[0] * p[0] + x[1] * p[1] + x[2] * p[2]);
	m[1][3] = -(y[0] * p[0] + y[1] * p[1] + y[2] * p[2]);
	m[2][3] = -(z[0] * p[0] + z[1] * p[1] + z[2] * p[2]);
}
static void mtx_perspective(Mtx44 m, f32 fovy_deg, f32 aspect, f32 n, f32 f)
{
	f32 c = 1.0f / tanf(fovy_deg * 0.5f * 3.14159265f / 180.0f), t = 1.0f / (f - n);
	int i, j;
	for (i = 0; i < 4; i++) for (j = 0; j < 4; j++) m[i][j] = 0;
	m[0][0] = c / aspect; m[1][1] = c;
	m[2][2] = -n * t; m[2][3] = -(f * n) * t;      /* GX clip z: 0..-w */
	m[3][2] = -1.0f;
}
static void mtx_rot_y(Mtx m, f32 a)
{
	f32 s = sinf(a), c = cosf(a);
	m[0][0] = c; m[0][1] = 0; m[0][2] = s; m[0][3] = 0;
	m[1][0] = 0; m[1][1] = 1; m[1][2] = 0; m[1][3] = 0;
	m[2][0] = -s; m[2][1] = 0; m[2][2] = c; m[2][3] = 0;
}
static void mtx_mul(Mtx r, Mtx a, Mtx b)
{
	Mtx t;
	int i, j;
	for (i = 0; i < 3; i++) for (j = 0; j < 4; j++)
		t[i][j] = a[i][0] * b[0][j] + a[i][1] * b[1][j] + a[i][2] * b[2][j] + (j == 3 ? a[i][3] : 0);
	for (i = 0; i < 3; i++) for (j = 0; j < 4; j++) r[i][j] = t[i][j];
}


/* ------------------------------------------------------------------------------------------ */
/* models from the SD card (wii/tools/bfres2wii.py: SD:/wiiu/plaza/<name>.wmdl, <name>_<i>.wtex) */
/* ------------------------------------------------------------------------------------------ */
static u8 *heap = (u8 *)0x90100000;                 /* MEM2 bump allocator (48 MB below IOS) */
static void *alloc(u32 n) { void *p = heap; heap += (n + 31) & ~31u; return p; }

struct shape { u32 nv, ni; s32 tex; f32 bb[6]; u32 flags; f32 *pos; s8 *nrm; u8 *col; f32 *uv; u16 *idx; };
struct model { int ns, nt; struct shape sh[16]; GXTexObj tex[16]; int ok; };

static void mkpath(char *o, const char *name, int tex)
{
	const char *pre = "wiiu/plaza/";
	while (*pre) *o++ = *pre++;
	while (*name) *o++ = *name++;
	if (tex >= 0) { *o++ = '_'; if (tex >= 10) *o++ = (char)('0' + tex / 10); *o++ = (char)('0' + tex % 10); }
	pre = tex >= 0 ? ".wtex" : ".wmdl";
	while (*pre) *o++ = *pre++;
	*o = 0;
}

static int load_model(struct model *m, const char *name)
{
	char path[80];
	u8 *d = heap, *p;
	int n, i, v2;
	mkpath(path, name, -1);
	n = plat_read(path, d, 16 << 20);
	if (n < 12 || d[0] != 'W' || d[1] != 'M') return 0;
	alloc((u32)n);
	v2 = d[3] == '2';                                /* WMD2: + u32 material flags per shape */
	m->ns = (int)*(u32 *)(d + 4); m->nt = (int)*(u32 *)(d + 8);
	if (m->ns > 16) m->ns = 16;
	if (m->nt > 16) m->nt = 16;
	p = d + 12;
	for (i = 0; i < m->ns; i++) {
		struct shape *s = &m->sh[i];
		u32 k;
		s->nv = *(u32 *)p; s->ni = *(u32 *)(p + 4); s->tex = *(s32 *)(p + 8);
		for (k = 0; k < 6; k++) s->bb[k] = *(f32 *)(p + 12 + 4 * k);
		s->flags = v2 ? *(u32 *)(p + 36) : 4;
		p += v2 ? 40 : 36;
		s->pos = (f32 *)p; p += s->nv * 12;
		s->nrm = (s8 *)p; p += s->nv * 4;
		s->col = p; p += s->nv * 4;
		s->uv = (f32 *)p; p += s->nv * 8;
		s->idx = (u16 *)p; p += s->ni * 2;
		p = d + ((p - d + 31) & ~31);
	}
	for (i = 0; i < m->nt; i++) {
		u8 *t = heap;
		mkpath(path, name, i);
		n = plat_read(path, t, 2 << 20);
		if (n > 32 && t[0] == 'W' && t[1] == 'I') {
			alloc((u32)n);
			GX_InitTexObj(&m->tex[i], t + 32, *(u16 *)(t + 4), *(u16 *)(t + 6), t[8], GX_REPEAT, GX_REPEAT, GX_FALSE);
			GX_InitTexObjFilterMode(&m->tex[i], GX_LINEAR, GX_LINEAR);
		}
	}
	m->ok = 1;
	return 1;
}

/* pass 0: opaque shapes; pass 1: translucent shapes lying flat on the floor (shadow, caustics);
   pass 2: the other translucent shapes. Blend and z write per shape from its FMAT render state. */
static void draw_model(struct model *m, int pass)
{
	int i;
	u32 k;
	for (i = 0; i < m->ns; i++) {
		struct shape *s = &m->sh[i];
		int xlu = (s->flags & 8) != 0, flat = s->bb[1] == s->bb[4], bl = s->flags & 3;
		if (pass != (xlu ? (flat ? 1 : 2) : 0)) continue;
		GX_SetArray(GX_VA_POS, s->pos, 12);
		GX_SetArray(GX_VA_NRM, s->nrm, 4);
		GX_SetArray(GX_VA_CLR0, s->col, 4);
		GX_SetArray(GX_VA_TEX0, s->uv, 8);
		GX_InvVtxCache();
		if (s->tex >= 0 && s->tex < m->nt) {
			GX_LoadTexObj(&m->tex[s->tex], GX_TEXMAP0);
			GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);
			GX_SetTevOp(GX_TEVSTAGE0, GX_MODULATE);
			if (s->flags & 16)                           /* baked light / 2 in the vertex colour: x2 */
				GX_SetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_2, GX_TRUE, GX_TEVPREV);
		} else {
			GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLOR0A0);
			GX_SetTevOp(GX_TEVSTAGE0, GX_PASSCLR);
			if (s->flags & 16)
				GX_SetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_2, GX_TRUE, GX_TEVPREV);
		}
		GX_SetBlendMode(bl ? GX_BM_BLEND : GX_BM_NONE, GX_BL_SRCALPHA, bl == 2 ? GX_BL_ONE : GX_BL_INVSRCALPHA, GX_LO_CLEAR);
		GX_SetZMode(GX_TRUE, GX_LEQUAL, (s->flags & 4) ? GX_TRUE : GX_FALSE);
		for (k = 0; k + 2 < s->ni; k += 3 * 21000) {
			u32 n = s->ni - k < 3 * 21000 ? s->ni - k : 3 * 21000, j;
			GX_Begin(GX_TRIANGLES, GX_VTXFMT0, (u16)n);
			for (j = 0; j < n; j++) {
				u16 v = s->idx[k + j];
				GX_Position1x16(v); GX_Normal1x16(v); GX_Color1x16(v); GX_TexCoord1x16(v);
			}
			GX_End();
		}
	}
}

/* ------------------------------------------------------------------------------------------ */
static u8 gx_fifo[256 * 1024] __attribute__((aligned(32)));

static struct model m_sky, m_floor, m_cube0, m_male;
/* LoungeMiis: spawn points from the menu's code (0x805b5d04, see tools/plaza_mii_spawn.py):
   sead::Random xorshift128, zoom 0 / cam+0x94 0 / count 11 as measured. Walk not ported yet. */
#define N_MIIS 12
static f32 mii_pos[N_MIIS][3];
static u32 rs[4];
static u32 rnd_u32(void)
{
	u32 x = rs[0], w = rs[3], t = x ^ (x << 11);
	rs[0] = rs[1]; rs[1] = rs[2]; rs[2] = w;
	rs[3] = (w ^ (w >> 19)) ^ (t ^ (t >> 8));
	return rs[3];
}
static f32 rnd_f(void) { return (f32)rnd_u32() * 2.3283064365386963e-10f; }
static void mii_spawn_all(u32 seed)
{
	u32 v = seed; int i;
	for (i = 0; i < 4; i++) { v = 0x6C078965u * (v ^ (v >> 30)) + (u32)i + 1; rs[i] = v; }
	for (i = 0; i < N_MIIS; i++) {
		f32 a = rnd_f() * 2 - 1, b = rnd_f() * 2 - 1;
		f32 spread = 200.0f * (11.0f / 30.0f), zb = 0.0f - 420.0f;   /* zoom < 1.2: extra 200, k 2 */
		f32 h = sqrtf(rnd_f() * 0.9999f + 0.0001f);                    /* exp(0.5 * log(u)) */
		f32 z = b * h * spread + zb, x = a * (350.0f + 200.0f), over = (x < 0 ? -x : x) - 350.0f;
		z -= spread;
		if (over > 0) z += 2.0f * over;
		mii_pos[i][0] = x; mii_pos[i][1] = 0; mii_pos[i][2] = z;
	}
}
/* cube slots: diorama controller +0x330, 11 x vec3, read by 0x805ac668 (measured in the original) */
static const f32 cube_slot[11][3] = { { 0, 0, 0 }, { -45.965f, 0, 174.651f }, { -129.570f, 0, 131.634f },
	{ -189.733f, 0, -9.420f }, { -129.570f, 0, -131.634f }, { -45.965f, 0, -174.651f }, { 45.965f, 0, -174.651f },
	{ 129.570f, 0, -131.634f }, { 189.733f, 0, -9.420f }, { 129.570f, 0, 131.634f }, { 45.965f, 0, 174.651f } };
/* camera zoom levels: menu table 0x80aa3680 (target z offset, target y, pitch deg, yaw factor,
   distance, fovy); camera = target + rotX(-pitch) (0, 0, distance), see the plan doc */
static const f32 cam_level[5][6] = { { 0, 438.9f, -19.2f, 0, 1560, 15 }, { 40, 14, 30, 0, 1950, 10 },
	{ -10, 7, 23, 0.025f, 1400, 10 }, { 0, 18, 22.5f, 0.02f, 600, 10 }, { 0, 16.8f, 20, 0.03f, 230, 10 } };
/* fog per level (table 0x80aa3604): level 0 -1000..2060, the others 2160..2610 (= Env Fog_00, white) */

static void set_model(Mtx view, f32 x, f32 y, f32 z, f32 ry, f32 sc)
{
	Mtx model, mv;
	int i, j;
	mtx_rot_y(model, ry);
	for (i = 0; i < 3; i++) for (j = 0; j < 3; j++) model[i][j] *= sc;
	model[0][3] = x; model[1][3] = y; model[2][3] = z;
	mtx_mul(mv, view, model);
	GX_LoadPosMtxImm(mv, GX_PNMTX0);
	for (i = 0; i < 3; i++) { mv[i][3] = 0; }
	GX_LoadNrmMtxImm(mv, GX_PNMTX0);
	GX_SetCurrentMtx(GX_PNMTX0);
}

static void lighting(Mtx view, u8 amb, GXColor tint)
{
	GXLightObj lo;
	GXColor ac = { amb, amb, amb, 0xFF };
	f32 lw[3] = { 3000, 8000, 5000 }, lv[3];
	int i;
	for (i = 0; i < 3; i++) lv[i] = view[i][0] * lw[0] + view[i][1] * lw[1] + view[i][2] * lw[2] + view[i][3];
	GX_InitLightPos(&lo, lv[0], lv[1], lv[2]);
	GX_InitLightColor(&lo, tint);
	GX_LoadLightObj(&lo, GX_LIGHT0);
	GX_SetChanAmbColor(GX_COLOR0A0, ac);
	GX_SetChanCtrl(GX_COLOR0, GX_ENABLE, GX_SRC_REG, GX_SRC_VTX, GX_LIGHT0, GX_DF_CLAMP, GX_AF_NONE);
	GX_SetChanCtrl(GX_ALPHA0, GX_DISABLE, GX_SRC_REG, GX_SRC_VTX, 0, GX_DF_NONE, GX_AF_NONE);
}

int rt_main(void)
{
	GXColor bg = { 0xC8, 0xB4, 0xC8, 0xFF };        /* plaza lilac */
	Mtx44 proj;
	Mtx view;
	f32 up[3] = { 0, 1, 0 }, ang = 0;
	int level = 1;                                   /* start on the overview level */
	u32 okeys = 0;
	u32 xfb;
	int have;

	plat_video_init();
	mode_setup();
	xfb = plat_xfb();
	plat_sd_init();

	GX_Init(gx_fifo, sizeof gx_fifo);
	GX_SetCopyClear(bg, GX_MAX_Z24);
	GX_SetViewport(0, 0, rmode.fbWidth, rmode.efbHeight, 0, 1);
	GX_SetDispCopyYScale(GX_GetYScaleFactor(rmode.efbHeight, rmode.xfbHeight));
	GX_SetScissor(0, 0, rmode.fbWidth, rmode.efbHeight);
	GX_SetDispCopySrc(0, 0, rmode.fbWidth, rmode.efbHeight);
	GX_SetDispCopyDst(rmode.fbWidth, rmode.xfbHeight);
	GX_SetCopyFilter(rmode.aa, rmode.sample_pattern, GX_TRUE, rmode.vfilter);
	GX_SetFieldMode(rmode.field_rendering, (rmode.viHeight == 2 * rmode.xfbHeight) ? GX_ENABLE : GX_DISABLE);
	GX_SetPixelFmt(GX_PF_RGB8_Z24, GX_ZC_LINEAR);
	GX_SetCullMode(GX_CULL_NONE);
	GX_SetDispCopyGamma(GX_GM_1_0);
	GX_CopyDisp((void *)xfb, GX_TRUE);

	have = load_model(&m_floor, "LoungeFloor");
	load_model(&m_sky, "LoungeVR");
	for (int k = 0; k < m_sky.ns; k++) m_sky.sh[k].flags &= ~4u;   /* sky as background (placement not measured) */
	load_model(&m_cube0, "Cube00");
	load_model(&m_male, "MaleBody");
	mii_spawn_all(plat_ticks());

	GX_SetNumChans(1);
	GX_SetNumTexGens(1);
	GX_SetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
	GX_SetNumTevStages(1);

	for (;;) {
		f32 c[3], at[3];
		const f32 *L = cam_level[level];
		f32 pr = L[2] * 0.0174532925f;
		int i, pass;
		u32 k = plat_keys();
		if ((k & ~okeys) & (16 | 8)) level = level == 4 ? 1 : level + 1;   /* A / right: next zoom level */
		if ((k & ~okeys) & (32 | 4)) level = level == 1 ? 4 : level - 1;   /* B / left: previous */
		okeys = k;
		L = cam_level[level]; pr = L[2] * 0.0174532925f;
		at[0] = 0; at[1] = L[1]; at[2] = L[0];
		c[0] = 0; c[1] = L[1] + L[4] * sinf(pr); c[2] = L[0] + L[4] * cosf(pr);
		mtx_lookat(view, c, at, up);
		/* vertical fovy as in the original (its 16:9 picture); the 4:3 frame shows less at the sides */
		mtx_perspective(proj, L[5], (f32)rmode.fbWidth / (f32)rmode.efbHeight, 10.0f, 100000.0f);
		GX_LoadProjectionMtx(proj, GX_PERSPECTIVE);
		{
			GXColor fc = { 0xFF, 0xFF, 0xFF, 0xFF };
			GX_SetFog(GX_FOG_LIN, level ? 2160.0f : -1000.0f, level ? 2610.0f : 2060.0f, 10.0f, 100000.0f, fc);
		}

		if (have) {
			GX_ClearVtxDesc();
			GX_SetVtxDesc(GX_VA_POS, GX_INDEX16);
			GX_SetVtxDesc(GX_VA_NRM, GX_INDEX16);
			GX_SetVtxDesc(GX_VA_CLR0, GX_INDEX16);
			GX_SetVtxDesc(GX_VA_TEX0, GX_INDEX16);
			GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
			GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_NRM, GX_NRM_XYZ, GX_S8, 6);
			GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
			GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);
			/* texture x vertex colour; the vertex colour holds the original gsys_default lighting,
			   baked per vertex by plaza_extract.py (tools/plaza_light.py) */
			GX_SetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_VTX, GX_SRC_VTX, 0, GX_DF_NONE, GX_AF_NONE);
			set_model(view, 0, 0, 0, 0, 1.0f);
			if (m_sky.ok) { GX_SetFog(GX_FOG_NONE, 0, 1, 0.1f, 1, (GXColor){ 0, 0, 0, 0 }); draw_model(&m_sky, 0); }
			{
				GXColor fc = { 0xFF, 0xFF, 0xFF, 0xFF };
				GX_SetFog(GX_FOG_LIN, level ? 2160.0f : -1000.0f, level ? 2610.0f : 2060.0f, 10.0f, 100000.0f, fc);
			}
			set_model(view, 0, 0, 0, 0, 1.0f);
			draw_model(&m_floor, 0);
			for (i = 0; i < N_MIIS && m_male.ok; i++) {
				set_model(view, mii_pos[i][0], mii_pos[i][1], mii_pos[i][2], 0, 1.0f);
				draw_model(&m_male, 0);
			}
			for (pass = 0; pass < 3; pass++)
				for (i = 0; i < 11; i++) {
					if (!m_cube0.ok) break;
					set_model(view, cube_slot[i][0], cube_slot[i][1], cube_slot[i][2], 0, 1.0f);
					draw_model(&m_cube0, pass);
				}
		} else {
			/* no models on the SD card: the GX test picture */
			Mtx model, mv;
			GX_ClearVtxDesc();
			GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
			GX_SetVtxDesc(GX_VA_CLR0, GX_DIRECT);
			GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
			GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
			GX_SetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_VTX, GX_SRC_VTX, 0, GX_DF_NONE, GX_AF_NONE);
			GX_SetNumTexGens(0);
			GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLOR0A0);
			GX_SetTevOp(GX_TEVSTAGE0, GX_PASSCLR);
			GX_SetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
			mtx_lookat(view, (f32[]){ 0, 60, 160 }, (f32[]){ 0, 0, 0 }, up);
			mtx_rot_y(model, ang * 4);
			mtx_mul(mv, view, model);
			GX_LoadPosMtxImm(mv, GX_PNMTX0);
			GX_SetCurrentMtx(GX_PNMTX0);
			GX_Begin(GX_TRIANGLES, GX_VTXFMT0, 3);
			GX_Position3f32(0, 50, 0);    GX_Color4u8(0xFF, 0x40, 0x40, 0xFF);
			GX_Position3f32(-30, 0, 0);   GX_Color4u8(0x40, 0xFF, 0x40, 0xFF);
			GX_Position3f32(30, 0, 0);    GX_Color4u8(0x40, 0x40, 0xFF, 0xFF);
			GX_End();
		}

		GX_SetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
		GX_SetColorUpdate(GX_TRUE);
		GX_CopyDisp((void *)xfb, GX_TRUE);
		gpu_finish();
		wait_vsync();
		ang += 0.004f;
	}
	return 0;
}
