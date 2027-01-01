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
static u8 gx_fifo[256 * 1024] __attribute__((aligned(32)));

int rt_main(void)
{
	GXColor bg = { 0xC8, 0xB4, 0xC8, 0xFF };        /* plaza lilac */
	Mtx44 proj;
	Mtx view, model, mv;
	f32 cam[3] = { 0, 60, 160 }, at[3] = { 0, 0, 0 }, up[3] = { 0, 1, 0 }, ang = 0;
	u32 xfb;

	plat_video_init();
	mode_setup();
	xfb = plat_xfb();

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

	/* vertices: position f32 x3, colour RGBA8, sent directly */
	GX_ClearVtxDesc();
	GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
	GX_SetVtxDesc(GX_VA_CLR0, GX_DIRECT);
	GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
	GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
	GX_SetNumChans(1);
	GX_SetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_VTX, GX_SRC_VTX, 0, GX_DF_NONE, GX_AF_NONE);
	GX_SetNumTexGens(0);
	GX_SetNumTevStages(1);
	GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLOR0A0);
	GX_SetTevOp(GX_TEVSTAGE0, GX_PASSCLR);
	GX_SetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
	GX_SetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);

	mtx_perspective(proj, 45.0f, 640.0f / 480.0f, 1.0f, 5000.0f);
	GX_LoadProjectionMtx(proj, GX_PERSPECTIVE);

	for (;;) {
		mtx_lookat(view, cam, at, up);
		mtx_rot_y(model, ang);
		mtx_mul(mv, view, model);
		GX_LoadPosMtxImm(mv, GX_PNMTX0);
		GX_SetCurrentMtx(GX_PNMTX0);

		/* a ground quad and a triangle standing on it */
		GX_Begin(GX_QUADS, GX_VTXFMT0, 4);
		GX_Position3f32(-80, 0, -80); GX_Color4u8(0xE8, 0xF8, 0xFF, 0xFF);
		GX_Position3f32(80, 0, -80);  GX_Color4u8(0xE8, 0xF8, 0xFF, 0xFF);
		GX_Position3f32(80, 0, 80);   GX_Color4u8(0xA8, 0xE0, 0xF0, 0xFF);
		GX_Position3f32(-80, 0, 80);  GX_Color4u8(0xA8, 0xE0, 0xF0, 0xFF);
		GX_End();
		GX_Begin(GX_TRIANGLES, GX_VTXFMT0, 3);
		GX_Position3f32(0, 50, 0);    GX_Color4u8(0xFF, 0x40, 0x40, 0xFF);
		GX_Position3f32(-30, 0, 0);   GX_Color4u8(0x40, 0xFF, 0x40, 0xFF);
		GX_Position3f32(30, 0, 0);    GX_Color4u8(0x40, 0x40, 0xFF, 0xFF);
		GX_End();

		GX_SetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
		GX_SetColorUpdate(GX_TRUE);
		GX_CopyDisp((void *)xfb, GX_TRUE);
		gpu_finish();
		wait_vsync();
		ang += 0.02f;
		(void)plat_keys;
	}
	return 0;
}
