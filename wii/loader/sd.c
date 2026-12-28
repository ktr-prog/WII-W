/*
 * SD card (Wii front slot) through IOS /dev/sdio/slot0, plus a read-only FAT16/FAT32 reader with
 * long file names. Card setup follows libogc's wiisd.c. Included from rt.c.
 */

/* ---- IOS open with access mode (1 = read, 2 = write, 3 = both) ---- */
static s32 ios_open_file_rw(const char *path, u32 mode)
{
	int n = 0, k;
	volatile u32 *w = (volatile u32 *)M->path;
	while (path[n] && n < 63) n++;
	for (k = 0; k < 16; k++) {
		u32 v = 0;
		int j;
		for (j = 0; j < 4; j++) { int i = k * 4 + j; v = (v << 8) | (u32)(i < n ? (u8)path[i] : 0); }
		w[k] = v;
	}
	SYNC();
	req_clear(SLOT_SYNC);
	M->s[SLOT_SYNC].req.cmd = IOS_OPEN;
	M->s[SLOT_SYNC].req.arg[0] = PHYS(M->path);
	M->s[SLOT_SYNC].req.arg[1] = mode;
	if (ipc_send(SLOT_SYNC)) return -1000;
	return ipc_wait(SLOT_SYNC, 2000);
}

/* ---- IOS ioctlv ---- */
static s32 ios_ioctlv_sync(s32 fd, u32 ioctl, u32 nin, u32 nio, volatile struct ioctlv *v)
{
	req_clear(SLOT_SYNC);
	M->s[SLOT_SYNC].req.cmd = IOS_IOCTLV;
	M->s[SLOT_SYNC].req.fd = (u32)fd;
	M->s[SLOT_SYNC].req.arg[0] = ioctl;
	M->s[SLOT_SYNC].req.arg[1] = nin;
	M->s[SLOT_SYNC].req.arg[2] = nio;
	M->s[SLOT_SYNC].req.arg[3] = PHYS(v);
	if (ipc_send(SLOT_SYNC)) return -1000;
	return ipc_wait(SLOT_SYNC, 5000);
}

/* all IPC data lives in one uncached block */
struct sdio_mem {
	u32 req[9];          u32 pad0[7];      /* 0x00 request */
	u32 rsp[4];          u32 pad1[4];      /* 0x40 response */
	u32 q[6];            u32 pad2[2];      /* 0x60 hcr query / misc */
	u32 val;             u32 pad3[7];      /* 0x80 single value */
	struct ioctlv vec[4];                  /* 0xA0 */
};
static struct sdio_mem sdio_storage __attribute__((aligned(32)));
static volatile struct sdio_mem *sm;
static s32 sd_fd = -1;
static u16 sd_rca;
static int sd_sdhc, sd_ok;
static u8 sd_csd[16];

/* 32 KB bounce buffer for DMA (cached; flushed/invalidated around each transfer) */
static u8 sd_bounce[0x8000] __attribute__((aligned(64)));

