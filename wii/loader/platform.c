/*
 * WODE-Menü mit Wiimote – eigenständiges Wii-Homebrew ohne libogc.
 *
 *  - Bild: eigener VI-Aufbau (Timing-Werte wie im NetBSD-Wii-Treiber),
 *    Modus (NTSC 480i / 480p / PAL 576i) wird vom laufenden System übernommen
 *  - Eingabe: Wiimote über eigenen Bluetooth-Stack (bt.c), GameCube-Pad über SI
 *  - Laufwerk: WODE-Befehle als DI-Lesebefehle (0xA8) an "magische" Adressen,
 *    abgefragt per Polling (keine Interrupts, IOS bekommt den DI-IRQ nicht)
 *  - Spielstart: WODE-Befehle 0x81/0x82/0xFF, danach Neustart über IOS (STM)
 */

#include "bt.c"
#include "font.h"

/* ------------------------------------------------------------------ */
/* Kleinkram                                                          */
/* ------------------------------------------------------------------ */

static void udelay(u32 us) { u32 t0 = mftb(); while (mftb() - t0 < us * 61u) ; }
static void mdelay(u32 ms) { u32 t0 = mftb(); while (mftb() - t0 < ms * TB_PER_MS) ; }

static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static void scpy(char *d, const char *s, int max) { int i = 0; while (s[i] && i < max - 1) { d[i] = s[i]; i++; } d[i] = 0; }

static char *fmt_hex(char *p, u32 v, int digits) { int i; for (i = digits - 1; i >= 0; i--) *p++ = "0123456789ABCDEF"[(v >> (i * 4)) & 15]; *p = 0; return p; }
static char *fmt_dec(char *p, s32 v)
{
	char b[12]; int n = 0; u32 u = v < 0 ? (u32)-v : (u32)v;
	if (v < 0) *p++ = '-';
	do { b[n++] = (char)('0' + u % 10); u /= 10; } while (u);
	while (n) *p++ = b[--n];
	*p = 0;
	return p;
}
static char *fmt_str(char *p, const char *s) { while (*s) *p++ = *s++; *p = 0; return p; }

/* ------------------------------------------------------------------ */
/* Bildausgabe                                                        */
/* ------------------------------------------------------------------ */

#define VI_BASE 0xCC002000
static inline void vi_w16(u32 o, u16 v) { *(volatile u16 *)(VI_BASE + o) = v; }
static inline void vi_w32(u32 o, u32 v) { *(volatile u32 *)(VI_BASE + o) = v; }
static inline u16 vi_r16(u32 o) { return *(volatile u16 *)(VI_BASE + o); }

#define FB_W 640
#define FB_MAXH 576
#define XFB_ADDR 0x81700000u              /* TV picture: top of MEM1, outside every heap */

static u32 fb_h = 480;
static int vi_mode;                       /* 0 = NTSC 480i, 1 = NTSC 480p, 2 = PAL 576i */
#ifndef HOST_TEST
static u32 *fb = (u32 *)XFB_ADDR;
#else
static u32 fb_host[FB_W / 2 * FB_MAXH];
static u32 *fb = fb_host;
#endif

