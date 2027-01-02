/*
 * Wii U Menu on the Wii: runtime.
 *
 * The converted menu image (wii/tools/rpx2wii.py) is linked at 0x80400000. Every imported Cafe OS
 * function lands in hle_dispatch() with its id; handlers below replace the system libraries.
 * Unknown functions return 0 and are logged once.
 */
#include "platform.c"
typedef unsigned long long u64;
typedef long long s64;

/* --------------------------------------------------------------------------------------------- */
/* image metadata                                                                                */
/* --------------------------------------------------------------------------------------------- */
extern const u8 menu_meta[], menu_meta_end[];
struct imghdr {
	u32 magic, base, size, entry, bss, bss_size, sda, sda2, stack;
	u32 nf, nd, foff, doff, soff, slen, stubs;
};
static const struct imghdr *H;
static const char *imp_lib(u32 i) { return (const char *)menu_meta + H->soff + ((const u32 *)(menu_meta + H->foff))[i * 3]; }
static const char *imp_name(u32 i) { return (const char *)menu_meta + H->soff + ((const u32 *)(menu_meta + H->foff))[i * 3 + 1]; }
static u32 dimp_addr(u32 i) { return ((const u32 *)(menu_meta + H->doff))[i * 3 + 2]; }
static const char *dimp_name(u32 i) { return (const char *)menu_meta + H->soff + ((const u32 *)(menu_meta + H->doff))[i * 3 + 1]; }

u32 menu_r2, menu_r13;
double hle_fret;
extern void hle_entry(void);
extern u32 call_menu(u32 fn, u32 a, u32 b, u32 c, u32 d, u32 e, u32 f);
extern void ctx_switch(void *save, void *load);
extern void thread_trampoline(void);

/* simulation flag: the PC-side tracer sets this word before starting (no real hardware) */
#define SIM_MAGIC (*(volatile u32 *)0x80003F00)
int sim; static int bigmem;      /* bigmem: measuring run in the harness with lots of extra memory */
static u32 scene_probe = 0x04000000;   /* measuring run: GroupScene size (harness 0x80003F24 overrides) */
static int scene_big;            /* measuring run: GroupScene and GroupRes in the harness's extra memory */
static void backtrace(u32 *fp);
static void idle_poll(void);

/* --------------------------------------------------------------------------------------------- */
/* small libc                                                                                    */
/* --------------------------------------------------------------------------------------------- */
static int scmp(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return (u8)*a - (u8)*b; }
static void *mcpy(void *d, const void *s, u32 n) { u8 *a = d; const u8 *b = s; if (a < b || a >= b + n) { while (n--) *a++ = *b++; } else { a += n; b += n; while (n--) *--a = *--b; } return d; }
static void mset(void *d, int c, u32 n) { u8 *a = d; while (n--) *a++ = (u8)c; }
static void flush_range(u32 a, u32 n) { u32 e = a + n; a &= ~31u; for (; a < e; a += 32) __asm__ volatile("dcbf 0,%0" ::"r"(a)); __asm__ volatile("sync"); }
static void inval_range(u32 a, u32 n) { u32 e = a + n; a &= ~31u; for (; a < e; a += 32) __asm__ volatile("dcbi 0,%0" ::"r"(a)); __asm__ volatile("sync"); }
static void icache_range(u32 a, u32 n) { u32 e = a + n; a &= ~31u; for (; a < e; a += 32) __asm__ volatile("dcbst 0,%0; sync; icbi 0,%0" ::"r"(a)); __asm__ volatile("sync; isync"); }

/* --------------------------------------------------------------------------------------------- */
/* console (log on screen + kept for the tracer)                                                 */
/* --------------------------------------------------------------------------------------------- */
static int fb_picture;          /* the renderer owns the screen: the log stays off it (until a crash) */
static void con_draw(void)
{
	int i, n = 0, y;
	if (sim || fb_picture) return;
	fill_rect(0, 0, FB_W, fb_h, C_BG);
	draw_text(20, 8, "Wii U Menu port - runtime log", C_TITLE, C_BG, 0);
	y = 30;
	for (i = LOG_LINES - 1; i >= 0 && n < (int)((fb_h - 40) / 18); i--, n++) ;
	for (i = n - 1; i >= 0; i--) {
		const char *l = logl[(log_head - i + LOG_LINES) % LOG_LINES];
		draw_text(20, y, l, C_FG, C_BG, 0);
		y += 18;
	}
	fb_flush();
}
static void logf_(const char *a, const char *b, const char *c, u32 v, int hex)
{
	char line[256], *p = line, *e = line + 250;
	const char *parts[3] = { a, b, c };
	int k;
	for (k = 0; k < 3; k++) { const char *q = parts[k]; while (q && *q && p < e) *p++ = *q++; }
	*p = 0;
	if (hex == 1 && p < e - 12) { *p++ = ' '; *p++ = '0'; *p++ = 'x'; p = fmt_hex(p, v, 8); }
	else if (hex == 2 && p < e - 12) { *p++ = ' '; p = fmt_dec(p, (s32)v); }
	lputs(line);
	lputs("\n");
	if (sim) {
		volatile char *out = (volatile char *)0x80003D80;
		for (k = 0; line[k] && k < 250; k++) out[k] = line[k];
		out[k] = 0;
		*(volatile u32 *)0x80003EF0 += 1;
	} else con_draw();
}
#define LOG(s) logf_(s, 0, 0, 0, 0)

/* --------------------------------------------------------------------------------------------- */
/* memory                                                                                        */
/* --------------------------------------------------------------------------------------------- */
/* MEM2: the menu's heaps (sead takes all of it), then 3 MB for the runtime itself (renderer, RAM
   files). MEM1 behind the menu image: foreground bucket, runtime data (system font), the menu's
   GroupSys heap (placed here by group_create), the MEM1 frame heap, then the XFB. */