static s32 sdio_cmd(u32 cmd, u32 type, u32 rsp, u32 arg, u32 blks, u32 bsize, void *buf, u32 *reply, u32 rlen)
{
	s32 r;
	int k;
	sm->req[0] = cmd; sm->req[1] = type; sm->req[2] = rsp; sm->req[3] = arg;
	sm->req[4] = blks; sm->req[5] = bsize; sm->req[6] = buf ? PHYS(buf) : 0; sm->req[7] = buf ? 1 : 0; sm->req[8] = 0;
	for (k = 0; k < 4; k++) sm->rsp[k] = 0;
	if (buf || sd_sdhc) {
		sm->vec[0].data = PHYS(sm->req); sm->vec[0].len = 36;
		sm->vec[1].data = buf ? PHYS(buf) : 0; sm->vec[1].len = blks * bsize;
		sm->vec[2].data = PHYS(sm->rsp); sm->vec[2].len = 16;
		r = ios_ioctlv_sync(sd_fd, 7, 2, 1, sm->vec);
	} else
		r = ios_ioctl_sync(sd_fd, 7, sm->req, 36, sm->rsp, 16);
	for (k = 0; reply && k < (int)(rlen / 4) && k < 4; k++) reply[k] = sm->rsp[k];
	return r;
}
static s32 sdio_hcr_set(u32 reg, u32 size, u32 data)
{
	sm->q[0] = reg; sm->q[1] = 0; sm->q[2] = 0; sm->q[3] = size; sm->q[4] = data; sm->q[5] = 0;
	return ios_ioctl_sync(sd_fd, 1, sm->q, 24, 0, 0);
}
static s32 sdio_hcr_get(u32 reg, u32 size, u32 *val)
{
	s32 r;
	sm->q[0] = reg; sm->q[1] = 0; sm->q[2] = 0; sm->q[3] = size; sm->q[4] = 0; sm->q[5] = 0;
	sm->val = 0;
	r = ios_ioctl_sync(sd_fd, 2, sm->q, 24, &sm->val, 4);
	*val = sm->val;
	return r;
}
static s32 sdio_hcr_wait(u32 reg, u32 size, int unset, u32 mask)
{
	int tries;
	u32 v;
	for (tries = 0; tries < 10; tries++) {
		if (sdio_hcr_get(reg, size, &v) < 0) return -1;
		if ((unset && !(v & mask)) || (!unset && (v & mask))) return 0;
		mdelay(10);
	}
	return -1;
}
static s32 sdio_status(void) { sm->val = 0; if (ios_ioctl_sync(sd_fd, 0x0B, 0, 0, &sm->val, 4) < 0) return -1; return (s32)sm->val; }
static s32 sdio_reset(void) { sm->val = 0; if (ios_ioctl_sync(sd_fd, 4, 0, 0, &sm->val, 4) < 0) return -1; sd_rca = (u16)(sm->val >> 16); return (s32)(sm->val & 0xFFFF); }
static s32 sdio_setclock(u32 c) { sm->val = c; return ios_ioctl_sync(sd_fd, 6, &sm->val, 4, 0, 0); }
static s32 sdio_buswidth_hc(int four)
{
	u32 hc;
	if (sdio_hcr_get(0x28, 1, &hc) < 0) return -1;
	hc &= 0xFF; hc &= ~2u; if (four) hc |= 2;
	return sdio_hcr_set(0x28, 1, hc);
}
static s32 sd_select(void) { return sdio_cmd(7, 3, 2, (u32)sd_rca << 16, 0, 0, 0, 0, 0); }
static s32 sd_deselect(void) { return sdio_cmd(7, 3, 2, 0, 0, 0, 0, 0, 0); }