static void video_init(void)
{
	u16 dcr = vi_r16(0x02);
	u32 fmt, inter;
	u32 taddr = XFB_ADDR & 0x3FFFFFFF, baddr;

	if (dcr & 1) { fmt = (dcr >> 8) & 3; inter = !(dcr & 4); }
	else if (vi_r16(0x6e) & 1) { fmt = 0; inter = 0; }     /* Komponentenkabel -> 480p */
	else { fmt = 0; inter = 1; }

	if (fmt == 1) { vi_mode = 2; inter = 1; fb_h = 574; }
	else if (!inter) { vi_mode = 1; fmt = 0; fb_h = 480; }
	else { vi_mode = 0; fmt = 0; fb_h = 480; }

	vi_w16(0x02, 0x0002);                 /* Reset */
	udelay(1000);
	vi_w16(0x02, (u16)((fmt << 8) | (inter ? 0 : 4)));

	if (vi_mode == 0) {                   /* NTSC 480i */
		vi_w16(0x00, 0x0f06);
		vi_w32(0x04, 0x476901AD); vi_w32(0x08, 0x02EA5140);
		vi_w32(0x0c, 0x00030018); vi_w32(0x10, 0x00020019);
		vi_w32(0x14, 0x410C410C); vi_w32(0x18, 0x40ED40ED);
		vi_w16(0x2c, 0x0000); vi_w16(0x2e, 0x0000);
	} else if (vi_mode == 1) {            /* NTSC 480p */
		vi_w16(0x00, 0x1e0c);
		vi_w32(0x04, 0x476901ad); vi_w32(0x08, 0x030a4940);
		vi_w32(0x0c, 0x00060030); vi_w32(0x10, 0x00060030);
		vi_w32(0x14, 0x81d881d8); vi_w32(0x18, 0x81d881d8);
		vi_w16(0x2c, 0x0000); vi_w16(0x2e, 0x0000);
	} else {                              /* PAL 576i */
		vi_w16(0x00, 0x11f5);
		vi_w32(0x04, 0x4b6a01b0); vi_w32(0x08, 0x02f85640);
		vi_w32(0x0c, 0x00010023); vi_w32(0x10, 0x00000024);
		vi_w32(0x14, 0x4d2b4d6d); vi_w32(0x18, 0x4d8a4d4c);
		vi_w16(0x2c, 0x013c); vi_w16(0x2e, 0x0144);
	}
	vi_w32(0x4c, 0x1ae771f0); vi_w32(0x50, 0x0db4a574); vi_w32(0x54, 0x00c1188e);
	vi_w32(0x58, 0xc4c0cbe2); vi_w32(0x5c, 0xfcecdecf); vi_w32(0x60, 0x13130f08);
	vi_w32(0x64, 0x00080C0f);
	vi_w32(0x68, 0x00ff0000); vi_w16(0x76, 0x00ff); vi_w32(0x78, 0x00ff00ff); vi_w32(0x7c, 0x00ff00ff);
	vi_w16(0x48, (u16)((40 << 8) | (inter ? 80 : 40)));   /* READS | STRIDES */
	vi_w16(0x4a, inter ? 256 : (244 | 0x1000));            /* HSR */
	vi_w16(0x6c, inter ? 0 : 1);                           /* 27 / 54 MHz */
	vi_w16(0x70, FB_W);

	baddr = taddr + (inter ? FB_W * 2 : 0);
	vi_w32(0x1c, 0x10000000 | (taddr >> 5));
	vi_w32(0x20, 0);
	vi_w32(0x24, 0x10000000 | (baddr >> 5));
	vi_w32(0x28, 0);
	vi_w16(0x02, vi_r16(0x02) | 1);       /* Anzeige an */
}

/* YCbCr-Paare (Y1 Cb Y2 Cr) */
static u32 rgb2yuv(u32 r, u32 g, u32 b)
{
	s32 y = (299 * (s32)r + 587 * (s32)g + 114 * (s32)b) / 1000;
	s32 cb = (-169 * (s32)r - 331 * (s32)g + 500 * (s32)b) / 1000 + 128;
	s32 cr = (500 * (s32)r - 419 * (s32)g - 81 * (s32)b) / 1000 + 128;
	y = 16 + y * 219 / 255;
	return ((u32)y << 24) | ((u32)cb << 16) | ((u32)y << 8) | (u32)cr;
}

static u32 C_BG, C_FG, C_DIM, C_HL, C_HLBG, C_TITLE, C_ERR, C_OK;

static void colors_init(void)
{
	C_BG = rgb2yuv(16, 24, 48);
	C_FG = rgb2yuv(235, 235, 235);
	C_DIM = rgb2yuv(140, 150, 170);
	C_HL = rgb2yuv(255, 255, 255);
	C_HLBG = rgb2yuv(40, 90, 170);
	C_TITLE = rgb2yuv(120, 200, 255);
	C_ERR = rgb2yuv(255, 110, 100);
	C_OK = rgb2yuv(120, 230, 140);
}

