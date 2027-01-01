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

/* SD card (FAT) from the loader */
static void *mcpy(void *d, const void *s, u32 n) { u8 *a = d; const u8 *b = s; while (n--) *a++ = *b++; return d; }
static void mset(void *d, int c, u32 n) { u8 *a = d; while (n--) *a++ = (u8)c; }
static void flush_range(u32 a, u32 n) { u32 e = a + n; a &= ~31u; for (; a < e; a += 32) __asm__ volatile("dcbf 0,%0" ::"r"(a)); __asm__ volatile("sync"); }
static void inval_range(u32 a, u32 n) { u32 e = a + n; a &= ~31u; for (; a < e; a += 32) __asm__ volatile("dcbi 0,%0" ::"r"(a)); __asm__ volatile("sync"); }
#include "../loader/sd.c"

static int sd_ok;
int plat_sd_init(void)
{
	ipc_init();
	sd_ok = sd_init() && fat_mount();
	return sd_ok;
}
/* whole file into dst (at most max bytes); returns its size, or -1 */
int plat_read(const char *path, void *dst, u32 max)
{
	struct fatfile f;
	u32 cc = 0, ci = 0, n;
	if (!sd_ok || !fat_lookup(path, &f) || f.isdir) return -1;
	n = f.size < max ? f.size : max;
	if (fat_read(&f, 0, n, dst, &cc, &ci) < (int)n) return -1;
	dc_flush_range(dst, n);
	return (int)f.size;
}
void plat_text(int x, int y, const char *s) { draw_text(x, y, s, 0xFFFFFFFF, 0, 600); }