static int sd_init(void)
{
	s32 st;
	u32 resp[4];
	int tries;
	if (!sm) { dc_flush_range(&sdio_storage, sizeof sdio_storage); sm = (volatile struct sdio_mem *)UNCACHED(&sdio_storage); }
	sd_fd = ios_open_file_rw("/dev/sdio/slot0", 1);
	if (sd_fd < 0) return 0;
	sdio_reset();
	st = sdio_status();
	if (st < 0 || !(st & 1)) return 0;                     /* no card */
	if (!(st & 0x10000)) {
		/* IOS did not initialize this card: do it like libogc */
		ios_close_sync(sd_fd);
		sd_fd = ios_open_file_rw("/dev/sdio/slot0", 1);
		if (sdio_hcr_set(0x2f, 1, 7) < 0 || sdio_hcr_wait(0x2f, 1, 1, 7) < 0) return 0;
		sdio_hcr_set(0x34, 4, 0x13f00c3);
		sdio_hcr_set(0x38, 4, 0x13f00c3);
		sd_sdhc = 1;
		if (sdio_hcr_set(0x29, 1, 0xe) < 0 || sdio_hcr_set(0x29, 1, 0xf) < 0) return 0;
		if (sdio_hcr_set(0x2c, 2, 0) < 0 || sdio_hcr_set(0x2c, 2, 0x101) < 0) return 0;
		if (sdio_hcr_wait(0x2c, 2, 0, 2) < 0 || sdio_hcr_set(0x2c, 2, 0x107) < 0) return 0;
		if (sdio_hcr_set(0x2e, 1, 0x0e) < 0) return 0;
		if (sdio_cmd(0, 0, 0, 0, 0, 0, 0, 0, 0) < 0) return 0;
		if (sdio_cmd(8, 0, 7, 0x1aa, 0, 0, 0, resp, 16) < 0 || (resp[0] & 0xFF) != 0xAA) return 0;
		for (tries = 0; tries < 10; tries++) {
			if (sdio_cmd(0x37, 3, 1, 0, 0, 0, 0, 0, 0) < 0) return 0;
			if (sdio_cmd(0x29, 0, 4, 0x40300000, 0, 0, 0, resp, 16) < 0) return 0;
			if (resp[0] & 0x80000000) break;
			mdelay(10);
		}
		if (tries == 10) return 0;
		sd_sdhc = (resp[0] >> 30) & 1;
		if (sdio_cmd(2, 0, 3, 0, 0, 0, 0, resp, 16) < 0) return 0;
		if (sdio_cmd(3, 0, 6, 0, 0, 0, 0, resp, 16) < 0) return 0;
		sd_rca = (u16)(resp[0] >> 16);
	} else sd_sdhc = (st & 0x100000) ? 1 : 0;
	{
		u32 csd[4];
		int k;
		if (sdio_cmd(9, 3, 3, (u32)sd_rca << 16, 0, 0, 0, csd, 16) < 0) return 0;
		for (k = 0; k < 16; k++) sd_csd[k] = (u8)(csd[k / 4] >> (24 - 8 * (k % 4)));
	}
	if (sd_select() < 0) return 0;
	if (sdio_cmd(0x10, 3, 1, 512, 0, 0, 0, 0, 0) < 0) { sd_deselect(); return 0; }
	if (sdio_cmd(0x37, 3, 1, (u32)sd_rca << 16, 0, 0, 0, 0, 0) < 0 || sdio_cmd(6, 3, 1, 2, 0, 0, 0, 0, 0) < 0 || sdio_buswidth_hc(1) < 0) { sd_deselect(); return 0; }
	sdio_setclock(1);
	sd_deselect();
	sd_ok = 1;
	return 1;
}

/* read sectors into any buffer (through the bounce buffer, 64 sectors at a time) */
static int sd_read(u32 sector, u32 count, void *dst)
{
	u8 *out = dst;
	if (!sd_ok) return 0;
	if (sd_select() < 0) return 0;
	while (count) {
		u32 n = count > 64 ? 64 : count;
		s32 r;
		flush_range((u32)sd_bounce, n * 512);
		inval_range((u32)sd_bounce, n * 512);
		r = sdio_cmd(0x12, 3, 1, sd_sdhc ? sector : sector * 512, n, 512, sd_bounce, 0, 0);
		if (r < 0) { sd_deselect(); return 0; }
		inval_range((u32)sd_bounce, n * 512);
		mcpy(out, sd_bounce, n * 512);
		out += n * 512; sector += n; count -= n;
	}
	sd_deselect();
	return 1;
}

/* ---------------------------------------------------------------------------------------------- */
/* FAT                                                                                            */
/* ---------------------------------------------------------------------------------------------- */
static struct {
	int ok, fat32;
	u32 part, spc, rsv, nfats, fatsz, root_clus, root_sec, root_cnt, data_sec, bps;
} fat;
static u8 fat_sec[512] __attribute__((aligned(32)));
static u32 fat_cached = 0xFFFFFFFF;
static u16 le16p(const u8 *p) { return (u16)(p[0] | (p[1] << 8)); }
static u32 le32p(const u8 *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((u32)p[3] << 24); }