static void fill_rect(int x, int y, int w, int h, u32 c)
{
	int i, j;
	x &= ~1; w = (w + 1) & ~1;
	for (j = y; j < y + h && j < (int)fb_h; j++) {
		u32 *row = fb + j * (FB_W / 2);
		for (i = x / 2; i < (x + w) / 2 && i < FB_W / 2; i++) row[i] = c;
	}
}

static void fb_flush(void)
{
	u32 a = (u32)fb, e = a + FB_W * 2 * fb_h;
#ifndef HOST_TEST
	for (; a < e; a += 32) __asm__ volatile("dcbf 0,%0" ::"r"(a) : "memory");
	__asm__ volatile("sync" ::: "memory");
#else
	(void)a; (void)e;
#endif
}

static int glyph_index(const unsigned char **s)
{
	unsigned char c = **s;
	(*s)++;
	if (c < 0x80) return (c >= 32 && c < 127) ? c - 32 : -1;
	if (c == 0xC3) {                     /* UTF-8 Umlaute */
		unsigned char d = **s; (*s)++;
		switch (d) {
		case 0x84: return 95; case 0x96: return 96; case 0x9C: return 97;
		case 0xA4: return 98; case 0xB6: return 99; case 0xBC: return 100; case 0x9F: return 101;
		}
		return 31;                       /* '?' */
	}
	if (c == 0xC2) { unsigned char d = **s; (*s)++; return d == 0xB0 ? 102 : 31; }
	return 31;
}

/* Schreibt Text, gibt Breite in Pixeln zurück */
static int draw_text(int x, int y, const char *str, u32 fg, u32 bg, int maxw)
{
	const unsigned char *s = (const unsigned char *)str;
	int x0 = x;
	u32 yf = fg >> 24, yb = bg >> 24;
	u32 cbcr = ((((fg >> 16) & 0xff) + ((bg >> 16) & 0xff)) / 2) << 16 | (((fg & 0xff) + (bg & 0xff)) / 2);
	while (*s) {
		int gi = glyph_index(&s), r;
		if (maxw && x - x0 + 8 > maxw) break;
		if (gi < 0) continue;
		for (r = 0; r < 16; r++) {
			u32 bits = font8x16[gi][r], *row;
			int k;
			if (y + r >= (int)fb_h) break;
			row = fb + (y + r) * (FB_W / 2) + x / 2;
			for (k = 0; k < 4; k++) {
				u32 y1 = (bits & (0x80 >> (k * 2))) ? yf : yb;
				u32 y2 = (bits & (0x40 >> (k * 2))) ? yf : yb;
				u32 cc = ((bits >> (6 - k * 2)) & 3) ? cbcr : (bg & 0x00ff00ff);
				if (((bits >> (6 - k * 2)) & 3) == 3) cc = fg & 0x00ff00ff;
				row[k] = (y1 << 24) | (y2 << 8) | cc;
			}
		}
		x += 8;
	}
	return x - x0;
}

/* ------------------------------------------------------------------ */
/* Bildschirm-Log (letzte Zeilen, unten eingeblendet)                 */
/* ------------------------------------------------------------------ */

#define LOG_LINES 64
#define LOG_COLS 72
static char logl[LOG_LINES][LOG_COLS + 1];
static int log_head, log_col, log_dirty, show_log;

static void lputc(char c)
{
	if (c == '\n' || log_col >= LOG_COLS) {
		log_head = (log_head + 1) % LOG_LINES;
		log_col = 0;
		logl[log_head][0] = 0;
		if (c == '\n') { log_dirty = 1; return; }
	}
	logl[log_head][log_col++] = c;
	logl[log_head][log_col] = 0;
	log_dirty = 1;
}
void lputs(const char *s) { while (*s) lputc(*s++); }
void lhex(u32 v) { char b[12]; b[0] = '0'; b[1] = 'x'; fmt_hex(b + 2, v, 8); lputs(b); }
void ldec(s32 v) { char b[12]; fmt_dec(b, v); lputs(b); }
void ltime(void) { char b[16]; char *p = b; *p++ = '['; p = fmt_dec(p, (s32)(mftb() / (TB_PER_MS * 100))); *p++ = ']'; *p++ = ' '; *p = 0; lputs(b); }