#define MEM2_START 0x90100000u
#define MEM2_END 0x932E0000u              /* runtime render buffers above (0.875 MB) plus 1.1 MB in MEM1: frame and depth
                                             buffer 1.8 MB, the rest is texture cache (the harness's 1.5 MB audio capture is sim-only) */
#define MEM2_RT_END 0x933C0000u           /* IOS keeps 0x933E0000 and up */
#define MEM1_BUCKET 0x80C00000u
#define MEM1_FREE_START 0x80C40000u       /* runtime data in MEM1 */
#define MEM1_FREE_END 0x80C80000u        /* (the system font is a Latin subset, 170 KB) */
#define MEM1_SYSGRP 0x80CC0000u           /* GroupScene (matched by its size) */
#define MEM1_SYSGRP_SIZE 0x007C0000u
#define MEM1_FRM_END 0x8176A000u          /* XFB (640x480 YUY2) from here to the end of MEM1 */
/* MEM1 base heap (frame heap, agl needs 2.25 MB): between the end of the runtime (its stack) and
   the menu image at 0x80400000; GroupScene has the MEM1 from the menu's data to the XFB */
#define MEM1_LOW_END 0x803F0000u
#define MEM1_FRM_SIZE 0x00030000u
/* group heap sizes on real memory (measured in the harness, plaza only) and their places:
   MEM1 0x80C80000..XFB: GroupSys + GroupSnd; MEM1 below the menu image: GroupMii, then the frame
   heap (agl uses ~128 KB of it); MEM2: GroupScene, GroupRes, GroupGfx */
#define SYS_SIZE   0x006C0000u
#define SND_SIZE   0x00420000u
#define MII_SIZE   0x00118000u      /* two full Mii slot heaps (PLAZA_MIIS), 211 empty ones of 1 KB, 168 KB FFL work heap */
#define SCENE_SIZE 0x01250000u
#define RES_SIZE   0x00E40000u
#define GFX_SIZE   0x01000000u

/* expanded heap: first fit, blocks with 16-byte header, kept in a list in address order */
struct blk { u32 size; u32 used; struct blk *next; u32 pad; };
struct exph { u32 magic; u32 start, end; struct blk *first; u32 total; u32 pad[3]; };
#define EXPH_MAGIC 0x45585048

static u32 exph_free_total(struct exph *h, int largest);
static struct exph *exph_create(u32 start, u32 size)
{
	struct exph *h = (struct exph *)((start + 31) & ~31u);
	u32 s = (u32)h + 64, e = (start + size) & ~31u;
	h->magic = EXPH_MAGIC; h->start = s; h->end = e;
	h->first = (struct blk *)s;
	h->first->size = e - s - 16; h->first->used = 0; h->first->next = 0;
	h->total = e - s;
	return h;
}
static void *exph_alloc(struct exph *h, u32 size, s32 align)
{
	struct blk *b;
	u32 al = (u32)(align < 0 ? -align : align);
	if (!h || h->magic != EXPH_MAGIC) return 0;
	if (al < 16) al = 16;
	size = (size + 15) & ~15u;
	for (b = h->first; b; b = b->next) {
		u32 data, pre;
		if (b->used) continue;
		data = ((u32)b + 16 + al - 1) & ~(al - 1);
		pre = data - ((u32)b + 16);
		if (pre && pre < 32) { data += al; pre += al; while (pre < 32) { data += al; pre += al; } }
		if (b->size < pre + size) continue;
		if (pre) {                                    /* split off the alignment gap as a free block */
			struct blk *nb = (struct blk *)(data - 16);
			nb->size = b->size - pre; nb->next = b->next; nb->used = 0;
			b->size = pre - 16; b->next = nb; b = nb;
		}
		if (b->size >= size + 48) {
			struct blk *rest = (struct blk *)((u32)b + 16 + size);
			rest->size = b->size - size - 16; rest->used = 0; rest->next = b->next;
			b->size = size; b->next = rest;
		}
		b->used = 1;
		return (void *)((u32)b + 16);
	}
	{
		static int nfail;
		if (nfail++ < 8) { logf_("!! heap full: wanted", 0, 0, size, 2); logf_("   free/largest", 0, 0, exph_free_total(h, 0), 2); logf_("   heap size", 0, 0, h->total, 2); }
	}
	return 0;
}
static void exph_free(struct exph *h, void *p)
{
	struct blk *b, *prev = 0;
	if (!p || !h || h->magic != EXPH_MAGIC) return;
	for (b = h->first; b; prev = b, b = b->next) {
		if ((u32)b + 16 == (u32)p) {
			b->used = 0;
			if (b->next && !b->next->used && (u32)b + 16 + b->size == (u32)b->next) { b->size += 16 + b->next->size; b->next = b->next->next; }
			if (prev && !prev->used && (u32)prev + 16 + prev->size == (u32)b) { prev->size += 16 + b->size; prev->next = b->next; }
			return;
		}
	}
}
static u32 exph_free_total(struct exph *h, int largest)
{
	struct blk *b;
	u32 t = 0;
	if (!h || h->magic != EXPH_MAGIC) return 0;
	for (b = h->first; b; b = b->next) if (!b->used) { if (largest) { if (b->size > t) t = b->size; } else t += b->size; }
	return t;
}

/* add a second, separate memory region to an expanded heap (blocks never merge across regions) */
static void exph_add_region(struct exph *h, u32 start, u32 size)
{
	struct blk *b = h->first, *nb = (struct blk *)((start + 31) & ~31u);
	nb->size = ((start + size) & ~31u) - (u32)nb - 16; nb->used = 0; nb->next = 0;
	while (b->next) b = b->next;
	b->next = nb;
	h->total += nb->size + 16;
}

/* frame heap: bump allocator from both ends */
struct frmh { u32 magic; u32 start, end, head, tail; u32 pad[3]; };
#define FRMH_MAGIC 0x46524D48

static struct exph *heap_mem2, *heap_mem1, *heap_rt, *heap_rt1;   /* menu MEM2; runtime MEM2 / MEM1 */
static u32 base_heap[9];
static u32 frmh_make(u32 start, u32 size);

/* --------------------------------------------------------------------------------------------- */
/* threads (cooperative, one Wii core for the three Wii U cores)                                */
/* --------------------------------------------------------------------------------------------- */
struct ctx { u32 lr, r1, r2, cr, gpr[19], pad; double fpr[18]; u32 ps[36]; };   /* ps: paired-single halves of f14-f31 */
enum { T_FREE, T_READY, T_SUSPENDED, T_WAITING, T_SLEEP, T_DONE };
struct thr {
	u32 os;                    /* menu-visible OSThread */
	struct ctx c;
	int state;
	s32 prio;
	u32 suspend;
	u64 wake;                  /* for T_SLEEP / timed waits */
	u32 waitobj;               /* what it waits for */
	s32 ret;
	u32 specific[16];
	s32 err;
	u32 entry, argc, argv, stack;
};
#define MAXTHR 48
static struct thr thr[MAXTHR];
static struct thr *cur;
static struct ctx idle_ctx;

static u64 tb_skew;          /* harness only: idle time is skipped by moving the clock forward */
static inline u64 tb64(void) { u32 hi, lo, hi2; do { __asm__ volatile("mftbu %0; mftb %1; mftbu %2" : "=r"(hi), "=r"(lo), "=r"(hi2)); } while (hi != hi2); return (((u64)hi << 32) | lo) + tb_skew; }
#define TICKS_PER_SEC 60750000u

static struct thr *thr_of(u32 os)
{
	int i;
	for (i = 0; i < MAXTHR; i++) if (thr[i].state != T_FREE && thr[i].os == os) return &thr[i];
	return 0;
}

static void run_alarms(void);
static u32 ax_frame_cb[4];
static u64 ax_next;
struct alarm { u32 os; u64 when, period; u32 cb; int on; };
#define MAXALARM 32
static struct alarm alarms[MAXALARM];

/* pick the next runnable thread (lowest priority value first, round robin among equals) */
static void schedule(void)
{
	for (;;) {
		struct thr *best = 0;
		int i, start = cur ? (int)(cur - thr) + 1 : 0;
		u64 now = tb64();
		run_alarms();
		for (i = 0; i < MAXTHR; i++) {
			struct thr *t = &thr[(start + i) % MAXTHR];
			if (t->state == T_SLEEP && now >= t->wake) t->state = T_READY;
			if (t->state == T_WAITING && t->wake && now >= t->wake) { t->state = T_READY; t->ret = -1; }
			if (t->state == T_READY && !t->suspend && (!best || t->prio < best->prio)) best = t;
		}
		if (best) {
			struct thr *old = cur;
			if (best == old) return;
			cur = best;
			ctx_switch(old ? &old->c : &idle_ctx, &best->c);
			return;
		}
		if (cur && cur->state == T_READY && !cur->suspend) return;
		if (sim) {                               /* nothing runnable: jump to the next timer */
			u64 next = ~0ull;
			for (i = 0; i < MAXTHR; i++) {
				if ((thr[i].state == T_SLEEP || (thr[i].state == T_WAITING && thr[i].wake)) && thr[i].wake < next) next = thr[i].wake;
			}
			for (i = 0; i < MAXALARM; i++) if (alarms[i].on && alarms[i].when < next) next = alarms[i].when;
			if (ax_frame_cb[0] && ax_next < next) next = ax_next;
			if (next != ~0ull && next > now) { tb_skew += next - now; continue; }
		}
		if (sim) {
			static u32 idles, dumped;
			if (++idles == 2000000 && !dumped) {
				dumped = 1;
				LOG("!! all threads blocked:");
				for (i = 0; i < MAXTHR; i++) if (thr[i].state != T_FREE) {
					logf_("   thread state", 0, 0, (u32)thr[i].state, 2);
					logf_("     prio", 0, 0, (u32)thr[i].prio, 2);
					logf_("     waitobj", 0, 0, thr[i].waitobj, 1);
					logf_("     lr", 0, 0, thr[i].c.lr, 1);
					logf_("     os", 0, 0, thr[i].os, 1);
				}
			}
		}
		idle_poll();
	}
}
/* Yield: on the Wii U the menu's threads run on three cores, so a thread that spins with
   OSYieldThread never starves lower-priority ones. Here yield hands over to the next ready
   thread in turn, whatever its priority. */
static void yield_(void)
{
	int i, start = cur ? (int)(cur - thr) + 1 : 0;
	u64 now = tb64();
	run_alarms();
	for (i = 0; i < MAXTHR - 1; i++) {
		struct thr *t = &thr[(start + i) % MAXTHR];
		if (t->state == T_SLEEP && now >= t->wake) t->state = T_READY;
		if (t->state == T_WAITING && t->wake && now >= t->wake) { t->state = T_READY; t->ret = -1; }
		if (t != cur && t->state == T_READY && !t->suspend) {
			struct thr *old = cur;
			cur = t;
			ctx_switch(old ? &old->c : &idle_ctx, &t->c);
			return;
		}
	}
	schedule();
}
static void block_on(u32 obj, u64 timeout_ticks)
{
	cur->state = T_WAITING;
	cur->waitobj = obj;
	cur->wake = timeout_ticks ? tb64() + timeout_ticks : 0;
	schedule();
}
static int wake_all(u32 obj)
{
	int i, n = 0;
	for (i = 0; i < MAXTHR; i++) if (thr[i].state == T_WAITING && thr[i].waitobj == obj) { thr[i].state = T_READY; thr[i].ret = 0; n++; }
	return n;
}
static int wake_one(u32 obj)
{
	int i;
	struct thr *b = 0;
	for (i = 0; i < MAXTHR; i++) if (thr[i].state == T_WAITING && thr[i].waitobj == obj && (!b || thr[i].prio < b->prio)) b = &thr[i];
	if (b) { b->state = T_READY; b->ret = 0; return 1; }
	return 0;
}

static struct thr *thr_new(u32 os)
{
	int i;
	for (i = 0; i < MAXTHR; i++) if (thr[i].state == T_FREE || (thr[i].state == T_DONE && thr[i].os == os)) {
		mset(&thr[i], 0, sizeof thr[i]);
		thr[i].os = os;
		return &thr[i];
	}
	LOG("!! too many threads");
	return 0;
}

void thread_exit_c(s32 ret)
{
	cur->ret = ret;
	cur->state = T_DONE;
	wake_all(cur->os);
	schedule();
	for (;;) ;
}

/* --------------------------------------------------------------------------------------------- */
/* alarms                                                                                        */
/* --------------------------------------------------------------------------------------------- */
static int in_alarm;
static void ax_tick(u64 now);
static void run_alarms(void)
{
	int i;
	u64 now = tb64();
	ax_tick(now);
	if (in_alarm) return;
	in_alarm = 1;
	for (i = 0; i < MAXALARM; i++) {
		struct alarm *a = &alarms[i];
		if (!a->on || now < a->when) continue;
		if (a->period) a->when += a->period; else a->on = 0;
		if (a->cb) call_menu(a->cb, a->os, 0, 0, 0, 0, 0);    /* (alarm, context) */
	}
	in_alarm = 0;
}
static struct alarm *alarm_of(u32 os, int create)
{
	int i;
	for (i = 0; i < MAXALARM; i++) if (alarms[i].os == os) return &alarms[i];
	if (!create) return 0;
	for (i = 0; i < MAXALARM; i++) if (!alarms[i].os) { alarms[i].os = os; return &alarms[i]; }
	return 0;
}

/* --------------------------------------------------------------------------------------------- */
/* HLE dispatch                                                                                  */
/* --------------------------------------------------------------------------------------------- */
typedef u64 (*hle_fn)(u32 *a, double *f, u32 *stk);
static hle_fn *handler;            /* per import id */
static u8 *logged;
static u32 ncalls, nunknown;
static int gx2_trace;          /* harness: log every GX2 call of one frame */

#define R(v) ((u64)(u32)(v) << 32)    /* result in r3 */
#define H(name) static u64 h_##name(u32 *a, double *f, u32 *stk)
#define UNUSED (void)a; (void)f; (void)stk

/* ---- printf family (Green Hills style, used by OSReport & co.) ---- */
static int vfmt_args(char *o, int max, const char *fmt, u32 *gpr, int gi, double *fpr, int fi, u32 *stk)
{
	int n = 0, si = 0;
#define PUT(c) do { if (n < max - 1) o[n] = (c); n++; } while (0)
#define NEXTI() (gi < 8 ? gpr[gi++] : stk[si++])
	while (*fmt) {
		char c = *fmt++, t[24];
		int width = 0, zero = 0, left = 0, lng = 0, prec = -1, k, len;
		if (c != '%') { PUT(c); continue; }
		while (*fmt == '-' || *fmt == '0' || *fmt == '+' || *fmt == ' ' || *fmt == '#') { if (*fmt == '-') left = 1; if (*fmt == '0') zero = 1; fmt++; }
		if (*fmt == '*') { width = (s32)NEXTI(); fmt++; } else while (*fmt >= '0' && *fmt <= '9') width = width * 10 + (*fmt++ - '0');
		if (*fmt == '.') { fmt++; prec = 0; if (*fmt == '*') { prec = (s32)NEXTI(); fmt++; } else while (*fmt >= '0' && *fmt <= '9') prec = prec * 10 + (*fmt++ - '0'); }
		while (*fmt == 'l' || *fmt == 'h' || *fmt == 'z' || *fmt == 'j' || *fmt == 't') { if (*fmt == 'l') lng++; fmt++; }
		c = *fmt++;
		len = 0;
		if (c == 'd' || c == 'i' || c == 'u' || c == 'x' || c == 'X' || c == 'p' || c == 'o') {
			u64 v;
			if (lng >= 2) { if (gi & 1) gi++; v = ((u64)NEXTI() << 32); v |= NEXTI(); }
			else v = NEXTI();
			if ((c == 'd' || c == 'i') && lng < 2) v = (u64)(s64)(s32)(u32)v;
			if (c == 'd' || c == 'i') {
				int neg = (s64)v < 0;
				u64 x = neg ? (u64)(-(s64)v) : v;
				do { t[len++] = (char)('0' + x % 10); x /= 10; } while (x && len < 22);
				if (neg) t[len++] = '-';
			} else {
				u32 base = (c == 'o') ? 8 : (c == 'u') ? 10 : 16;
				do { u32 dgt = (u32)(v % base); t[len++] = (char)(dgt < 10 ? '0' + dgt : (c == 'X' ? 'A' : 'a') + dgt - 10); v /= base; } while (v && len < 22);
			}
			while (len < prec) t[len++] = '0';
			if (!left) for (k = len; k < width; k++) PUT(zero ? '0' : ' ');
			while (len) PUT(t[--len]);
			if (left) for (k = 0; k < width - (int)0; k++) { (void)0; break; }
		} else if (c == 's') {
			const char *s = (const char *)NEXTI();
			int l = 0;
			if (!s) s = "(null)";
			while (s[l] && (prec < 0 || l < prec)) l++;
			if (!left) for (k = l; k < width; k++) PUT(' ');
			for (k = 0; k < l; k++) PUT(s[k]);
			if (left) for (k = l; k < width; k++) PUT(' ');
		} else if (c == 'c') {
			PUT((char)NEXTI());
		} else if (c == 'f' || c == 'g' || c == 'e') {
			double d = fi < 8 ? fpr[fi++] : 0;
			s32 ip;
			u32 frac;
			if (d < 0) { PUT('-'); d = -d; }
			ip = (s32)d;
			frac = (u32)((d - ip) * 1000000.0);
			fmt_dec(t, ip); for (k = 0; t[k]; k++) PUT(t[k]);
			PUT('.');
			if (prec < 0) prec = 6;
			for (k = 0; k < 6 && k < prec; k++) { u32 dd = 100000; int j; for (j = 0; j < k; j++) dd /= 10; PUT((char)('0' + (frac / dd) % 10)); }
		} else if (c == '%') PUT('%');
	}
	if (n < max) o[n] = 0; else if (max) o[max - 1] = 0;
	return n;
#undef PUT
#undef NEXTI
}

H(OSReport) { char b[200]; UNUSED; vfmt_args(b, sizeof b, (const char *)a[0], a, 1, f, 0, stk); { int l = slen(b); if (l && b[l - 1] == '\n') b[l - 1] = 0; } logf_("OSReport: ", b, 0, 0, 0); return 0; }
H(COSWarn) { char b[200]; UNUSED; vfmt_args(b, sizeof b, (const char *)a[1], a, 2, f, 0, stk); logf_("COSWarn: ", b, 0, 0, 0); return 0; }
H(OSLogPrintf) { char b[200]; UNUSED; vfmt_args(b, sizeof b, (const char *)a[3], a, 4, f, 0, stk); logf_("OSLog: ", b, 0, 0, 0); return 0; }
H(OSConsoleWrite) { char b[160]; u32 n = a[1] < 159 ? a[1] : 159; UNUSED; mcpy(b, (void *)a[0], n); b[n] = 0; logf_("Console: ", b, 0, 0, 0); return 0; }
H(OSPanic) { char b[200]; UNUSED; fb_picture = 0; vfmt_args(b, sizeof b, (const char *)a[2], a, 3, f, 0, stk); logf_("OSPanic: ", (const char *)a[0], 0, a[1], 2); logf_("  msg: ", b, 0, 0, 0); logf_("  fmt: ", (const char *)a[2], " LR", stk[-1], 1); if (heap_mem2) { logf_("  MEM2 free", 0, 0, exph_free_total(heap_mem2, 0), 1); logf_("  largest", 0, 0, exph_free_total(heap_mem2, 1), 1); } if (heap_rt) logf_("  rt free", 0, 0, exph_free_total(heap_rt, 0), 1); if (base_heap[0]) { struct frmh *fh = (struct frmh *)base_heap[0]; logf_("  MEM1 frame free", 0, 0, fh->tail - fh->head, 1); } backtrace((u32 *)(stk - 2)); for (;;) idle_poll(); return 0; }

static void backtrace(u32 *fp)
{
	int i;
	for (i = 0; i < 12 && fp && ((u32)fp >> 28) >= 8; i++) {
		u32 *next = (u32 *)fp[0];
		if (!next || ((u32)next >> 28) < 8) break;
		logf_("  bt", 0, 0, next[1], 1);
		fp = next;
	}
}

/* ---- memory ---- */
H(memcpy) { UNUSED; mcpy((void *)a[0], (void *)a[1], a[2]); return R(a[0]); }
H(memset) { UNUSED; mset((void *)a[0], (int)a[1], a[2]); return R(a[0]); }
H(OSBlockSet) { UNUSED; mset((void *)a[0], (int)a[1], a[2]); return R(a[0]); }
/* clip cache operations to real memory (Wii U code may name ranges sized for its 32 MB MEM1) */
static u32 clip_range(u32 a0, u32 n)
{
	u32 e = a0 + n, top;
	if (a0 >= 0x80000000 && a0 < 0x81800000) top = 0x81800000;
	else if (a0 >= 0x90000000 && a0 < 0x94000000) top = bigmem ? 0xCC000000 : 0x94000000;
	else if (bigmem && a0 >= 0x94000000 && a0 < 0xCC000000) top = 0xCC000000;
	else return 0;
	if (e > top || e < a0) { static int nw; if (nw++ < 4) { logf_("!! cache range clipped", 0, 0, a0, 1); logf_("   len", 0, 0, n, 1); } e = top; }
	return e - a0;
}
H(DCFlushRange) { UNUSED; flush_range(a[0], clip_range(a[0], a[1])); return 0; }
H(DCInvalidateRange) { UNUSED; inval_range(a[0], clip_range(a[0], a[1])); return 0; }
H(DCZeroRange) { UNUSED; mset((void *)a[0], 0, a[1]); return 0; }
H(OSIsAddressRangeDCValid) { UNUSED; return R(1); }
H(OSMemoryBarrier) { UNUSED; __asm__ volatile("sync"); return 0; }

static u64 heap_alloc_any(u32 h, u32 size, s32 align)
{
	struct exph *e = (struct exph *)h;
	if (e && e->magic == EXPH_MAGIC) return R(exph_alloc(e, size, align));
	if (e && e->magic == FRMH_MAGIC) {
		struct frmh *fh = (struct frmh *)h;
		u32 al = (u32)(align < 0 ? -align : align), p;
		if (al < 4) al = 4;
		if (align >= 0) { p = (fh->head + al - 1) & ~(al - 1); if (p + size > fh->tail) return 0; fh->head = p + size; }
		else { p = (fh->tail - size) & ~(al - 1); if (p < fh->head) return 0; fh->tail = p; }
		return R(p);
	}
	return R(exph_alloc(heap_mem2, size, align));
}
H(MEMCreateExpHeapEx) { UNUSED; logf_("MEMCreateExpHeapEx size", 0, 0, a[1], 2); return R(exph_create(a[0], a[1])); }
H(MEMDestroyExpHeap) { UNUSED; ((struct exph *)a[0])->magic = 0; return R(a[0]); }
H(MEMAllocFromExpHeapEx) { UNUSED; return heap_alloc_any(a[0], a[1], (s32)a[2]); }
H(MEMFreeToExpHeap) { UNUSED; exph_free((struct exph *)a[0], (void *)a[1]); return 0; }
/* sead makes its root heap from all of MEM2; the menu also allocates from MEM2 directly (the error
   viewer's buffers, ...), so keep some back on real memory */
#define MEM2_DIRECT_RESERVE 0x00020000u
H(MEMGetAllocatableSizeForExpHeapEx)
{
	u32 n = exph_free_total((struct exph *)a[0], 1);
	UNUSED;
	if (!bigmem && (struct exph *)a[0] == heap_mem2) n = n > MEM2_DIRECT_RESERVE ? n - MEM2_DIRECT_RESERVE : 0;
	return R(n);
}
H(MEMGetTotalFreeSizeForExpHeap) { UNUSED; return R(exph_free_total((struct exph *)a[0], 0)); }
static u32 frmh_make(u32 start, u32 size)
{
	struct frmh *fh = (struct frmh *)((start + 31) & ~31u);
	fh->magic = FRMH_MAGIC; fh->start = (u32)fh + 32; fh->end = start + size; fh->head = fh->start; fh->tail = fh->end;
	return (u32)fh;
}
H(MEMCreateFrmHeapEx) { UNUSED; return R(frmh_make(a[0], a[1])); }
H(MEMDestroyFrmHeap) { UNUSED; ((struct frmh *)a[0])->magic = 0; return R(a[0]); }
H(MEMAllocFromFrmHeapEx) { UNUSED; return heap_alloc_any(a[0], a[1], (s32)a[2]); }
H(MEMGetAllocatableSizeForFrmHeapEx)
{
	struct frmh *fh = (struct frmh *)a[0];
	UNUSED;
	if (!fh) return 0;
	if (fh->magic == EXPH_MAGIC) return R(exph_free_total((struct exph *)fh, 1));
	return R(fh->magic == FRMH_MAGIC ? fh->tail - fh->head : 0);
}
H(MEMGetBaseHeapHandle) { UNUSED; logf_("MEMGetBaseHeapHandle", 0, 0, a[0], 2); return R(a[0] < 9 ? base_heap[a[0]] : 0); }

/* default heap: called through the data-import function pointers */
static void *def_alloc(u32 size) { return exph_alloc(heap_mem2, size, 32); }
static void *def_alloc_ex(u32 size, s32 align) { return exph_alloc(heap_mem2, size, align); }
static void def_free(void *p) { exph_free(heap_mem2, p); }

/* ---- system / time ---- */
static u32 sysinfo[8] __attribute__((aligned(32)));
H(OSGetSystemInfo) { UNUSED; return R(sysinfo); }
H(OSGetTime) { u64 t = tb64(); UNUSED; return ((u64)(u32)(t >> 32) << 32) | (u32)t; }
H(OSGetSystemTime) { u64 t = tb64(); UNUSED; return ((u64)(u32)(t >> 32) << 32) | (u32)t; }
H(OSGetCoreId) { UNUSED; return R(1); }
H(OSGetMainCoreId) { UNUSED; return R(1); }
H(OSGetConsoleType) { UNUSED; return R(0x03000050); }
H(OSDisableInterrupts) { UNUSED; return R(1); }
H(OSRestoreInterrupts) { UNUSED; return R(1); }
H(OSIsHomeButtonMenuEnabled) { UNUSED; return R(1); }
H(bspGetHardwareVersion) { UNUSED; return R(0x21201000); }
H(OSTicksToCalendarTime)
{
	/* (u64 ticks in r3:r4, OSCalendarTime *ct) - fixed date until the RTC is read */
	u32 *ct = (u32 *)a[2];
	UNUSED;
	if (ct) { mset(ct, 0, 40); ct[0] = 0; ct[1] = 0; ct[2] = 12; ct[3] = 28; ct[4] = 11; ct[5] = 2026; ct[6] = 1; ct[7] = 361; }
	return 0;
}

/* ---- threads ---- */
static u32 os_main_thread;
H(OSGetCurrentThread) { UNUSED; return R(cur->os); }
H(OSCreateThread)
{
	/* (thread, entry, argc, argv, stack top, stack size, priority, attr) */
	struct thr *t = thr_new(a[0]);
	UNUSED;
	if (!t) return R(0);
	mset((void *)a[0], 0, 0x6A0);
	*(u32 *)(a[0]) = 0x74487244;                   /* "tHrD" tag at the start */
	t->entry = a[1]; t->argc = a[2]; t->argv = a[3]; t->stack = a[4];
	t->prio = (s32)a[6];
	t->suspend = 1;
	t->state = T_READY;
	t->c.lr = (u32)thread_trampoline;
	t->c.r1 = (a[4] - 64) & ~15u;
	*(u32 *)t->c.r1 = 0;
	t->c.r2 = menu_r2;
	t->c.gpr[0] = menu_r13;                        /* r13 */
	t->c.gpr[1] = a[1];                            /* r14 = entry */
	t->c.gpr[2] = a[2];                            /* r15 = argc */
	t->c.gpr[3] = a[3];                            /* r16 = argv */
	return R(1);
}
H(OSResumeThread)
{
	struct thr *t = thr_of(a[0]);
	s32 old;
	UNUSED;
	if (!t) return R(0);
	old = (s32)t->suspend;
	if (t->suspend) t->suspend--;
	if (!t->suspend && t->prio < cur->prio) yield_();
	return R(old);
}
H(OSJoinThread)
{
	struct thr *t = thr_of(a[0]);
	UNUSED;
	if (!t) return R(0);
	while (t->state != T_DONE) block_on(a[0], 0);
	if (a[1]) *(s32 *)a[1] = t->ret;
	t->state = T_FREE;
	return R(1);
}
H(OSIsThreadTerminated) { struct thr *t = thr_of(a[0]); UNUSED; return R(!t || t->state == T_DONE); }
H(OSYieldThread) { UNUSED; yield_(); return 0; }
H(OSSleepTicks)
{
	u64 ticks = ((u64)a[0] << 32) | a[1];
	UNUSED;
	/* Wii U timebase (62.15625 MHz) vs Wii (60.75 MHz): close enough for sleeping */
	cur->state = T_SLEEP;
	cur->wake = tb64() + ticks;
	schedule();
	return 0;
}
H(OSGetThreadPriority) { struct thr *t = thr_of(a[0]); UNUSED; return R(t ? t->prio : 16); }
H(OSSetThreadSpecific) { UNUSED; if (a[0] < 16) cur->specific[a[0]] = a[1]; return 0; }
H(OSGetThreadSpecific) { UNUSED; return R(a[0] < 16 ? cur->specific[a[0]] : 0); }
H(OSSetThreadAffinity) { UNUSED; return R(1); }
H(OSSetThreadName) { UNUSED; return 0; }
H(OSSetThreadCleanupCallback) { UNUSED; return 0; }
H(__gh_errno_ptr) { UNUSED; return R(&cur->err); }
H(__gh_set_errno) { UNUSED; cur->err = (s32)a[0]; return 0; }

/* ---- mutexes: OSMutex is 0x2C bytes; we use word 4 = owner, word 5 = count ---- */
H(OSInitMutex) { u32 *m = (u32 *)a[0]; UNUSED; mset(m, 0, 0x2C); m[0] = 0x6D557458; return 0; }
H(OSLockMutex)
{
	u32 *m = (u32 *)a[0];
	UNUSED;
	while (m[4] && m[4] != cur->os) block_on(a[0], 0);
	m[4] = cur->os; m[5]++;
	return 0;
}
H(OSTryLockMutex)
{
	u32 *m = (u32 *)a[0];
	UNUSED;
	if (m[4] && m[4] != cur->os) return R(0);
	m[4] = cur->os; m[5]++;
	return R(1);
}
H(OSUnlockMutex)
{
	u32 *m = (u32 *)a[0];
	UNUSED;
	if (m[4] == cur->os && m[5] && --m[5] == 0) { m[4] = 0; wake_one(a[0]); }
	return 0;
}
H(OSFastMutex_Init) { UNUSED; mset((void *)a[0], 0, 0x2C); return 0; }

/* ---- events: OSEvent 0x24 bytes, word 4 = value, word 5 = mode (0 manual, 1 auto) ---- */
H(OSInitEvent) { u32 *e = (u32 *)a[0]; UNUSED; mset(e, 0, 0x24); e[0] = 0x65566E54; e[4] = a[1]; e[5] = a[2]; return 0; }
H(OSSignalEvent)
{
	u32 *e = (u32 *)a[0];
	UNUSED;
	if (e[5] == 1) { if (!wake_one(a[0])) e[4] = 1; }
	else { e[4] = 1; wake_all(a[0]); }
	return 0;
}
H(OSResetEvent) { UNUSED; ((u32 *)a[0])[4] = 0; return 0; }
H(OSWaitEvent)
{
	u32 *e = (u32 *)a[0];
	UNUSED;
	if (e[4]) { if (e[5] == 1) e[4] = 0; return 0; }
	block_on(a[0], 0);
	return 0;
}
H(OSWaitEventWithTimeout)
{
	u32 *e = (u32 *)a[0];
	u64 ns = ((u64)a[2] << 32) | a[3];
	UNUSED;
	if (e[4]) { if (e[5] == 1) e[4] = 0; return R(1); }
	block_on(a[0], ns * 61 / 1000 + 1);
	return R(cur->ret == 0);
}

/* ---- message queues: OSMessageQueue 0x38: word 4 = array, 5 = size, 6 = first, 7 = used ---- */
H(OSInitMessageQueue) { u32 *q = (u32 *)a[0]; UNUSED; mset(q, 0, 0x38); q[0] = 0x6D536751; q[4] = a[1]; q[5] = a[2]; return 0; }
H(OSSendMessage)
{
	u32 *q = (u32 *)a[0], *msg = (u32 *)a[1];
	UNUSED;
	while (q[7] >= q[5]) { if (!(a[2] & 1)) return R(0); block_on(a[0] + 1, 0); }
	mcpy((u32 *)q[4] + 4 * ((q[6] + q[7]) % q[5]), msg, 16);
	q[7]++;
	wake_one(a[0]);
	return R(1);
}
H(OSReceiveMessage)
{
	u32 *q = (u32 *)a[0], *msg = (u32 *)a[1];
	UNUSED;
	while (!q[7]) { if (!(a[2] & 1)) return R(0); block_on(a[0], 0); }
	mcpy(msg, (u32 *)q[4] + 4 * q[6], 16);
	q[6] = (q[6] + 1) % q[5]; q[7]--;
	wake_one(a[0] + 1);
	return R(1);
}

/* ---- rendezvous ---- */
H(OSInitRendezvous) { UNUSED; mset((void *)a[0], 0, 16); return 0; }
H(OSWaitRendezvous) { UNUSED; return R(1); }

/* ---- alarms: OSAlarm 0x58 bytes ---- */
H(OSCreateAlarm) { UNUSED; mset((void *)a[0], 0, 0x58); alarm_of(a[0], 1); return 0; }
H(OSSetAlarm)
{
	struct alarm *al = alarm_of(a[0], 1);
	u64 t = ((u64)a[2] << 32) | a[3];
	UNUSED;
	if (al) { al->when = tb64() + t; al->period = 0; al->cb = a[4]; al->on = 1; }
	return R(1);
}
H(OSSetPeriodicAlarm)
{
	struct alarm *al = alarm_of(a[0], 1);
	u64 start = ((u64)a[2] << 32) | a[3], per = ((u64)a[4] << 32) | a[5];
	UNUSED;
	if (al) { al->when = start > tb64() ? start : tb64() + per; al->period = per ? per : 1; al->cb = a[6]; al->on = 1; }
	return R(1);
}
H(OSCancelAlarm) { struct alarm *al = alarm_of(a[0], 0); UNUSED; if (al) al->on = 0; return R(1); }
H(OSSetAlarmUserData) { UNUSED; ((u32 *)a[0])[0x14] = a[1]; return 0; }
H(OSGetAlarmUserData) { UNUSED; return R(((u32 *)a[0])[0x14]); }

/* ---- dynamic loading: handles are ids, exports get stubs made at runtime ---- */
#define DYNSTUBS 512
static u32 dynstub[DYNSTUBS * 2] __attribute__((aligned(32)));
static const char *dynname[DYNSTUBS];
static int ndyn;
static u32 dyn_stub_for(const char *name)
{
	int i;
	u32 addr;
	for (i = 0; i < ndyn; i++) if (!scmp(dynname[i], name)) return (u32)&dynstub[i * 2];
	if (ndyn >= DYNSTUBS) return 0;
	i = ndyn++;
	dynname[i] = name;
	addr = (u32)&dynstub[i * 2];
	dynstub[i * 2] = 0x39600000 | (0x4000 + i);                       /* li r11, 0x4000+i */
	dynstub[i * 2 + 1] = 0x48000000 | (((u32)hle_entry - (addr + 4)) & 0x03FFFFFC);
	icache_range(addr, 8);
	return addr;
}
H(OSDynLoad_Acquire) { UNUSED; if (a[1]) *(u32 *)a[1] = 0x4C494200 | (a[0] & 0xFF); logf_("DynLoad acquire ", (const char *)a[0], 0, 0, 0); return R(0); }
H(OSDynLoad_Release) { UNUSED; return 0; }
H(OSDynLoad_SetAllocator) { UNUSED; return 0; }
H(OSDynLoad_FindExport)
{
	/* (handle, isData, name, &addr) - names are kept, so copy them */
	static char names[DYNSTUBS][48];
	const char *n = (const char *)a[2];
	int k;
	UNUSED;
	for (k = 0; k < 47 && n[k]; k++) names[ndyn][k] = n[k];
	names[ndyn][k] = 0;
	if (a[1]) { u32 *slot = (u32 *)exph_alloc(heap_mem2, 64, 32); mset(slot, 0, 64); *(u32 *)a[3] = (u32)slot; }
	else *(u32 *)a[3] = dyn_stub_for(names[ndyn]);
	logf_("DynLoad export ", n, 0, 0, 0);
	return R(0);
}

/* ---- misc stubs that need a non-zero answer ---- */

H(ENVGetEnvironmentVariable) { UNUSED; if (a[1] && a[2]) *(char *)a[1] = 0; return R(-1); }
H(OSIsDebuggerPresent) { UNUSED; return R(0); }
H(OSGetSystemMode) { UNUSED; return R(0); }
H(OSGetBootPMFlags) { UNUSED; return R(0); }
H(_Exit) { UNUSED; LOG("menu called _Exit"); for (;;) idle_poll(); return 0; }
H(exit) { UNUSED; LOG("menu called exit"); for (;;) idle_poll(); return 0; }


struct hentry { const char *name; hle_fn fn; };
#define E(n) { #n, h_##n }
static const struct hentry table[] = {
	E(OSReport), E(COSWarn), E(OSLogPrintf), E(OSConsoleWrite), E(OSPanic),
	E(memcpy), { "memmove", h_memcpy }, { "OSBlockMove", h_memcpy }, E(memset), E(OSBlockSet),
	E(DCFlushRange), { "DCStoreRange", h_DCFlushRange }, E(DCInvalidateRange), E(DCZeroRange),
	E(OSIsAddressRangeDCValid), E(OSMemoryBarrier),
	E(MEMCreateExpHeapEx), E(MEMDestroyExpHeap), E(MEMAllocFromExpHeapEx), E(MEMFreeToExpHeap),
	E(MEMGetAllocatableSizeForExpHeapEx), E(MEMGetTotalFreeSizeForExpHeap),
	E(MEMCreateFrmHeapEx), E(MEMDestroyFrmHeap), E(MEMAllocFromFrmHeapEx), E(MEMGetAllocatableSizeForFrmHeapEx),
	E(MEMGetBaseHeapHandle),
	E(OSGetSystemInfo), E(OSGetTime), E(OSGetSystemTime), E(OSGetCoreId), E(OSGetMainCoreId), E(OSGetConsoleType),
	E(OSDisableInterrupts), E(OSRestoreInterrupts), E(OSIsHomeButtonMenuEnabled), E(bspGetHardwareVersion),
	E(OSTicksToCalendarTime),
	E(OSGetCurrentThread), E(OSCreateThread), E(OSResumeThread), E(OSJoinThread), E(OSIsThreadTerminated),
	E(OSYieldThread), E(OSSleepTicks), E(OSGetThreadPriority), E(OSSetThreadSpecific), E(OSGetThreadSpecific),
	E(OSSetThreadAffinity), E(OSSetThreadName), E(OSSetThreadCleanupCallback), E(__gh_errno_ptr), E(__gh_set_errno),
	E(OSInitMutex), E(OSLockMutex), E(OSTryLockMutex), E(OSUnlockMutex),
	E(OSFastMutex_Init), { "OSFastMutex_Lock", h_OSLockMutex }, { "OSFastMutex_Unlock", h_OSUnlockMutex },
	E(OSInitEvent), E(OSSignalEvent), E(OSResetEvent), E(OSWaitEvent), E(OSWaitEventWithTimeout),
	E(OSInitMessageQueue), E(OSSendMessage), E(OSReceiveMessage), E(OSInitRendezvous), E(OSWaitRendezvous),
	E(OSCreateAlarm), E(OSSetAlarm), E(OSSetPeriodicAlarm), E(OSCancelAlarm), E(OSSetAlarmUserData), E(OSGetAlarmUserData),
	E(OSDynLoad_Acquire), E(OSDynLoad_Release), E(OSDynLoad_SetAllocator), E(OSDynLoad_FindExport),
	E(ENVGetEnvironmentVariable), E(OSIsDebuggerPresent), E(OSGetSystemMode), E(OSGetBootPMFlags),
	E(_Exit), E(exit), { "__PPCExit", h_exit },
};

#include "sd.c"
#include "fs.c"
#include "gx2.c"
#include "sys.c"
#include "inflate.c"
#include "ax.c"
#include "act.c"
#include "input.c"

/* rewrite the conditional branch at 'ad' (bc to T) so that taking it yields first:
   ad: b stub ; stub: bc same,+8 ; b ad+4 ; bl OSYieldThread ; b T */
static u32 spin_stubs[4 * 16] __attribute__((aligned(32)));
static int nspin;
static u32 dyn_stub_for(const char *name);
static void spin_patch(u32 ad)
{
	u32 ins = *(u32 *)ad, *st, t, ys;
	if (nspin >= 16) return;
	if ((ins >> 26) == 18 && !(ins & 3)) {                                     /* plain b T */
		s32 d = (s32)(ins << 6) >> 6;
		t = ad + (u32)(d & ~3);
		st = &spin_stubs[nspin++ * 4];
		ys = dyn_stub_for("OSYieldThread");
		st[0] = 0x48000001 | ((ys - (u32)&st[0]) & 0x03FFFFFC);
		st[1] = 0x48000000 | ((t - (u32)&st[1]) & 0x03FFFFFC);
		*(u32 *)ad = 0x48000000 | (((u32)st - ad) & 0x03FFFFFC);
		flush_range((u32)st, 16); icache_range((u32)st, 16);
		return;
	}
	if ((ins >> 26) != 16) return;
	t = ad + (u32)(s32)(short)(ins & 0xFFFC);
	st = &spin_stubs[nspin++ * 4];
	ys = dyn_stub_for("OSYieldThread");
	st[0] = (ins & 0xFFFF0000u) | 8;                                           /* bc BO,BI,+8 */
	st[1] = 0x48000000 | (((ad + 4) - (u32)&st[1]) & 0x03FFFFFC);
	st[2] = 0x48000001 | ((ys - (u32)&st[2]) & 0x03FFFFFC);                  /* bl yield */
	st[3] = 0x48000000 | ((t - (u32)&st[3]) & 0x03FFFFFC);
	*(u32 *)ad = 0x48000000 | (((u32)st - ad) & 0x03FFFFFC);
	flush_range((u32)st, 16); icache_range((u32)st, 16);
}

static hle_fn find_in(const struct hentry *t, u32 n, const char *name)
{
	u32 k;
	for (k = 0; k < n; k++) if (!scmp(t[k].name, name)) return t[k].fn;
	return 0;
}
#define FIND(t) find_in(t, sizeof t / sizeof t[0], name)
static hle_fn find_handler(const char *name)
{
	hle_fn f = FIND(table);
	if (!f) f = FIND(fs_table);
	if (!f) f = FIND(gx2_table);
	if (!f) f = FIND(sys_table);
	if (!f) f = FIND(zlib_table);
	if (!f) f = FIND(ax_table);
	if (!f) f = FIND(act_table);
	if (!f) f = FIND(input_table);
	return f;
}

/* Miiverse (Olive) is not created (its data takes 39 MB); the calls into it from the menu's
   Olive holder return 0 for a missing object: each wrapper entry jumps to a thunk
   "cmpwi r3,0; beqlr; <first instruction>; b entry+4". */
static const u32 olive_entries[] = {
	0x80517724, 0x8051772c, 0x80517734, 0x80517750, 0x8051776c, 0x805177b0, 0x805177f4, 0x8051783c,
	0x80517878, 0x805178bc, 0x80517900, 0x80517944, 0x80517a10, 0x80517a1c, 0x80517a9c, 0x80517aa4,
	0x80517aac, 0x80517ab4, 0x80517abc, 0x80517ac4, 0x80517b04, 0x80517b10, 0x80517b1c, 0x80517b28,
	0x80517b34, 0x80517b4c, 0x80517b80, 0x80517b90, 0x80517bc4, 0x80517bd4,
};
static u32 olive_thunk[sizeof olive_entries / sizeof olive_entries[0]][4] __attribute__((aligned(32)));
static void olive_guard(void)
{
	u32 i;
	for (i = 0; i < sizeof olive_entries / sizeof olive_entries[0]; i++) {
		u32 e = olive_entries[i], *t = olive_thunk[i];
		t[0] = 0x2c030000;                                   /* cmpwi r3, 0 */
		t[1] = 0x4d820020;                                   /* beqlr */
		t[2] = *(u32 *)e;
		t[3] = 0x48000000 | ((e + 4 - (u32)&t[3]) & 0x03FFFFFC);
		*(u32 *)e = 0x48000000 | (((u32)t - e) & 0x03FFFFFC);
		flush_range((u32)t, 16); icache_range((u32)t, 16);
		flush_range(e, 4); icache_range(e, 4);
	}
	LOG("Miiverse calls guarded");
}


/* Layout text boxes get string and glyph buffers for their longest possible text (many hundreds of
   characters each, 12 MB over all screens at 160); cap the length at 64 characters:
   nw::lyt::TextBox::AllocStringBuffer(len) at 0x807fb404, "or. r31,r4,r4" -> thunk */
#define LYT_TEXT_MAX 64
static u32 lyt_thunk[5] __attribute__((aligned(32)));
#define LYT_COPY_ID 0x7F01
#define PLAZA_MII_ID 0x7F02
#define LOOKAT_ID 0x7F03
static u32 lyt_copy_stub[2] __attribute__((aligned(32)));
static u64 lyt_copy(u32 *a);
/* Entry pools of the title list scene objects (0x80577a4c(?, ?, count)) are sized for 300 titles;
   the port lists at most TITLE_MAX. */
static u32 tpool_thunk[5] __attribute__((aligned(32)));
/* The message manager loads AllMessage.szs for every language of the region (0x8046fb40, loop over
   12 language ids, each one 0x804834c4 accepts is loaded). Only the system language is needed;
   the others (180 KB stubs each) are skipped: "cmpwi r3,0; bne load" -> thunk */
static u32 msgl_thunk[6] __attribute__((aligned(32)));
static void msg_lang_only(void)
{
	u32 e = 0x8046fbd0, cur = cafe_language();
	if (*(u32 *)e != 0x2c030000 || *(u32 *)(e + 4) != 0x40820080) { LOG("!! message language loop pattern not found"); return; }
	msgl_thunk[0] = 0x2c030000;                                  /* cmpwi r3, 0 */
	msgl_thunk[1] = 0x41820010;                                  /* beq skip */
	msgl_thunk[2] = 0x2c160000 | (cur & 0xffff);                 /* cmpwi r22, cur */
	msgl_thunk[3] = 0x40820008;                                  /* bne skip */
	msgl_thunk[4] = 0x48000000 | ((0x8046fc54 - (u32)&msgl_thunk[4]) & 0x03FFFFFC);   /* b load */
	msgl_thunk[5] = 0x48000000 | ((0x8046fbd8 - (u32)&msgl_thunk[5]) & 0x03FFFFFC);   /* skip: b next */
	*(u32 *)e = 0x48000000 | (((u32)msgl_thunk - e) & 0x03FFFFFC);
	flush_range((u32)msgl_thunk, 24); icache_range((u32)msgl_thunk, 24);
	flush_range(e, 4); icache_range(e, 4);
	LOG("messages: system language only");
}

static void tpool_cap(void)
{
	u32 e = 0x80577a64;
	if (*(u32 *)e != 0x7cbd2b78) { LOG("!! title pool pattern not found"); return; }
	tpool_thunk[0] = 0x2b850000 | 64;                            /* cmplwi cr7, r5, 64 (cr0 is live) */
	tpool_thunk[1] = 0x409d0008;                                 /* ble cr7, +8 */
	tpool_thunk[2] = 0x38a00000 | 64;                            /* li r5, 64 */
	tpool_thunk[3] = 0x7cbd2b78;                                 /* mr r29, r5 */
	tpool_thunk[4] = 0x48000000 | ((e + 4 - (u32)&tpool_thunk[4]) & 0x03FFFFFC);
	*(u32 *)e = 0x48000000 | (((u32)tpool_thunk - e) & 0x03FFFFFC);
	flush_range((u32)tpool_thunk, 20); icache_range((u32)tpool_thunk, 20);
	flush_range(e, 4); icache_range(e, 4);
	LOG("title entry pools capped");
}

static void lyt_text_cap(void)
{
	u32 e = 0x807fb410;
	if (*(u32 *)e != 0x7c9f2379) { LOG("!! text buffer pattern not found"); return; }
	lyt_thunk[0] = 0x28040000 | LYT_TEXT_MAX;                    /* cmplwi r4, max */
	lyt_thunk[1] = 0x40810008;                                   /* ble +8 */
	lyt_thunk[2] = 0x38800000 | LYT_TEXT_MAX;                    /* li r4, max */
	lyt_thunk[3] = 0x7c9f2379;                                   /* or. r31, r4, r4 */
	lyt_thunk[4] = 0x48000000 | ((e + 4 - (u32)&lyt_thunk[4]) & 0x03FFFFFC);
	*(u32 *)e = 0x48000000 | (((u32)lyt_thunk - e) & 0x03FFFFFC);
	flush_range((u32)lyt_thunk, 20); icache_range((u32)lyt_thunk, 20);
	flush_range(e, 4); icache_range(e, 4);
	/* the copy into the capped buffer (bl memcpy at 0x807fb7f4) can cut a text tag in half; the text
	   parser then reads the rest of the tag header from whatever follows the buffer */
	e = 0x807fb7f4;
	if (*(u32 *)e != (0x48000001 | ((0x80a6b128 - e) & 0x03FFFFFC))) { LOG("!! text copy pattern not found"); return; }
	lyt_copy_stub[0] = 0x39600000 | LYT_COPY_ID;                              /* li r11, id */
	lyt_copy_stub[1] = 0x48000000 | ((H->base - (u32)&lyt_copy_stub[1]) & 0x03FFFFFC);
	flush_range((u32)lyt_copy_stub, 8); icache_range((u32)lyt_copy_stub, 8);
	*(u32 *)e = 0x48000001 | (((u32)lyt_copy_stub - e) & 0x03FFFFFC);
	flush_range(e, 4); icache_range(e, 4);
	LOG("layout text buffers capped");
}

/* agl's dynamic texture pools (0x809bf754(pool, surface, ...)) only hold render targets: the GPU
   draws them, the CPU never fills them, and here our GX layer keeps them. A token block each, so
   the 256 KB MEM1 pool does not run out on the 320x180 mip chains of the render passes. */
static u32 dyntex_thunk[6] __attribute__((aligned(32)));
/* Plaza only: no GamePad app grid. The plaza Mii manager keeps the app grid's GamePad Mii buttons
   (appgrid+0x54, built with the DRC layers only) at +0x1c and calls their methods; those methods
   become "return 0" (index getters "return -1": nothing touched), the manager gets an empty
   object, and the app grid scene is never built (0x8061bdbc) nor updated. */
static const struct { u32 a, w0, w1, neg; } miibtn_stub[] = {
		{ 0x805b72cc, 0x7c0802a6, 0x9421fff0, 0 },
		{ 0x805b7354, 0x7c0802a6, 0x9421fff0, 0 },
		{ 0x805b73f4, 0x7c0802a6, 0x9421fff0, 0 },
		{ 0x805b7d8c, 0x7c0802a6, 0x9421fff0, 1 },
		{ 0x805b84e0, 0x7c0802a6, 0x9421fff0, 0 },
		{ 0x805b85d8, 0x7c0802a6, 0x9421fff0, 0 },
		{ 0x805b8638, 0x7c0802a6, 0x9421fff0, 0 },
		{ 0x805b8818, 0x7c0802a6, 0x9421ffe0, 0 },
		{ 0x805b8890, 0x80630008, 0x4bfff20c, 0 },
		{ 0x805b8898, 0x80630004, 0x48023058, 0 },
		{ 0x805b88a0, 0x81830004, 0x818c0050, 0 },
		{ 0x805b94f8, 0x9421ff40, 0xbf6100ac, 0 },
		{ 0x805b9614, 0x9421ff40, 0xbf6100ac, 0 },
		{ 0x805b9800, 0x7c0802a6, 0x9421fff0, 0 },
		{ 0x805b985c, 0x7c0802a6, 0x9421fff0, 0 },
		{ 0x805b98b8, 0x80630038, 0x81830000, 0 },
		{ 0x805b98cc, 0x8063003c, 0x81830000, 0 },
		{ 0x805b98e0, 0x80630040, 0x81830000, 0 },
		{ 0x805b98f4, 0x80630044, 0x81830000, 0 },
		{ 0x805b9908, 0x7c0802a6, 0x90010004, 0 },
		{ 0x805b9978, 0x7c0802a6, 0x90010004, 0 },
		{ 0x805b99e4, 0x7c0802a6, 0x90010004, 0 },
		{ 0x805b9a50, 0x7c0802a6, 0x90010004, 0 },
		{ 0x805b9abc, 0x80630050, 0x480210fc, 0 },
		{ 0x805b9ac4, 0x80630050, 0x48021100, 0 },
		{ 0x805b9acc, 0x7c0802a6, 0x9421fff0, 0 },
		{ 0x805b9b70, 0x7c0802a6, 0x9421fff0, 1 },
		{ 0x805b9bf8, 0x7c0802a6, 0x9421fff0, 1 },
		{ 0x805b9c80, 0x3d8080aa, 0x3800ffff, 0 },
		{ 0x805b9ccc, 0x3d8080b6, 0x818c5a20, 0 },
		{ 0x805b9d04, 0x3d8080b6, 0x818c5a20, 0 },
};
/* app grid accessors that forward to its launcher/accounts/Mii buttons (lwz r3,off(r3); b method):
   the app grid has none of them now, so they answer 0 */
static const u32 appgrid_fwd[] = {
	0x805f9ea0, 0x8063004c,
	0x805fa350, 0x8063004c,
	0x805fa358, 0x8063004c,
	0x805fa360, 0x80630050,
	0x805fa368, 0x80630050,
	0x805fa370, 0x80630050,
	0x805fa378, 0x80630050,
	0x805fa400, 0x80630050,
	0x805fa408, 0x80630050,
	0x805fa410, 0x80630050,
	0x805fa4e4, 0x80630050,
	0x805fa610, 0x80630050,
	0x805fa618, 0x80630050,
	0x805fa620, 0x80630050,
	0x805fa628, 0x80630050,
	0x805fa65c, 0x80630050,
	0x805fa664, 0x80630050,
	0x805fa66c, 0x80630050,
	0x805fa6ec, 0x80630050,
	0x805fa6f4, 0x80630050,
	0x805fa6fc, 0x80630050,
	0x805fa704, 0x80630050,
	0x805fa70c, 0x80630054,
	0x805fa714, 0x80630050,
	0x805fa71c, 0x80630050,
	0x805fa724, 0x80630050,
	0x805fa72c, 0x80630050,
	0x805fa734, 0x80630050,
	0x805fa800, 0x80630050,
	0x805fa808, 0x80630050,
	0x805fb0c0, 0x80630050,
};
static u32 miibtn_dummy[16] __attribute__((aligned(32)));
static u32 miibtn_thunk[4] __attribute__((aligned(32)));
/* instead of building the app grid scene (0x8061bdbc bl 0x80433908): only the part other menu
   objects ask for, appgrid+0x5c (0x8061da84, set up as at 0x805f9d5c) */
static u32 appgrid_thunk[23] __attribute__((aligned(32)));
#define BL(from, to) (0x48000001 | (((to) - (from)) & 0x03FFFFFC))
static void appgrid_minimal(void)
{
	u32 *t = appgrid_thunk, e = 0x8061bdbc;
	if (*(u32 *)e != BL(e, 0x80433908)) { LOG("!! app grid build pattern not found"); return; }
	t[0] = 0x7c0802a6;  t[1] = 0x9421fff0;  t[2] = 0x90010014;  t[3] = 0x93e1000c;   /* mflr r0; stwu r1,-16(r1); stw r0,20(r1); stw r31,12(r1) */
	t[4] = 0x7c7f1b78;                                                            /* mr r31, r3 */
	t[5] = BL((u32)&t[5], 0x8061da84);                                            /* bl create */
	t[6] = 0x7fe4fb78;  t[7] = 0x907f005c;                                        /* mr r4, r31; stw r3, 0x5c(r31) */
	t[8] = BL((u32)&t[8], 0x804e5018);                                            /* bl register */
	t[9] = 0x807f005c;                                                            /* lwz r3, 0x5c(r31) */
	t[10] = 0x81830000; t[11] = 0x816c000c; t[12] = 0x7d6903a6; t[13] = 0x4e800421; /* lwz r12,0(r3); lwz r11,0xc(r12); mtctr r11; bctrl */
	t[14] = 0x81830004; t[15] = 0x800c0014; t[16] = 0x7c0903a6; t[17] = 0x4e800421; /* lwz r12,4(r3); lwz r0,0x14(r12); mtctr r0; bctrl */
	t[18] = 0x83e1000c; t[19] = 0x80010014; t[20] = 0x7c0803a6; t[21] = 0x38210010; /* lwz r31,12(r1); lwz r0,20(r1); mtlr r0; addi r1,r1,16 */
	t[22] = 0x4e800020;                                                           /* blr */
	flush_range((u32)t, sizeof appgrid_thunk); icache_range((u32)t, sizeof appgrid_thunk);
	*(u32 *)e = BL(e, (u32)t);
	flush_range(e, 4); icache_range(e, 4);
}
static void plaza_only(void)
{
	u32 i, e = 0x805fa344, p = (u32)miibtn_dummy;
	for (i = 0; i < sizeof miibtn_stub / sizeof miibtn_stub[0]; i++) {
		u32 *f = (u32 *)miibtn_stub[i].a;
		if (f[0] != miibtn_stub[i].w0 || f[1] != miibtn_stub[i].w1) { logf_("!! Mii button method changed", 0, 0, miibtn_stub[i].a, 1); return; }
	}
	if (*(u32 *)e != 0x80030054) { LOG("!! app grid getter pattern not found"); return; }
	for (i = 0; i < sizeof miibtn_stub / sizeof miibtn_stub[0]; i++) {
		u32 *f = (u32 *)miibtn_stub[i].a;
		f[0] = miibtn_stub[i].neg ? 0x3860ffff : 0x38600000;      /* li r3, -1 / 0 */
		f[1] = 0x4e800020;                                         /* blr */
		flush_range((u32)f, 8); icache_range((u32)f, 8);
	}
	miibtn_thunk[0] = 0x3c000000 | (p >> 16);                      /* lis r0, dummy@h */
	miibtn_thunk[1] = 0x60000000 | (p & 0xFFFF);                   /* ori r0, r0, dummy@l */
	miibtn_thunk[2] = 0x9004001c;                                  /* stw r0, 0x1c(r4) */
	miibtn_thunk[3] = 0x4e800020;                                  /* blr */
	flush_range((u32)miibtn_thunk, 16); icache_range((u32)miibtn_thunk, 16);
	*(u32 *)e = 0x48000000 | (((u32)miibtn_thunk - e) & 0x03FFFFFC);
	flush_range(e, 4); icache_range(e, 4);
	for (i = 0; i < sizeof appgrid_fwd / sizeof appgrid_fwd[0]; i += 2) {
		u32 *f = (u32 *)appgrid_fwd[i];
		if (f[0] != appgrid_fwd[i + 1]) { logf_("!! app grid accessor changed", 0, 0, appgrid_fwd[i], 1); continue; }
		f[0] = 0x38600000; f[1] = 0x4e800020;                      /* li r3, 0; blr */
		flush_range((u32)f, 8); icache_range((u32)f, 8);
	}
	LOG("plaza only: GamePad Mii buttons gone");
}

static u32 scene3d_thunk[3] __attribute__((aligned(32)));
static void scene3d_one(void)
{
	u32 e = 0x8061b8e8;
	if (*(u32 *)e != 0x907b0014) { LOG("!! 3D scene pattern not found"); return; }
	scene3d_thunk[0] = 0x907b0014;                              /* stw r3, 0x14(r27)  plaza scene */
	scene3d_thunk[1] = 0x907b0018;                              /* stw r3, 0x18(r27)  (was the launcher scene) */
	scene3d_thunk[2] = 0x48000000 | ((e + 4 - (u32)&scene3d_thunk[2]) & 0x03FFFFFC);
	flush_range((u32)scene3d_thunk, 12); icache_range((u32)scene3d_thunk, 12);
	*(u32 *)e = 0x48000000 | (((u32)scene3d_thunk - e) & 0x03FFFFFC);
	flush_range(e, 4); icache_range(e, 4);
}

/* Plaza start: on the Wii U the launcher's state machine (state 0x80645144) starts the plaza's
   camera controller (0x805a8ec0), which starts the diorama and its lounge actors (Mii holder,
   cubes). That state machine belongs to the GamePad launcher, which the plaza-only build does
   not run, so the lounge was never started. The camera controller's constructor (0x805a6380)
   and the diorama controller's (0x805ae570) leave their objects here; the frame loop (where
   the app grid calc was, 0x8061a81c) then links the camera to its diorama (+0x20) and to an
   empty Mii button container (+0x1c), as the launcher did, and starts it once. */
static u32 plaza_state[8] __attribute__((aligned(32)));     /* camera controller, started, diorama controller */
static u32 plaza_cap[8] __attribute__((aligned(32)));
static u32 plaza_tick[40] __attribute__((aligned(32)));
static u32 plaza_dcap[8] __attribute__((aligned(32)));
static u32 plaza_btn[16] __attribute__((aligned(32)));      /* empty Mii button container (its methods are stubs) */
static u32 ha16(u32 a) { return ((a >> 16) + ((a & 0x8000) ? 1 : 0)) & 0xFFFF; }
static void plaza_start(void)
{
	u32 st = (u32)plaza_state, i = 0;
	u32 cap = 0x805a6850, dcap = 0x805ae884, tick = 0x8061a81c, cam_start = 0x805a8ec0;
	if (*(u32 *)cap != 0x7fc3f378 || (*(u32 *)tick != 0x60000000 && *(u32 *)tick != 0x4e800421) || *(u32 *)cam_start != 0x7c0802a6 || *(u32 *)dcap != 0x7fa3eb78) { LOG("!! plaza start patterns not found"); return; }
	plaza_cap[0] = 0x3d600000 | ha16(st);                         /* lis r11, st@ha */
	plaza_cap[1] = 0x93cb0000 | (st & 0xFFFF);                    /* stw r30, st@l(r11) */
	plaza_cap[2] = 0x7fc3f378;                                    /* mr r3, r30 */
	plaza_cap[3] = 0x48000000 | ((cap + 4 - (u32)&plaza_cap[3]) & 0x03FFFFFC);
	plaza_dcap[0] = 0x3d600000 | ha16(st);                        /* lis r11, st@ha */
	plaza_dcap[1] = 0x93ab0000 | ((st + 8) & 0xFFFF);             /* stw r29, diorama */
	plaza_dcap[2] = 0x7fa3eb78;                                   /* mr r3, r29 */
	plaza_dcap[3] = 0x48000000 | ((dcap + 4 - (u32)&plaza_dcap[3]) & 0x03FFFFFC);
	plaza_tick[i++] = 0x7c0802a6;                                 /* mflr r0 */
	plaza_tick[i++] = 0x9421fff0;                                 /* stwu r1, -16(r1) */
	plaza_tick[i++] = 0x90010014;                                 /* stw r0, 20(r1) */
	plaza_tick[i++] = 0x3d600000 | ha16(st);                      /* lis r11, st@ha */
	plaza_tick[i++] = 0x806b0000 | (st & 0xFFFF);                 /* lwz r3, camera controller */
	plaza_tick[i++] = 0x2c030000;                                 /* cmpwi r3, 0 */
	plaza_tick[i++] = 0x41820054;                                 /* beq done */
	plaza_tick[i++] = 0x818b0000 | ((st + 4) & 0xFFFF);           /* lwz r12, started */
	plaza_tick[i++] = 0x2c0c0000;                                 /* cmpwi r12, 0 */
	plaza_tick[i++] = 0x40820048;                                 /* bne done */
	plaza_tick[i++] = 0x818b0000 | ((st + 8) & 0xFFFF);           /* lwz r12, diorama controller */
	plaza_tick[i++] = 0x2c0c0000;                                 /* cmpwi r12, 0 */
	plaza_tick[i++] = 0x4182003c;                                 /* beq done */
	plaza_tick[i++] = 0x80030020;                                 /* lwz r0, 0x20(r3) */
	plaza_tick[i++] = 0x2c000000;                                 /* cmpwi r0, 0 */
	plaza_tick[i++] = 0x40820008;                                 /* bne +8 */
	plaza_tick[i++] = 0x91830020;                                 /* stw r12, 0x20(r3): the camera's diorama */
	plaza_tick[i++] = 0x60000000;                                 /* nop  (+0x1c is never set without the */
	plaza_tick[i++] = 0x60000000;                                 /* nop   launcher: always our empty one) */
	plaza_tick[i++] = 0x60000000;                                 /* nop */
	plaza_tick[i++] = 0x3d800000 | ha16((u32)plaza_btn);          /* lis r12, btn@ha */
	plaza_tick[i++] = 0x398c0000 | ((u32)plaza_btn & 0xFFFF);     /* addi r12, r12, btn@l */
	plaza_tick[i++] = 0x9183001c;                                 /* stw r12, 0x1c(r3): Mii buttons (none) */
	plaza_tick[i++] = 0x39800001;                                 /* li r12, 1 */
	plaza_tick[i++] = 0x918b0000 | ((st + 4) & 0xFFFF);           /* stw r12, started */
	plaza_tick[i] = 0x48000001 | ((cam_start - (u32)&plaza_tick[i]) & 0x03FFFFFC); i++;   /* bl camera controller start */
	plaza_tick[i++] = 0x60000000;                                 /* nop */
	plaza_tick[i++] = 0x80010014;                                 /* done: lwz r0, 20(r1) */
	plaza_tick[i++] = 0x7c0803a6;                                 /* mtlr r0 */
	plaza_tick[i++] = 0x38210010;                                 /* addi r1, r1, 16 */
	plaza_tick[i++] = 0x4e800020;                                 /* blr */
	flush_range((u32)plaza_state, sizeof plaza_state);
	flush_range((u32)plaza_cap, sizeof plaza_cap); icache_range((u32)plaza_cap, sizeof plaza_cap);
	flush_range((u32)plaza_tick, sizeof plaza_tick); icache_range((u32)plaza_tick, sizeof plaza_tick);
	flush_range((u32)plaza_dcap, sizeof plaza_dcap); icache_range((u32)plaza_dcap, sizeof plaza_dcap);
	*(u32 *)dcap = 0x48000000 | (((u32)plaza_dcap - dcap) & 0x03FFFFFC); flush_range(dcap, 4); icache_range(dcap, 4);
	*(u32 *)cap = 0x48000000 | (((u32)plaza_cap - cap) & 0x03FFFFFC);
	*(u32 *)tick = 0x48000001 | (((u32)plaza_tick - tick) & 0x03FFFFFC);
	flush_range(cap, 4); icache_range(cap, 4); flush_range(tick, 4); icache_range(tick, 4);
	/* the launcher marks the plaza paused (+0x20 of its scene object, read by 0x8061f508) while
	   its state machine is in one of its own states; without the launcher it never leaves them */
	if (*(u32 *)0x80643810 == 0x7c0802a6) {
		*(u32 *)0x80643810 = 0x38600000; *(u32 *)0x80643814 = 0x4e800020;      /* li r3, 0; blr: not paused */
		flush_range(0x80643810, 8); icache_range(0x80643810, 8);
	} else LOG("!! plaza pause pattern not found");
	LOG("plaza start: camera controller started from the frame loop");
}
/* Plaza Miis: on the Wii U the lounge's Mii assigner (0x805b187c, called each frame by the Mii
   holder at 0x805b5cd4) gets its Miis as 0x188-byte records, one per Miiverse post: 0x805b8a9c
   builds a record from a post (Mii store data at post+0x24, its type at +0x84/+0x88, the post text
   as two sead strings at +0x90/+0xc8) and 0x805b3268(assigner, record) queues it. The assigner then
   puts the Mii into its Mii list (slot, FFL model) and hands it to a LoungeMii actor. Without
   Miiverse nothing is queued; here the holder's call goes through an HLE stub that, once, queues a
   record for each of the Wii's own Miis (RFL_DB.dat), built from a post made up from them. */
static u32 plaza_mii_stub[2] __attribute__((aligned(32)));
#define PLAZA_MIIS 2
#define PLAZA_MIIS_SIM 12        /* harness: queue up to 12 (placement measuring; slots past 2 get small heaps) */
static u8 plaza_mii_data[PLAZA_MIIS_SIM * 0x60] __attribute__((aligned(32)));
static u32 plaza_post[0x40] __attribute__((aligned(32)));      /* the made-up post (0x100 bytes) */
static u32 plaza_str_vt[8] __attribute__((aligned(32)));       /* string vtable: all methods blr */
static u32 plaza_str[2] __attribute__((aligned(32)));          /* empty text */
static u32 plaza_rec[0x188 / 4] __attribute__((aligned(32)));  /* the record (queueing copies it) */
static int plaza_mii_done;
int act_plaza_miis(u8 *out, int max);
/* Our own look-at camera: sead::LookAtCamera's matrix update (0x80840cdc(camera, Matrix34f *out);
   camera +0x34 position, +0x40 target, +0x4c up) came out rolled by 180 degrees here, which put
   the plaza's floor off the picture. This one builds the view matrix directly:
   z = normalize(pos - at), x = normalize(up x z), y = z x x; rows x, y, z with -dot(row, pos). */
static u32 lookat_stub[2] __attribute__((aligned(32)));
#define PLAZA_ZOOM 0.25f
static const float plaza_cam[9] = { 0.0f, 350.0f, 356.0f,  0.0f, 0.0f, -250.0f,  0.0f, 1.0f, 0.0f };   /* position, target, up */
static u64 lookat(u32 *a)
{
	const float *p = (const float *)(a[0] + 0x34), *t = (const float *)(a[0] + 0x40), *u = (const float *)(a[0] + 0x4c);
	float *m = (float *)a[1], z[3], x[3], y[3], l;
	int i;
	if (plaza_state[0] && a[0] == plaza_state[0] + 0x7ec && !(sim && *(volatile u32 *)0x80003F3C)) {   /* plaza camera: own place (harness NOPLAZACAM: off) */
		float *c = (float *)(a[0] + 0x34);                     /* the floor, looking down about 25 degrees */
		for (i = 0; i < 9; i++) c[i] = plaza_cam[i];
	}
	z[0] = p[0] - t[0]; z[1] = p[1] - t[1]; z[2] = p[2] - t[2];
	l = z[0] * z[0] + z[1] * z[1] + z[2] * z[2];
	if (l <= 0) return 0;                                 /* position == target: keep the old matrix */
	l = rsqrtf_(l); z[0] *= l; z[1] *= l; z[2] *= l;
	x[0] = u[1] * z[2] - u[2] * z[1]; x[1] = u[2] * z[0] - u[0] * z[2]; x[2] = u[0] * z[1] - u[1] * z[0];
	l = x[0] * x[0] + x[1] * x[1] + x[2] * x[2];
	if (l <= 0) return 0;
	l = rsqrtf_(l); x[0] *= l; x[1] *= l; x[2] *= l;
	y[0] = z[1] * x[2] - z[2] * x[1]; y[1] = z[2] * x[0] - z[0] * x[2]; y[2] = z[0] * x[1] - z[1] * x[0];
	if (plaza_state[0] && a[0] == plaza_state[0] + 0x7ec && !(sim && *(volatile u32 *)0x80003F3C)) {   /* plaza: the projection is a 12 degree telephoto */
		for (i = 0; i < 3; i++) { x[i] *= PLAZA_ZOOM; y[i] *= PLAZA_ZOOM; }   /* (set by the launcher): scaling x and y */
	}                                                         /* of the view widens it to about 45 degrees */
	for (i = 0; i < 3; i++) { m[i] = x[i]; m[4 + i] = y[i]; m[8 + i] = z[i]; }
	m[3] = -(x[0] * p[0] + x[1] * p[1] + x[2] * p[2]);
	m[7] = -(y[0] * p[0] + y[1] * p[1] + y[2] * p[2]);
	m[11] = -(z[0] * p[0] + z[1] * p[1] + z[2] * p[2]);
	return 0;
}
static void lookat_patch(void)
{
	u32 e = 0x80840cdc;
	if (*(u32 *)e != 0x7c0802a6 || *(u32 *)(e + 4) != 0x9421ffc8) { LOG("!! look-at camera pattern not found"); return; }
	lookat_stub[0] = 0x39600000 | LOOKAT_ID;                                    /* li r11, id */
	lookat_stub[1] = 0x48000000 | ((H->base - (u32)&lookat_stub[1]) & 0x03FFFFFC);
	flush_range((u32)lookat_stub, 8); icache_range((u32)lookat_stub, 8);
	*(u32 *)e = 0x48000000 | (((u32)lookat_stub - e) & 0x03FFFFFC);           /* b stub (returns to the caller) */
	flush_range(e, 4); icache_range(e, 4);
}
static u64 plaza_mii(u32 *a)
{
	if (!plaza_mii_done && a[0]) {
		int n, i, k, queued = 0;
		plaza_mii_done = 1;
		n = act_plaza_miis(plaza_mii_data, sim ? PLAZA_MIIS_SIM : PLAZA_MIIS);
		for (k = 0; k < 8; k++) plaza_str_vt[k] = 0x80a5c45c;     /* a blr in the menu */
		for (i = 0; i < n; i++) {
			u8 *p = (u8 *)plaza_post;
			u32 rec;
			mset(p, 0, sizeof plaza_post);
			*(u32 *)(p + 0x20) = 0x100 + i;                           /* poster id (duplicates are dropped) */
			mcpy(p + 0x24, plaza_mii_data + i * 0x60, 0x60);         /* Mii store data */
			*(u32 *)(p + 0x90) = (u32)plaza_str; *(u32 *)(p + 0x94) = (u32)plaza_str_vt;
			*(u32 *)(p + 0xc8) = (u32)plaza_str; *(u32 *)(p + 0xcc) = (u32)plaza_str_vt;
			mset(plaza_rec, 0, sizeof plaza_rec);
			rec = call_menu(0x805b8a9c, (u32)plaza_rec, (u32)(i + 1), (u32)p, 0, 0, 0);
			if (rec && call_menu(0x805b3268, a[0], rec, 0, 0, 0, 0)) queued++;
		}
		logf_("plaza Miis queued", 0, 0, (u32)queued, 2);
	}
	return R(call_menu(0x805b187c, a[0], a[1], 0, 0, 0, 0));
}
/* The Mii slot manager (0x801a0188) gives each of its 213 slots a heap of ~320 KB for the FFL model
   (75 MB in all): only the first PLAZA_MIIS slots (the ones the Mii list hands out first) keep their
   size, the rest get 1 KB (inner heap 256 B; an empty slot allocates nothing from it). cr1 is used:
   the branches after these loads test cr0. */
static u32 plaza_heap_thunk[2][6] __attribute__((aligned(32)));
static void plaza_mii_heaps(void)
{
	static const u32 site[2] = { 0x80476380, 0x804764e8 }, load[2] = { 0x7f68482e, 0x7f69502e }, small[2] = { 0x3b600400, 0x3b600100 };
	int k;
	for (k = 0; k < 2; k++) {
		u32 e = site[k], *t = plaza_heap_thunk[k];
		if (*(u32 *)e != load[k]) { LOG("!! plaza Mii heap pattern not found"); continue; }
		t[0] = 0x289E0000 | (sim ? PLAZA_MIIS_SIM : PLAZA_MIIS);        /* cmplwi cr1, r30, N */
		t[1] = 0x4084000c;                                             /* bge cr1, +12 */
		t[2] = load[k];                                                /* lwzx r27, size array */
		t[3] = 0x48000000 | ((e + 4 - (u32)&t[3]) & 0x03FFFFFC);
		t[4] = small[k];                                               /* li r27, small */
		t[5] = 0x48000000 | ((e + 4 - (u32)&t[5]) & 0x03FFFFFC);
		flush_range((u32)t, 24); icache_range((u32)t, 24);
		*(u32 *)e = 0x48000000 | (((u32)t - e) & 0x03FFFFFC);
		flush_range(e, 4); icache_range(e, 4);
	}
}
static void plaza_miis(void)
{
	u32 e = 0x805b5cd4;
	if (*(u32 *)e != (0x48000001 | ((0x805b187c - e) & 0x03FFFFFC))) { LOG("!! plaza Mii pattern not found"); return; }
	plaza_mii_stub[0] = 0x39600000 | PLAZA_MII_ID;                              /* li r11, id */
	plaza_mii_stub[1] = 0x48000000 | ((H->base - (u32)&plaza_mii_stub[1]) & 0x03FFFFFC);
	flush_range((u32)plaza_mii_stub, 8); icache_range((u32)plaza_mii_stub, 8);
	*(u32 *)e = 0x48000001 | (((u32)plaza_mii_stub - e) & 0x03FFFFFC);
	flush_range(e, 4); icache_range(e, 4);
}
static void dyntex_token(void)
{
	u32 e = 0x809bf754;
	if (*(u32 *)e != 0x7c0802a6) { LOG("!! dynamic texture pool pattern not found"); return; }
	dyntex_thunk[0] = 0x38000800;                               /* li r0, 0x800 */
	dyntex_thunk[1] = 0x90040024;                               /* stw r0, 0x24(r4)  imageSize */
	dyntex_thunk[2] = 0x38000000;                               /* li r0, 0 */
	dyntex_thunk[3] = 0x9004002c;                               /* stw r0, 0x2c(r4)  mipSize */
	dyntex_thunk[4] = 0x7c0802a6;                               /* mflr r0 */
	dyntex_thunk[5] = 0x48000000 | ((e + 4 - (u32)&dyntex_thunk[5]) & 0x03FFFFFC);
	flush_range((u32)dyntex_thunk, 24); icache_range((u32)dyntex_thunk, 24);
	*(u32 *)e = 0x48000000 | (((u32)dyntex_thunk - e) & 0x03FFFFFC);
	flush_range(e, 4); icache_range(e, 4);
	LOG("dynamic textures are tokens");
}

/* memcpy of a text box string; a tag (0x0e group type size params / 0x0f group type) that no
   longer fits ends the string where it starts */
static u64 lyt_copy(u32 *a)
{
	u16 *d = (u16 *)a[0];
	u32 n = a[2] / 2, i = 0, len;
	mcpy(d, (void *)a[1], a[2]);
	while (i < n && d[i]) {
		if (d[i] == 0x0e) len = i + 4 <= n ? 4 + d[i + 3] / 2 : n + 1;
		else if (d[i] == 0x0f) len = 3;
		else len = 1;
		if (i + len > n) { d[i] = 0; break; }
		i += len;
	}
	return R(a[0]);
}

/* A scene object keeps a pool of 8000 entries of 0x70 bytes (875 KB); 1024 do here. Its class
   (0x804d4e00-0x804d9b00) compares indices with 8000 everywhere: those immediates change too. */
#define POOL_N 0x400
static void pool_shrink(void)
{
	u32 a, n = 0;
	if (*(u32 *)0x804d4e48 != 0x3c60000e || *(u32 *)0x804d4e4c != 0x3863ac00) { LOG("!! pool pattern not found"); return; }
	*(u32 *)0x804d4e48 = 0x3c600000 | ((POOL_N * 0x70 + 0x8000) >> 16);          /* lis r3, hi */
	*(u32 *)0x804d4e4c = 0x38630000 | ((POOL_N * 0x70) & 0xFFFF);                /* addi r3, r3, lo */
	for (a = 0x804d4e00; a < 0x804d9b00; a += 4) {
		u32 w = *(u32 *)a, op = w >> 26, ra = (w >> 16) & 31;
		if ((w & 0xFFFF) == 0x1f40 && ((op == 14 && ra == 0) || op == 10 || op == 11)) { *(u32 *)a = (w & 0xFFFF0000) | POOL_N; n++; }
	}
	flush_range(0x804d4e00, 0x4d00); icache_range(0x804d4e00, 0x4d00);
	logf_("scene pool 8000 -> 1024 entries, constants:", 0, 0, n, 2);
}

/* MenNimMgr (title downloads) is one object of 4.8 MB: a 0x21200-byte head, 64 download slots of
   0x12078 bytes, a counter behind them. Nothing downloads here, 4 slots are kept: slot count
   compares (0x40) in its class, the counter's offset and the object size change. */
#define NIM_SLOTS 2
static void patch_lo(u32 a, u32 old, s32 v)
{
	if (*(u32 *)a == old) *(u32 *)a = (old & 0xFFFF0000) | ((u32)v & 0xFFFF);
	else logf_("!! nim patch mismatch at", 0, 0, a, 1);
}
static void nim_shrink(void)
{
	u32 a, n = 0, tail = NIM_SLOTS * 0x12078, size = 0x21200 + tail + 8;
	s32 thi = (s32)((tail + 0x8000) >> 16), tlo = (s32)tail - (thi << 16);
	s32 ehi = (s32)((0x21200 + tail + 0x8000) >> 16), elo = (s32)(0x21200 + tail) - (ehi << 16);
	s32 shi = (s32)((size + 0x8000) >> 16), slo = (s32)size - (shi << 16);
	if (*(u32 *)0x8066baa8 != 0x3c60004a) { LOG("!! nim pattern not found"); return; }
	for (a = 0x8066a600; a < 0x8066d700; a += 4) {
		u32 w = *(u32 *)a, op = w >> 26;
		if ((op == 10 || op == 11) && (w & 0xFFFF) == 0x40) { *(u32 *)a = (w & 0xFFFF0000) | NIM_SLOTS; n++; }
	}
	patch_lo(0x8066b4ec, 0x38800040, NIM_SLOTS);         /* the slot table's constructor: slot count ... */
	patch_lo(0x8066b4a4, 0x3fc00048, thi);               /* ... and its size (= offset of its counter) */
	patch_lo(0x8066b4ac, 0x3bde1e00, tlo);
	patch_lo(0x8066b1e8, 0x38800040, NIM_SLOTS);         /* each slot's task objects (64 KB buffer each) */
	patch_lo(0x8066aa74, 0x3ce60048, thi); patch_lo(0x8066aa78, 0x92a71e00, tlo);
	patch_lo(0x8066cc24, 0x3e5e0048, thi); patch_lo(0x8066cc2c, 0x84121e00, tlo);
	patch_lo(0x8066aad8, 0x3d9d004a, ehi); patch_lo(0x8066aae4, 0x93cc3000, elo);
	patch_lo(0x8066baa8, 0x3c60004a, shi); patch_lo(0x8066bab0, 0x38633008, slo);
	patch_lo(0x8066b628, 0x3c60004a, shi); patch_lo(0x8066b62c, 0x38633008, slo);
	flush_range(0x8066a600, 0x1600); icache_range(0x8066a600, 0x1600);
	logf_("download manager slots and tasks 64 -> 2, compares:", 0, 0, n, 2);
}

/* Title capacity: the menu keeps lists and per-title objects for 360 titles (several MB of the
   scene). The Wii shows a few dozen (system apps, Wii channels): 64. The title list classes
   (0x80564000-0x80574000) and the boot texture class (0x80617000-0x80619000) compare and count
   with 360; the list sizes (360 x 0x86c) and the boot texture array (360 x 0x50) shrink with it. */
#define TITLE_MAX 64
static void title_shrink(void)
{
	u32 a, n = 0, list = TITLE_MAX * 0x86c;
	s32 hi = (s32)((list + 0x8000) >> 16), lo = (s32)list - (hi << 16);
	static const u32 ranges[][2] = { { 0x80564000, 0x80574000 }, { 0x80617000, 0x80619000 } };
	u32 r;
	if (*(u32 *)0x8057115c != 0x3c60000c || *(u32 *)0x804d5184 != 0x3c60000c) { LOG("!! title list pattern not found"); return; }
	for (r = 0; r < 2; r++)
		for (a = ranges[r][0]; a < ranges[r][1]; a += 4) {
			u32 w = *(u32 *)a, op = w >> 26, ra = (w >> 16) & 31;
			if ((w & 0xFFFF) == 0x168 && ((op == 14 && ra == 0) || op == 10 || op == 11)) { *(u32 *)a = (w & 0xFFFF0000) | TITLE_MAX; n++; }
		}
	{	/* every "lis rX,0xc; addi rY,rX,-0x28c0" (= list size) in the menu's own code */
		static const u32 pairs[][2] = {
			{ 0x804d50f8, 0x804d5100 }, { 0x804d5184, 0x804d518c }, { 0x804d588c, 0x804d5894 },
			{ 0x804d58a4, 0x804d58ac }, { 0x8057115c, 0x80571160 }, { 0x80571620, 0x80571628 },
			{ 0x8074e790, 0x8074e79c },
		};
		for (r = 0; r < sizeof pairs / sizeof pairs[0]; r++) {
			u32 *l = (u32 *)pairs[r][0], *ad = (u32 *)pairs[r][1];
			if ((*l & 0xFFFF) != 0xc || (*ad & 0xFFFF) != 0xd740) { logf_("!! title list size pattern at", 0, 0, pairs[r][0], 1); continue; }
			*l = (*l & 0xFFFF0000) | (u32)(hi & 0xFFFF); *ad = (*ad & 0xFFFF0000) | (u32)(lo & 0xFFFF);
			flush_range((u32)l, 0x20); icache_range((u32)l, 0x20);
		}
	}
	patch_lo(0x806177ac, 0x38607080, TITLE_MAX * 0x50);
	flush_range(0x80564000, 0x10000); icache_range(0x80564000, 0x10000);
	flush_range(0x804d5000, 0x400); icache_range(0x804d5000, 0x400);
	flush_range(0x80617000, 0x2000); icache_range(0x80617000, 0x2000);
	logf_("title capacity 360 -> 64, constants:", 0, 0, n, 2);
}

/* The menu creates its six group heaps from the sead root heap (all of MEM2). GroupSys goes to
   MEM1 instead (sead::ExpHeap::create(address, size, name, opt)), so MEM2 holds the other five. */
#define GROUP_STUB_ID 0x7F00
static u32 group_stub[2] __attribute__((aligned(32)));
/* group heaps placed in MEM1, matched by their (unique) sizes in the group table */
static int scene_big;
static struct { u32 size, addr, done, h; } mem1_groups[] = {
	{ SYS_SIZE, 0x80C80000, 0 },                 /* GroupSys */
	{ SND_SIZE, 0x80C80000 + SYS_SIZE, 0 },      /* GroupSnd (ends below the XFB) */
	{ MII_SIZE, 0, 0 },                          /* GroupMii: at the runtime's stack top (set in rt_main) */
	{ 0, 0, 1 },                                 /* measuring runs: GroupScene */
	{ 0, 0, 1 },                                 /* measuring runs: GroupRes */
};
/* other sead heaps the menu creates with fixed sizes (return address of the create call -> size
   on real memory); measured in the harness */
/* Heaps the Mii Plaza and the TV screens never touch shrink to req / div (at least min). */
static const struct { u32 lr, min, div; } heap_fit[] = {
	{ 0x804f108c, 0x80000, 0 },    /* 61 MB, 6.2 MB, 5.6 MB: TextureCreator icon pools (192 KB is too little) */
	{ 0x8057b228, 0x10000, 0 },     /* 46 MB TopicDataHolder (Miiverse) */
	{ 0x8057b4ec, 0x10000, 0 },     /* 41 MB OliveHeap (Miiverse) */
	{ 0x80664d9c, 0x4000, 0 },     /* 10 MB */
	{ 0x804c6fac, 0x10000, 0 },     /* 8 MB */
	{ 0x80617534, 0x30000, 0 },     /* 7 MB BootTexWorkHeap: holds the two shrunk boot image buffers */
	{ 0x804e0b20, 0x8000, 0 },     /* 6.1 MB, holds the next one */
	{ 0x804e0b60, 0xF000, 0 },     /* 6.1 MB; the plaza Mii list takes ~29 KB per Mii */
	{ 0x8057b2f8, 0x10000, 0 },     /* 5 MB */
	{ 0x8057b3bc, 0x10000, 0 },     /* 5 MB */
	{ 0x8057b480, 0x10000, 0 },     /* 5 MB */
	{ 0x80617620, 0x4000, 0 },     /* 3.5 MB */
	{ 0x8061d048, 0x4000, 0 },     /* 3 MB */
	{ 0x8061d080, 0x4000, 0 },     /* 2 MB */
	{ 0x80617664, 0x4000, 0 },     /* 1.65 MB */
	{ 0x80575d90, 0x8000, 0 },     /* 1 MB x5 */
	{ 0x80477644, 0x2A000, 0 },    /* MiiWorkHeap 0.28 MB: an FFL model build takes 163 KB of it */
	{ 0x804b4028, 0x20000, 0 },     /* 0.93 MB, 70 KB used */
	{ 0x80504fdc, 0x10000, 0 },     /* 0.5 MB cURL (no network) */
	{ 0x805022b4, 0x10000, 0 },     /* 0.25 MB TestConnect (no network) */
	{ 0x8057b480, 0x10000, 0 },     /* 5 MB Miiverse heap */
	{ 0x804b3c4c, 0x40000, 0 },     /* 0.78 MB AccountEulaList */
	{ 0x80576240, 0x50000, 0 },     /* 18 MB BossHeap (SpotPass, no network): holds BossStorage + Clothes heaps */
	/* 0x808eaa34 gsys ParticleMgr: size 0 = the rest of agl (~4 MB); 2 MB is not enough */
	{ 0x80664e4c, 0x4000, 0 },     /* 10 MB H264Heap2nd (no video) */
};
static u64 group_create(u32 *a, u32 lr)
{
	u32 i;
	for (i = 0; i < sizeof heap_fit / sizeof heap_fit[0]; i++)
		if (heap_fit[i].lr == lr) {
			u32 n = heap_fit[i].div ? a[0] / heap_fit[i].div : heap_fit[i].min;
			if (n < heap_fit[i].min) n = heap_fit[i].min;
			if (a[0] > n || a[0] == 0) a[0] = n;           /* 0: "all that is left" */
			break;
		}
	for (i = 0; i < sizeof mem1_groups / sizeof mem1_groups[0]; i++) {
		u32 h, *ind;
		if (mem1_groups[i].done || a[0] != mem1_groups[i].size) continue;
		mem1_groups[i].done = 1;
		h = call_menu(0x808489dc, mem1_groups[i].addr, a[0], a[1], a[4], 0, 0);
		/* sead finds the heap of a pointer through its root and independent heap lists
		   (count, capacity, array at 0x80bb33c8): add it there, it is not under the root */
		ind = (u32 *)0x80bb33c8;
		mem1_groups[i].h = h;
		if (h && ind[0] < ind[1] && ind[2]) { ((u32 *)ind[2])[ind[0]] = h; ind[0]++; logf_("group heap placed in MEM1 at", 0, 0, mem1_groups[i].addr, 1); }
		else LOG("!! group heap in MEM1 not registered");
		return R(h);
	}
	{
		u32 h = call_menu(0x80848850, a[0], a[1], a[2], a[3], a[4], 0);
		if (sim && *(volatile u32 *)0x80003F20) { logf_("heap create lr", 0, 0, lr, 1); logf_("   size", 0, 0, a[0], 1); logf_("   heap", 0, 0, h, 1); }
		return R(h);
	}
}

u64 hle_dispatch(u32 id, u32 *a, double *f, u32 *stk)
{
	if (id == GROUP_STUB_ID) return group_create(a, ((u32 *)stk)[-1]);
	if (id == LYT_COPY_ID) return lyt_copy(a);
	if (id == PLAZA_MII_ID) return plaza_mii(a);
	if (id == LOOKAT_ID) return lookat(a);
	hle_fn fn = 0;
	const char *name;
	ncalls++;
	if (id < H->nf) {
		if (dl.on && !dl_replaying && gx2_is_recordable(id)) return gx2_record(id, a, f);
		fn = handler[id]; name = imp_name(id);
	}
	else if (id >= 0x4000 && id < 0x4000 + (u32)ndyn) {
		static hle_fn dynfn[DYNSTUBS];
		static u8 dynlooked[DYNSTUBS];
		u32 di = id - 0x4000;
		name = dynname[di];
		if (!dynlooked[di]) {
			dynlooked[di] = 1;
			dynfn[di] = find_handler(name);
			if (!dynfn[di]) logf_("stub (dynamic) ", name, 0, 0, 0);
		}
		fn = dynfn[di];
	} else if (id == 0x7FFF) { logf_("!! call to undefined symbol, LR", 0, 0, ((u32 *)stk)[-1], 1); return 0; }
	else name = "?";
	if ((gx2_trace && name[0] == 'G' && name[1] == 'X' && name[2] == '2') || (sim && *(volatile u32 *)0x80003F0C)) {
		char b[160], *p = fmt_str(b, dl.on && !dl_replaying ? "  [dl] " : "  ");
		int k;
		p = fmt_str(p, name);
		for (k = 0; k < 6; k++) { *p++ = ' '; p = fmt_hex(p, a[k], 8); }
		LOG(b);
	}
	if (fn) return fn(a, f, stk);
	if (id < H->nf && !logged[id]) {
		logged[id] = 1;
		nunknown++;
		logf_("stub ", imp_lib(id), ":", 0, 0);
		logf_("     ", name, 0, 0, 0);
	}
	return 0;
}

/* --------------------------------------------------------------------------------------------- */
/* exceptions: show where the menu crashed                                                       */
/* --------------------------------------------------------------------------------------------- */
/* Each vector (translation off) saves SRR0/SRR1/DAR/DSISR/LR/r1 at physical 0x3A00, then returns
   with translation on into exc_show, which prints them on the log screen and stops. */
#define EXC_SAVE 0x80003A00u
static void exc_show(void)
{
	volatile u32 *v = (volatile u32 *)EXC_SAVE;
	static const char *names[] = { "?", "?", "machine check", "DSI (data access)", "ISI (instruction fetch)", "?",
	                               "alignment", "program", "FP unavailable" };
	u32 id = v[6];
	fb_picture = 0;
	logf_("!! CPU exception: ", id < 9 ? names[id] : "?", 0, id << 8, 1);
	logf_("   pc  (SRR0)", 0, 0, v[0], 1);
	logf_("   msr (SRR1)", 0, 0, v[1], 1);
	logf_("   dar", 0, 0, v[2], 1);
	logf_("   dsisr", 0, 0, v[3], 1);
	logf_("   lr", 0, 0, v[4], 1);
	backtrace((u32 *)v[5]);
	for (;;) idle_poll();
}
static void exc_install(void)
{
	static const u32 vec[] = { 0x200, 0x300, 0x400, 0x600, 0x700, 0x800 };
	u32 i, h = (u32)exc_show;
	if (sim) return;
	for (i = 0; i < sizeof vec / sizeof vec[0]; i++) {
		u32 *w = (u32 *)(0x80000000u | vec[i]), n = 0;
		w[n++] = 0x7c7043a6;                       /* mtsprg0 r3 */
		w[n++] = 0x7c7a02a6; w[n++] = 0x90603a00;  /* mfsrr0 r3; stw r3, 0x3a00(0) */
		w[n++] = 0x7c7b02a6; w[n++] = 0x90603a04;  /* mfsrr1 r3; stw r3, 0x3a04(0) */
		w[n++] = 0x7c7302a6; w[n++] = 0x90603a08;  /* mfdar r3 */
		w[n++] = 0x7c7202a6; w[n++] = 0x90603a0c;  /* mfdsisr r3 */
		w[n++] = 0x7c6802a6; w[n++] = 0x90603a10;  /* mflr r3 */
		w[n++] = 0x90203a14;                       /* stw r1, 0x3a14(0) */
		w[n++] = 0x38600000 | (vec[i] >> 8); w[n++] = 0x90603a18;   /* li r3, id; stw r3, 0x3a18(0) */
		w[n++] = 0x3c600000 | (h >> 16); w[n++] = 0x60630000 | (h & 0xFFFF);   /* lis/ori r3, exc_show */
		w[n++] = 0x7c7a03a6;                       /* mtsrr0 r3 */
		w[n++] = 0x7c6000a6; w[n++] = 0x60630030;  /* mfmsr r3; ori r3, r3, IR|DR */
		w[n++] = 0x7c7b03a6;                       /* mtsrr1 r3 */
		w[n++] = 0x4c000064;                       /* rfi */
		flush_range((u32)w, n * 4); icache_range((u32)w, n * 4);
	}
}

/* --------------------------------------------------------------------------------------------- */
int rt_main(void)
{
	u32 i, k;
	static u32 handler_store[2048], logged_store[600];
	struct thr *t;

	sim = SIM_MAGIC == 0x53494D55;               /* "SIMU" */
	if (!sim) {
		colors_init();
		video_init();
		ipc_init();
		ipc_probe_path_mode();
		si_init();
	}
	H = (const struct imghdr *)menu_meta;
	LOG("Wii U Menu port: runtime start");
	if (H->magic != 0x5755494D) { LOG("!! bad image header"); for (;;) ; }
	if (H->nf > 2048) { LOG("!! too many imports"); for (;;) ; }
	handler = (hle_fn *)handler_store;
	logged = (u8 *)logged_store;

	exc_install();
	/* Cafe OS starts every thread with GQR2..5 = u8, u16, s8, s16 (load and store); the menu's
	   psq_l/psq_st rely on them (with the Wii's GQR3 = float a 2-byte aligned psq_l raised an
	   alignment exception on hardware) */
	__asm__ volatile("mtspr 914, %0\n\tmtspr 915, %1\n\tmtspr 916, %2\n\tmtspr 917, %3"
	                 :: "r"(0x00040004), "r"(0x00050005), "r"(0x00060006), "r"(0x00070007));
	/* heaps */
	bigmem = sim && *(volatile u32 *)0x80003F04 == 0x4249474D;   /* "BIGM": harness maps 256 MB extra */
	if (sim && *(volatile u32 *)0x80003F1C == 0x53434E42) {      /* "SCNB": measure GroupScene's need */
		if (*(volatile u32 *)0x80003F24) scene_probe = *(volatile u32 *)0x80003F24;
		mem1_groups[0].done = mem1_groups[1].done = mem1_groups[2].done = 1;   /* sead's list of independent heaps holds few */
		mem1_groups[3].size = scene_probe; mem1_groups[3].addr = 0x94000000; mem1_groups[3].done = 0; scene_big = 1;
		mem1_groups[4].size = 0x03F00000; mem1_groups[4].addr = 0x98000000; mem1_groups[4].done = 0;
	}
	if (bigmem) {
		heap_mem2 = exph_create(0x94000000, 0x38000000);
		exph_add_region(heap_mem2, MEM2_START, MEM2_END - MEM2_START);
	} else heap_mem2 = exph_create(MEM2_START, MEM2_END - MEM2_START);
	heap_mem1 = 0;
	heap_rt = bigmem ? heap_mem2 : exph_create(MEM2_END, MEM2_RT_END - MEM2_END);
	heap_rt1 = bigmem ? heap_mem2 : exph_create(MEM1_FREE_START, MEM1_FREE_END - MEM1_FREE_START);
	{	/* MEM1: frame heap, from the runtime's stack top (rounded to 64 KB) to below the menu image */
		extern char __stack_top[];
		u32 lo = ((u32)__stack_top + 0xFFFF) & ~0xFFFFu;
		mem1_groups[2].addr = lo;
		base_heap[0] = frmh_make(lo + MII_SIZE, MEM1_FRM_SIZE);                      /* agl uses ~128 KB */
		if (!bigmem) exph_add_region(heap_rt, lo + MII_SIZE + MEM1_FRM_SIZE, MEM1_LOW_END - (lo + MII_SIZE + MEM1_FRM_SIZE));
	}
	if (bigmem) base_heap[0] = frmh_make((u32)exph_alloc(heap_mem2, 0x2400000, 64), 0x2400000);   /* like the Wii U's */
	base_heap[1] = (u32)heap_mem2;                                                  /* MEM2: expanded heap */
	base_heap[8] = frmh_make(MEM1_BUCKET, MEM1_FREE_START - MEM1_BUCKET);          /* foreground bucket (MEM1, keeps MEM2 in one piece) */
	sysinfo[0] = 243000000; sysinfo[1] = 0; sysinfo[2] = 729000000;    /* bus clock, core clock */

	/* resolve imports */
	for (i = 0; i < H->nf; i++) {
		handler[i] = 0;
		for (k = 0; k < sizeof table / sizeof table[0]; k++) if (!scmp(table[k].name, imp_name(i))) { handler[i] = table[k].fn; break; }
		for (k = 0; !handler[i] && k < sizeof fs_table / sizeof fs_table[0]; k++) if (!scmp(fs_table[k].name, imp_name(i))) { handler[i] = fs_table[k].fn; break; }
		for (k = 0; !handler[i] && k < sizeof gx2_table / sizeof gx2_table[0]; k++) if (!scmp(gx2_table[k].name, imp_name(i))) { handler[i] = gx2_table[k].fn; break; }
		for (k = 0; !handler[i] && k < sizeof sys_table / sizeof sys_table[0]; k++) if (!scmp(sys_table[k].name, imp_name(i))) { handler[i] = sys_table[k].fn; break; }
		for (k = 0; !handler[i] && k < sizeof zlib_table / sizeof zlib_table[0]; k++) if (!scmp(zlib_table[k].name, imp_name(i))) { handler[i] = zlib_table[k].fn; break; }
		for (k = 0; !handler[i] && k < sizeof ax_table / sizeof ax_table[0]; k++) if (!scmp(ax_table[k].name, imp_name(i))) { handler[i] = ax_table[k].fn; break; }
		for (k = 0; !handler[i] && k < sizeof act_table / sizeof act_table[0]; k++) if (!scmp(act_table[k].name, imp_name(i))) { handler[i] = act_table[k].fn; break; }
		for (k = 0; !handler[i] && k < sizeof input_table / sizeof input_table[0]; k++) if (!scmp(input_table[k].name, imp_name(i))) { handler[i] = input_table[k].fn; break; }
	}
	for (i = 0; i < H->nd; i++) {
		u32 *slot = (u32 *)dimp_addr(i);
		const char *n = dimp_name(i);
		if (!scmp(n, "MEMAllocFromDefaultHeap")) slot[0] = (u32)def_alloc;
		else if (!scmp(n, "MEMAllocFromDefaultHeapEx")) slot[0] = (u32)def_alloc_ex;
		else if (!scmp(n, "MEMFreeToDefaultHeap")) slot[0] = (u32)def_free;
		else if (!scmp(n, "__gh_FOPEN_MAX")) slot[0] = 20;
	}
	/* trampoline at the image base */
	*(u32 *)H->base = 0x48000000 | (((u32)hle_entry - H->base) & 0x03FFFFFC);
	mset((void *)H->bss, 0, H->bss_size);
	flush_range(H->base, H->size);
	icache_range(H->base, H->size);
	menu_r2 = H->sda2; menu_r13 = H->sda;

	/* The menu reserves six sead heaps totalling 883 MB (table in .rodata: name, size).
	   Shrink them to what fits into the Wii's MEM2; real use is measured on the way. */
	{
		static const struct { const char *name; u32 size; } fit[] = {
			{ "GroupSys", SYS_SIZE }, { "GroupGfx", GFX_SIZE }, { "GroupRes", RES_SIZE },
			{ "GroupSnd", SND_SIZE }, { "GroupScene", SCENE_SIZE }, { "GroupMii", MII_SIZE },
		};
		static const u32 big[6] = { 0x3600000, 0x6400000, 0x6000000, 0x800000, 0x19000000, 0x8000000 };
		u32 *tab = 0, ad;
		for (ad = H->base; ad < H->base + H->size - 48 && !tab; ad += 4) {
			u32 *w = (u32 *)ad;
			if (w[1] == 0x3600000 && w[3] == 0x6400000 && w[5] == 0x6000000) tab = w;
		}
		if (tab) {
			for (k = 0; k < 6; k++) if (!scmp((const char *)tab[k * 2], fit[k].name)) tab[k * 2 + 1] = bigmem ? big[k] : (scene_big && k == 4) ? scene_probe : (scene_big && k == 2) ? 0x03F00000 : fit[k].size;
			LOG("sead heap table resized (883 MB -> 45 MB)");
		} else LOG("!! sead heap table not found");
	}

	/* agl::DynamicTextureAllocator reserves all of the Wii U's 32 MB MEM1 plus 32 MB of MEM2 for
	   render targets. Render targets live in the Wii's EFB here (GX2 reports them small), so
	   3 MB MEM1 + 4 MB MEM2 is plenty. Pattern: lwz r9,0x2b0(r28); lis r8,0x200; lwz r0,0x2ac(r28) */
	{
		u32 ad, n = 0;
		for (ad = H->base; ad < H->base + H->size - 16; ad += 4) {
			u32 *w = (u32 *)ad;
			if (!bigmem && w[0] == 0x813c02b0 && w[1] == 0x3d000200 && w[2] == 0x801c02ac && w[3] == 0x3908ff80) {
				w[0] = 0x3d200008;            /* lis r9, 0x8    -> 512 KB MEM2 (all dynamic textures are 2 KB tokens, see dyntex_token) */
				w[1] = 0x3d000002;            /* lis r8, 0x2    -> 128 KB - 0x80 MEM1 (tokens only; agl needs 2.25 MB more there) */
				n++;
			}
		}
		LOG(n ? "texture allocator resized (64 MB -> 7 MB)" : "!! texture allocator pattern not found");
	}
	/* TexHeap (title icons in the menu's scene) asks for 75 MB; icons are 4-bit Wii textures
	   here; 24 MB holds its icon pools. Pattern: stw r0,0xc(r1); lis r3,0x4b0; stw r28,0x10(r1) */
	{
		u32 ad, n = 0;
		for (ad = H->base; ad < H->base + H->size - 12; ad += 4) {
			u32 *w = (u32 *)ad;
			if (!bigmem && w[0] == 0x9001000c && w[1] == 0x3c6004b0 && w[2] == 0x93810010) { w[1] = 0x3c600019; n++; }
		}
		LOG(n ? "TexHeap resized (75 MB -> 1.56 MB: its three 512 KB icon pools)" : "!! TexHeap pattern not found");
	}

	/* Work memory for system libraries we replace with stubs (error viewer 22 MB, software
	   keyboard 26 MB): they never touch it, so it shrinks to 64 KB. */
	{
		static const u32 fix[][3] = {
			{ 0x8067e274, 0x3c800160, 0x3c800004 },     /* erreula: heap over its (shrunk) work memory ... */
			{ 0x8067e308, 0x3f9c0160, 0x3f9c0004 },     /* ... and the menu's check of its use, same size */
			{ 0x8067e530, 0x3c800128, 0x3c800002 },     /* erreula: framework buffer 18.5 MB -> 128 KB */
			{ 0x8067e894, 0x3c600160, 0x3c600004 },     /* erreula: work memory 22 MB -> 256 KB */
			{ 0x8076536c, 0x546007ff, 0x3c600001 },     /* swkbd: work memory size ... */
			{ 0x80765370, 0x39800000, 0x4e800020 },     /* ... and return */
			{ 0x808ea5b4, 0x801c02b4, 0x3c000004 },     /* gfx triple-buffered GPU work buffer: 24 MB -> 1.5 MB */
			{ 0x808d3858, 0x7d6a5030, 0x39400100 },     /* gsys draw buffers (x2): 1024 -> 256 ... */
			{ 0x808d38f0, 0x7c066030, 0x38c00400 },     /* ... 4096 -> 1024 ... */
			{ 0x808d3944, 0x3c000008, 0x3c000002 },
			{ 0x808d3844, 0x7c0a3830, 0x39400100 },     /* (the counts are rounded to powers of two first) */
			{ 0x808d38dc, 0x7c065830, 0x38c00400 },
			{ 0x80465ca0, 0x39600800, 0x39600200 },     /* font glyph cache 2048x2048 -> 512x512 (4 MB -> 256 KB) */
			{ 0x80465cd0, 0x3908f000, 0x39004000 },     /* font work: 12 x 60 KB -> 12 x 16 KB per font (x3) */
			{ 0x808ebe40, 0x5419d97e, 0x3b200001 },     /* framework calc every frame: the menu's status (GamePad missing, bit 2 of
			                                                 its +0x368) set the framework's wait value after ~23 frames and the whole
			                                                 scene logic stopped while drawing went on */
			/* Mii plaza slot heaps: see plaza_mii_heaps (the first PLAZA_MIIS full size, the rest 4 KB / 2 KB) */
			{ 0x8047639c, 0x83680000, 0x3b600400 },
			{ 0x80476504, 0x83690000, 0x3b600100 },
			{ 0x80664eec, 0x481c805d, 0x38600000 },     /* (both H.264 decoders) */
			{ 0x80664f1c, 0x481c802d, 0x38600000 },     /* H.264 (video) work memory not allocated (875 KB): */
			{ 0x80664f3c, 0x481c800d, 0x38600000 },     /* the menu handles that, no videos here */
			{ 0x80617374, 0x3c600001, 0x38600040 },     /* 360 per-title boot texture buffers 64 KB -> 108 B (23 MB; no title boot images) */
			{ 0x80617400, 0x38603440, 0x38600040 },     /* ... and their 13 KB side buffers -> 64 B */
			{ 0x80617570, 0x3c60002a, 0x3c600001 },     /* boot image decode buffers (TV 2.8 MB, GamePad 1.2 MB) -> 80 KB / 50 KB: */
			{ 0x8061758c, 0x3c600013, 0x3c600001 },     /* only used when a title starts */
			{ 0x806176a0, 0x3c60003e, 0x3c600001 },     /* boot image source buffer 3.8 MB -> 39 KB (title start only) */
			{ 0x80485590, 0x3d200001, 0x39207000 },     /* scene worker thread stacks 64 KB -> 28 KB (x9) */
			{ 0x8061960c, 0x39600058, 0x39600004 },     /* title icon slots 88 -> 4 (82 KB each; Wii channels show names) */
			{ 0x8057b16c, 0x4bf9c495, 0x38600000 },     /* Miiverse (Olive) data: not created (39 MB) ... */
			{ 0x8057b174, 0x4bf9c5b1, 0x60000000 },     /* ... nor started */
			{ 0x808dbd5c, 0x3c600005, 0x3c600002 },     /* gsys work buffers (x4): 320 KB -> 128 KB */
			{ 0x808d3928, 0x7ce83030, 0x39000020 },     /* gsys contexts 128 -> 32 (22 KB each) */
			{ 0x808d393c, 0x7d684830, 0x39000020 },     /* ... 512 KB -> 128 KB: 1.6 MB -> 0.4 MB each */
			/* light map cubes: face size max(entries, 16) instead of max(entries, 64) (CPU-baked) */
			{ 0x809639f4, 0x281e0040, 0x281e0010 },
			{ 0x809639fc, 0x3bc00040, 0x3bc00010 },
			{ 0x8092bd54, 0x4182000c, 0x4800000c },     /* geometry shader ring buffers: token sizes (gx2.c), */
			{ 0x8092bd6c, 0x41820008, 0x48000008 },     /* not n * 16 KB (agl put 2.25 MB of them in MEM1) */
			{ 0x808ea3d8, 0x801c02ac, 0x3c000028 },     /* agl work heap: 8 MB -> 2.5 MB (2.24 MB used; was 3 MB for the sensor bar texture) */
			{ 0x80a34fdc, 0x3d400080, 0x3d400001 },     /* drmapp: minimum work memory 8 MB -> 64 KB */
			{ 0x80a35144, 0x3c600080, 0x3c600001 },     /* drmapp: work memory 8 MB -> 64 KB */
			{ 0x80a350a0, 0x3c800050, 0x38804000 },     /* drmapp: RPL buffer 5 MB -> 16 KB (drmapp is HLE) */
			{ 0x80a35104, 0x3c000050, 0x38004000 },     /* drmapp: size passed to Initialize */
			{ 0x804b3c64, 0x3c80000d, 0x3c800003 },     /* EULA list buffer 800 KB -> 160 KB (offline) */
			{ 0x80a54b38, 0x3c60000c, 0x38600000 },     /* SpotPass news work size 776 KB -> 9 KB */
			/* background services the Wii port has no use for: construct the objects, skip their setup */
			{ 0x8056a5b0, 0x4bf9a9cd, 0x60000000 },     /* cURL heap + init */
			{ 0x8056a5b4, 0x4bf9ad15, 0x60000000 },     /* network test init */
			{ 0x8056a604, 0x48010b89, 0x60000000 },     /* Miiverse (Olive) data holders */
			{ 0x8056a64c, 0x4800bba9, 0x60000000 },     /* SpotPass (BOSS) manager */
			{ 0x8056a688, 0x4bf71b19, 0x60000000 },     /* SpotPass news */
			{ 0x804f02f8, 0x811d0014, 0x39000010 },     /* TextureCreator: 372 title icon slots -> 16 */
			/* PrePdmData (play log, allocated per category): entry pool 0x474a -> 0x200 entries each */
			{ 0x804e2f94, 0x3ec0000a, 0x3ec00000 },     /* pool size 0x4824 */
			{ 0x804e2fac, 0x3ad60668, 0x3ad64824 },
			{ 0x804e2f90, 0x3ea0000a, 0x3ea00000 },     /* last entry offset 0x47dc */
			{ 0x804e2fb0, 0x3ab50644, 0x3ab547dc },
			{ 0x804e2f8c, 0x3e800004, 0x3e800000 },     /* index array 0x2000 */
			{ 0x804e2fb4, 0x3a9474a0, 0x3a942000 },
			{ 0x804e2fb8, 0x3a60474a, 0x3a600200 },     /* entry count */
			{ 0x804e300c, 0x38804749, 0x388001ff },     /* free list links */
			{ 0x804e3174, 0x3c600007, 0x3c600000 },     /* second pool (0x18 per entry): size 0x3018 */
			{ 0x804e3180, 0x3863aef0, 0x38633018 },
			{ 0x804e3190, 0x39204749, 0x392001ff },     /* its free list links */
			{ 0x804e31b4, 0x3ca30007, 0x3ca30000 },     /* its last entry at 0x2fe8 */
			{ 0x804e31bc, 0x93c5aed8, 0x93c52fe8 },
			{ 0x804e31b8, 0x3900474a, 0x39000200 },     /* its entry count */
			{ 0x804e32f0, 0x2c00474a, 0x2c000200 },     /* GetPlayDiaryMaxLength check (HLE returns 0x200) */
			{ 0x804e4210, 0x38c0474a, 0x38c00200 },     /* GetPlayDiary buffer lengths */
			{ 0x804e4244, 0x38c0474a, 0x38c00200 },
			/* Mii Plaza: 210 Mii slots (200 visitors + 10) -> 12 (2 + 10): no visitors offline; each slot builds Mii models, layouts and ~7 face textures */
			{ 0x805b1158, 0x3ac000d2, 0x3ac0000c },
			{ 0x805b1184, 0x3ac000d2, 0x3ac0000c },
			{ 0x805b43f4, 0x38a000d2, 0x38a0000c },
			{ 0x805b4548, 0x388000d2, 0x3880000c },
			{ 0x805b4474, 0x388000c8, 0x38800002 },
			{ 0x805b44cc, 0x388000c8, 0x38800002 },
			{ 0x805b4518, 0x388000c8, 0x38800002 },
			{ 0x805b4530, 0x388000c8, 0x38800002 },
			{ 0x809477ac, 0x807b0270, 0x38600800 },     /* render layer light probe images (GPU-only, 1.5 MB): token memory */
			{ 0x80947854, 0x807b0278, 0x38600800 },     /* same, second cube map (2 MB) */
			/* app grid: 35 icon slots per icon set -> 2 (Mii Plaza only for now; each slot is a ~67 KB layout) */
			{ 0x8060b09c, 0x38c00023, 0x38c00002 },
			{ 0x8060b0d4, 0x38c00023, 0x38c00002 },
			{ 0x8060b148, 0x38c00023, 0x38c00002 },
			{ 0x8060b184, 0x38c00023, 0x38c00002 },
			/* Mii Plaza only: no account settings scene (5/6); the plaza's checks for the
			   object that scene registers (manager +0x54, TextAreaPassword) are dropped */
			{ 0x8061bf48, 0x4be179c1, 0x60000000 },
			{ 0x8061bf10, 0x4be89235, 0x60000000 },     /* ... and its layers are not registered for drawing */
			{ 0x805a8cc4, 0x40820010, 0x48000010 },     /* plaza Mii manager: fatal 0x5f */
			{ 0x806352d8, 0x4082000c, 0x4800000c },     /* fatal 0x7a */
			{ 0x80624d5c, 0x4182000c, 0x4800000c },     /* fatal 0x9f (account scene objects at +0x48/+0x4c) */
			{ 0x80433afc, 0x881c0024, 0x801c0030 },     /* scene draw: a scene that is not built (no layout set at +0x30) */
			{ 0x80433b0c, 0x4082000c, 0x41820024 },     /* is not drawn (was fatal 0xc4 for "not initialized") */
			{ 0x80433b10, 0x386000c4, 0x48000008 },
			{ 0x805f99ec, 0x38a00001, 0x48000370 },     /* app grid init: only appgrid+0x5c, no launcher, Mii buttons, ... */
			{ 0x805fa2c0, 0x9421ffe0, 0x4e800020 },     /* app grid draw (Mii buttons, launcher): nothing to draw */
			/* menu controller image buffer (0x8063da94, filled from title data by 0x8056893c): 600 KB ->
			   128 KB, with the same limit for the loader (our images are shrunk) */
			{ 0x8063dae8, 0x3c600009, 0x3c600002 },
			{ 0x8063daf0, 0x38636000, 0x38630000 },
			{ 0x8063eb3c, 0x3ca00009, 0x3ca00002 },
			{ 0x8063eb48, 0x38a56000, 0x38a50000 },
			/* LaunchDirector (app launch, 0x80664d40): its two lookup tables of 8000 x 0x70 bytes
			   (1.75 MB, searched in full at 0x80666714/0x806667c4) hold 256 entries */
			{ 0x80664ee4, 0x3c60000e, 0x38607000 },
			{ 0x80664f10, 0x3c60000e, 0x38607000 },
			{ 0x80664f2c, 0x3c60000e, 0x38607000 },
			{ 0x80664ee8, 0x3863ac00, 0x60000000 },
			{ 0x80664f14, 0x3863ac00, 0x60000000 },
			{ 0x80664f34, 0x3863ac00, 0x60000000 },
			{ 0x80664f00, 0x38801f40, 0x38800100 },
			{ 0x80664f50, 0x38801f40, 0x38800100 },
			{ 0x80666714, 0x281f1f40, 0x281f0100 },
			{ 0x806667c4, 0x281f1f40, 0x281f0100 },
			{ 0x80619e54, 0x4be19b99, 0x60000000 },     /* frame loop: no update of the GamePad app grid scene */
			{ 0x8061a81c, 0x4e800421, 0x60000000 },     /* frame loop: no calc of the GamePad app grid scene */
			{ 0x80619e5c, 0x4be19b91, 0x60000000 },     /* frame loop: no update of the removed account settings scene */
			{ 0x8061a830, 0x4e800421, 0x60000000 },     /* frame loop: no calc of the removed account settings scene */
			{ 0x8056d924, 0x4800dc09, 0x60000000 },     /* frame loop: no Miiverse (Olive) update */
			{ 0x8056d92c, 0x480089cd, 0x60000000 },     /* frame loop: no SpotPass (BOSS) update */
			/* no launcher 3D scene (GamePad app grid background, 0x8061b8ac); nothing is attached to
			   the 3D:DRC plaza layer (0x8061bc58); the field points at the plaza scene (thunk) */
			{ 0x8061b8ac, 0x48278541, 0x48000010 },
			{ 0x8061bc58, 0x48258e6d, 0x60000000 },
			/* lounge room (LoungeVR): one instance (TV plaza) instead of two; the second one was the
			   GamePad app grid background in the launcher 3D scene */
			{ 0x8056197c, 0x38a00002, 0x38a00001 },
			{ 0x80561a88, 0x4bee179d, 0x480000e0 },
			{ 0x80561b6c, 0x93b80114, 0x60000000 },
			{ 0x80561b78, 0x901800dc, 0x60000000 },
			/* no sensor bar picture: Model/Wii.szs (SensorBar.tga) and its SensorBarTexHeap are not loaded */
			{ 0x8056aaa8, 0x3d2080aa, 0x48000148 },
			{ 0x8061f8dc, 0x4bf4faf5, 0x60000000 },     /* its getter returns no texture */
			{ 0x80448e08, 0x4bfffc7d, 0x60000000 },     /* TV/DRC enable: no copy of the last app frame (GX2GetLastFrame is always 0) */
			/* Mii Plaza only: the news panels of the app grid (LoungeNews, CaffeineNews) are not set up */
			{ 0x80614de0, 0x4bffdd05, 0x60000000 },
			{ 0x80614e00, 0x4bfea545, 0x60000000 },
			{ 0x809472cc, 0x831d0000, 0x3b000002 },     /* agl render layers: 10 buffered frames -> 2 (6.8 MB -> 1.4 MB each) */
			/* a scene pool of 1024 entries (0x1a8 bytes, 435 KB): 256 here, every bound changes */
			{ 0x8059ecdc, 0x38600400, 0x38600100 },
			{ 0x8059ed3c, 0x38800400, 0x38800100 },
			{ 0x8059ede4, 0x3b600400, 0x3b600100 },
			{ 0x8059ee84, 0x281c0400, 0x281c0100 },
			{ 0x8059ee98, 0x2c1c0400, 0x2c1c0100 },
			{ 0x8059f070, 0x2c000400, 0x2c000100 },
			{ 0x8059f0c0, 0x2c1a0400, 0x2c1a0100 },
			{ 0x8059f104, 0x281a0400, 0x281a0100 },
			{ 0x8059f230, 0x281d0400, 0x281d0100 },
		};
		unsigned q, n = 0;
		for (q = 0; q < sizeof fix / sizeof fix[0]; q++)
			if (sim && *(volatile u32 *)0x80003F2C && (fix[q][0] == 0x8056d924 || fix[q][0] == 0x8056d92c)) continue;   /* harness KEEPOLV: Olive/BOSS updates kept */
			else if (sim && *(volatile u32 *)0x80003F28 && (fix[q][0] == 0x805f99ec || fix[q][0] == 0x805fa2c0 || fix[q][0] == 0x80619e54 || fix[q][0] == 0x8061a81c)) continue;   /* harness KEEPGRID: app grid kept */
			else if (*(u32 *)fix[q][0] == fix[q][1]) { *(u32 *)fix[q][0] = fix[q][2]; n++; }
		logf_("stub library work memory patches:", 0, 0, n, 2);
	}

	/* Spin-waits written for three cores: a thread polls flags that other cores' threads clear.
	   With one core they must yield, so the polling branch goes through OSYieldThread. */
	{
		static const struct { u32 tail[3]; } spins[] = {
			{ { 0x80060094, 0x2c000000, 0x4082ffcc } },     /* sead worker wait: lwz r0,0x94(r6); cmpwi; bne */
			{ { 0x80060094, 0x2c000000, 0x4082ffb0 } },
			/* sead job queue: wait until the per-core done counters reach the job count */
			{ { 0x7c191840, 0x40800034, 0x48000028 } },     /* cmplw r25,r3; bge done; b again */
		};
		u32 ad, n = 0;
		unsigned k2;
		for (ad = H->base; ad < H->base + H->size - 12; ad += 4) {
			u32 *w = (u32 *)ad;
			for (k2 = 0; k2 < sizeof spins / sizeof spins[0]; k2++)
				if (w[0] == spins[k2].tail[0] && w[1] == spins[k2].tail[1] && w[2] == spins[k2].tail[2]) { spin_patch(ad + 8); n++; }
		}
		logf_("spin-wait loops patched to yield:", 0, 0, n, 2);
	}
	olive_guard();
	pool_shrink();
	nim_shrink();
	title_shrink();
	lyt_text_cap();
	if (!bigmem) dyntex_token();
	scene3d_one();
	if (!(sim && *(volatile u32 *)0x80003F34)) plaza_start();   /* harness NOPLAZASTART: off */
	if (!(sim && *(volatile u32 *)0x80003F34)) { plaza_miis(); plaza_mii_heaps(); lookat_patch(); }
	if (sim && *(volatile u32 *)0x80003F64 && *(u32 *)0x804480a0 == 0x7c641b78) {    /* harness NOASSERT: menu asserts return (measuring only) */
		*(u32 *)0x804480a0 = 0x4e800020; flush_range(0x804480a0, 4); icache_range(0x804480a0, 4);
	}
	if (sim && *(volatile u32 *)0x80003F60 && *(u32 *)0x80481abc == 0x41820028) {   /* harness NOBLOCKWIN: the scene keeps its */
		*(u32 *)0x80481abc = 0x48000028; flush_range(0x80481abc, 4); icache_range(0x80481abc, 4);   /* children running while the */
		if (*(u32 *)0x806411cc == 0x7c0802a6) {          /* launcher's "title icons ready?" (0x806411cc) asks the removed */
			*(u32 *)0x806411cc = 0x38600001; *(u32 *)0x806411d0 = 0x4e800020;   /* app grid's texture creator: ready */
			flush_range(0x806411cc, 8); icache_range(0x806411cc, 8);
		}
	}                                                                                        /* launcher waits for its window */
	if (!(sim && *(volatile u32 *)0x80003F28)) plaza_only();
	if (sim && *(volatile u32 *)0x80003F30 && *(u32 *)0x805a5c8c == 0x880302e4) {   /* harness FORCEACT: lounge actors count as started */
		*(u32 *)0x805a5c8c = 0x38600000; *(u32 *)0x805a5c90 = 0x4e800020;
		flush_range(0x805a5c8c, 8); icache_range(0x805a5c8c, 8);
		LOG("harness: lounge actors forced active");
	}
	if (!bigmem) tpool_cap();
	if (!bigmem) msg_lang_only();
	/* group heap creation call: bl 0x80848850 at 0x8044966c -> group_stub */
	if (!bigmem && *(u32 *)0x8044966c == (0x48000001 | ((0x80848850 - 0x8044966c) & 0x03FFFFFC))) {
		group_stub[0] = 0x39600000 | GROUP_STUB_ID;                                  /* li r11, id */
		group_stub[1] = 0x48000000 | ((H->base - (u32)&group_stub[1]) & 0x03FFFFFC);  /* b trampoline */
		flush_range((u32)group_stub, 8); icache_range((u32)group_stub, 8);
		*(u32 *)0x8044966c = 0x48000001 | (((u32)group_stub - 0x8044966c) & 0x03FFFFFC);
		flush_range(0x8044966c, 4); icache_range(0x8044966c, 4);
		for (k = 0; k < sizeof heap_fit / sizeof heap_fit[0]; k++) {
			u32 site = heap_fit[k].lr - 4;
			if (!heap_fit[k].lr || *(u32 *)site != (0x48000001 | ((0x80848850 - site) & 0x03FFFFFC))) continue;
			*(u32 *)site = 0x48000001 | (((u32)group_stub - site) & 0x03FFFFFC);
			flush_range(site, 4); icache_range(site, 4);
		}
		LOG("group heap creation hooked");
	}
	flush_range(H->base, H->size);
	icache_range(H->base, H->size);

	/* main thread */
	os_main_thread = (u32)exph_alloc(heap_mem2, 0x6A0, 32);
	mset((void *)os_main_thread, 0, 0x6A0);
	t = thr_new(os_main_thread);
	t->prio = 16; t->state = T_READY;
	t->stack = (u32)exph_alloc(heap_mem2, 0x100000, 32) + 0x100000;
	t->c.lr = (u32)thread_trampoline;
	t->c.r1 = (t->stack - 64) & ~15u;
	*(u32 *)t->c.r1 = 0;
	t->c.r2 = menu_r2;
	t->c.gpr[0] = menu_r13;
	t->c.gpr[1] = H->entry;
	t->c.gpr[2] = 1;
	{
		u32 *argv = (u32 *)exph_alloc(heap_mem2, 32, 32);
		argv[0] = (u32)"men.rpx"; argv[1] = 0;
		t->c.gpr[3] = (u32)argv;
	}
	LOG("starting men.rpx");
	cur = 0;
	schedule();
	LOG("all menu threads ended");
	for (;;) idle_poll();
	return 0;
}

static void idle_poll(void) { if (!sim) bt_poll(); }

/* 64-bit division helpers (no compiler runtime in this freestanding build) */
u64 __udivmoddi4(u64 n, u64 d, u64 *rem)
{
	u64 q = 0, r = 0;
	int i;
	if (!d) { if (rem) *rem = 0; return ~0ull; }
	for (i = 63; i >= 0; i--) {
		r = (r << 1) | ((n >> i) & 1);
		if (r >= d) { r -= d; q |= 1ull << i; }
	}
	if (rem) *rem = r;
	return q;
}
u64 __udivdi3(u64 n, u64 d) { return __udivmoddi4(n, d, 0); }
u64 __umoddi3(u64 n, u64 d) { u64 r; __udivmoddi4(n, d, &r); return r; }
s64 __divdi3(s64 n, s64 d) { int neg = (n < 0) ^ (d < 0); u64 q = __udivmoddi4(n < 0 ? -(u64)n : (u64)n, d < 0 ? -(u64)d : (u64)d, 0); return neg ? -(s64)q : (s64)q; }
s64 __moddi3(s64 n, s64 d) { u64 r; __udivmoddi4(n < 0 ? -(u64)n : (u64)n, d < 0 ? -(u64)d : (u64)d, &r); return n < 0 ? -(s64)r : (s64)r; }