static int fat_mount(void)
{
	u8 *b = fat_sec;
	u32 lba = 0;
	if (!sd_read(0, 1, b)) return 0;
	if (b[510] == 0x55 && b[511] == 0xAA && !(b[0] == 0xEB || b[0] == 0xE9)) {
		int i;
		for (i = 0; i < 4; i++) { u8 t = b[0x1BE + i * 16 + 4]; if (t == 0x0B || t == 0x0C || t == 0x0E || t == 0x06 || t == 0x04) { lba = le32p(b + 0x1BE + i * 16 + 8); break; } }
		if (!sd_read(lba, 1, b)) return 0;
	}
	fat.part = lba;
	fat.bps = le16p(b + 11);
	if (fat.bps != 512) return 0;
	fat.spc = b[13];
	fat.rsv = le16p(b + 14);
	fat.nfats = b[16];
	fat.root_cnt = le16p(b + 17);
	fat.fatsz = le16p(b + 22) ? le16p(b + 22) : le32p(b + 36);
	fat.fat32 = fat.root_cnt == 0;
	fat.root_clus = fat.fat32 ? le32p(b + 44) : 0;
	fat.root_sec = lba + fat.rsv + fat.nfats * fat.fatsz;
	fat.data_sec = fat.root_sec + (fat.root_cnt * 32 + 511) / 512;
	fat.ok = fat.spc != 0;
	fat_cached = 0xFFFFFFFF;
	return fat.ok;
}
static u32 fat_next(u32 clus)
{
	u32 off = fat.fat32 ? clus * 4 : clus * 2, sec = fat.part + fat.rsv + off / 512;
	if (sec != fat_cached) { if (!sd_read(sec, 1, fat_sec)) return 0x0FFFFFFF; fat_cached = sec; }
	if (fat.fat32) return le32p(fat_sec + off % 512) & 0x0FFFFFFF;
	{ u32 v = le16p(fat_sec + off % 512); return v >= 0xFFF8 ? 0x0FFFFFFF : v; }
}
static int fat_eoc(u32 c) { return c < 2 || c >= 0x0FFFFFF8; }
static u32 clus_sec(u32 c) { return fat.data_sec + (c - 2) * fat.spc; }

struct fatfile { u32 first, size, isdir; };

static int ci_eq(const char *a, const char *b, int n)
{
	int i;
	for (i = 0; i < n; i++) {
		char x = a[i], y = b[i];
		if (x >= 'a' && x <= 'z') x -= 32;
		if (y >= 'a' && y <= 'z') y -= 32;
		if (x != y) return 0;
		if (!x) return 1;
	}
	return 1;
}