/* ------------------------------------------------------------------ */
/* Laufwerk / WODE                                                     */
/* ------------------------------------------------------------------ */

static volatile u32 *DI = (volatile u32 *)0xCD006000;
static u8 resp[0x100];                   /* Antwort, aus dem ungecachten Puffer kopiert */
#define DISR 0
#define DICVR 1
#define DICMD0 2
#define DICMD1 3
#define DICMD2 4
#define DIMAR 5
#define DILEN 6
#define DICR 7
#define DIIMM 8

static u8 di_buf_storage[0x100] __attribute__((aligned(32)));
static volatile u8 *dib;
static u32 di_last_sr, di_last_err;

static void di_setup(void)
{
	dib = (volatile u8 *)UNCACHED(di_buf_storage);
	dc_flush_range(di_buf_storage, sizeof di_buf_storage);
	/* IOS (Starlet) soll keine DI-Interrupts mehr abfangen */
	*(volatile u32 *)0xCD80003C &= ~(1u << 18);
	*(volatile u32 *)0xCD800038 = 1u << 18;
	DI[DISR] = 0x54;                     /* Flags löschen, alle DI-Interrupts aus */
	DI[DICVR] = 0x04;
}

/* ---- IOS /dev/di ---- */
static u8 iosdi_storage[0x40] __attribute__((aligned(32)));
static volatile u32 *iosdi_in;
static s32 iosdi_fd = -100;
static s32 iosdi_reset_ret = -100, iosdi_last_ret = -100;
static int di_via_ios;                   /* 1 = WODE-Befehle über IOS schicken */
static int di_regs_ok;
static u32 di_dump_before[10], di_dump_after[10];

static s32 ios_ioctl_sync(s32 fd, u32 ioctl, volatile void *in, u32 inlen, volatile void *out, u32 outlen)
{
	req_clear(SLOT_SYNC);
	M->s[SLOT_SYNC].req.cmd = IOS_IOCTL;
	M->s[SLOT_SYNC].req.fd = (u32)fd;
	M->s[SLOT_SYNC].req.arg[0] = ioctl;
	M->s[SLOT_SYNC].req.arg[1] = in ? PHYS(in) : 0;
	M->s[SLOT_SYNC].req.arg[2] = inlen;
	M->s[SLOT_SYNC].req.arg[3] = out ? PHYS(out) : 0;
	M->s[SLOT_SYNC].req.arg[4] = outlen;
	if (ipc_send(SLOT_SYNC)) return -1000;
	return ipc_wait(SLOT_SYNC, 5000);
}

static void iosdi_open(void)
{
	if (iosdi_fd >= 0) return;
	dc_flush_range(iosdi_storage, sizeof iosdi_storage);
	iosdi_in = (volatile u32 *)UNCACHED(iosdi_storage);
	iosdi_fd = ios_open_sync("/dev/di");
}

static s32 iosdi_reset(void)
{
	int i;
	iosdi_open();
	if (iosdi_fd < 0) return iosdi_fd;
	for (i = 0; i < 16; i++) iosdi_in[i] = 0;
	iosdi_in[0] = 0x8A000000;            /* DVDLowReset */
	iosdi_in[1] = 1;                     /* mit Anlauf */
	return ios_ioctl_sync(iosdi_fd, 0x8A, iosdi_in, 0x20, iosdi_in + 8, 0x20);
}

/* DVDLowUnencryptedRead über IOS: derselbe Laufwerksbefehl 0xA8 */
static s32 iosdi_read(u32 off, u32 len)
{
	int i;
	iosdi_open();
	if (iosdi_fd < 0) return iosdi_fd;
	for (i = 0; i < 8; i++) iosdi_in[i] = 0;
	iosdi_in[0] = 0x8D000000;
	iosdi_in[1] = len;
	iosdi_in[2] = off >> 2;
	return ios_ioctl_sync(iosdi_fd, 0x8D, iosdi_in, 0x20, dib, len);
}

