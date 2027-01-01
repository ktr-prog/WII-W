/*
 * Wii-native Mii Plaza: platform side (video, Wiimote, SD) from the loader, plus the few C
 * library functions libogc's GX needs. Kept apart from the GX code (main.c) so the two sets of
 * headers do not meet.
 */
#include "../loader/platform.c"

void plat_video_init(void) { video_init(); }
u32 plat_xfb(void) { return XFB_ADDR; }
u32 plat_fb_h(void) { return fb_h; }
int plat_vi_mode(void) { return vi_mode; }
u32 plat_keys(void) { return read_keys(); }
void plat_dcflush(void *p, u32 n) { dc_flush_range(p, n); }
u32 plat_ticks(void) { return mftb(); }

/* math for GX (GX_SetViewport etc.) and our matrices */
float sqrtf(float x)
{
	float r;
	if (x <= 0) return 0;
	__asm__("frsqrte %0,%1" : "=f"(r) : "f"(x));
	r = r * (1.5f - 0.5f * x * r * r);
	r = r * (1.5f - 0.5f * x * r * r);
	r = r * (1.5f - 0.5f * x * r * r);
	return x * r;
}
static float wrap_pi(float x)
{
	const float tp = 6.28318530718f;
	while (x > 3.14159265359f) x -= tp;
	while (x < -3.14159265359f) x += tp;
	return x;
}
float sinf(float x)
{
	float x2, r;
	x = wrap_pi(x);
	if (x > 1.57079632679f) x = 3.14159265359f - x;
	else if (x < -1.57079632679f) x = -3.14159265359f - x;
	x2 = x * x;
	r = x * (1 - x2 / 6 * (1 - x2 / 20 * (1 - x2 / 42 * (1 - x2 / 72))));
	return r;
}
float cosf(float x) { return sinf(x + 1.57079632679f); }
float tanf(float x) { float c = cosf(x); return c == 0 ? 1e30f : sinf(x) / c; }