/* iterate a directory; cb returns 1 to stop */
typedef int (*dir_cb)(const char *name, const u8 *ent, void *ud);
static u8 dir_buf[512] __attribute__((aligned(32)));
static int fat_dir_iter(u32 clus, dir_cb cb, void *ud)
{
	char lfn[260];
	int has_lfn = 0;
	u32 sec_in = 0, nsec, s0;
	int rootfixed = !fat.fat32 && clus == 0;
	nsec = rootfixed ? (fat.root_cnt * 32 + 511) / 512 : fat.spc;
	s0 = rootfixed ? fat.root_sec : clus_sec(clus);
	for (;;) {
		u32 i;
		if (sec_in >= nsec) {
			if (rootfixed) return 0;
			clus = fat_next(clus);
			if (fat_eoc(clus)) return 0;
			s0 = clus_sec(clus); sec_in = 0;
		}
		if (!sd_read(s0 + sec_in, 1, dir_buf)) return 0;
		sec_in++;
		for (i = 0; i < 512; i += 32) {
			u8 *e = dir_buf + i;
			if (e[0] == 0) return 0;
			if (e[0] == 0xE5) { has_lfn = 0; continue; }
			if (e[11] == 0x0F) {
				int seq = (e[0] & 0x1F) - 1, k;
				static const u8 pos[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
				if (e[0] & 0x40) { mset(lfn, 0, sizeof lfn); has_lfn = 1; }
				for (k = 0; k < 13 && seq * 13 + k < 255; k++) {
					u16 ch = le16p(e + pos[k]);
					if (ch == 0 || ch == 0xFFFF) break;
					lfn[seq * 13 + k] = ch < 128 ? (char)ch : '?';
				}
				continue;
			}
			if (e[11] & 0x08) { has_lfn = 0; continue; }     /* volume label */
			{
				char sn[13];
				int k, n = 0;
				const char *name;
				if (!has_lfn) {
					for (k = 0; k < 8 && e[k] != ' '; k++) sn[n++] = (char)e[k];
					if (e[8] != ' ') { sn[n++] = '.'; for (k = 8; k < 11 && e[k] != ' '; k++) sn[n++] = (char)e[k]; }
					sn[n] = 0;
					name = sn;
				} else name = lfn;
				if (cb(name, e, ud)) return 1;
				has_lfn = 0;
			}
		}
	}
}
struct find_ud { const char *want; int len; struct fatfile *out; };
static int find_cb(const char *name, const u8 *e, void *ud)
{
	struct find_ud *f = ud;
	if ((int)slen(name) != f->len || !ci_eq(name, f->want, f->len)) return 0;
	f->out->first = le16p(e + 26) | ((u32)le16p(e + 20) << 16);
	f->out->size = le32p(e + 28);
	f->out->isdir = (e[11] & 0x10) != 0;
	return 1;
}
/* path like "wiiu/menu/content/Common/Package/Men.pack" (no leading device) */
static int fat_lookup(const char *path, struct fatfile *out)
{
	u32 dir = fat.fat32 ? fat.root_clus : 0;
	if (!fat.ok) return 0;
	out->first = dir; out->size = 0; out->isdir = 1;
	while (*path == '/') path++;
	while (*path) {
		struct find_ud f;
		int n = 0;
		while (path[n] && path[n] != '/') n++;
		f.want = path; f.len = n; f.out = out;
		if (!out->isdir || !fat_dir_iter(out->first, find_cb, &f)) return 0;
		path += n;
		while (*path == '/') path++;
	}
	return 1;
}
/* read [off, off+len) of a file; remembers the last cluster position to keep sequential reads fast */
static int fat_read(struct fatfile *f, u32 off, u32 len, u8 *dst, u32 *cache_clus, u32 *cache_idx)
{
	static u8 tmp[512] __attribute__((aligned(32)));
	u32 cbytes = fat.spc * 512, ti, idx, c, done = 0;
	if (off >= f->size) return 0;
	if (off + len > f->size) len = f->size - off;
	ti = off / cbytes;
	if (*cache_clus && *cache_idx <= ti) { c = *cache_clus; idx = *cache_idx; }
	else { c = f->first; idx = 0; }
	while (idx < ti) { c = fat_next(c); idx++; if (fat_eoc(c)) return 0; }
	*cache_clus = c; *cache_idx = idx;
	off %= cbytes;
	while (done < len) {
		u32 sec = off / 512, so = off % 512;
		if (so == 0 && len - done >= 512) {
			u32 nsec = (len - done) / 512;
			if (nsec > fat.spc - sec) nsec = fat.spc - sec;
			if (!sd_read(clus_sec(c) + sec, nsec, dst + done)) return (int)done;
			done += nsec * 512; off += nsec * 512;
		} else {
			u32 n = 512 - so;
			if (n > len - done) n = len - done;
			if (!sd_read(clus_sec(c) + sec, 1, tmp)) return (int)done;
			mcpy(dst + done, tmp + so, n);
			done += n; off += n;
		}
		if (off >= cbytes && done < len) {
			c = fat_next(c); off = 0;
			if (fat_eoc(c)) break;
			idx++;
			*cache_clus = c; *cache_idx = idx;
		}
	}
	return (int)done;
}