static int di_regtest(void)
{
	u32 v;
	DI[DICMD2] = 0x12345678;
	v = DI[DICMD2];
	DI[DICMD2] = 0;
	return v == 0x12345678;
}

static void di_dump(u32 *d) { int i; for (i = 0; i < 10; i++) d[i] = DI[i]; }

static int di_wait(u32 ms)
{
	u32 t0 = mftb();
	while (DI[DICR] & 1) {
		if (mftb() - t0 > ms * TB_PER_MS) {
			DI[DISR] = 0x55;             /* Abbruch anfordern */
			mdelay(10);
			return -2;
		}
	}
	di_last_sr = DI[DISR];
	DI[DISR] = 0x54;
	if (di_last_sr & 0x04) return -1;    /* Fehler (DEINT) */
	return 0;
}

static u32 di_timeout_ms = 3000;
static int di_cmd_read(u32 c0, u32 c1, u32 c2, u32 len)
{
	unc_zero(dib, len);
	DI[DISR] = 0x54;
	DI[DICMD0] = c0;
	DI[DICMD1] = c1;
	DI[DICMD2] = c2;
	DI[DIMAR] = PHYS(dib);
	DI[DILEN] = len;
	DI[DICR] = 3;                        /* DMA + Start, Lesen */
	return di_wait(di_timeout_ms);
}

static u32 di_request_error(void)
{
	DI[DISR] = 0x54;
	DI[DICMD0] = 0xE0000000;
	DI[DICMD1] = 0; DI[DICMD2] = 0;
	DI[DICR] = 1;                        /* Immediate */
	if (di_wait(1000)) return 0xFFFFFFFF;
	return DI[DIIMM];
}

/* WODE-Befehl: Lesen von len Bytes an "Adresse" off */
static int wode_cmd(u32 off, u32 len)
{
	int r;
	if (di_via_ios) {
		unc_zero(dib, len);
		iosdi_last_ret = iosdi_read(off, len);
		unc_read(resp, dib, len);
		return iosdi_last_ret >= 0 ? 0 : -1;
	}
	r = di_cmd_read(0xA8000000, off >> 2, len, len);
	if (r) di_last_err = di_request_error();
	unc_read(resp, dib, len);
	return r;
}

static u32 be32(volatile const u8 *p) { return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3]; }

#define MAXPART 32
#define MAXISO 256
struct part { char name[48]; u32 nisos; };
struct iso { char name[48]; u32 type, region; };

static struct part parts[MAXPART];
static struct iso isos[MAXISO];
static int nparts, nisos_cur, cur_part = -1;
static int wode_ok;
static u16 ver_boot, ver_wode, ver_fpga;
static char status[96];
static u32 status_col;

static void set_status(const char *s, u32 col) { scpy(status, s, sizeof status); status_col = col; }

static void copy_name(char *d, volatile const u8 *s, int max)
{
	int i;
	for (i = 0; i < max - 1 && i < 64 && s[i]; i++) d[i] = (s[i] >= 32 && s[i] < 127) ? (char)s[i] : '?';
	d[i] = 0;
	while (i > 0 && d[i - 1] == ' ') d[--i] = 0;
}

static int wode_detect_once(void);
static int wode_detect(void)
{
	di_dump(di_dump_before);
	di_regs_ok = di_regtest();
	if (!di_regs_ok) {
		DI = (volatile u32 *)0xCD806000;
		di_regs_ok = di_regtest();
		ltime(); lputs("DI an 0xCD806000: "); ldec(di_regs_ok); lputs("\n");
		if (!di_regs_ok) DI = (volatile u32 *)0xCD006000;
	}
	ltime(); lputs("DI-Register Test: "); ldec(di_regs_ok); lputs("\n");
	if (!di_regs_ok) {
		iosdi_reset_ret = iosdi_reset();
		ltime(); lputs("IOS /dev/di fd="); ldec(iosdi_fd); lputs(" Reset="); ldec(iosdi_reset_ret); lputs("\n");
		mdelay(500);
		DI = (volatile u32 *)0xCD006000;
		di_regs_ok = di_regtest();
		if (!di_regs_ok) { DI = (volatile u32 *)0xCD806000; di_regs_ok = di_regtest(); if (!di_regs_ok) DI = (volatile u32 *)0xCD006000; }
		ltime(); lputs("DI-Register Test nach Reset: "); ldec(di_regs_ok); lputs("\n");
	}
	di_via_ios = 0;
	if (di_regs_ok && wode_detect_once()) { di_dump(di_dump_after); return 1; }
	/* Ausweichweg über IOS */
	di_via_ios = 1;
	if (wode_detect_once()) { ltime(); lputs("WODE über IOS erreichbar\n"); di_dump(di_dump_after); return 1; }
	ltime(); lputs("IOS-Lesen Ergebnis "); ldec(iosdi_last_ret); lputs("\n");
	di_via_ios = !di_regs_ok;
	di_dump(di_dump_after);
	return 0;
}

static int wode_detect_once(void)
{
	int tries;
	for (tries = 0; tries < 2; tries++) {
		if (wode_cmd(0xFF574F44, 0x20) == 0 && resp[0] == 'W' && resp[1] == 'O' && resp[2] == 'D' && resp[3] == 'E')
			return 1;
		/* Laufwerk einmal "wecken": Disk-ID lesen, dann erneut versuchen */
		if (!di_via_ios) di_cmd_read(0xA8000040, 0, 0x20, 0x20);
		mdelay(200);
	}
	return 0;
}

static void wode_load_info(void)
{
	int i;
	if (wode_cmd(0x31000000, 0x20) == 0) {
		ver_boot = (u16)((resp[0] << 8) | resp[1]);
		ver_wode = (u16)((resp[2] << 8) | resp[3]);
		ver_fpga = (u16)((resp[4] << 8) | resp[5]);
	}
	nparts = 0;
	if (wode_cmd(0x10000000, 0x20) == 0) {
		u32 n = be32(resp);
		if (n > MAXPART) n = MAXPART;
		for (i = 0; i < (int)n; i++) {
			if (wode_cmd(0x11000000 | ((u32)i << 16), 0x80)) break;
			copy_name(parts[i].name, resp, sizeof parts[i].name);
			parts[i].nisos = be32(resp + 0x40);
			if (!parts[i].name[0]) scpy(parts[i].name, "(ohne Namen)", sizeof parts[i].name);
			nparts = i + 1;
		}
	}
}

static void wode_load_isos(int p)
{
	int i, n = (int)parts[p].nisos;
	if (n > MAXISO) n = MAXISO;
	nisos_cur = 0;
	for (i = 0; i < n; i++) {
		if (wode_cmd(0x13000000 | ((u32)p << 16) | ((u32)(i & 0xFF) << 8), 0x80)) break;
		copy_name(isos[i].name, resp, sizeof isos[i].name);
		isos[i].type = be32(resp + 0x40);
		isos[i].region = be32(resp + 0x44);
		nisos_cur = i + 1;
	}
	cur_part = p;
}

/* ------------------------------------------------------------------ */
/* Neustart / Rückkehr                                                */
/* ------------------------------------------------------------------ */

static u8 stm_storage[0x60] __attribute__((aligned(32)));

static void ipc_init(void)
{
	if (M) return;
	M = (volatile struct ipcmem *)UNCACHED(&ipcmem_storage);
	dc_flush_range(&ipcmem_storage, sizeof ipcmem_storage);
	ipc_poll();
	ipc_reinit();
}

static void stm_hotreset(void)
{
	s32 fd;
	ipc_init();
	fd = ios_open_sync("/dev/stm/immediate");
	if (fd < 0) return;
	{
		volatile u8 *in, *out;
		dc_flush_range(stm_storage, sizeof stm_storage);
		in = (volatile u8 *)UNCACHED(stm_storage); out = in + 0x20;
		unc_zero(in, 0x60);
		req_clear(SLOT_SYNC);
		M->s[SLOT_SYNC].req.cmd = IOS_IOCTL;
		M->s[SLOT_SYNC].req.fd = (u32)fd;
		M->s[SLOT_SYNC].req.arg[0] = 0x2001;                 /* IOCTL_STM_HOTRESET */
		M->s[SLOT_SYNC].req.arg[1] = PHYS(in);
		M->s[SLOT_SYNC].req.arg[2] = 0x20;
		M->s[SLOT_SYNC].req.arg[3] = PHYS(out);
		M->s[SLOT_SYNC].req.arg[4] = 0x20;
		if (ipc_send(SLOT_SYNC)) return;
		ipc_wait(SLOT_SYNC, 2000);
	}
}

static void return_to_loader(void)
{
	/* DI-Interrupt wieder an IOS geben */
	*(volatile u32 *)0xCD80003C |= (1u << 18);
	if (*(volatile u32 *)0x80001804 == 0x53545542 && *(volatile u32 *)0x80001808 == 0x48415858) {   /* "STUBHAXX" */
#ifndef HOST_TEST
		__asm__ volatile("mtctr %0; bctr" ::"r"(0x80001800));
#endif
	}
	stm_hotreset();
	for (;;) ;
}

/* ------------------------------------------------------------------ */
/* GameCube-Pad (SI, Kanal 0)                                         */
/* ------------------------------------------------------------------ */

#define SI ((volatile u32 *)0xCD006400)

static void si_init(void)
{
	SI[0] = 0x00400300;                  /* Kanal 0: Abfrage-Befehl */
	SI[14] = 0x80000000;                 /* SISR: Ausgabepuffer übernehmen */
	SI[12] = (7u << 16) | (1u << 8) | 0x80;   /* SIPOLL: Kanal 0, 1x pro Bild */
}

static u16 si_buttons(void)
{
	u32 h = SI[1];
	u16 b = 0;
	if (h & 0x80000000) return 0;        /* Fehler / kein Pad */
	if (h & 0x01000000) b |= 0x0100;     /* A */
	if (h & 0x02000000) b |= 0x0200;     /* B */
	if (h & 0x10000000) b |= 0x1000;     /* Start */
	if (h & 0x00010000) b |= 0x0001;     /* links */
	if (h & 0x00020000) b |= 0x0002;     /* rechts */
	if (h & 0x00040000) b |= 0x0004;     /* runter */
	if (h & 0x00080000) b |= 0x0008;     /* hoch */
	if (h & 0x00100000) b |= 0x0010;     /* Z */
	return b;
}

/* ------------------------------------------------------------------ */
/* Eingabe (vereinheitlicht)                                          */
/* ------------------------------------------------------------------ */

enum { K_UP = 1, K_DOWN = 2, K_LEFT = 4, K_RIGHT = 8, K_A = 16, K_B = 32, K_HOME = 64, K_LOG = 128 };

static u32 read_keys(void)
{
	u32 k = 0;
	int i;
	u16 g;
	for (i = 0; i < MAXCONN; i++) {
		u16 w;
		if (!conns[i].hid_ready) continue;
		w = conns[i].buttons;
		if (w & 0x0800) k |= K_UP;
		if (w & 0x0400) k |= K_DOWN;
		if (w & 0x0100) k |= K_LEFT;
		if (w & 0x0200) k |= K_RIGHT;
		if (w & (0x0008 | 0x0001)) k |= K_A;      /* A oder 2 */
		if (w & (0x0004 | 0x0002)) k |= K_B;      /* B oder 1 */
		if (w & 0x0080) k |= K_HOME;
		if (w & 0x0010) k |= K_LOG;               /* Minus = Log ein/aus */
	}
	g = si_buttons();
	if (g & 0x0008) k |= K_UP;
	if (g & 0x0004) k |= K_DOWN;
	if (g & 0x0001) k |= K_LEFT;
	if (g & 0x0002) k |= K_RIGHT;
	if (g & 0x0100) k |= K_A;
	if (g & 0x0200) k |= K_B;
	if (g & 0x1000) k |= K_HOME;
	if (g & 0x0010) k |= K_LOG;
	return k;
}

static int wiimote_connected(void)
{
	int i;
	for (i = 0; i < MAXCONN; i++) if (conns[i].hid_ready) return 1;
	return 0;
}

