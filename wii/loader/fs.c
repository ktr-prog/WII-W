/*
 * Cafe OS FS (coreinit FSxxx) on the Wii. Menu paths are mapped onto the SD card:
 *   /vol/content/...            -> sd:/wiiu/menu/content/...
 *   /vol/code/..., /vol/meta/.. -> sd:/wiiu/menu/code/..., meta/...
 *   /vol/storage_mlc01/...      -> sd:/wiiu/mlc01/...
 * In the PC harness (sim) the same paths are served from the dump on the host.
 * Read-only for now. Included from rt.c.
 */
#define FS_OK 0
#define FS_END (-2)
#define FS_NOT_FOUND (-6)
#define FS_PERMISSION (-10)

struct fh { int used, isdir; struct fatfile f; u32 pos, cclus, cidx; char path[200]; u32 dirpos; int ram; };

/* RAM files: anything the menu writes (save data, Mii database) lives in memory for the session.
   They shadow SD files of the same path. */
struct ramf { int used; char path[200]; u8 *data; u32 size, cap; };
#define MAXRAMF 24
static struct ramf ramfs[MAXRAMF];
static struct ramf *ramf_find(const char *mp)
{
	int i;
	for (i = 0; i < MAXRAMF; i++) if (ramfs[i].used && !scmp(ramfs[i].path, mp)) return &ramfs[i];
	return 0;
}
static struct ramf *ramf_create(const char *mp)
{
	int i;
	struct ramf *r = ramf_find(mp);
	if (r) return r;
	for (i = 0; i < MAXRAMF; i++) if (!ramfs[i].used) break;
	if (i == MAXRAMF) return 0;
	r = &ramfs[i];
	mset(r, 0, sizeof *r);
	r->used = 1;
	{ int k; for (k = 0; mp[k] && k < 199; k++) r->path[k] = mp[k]; r->path[k] = 0; }
	return r;
}
static int ramf_reserve(struct ramf *r, u32 need)
{
	u8 *n;
	u32 cap;
	if (need <= r->cap) return 1;
	cap = need < 0x1000 ? 0x1000 : need + need / 2;
	n = (u8 *)exph_alloc(heap_rt, cap, 32);
	if (!n) return 0;
	if (r->data) { mcpy(n, r->data, r->size); exph_free(heap_rt, r->data); }
	r->data = n; r->cap = cap;
	return 1;
}
#define MAXFH 32
static struct fh fhs[MAXFH];
static char fs_cwd[128] = "/vol/content";
static int fs_ready;

/* ---- sim backend: the PC harness answers requests written to 0x80003C00 ---- */
struct simreq { u32 op, off, len, dst; char path[240]; s32 res; u32 size, isdir; };
#define SIMREQ ((volatile struct simreq *)0x80003C00)
static s32 sim_call(u32 op, const char *path, u32 off, u32 len, u32 dst, u32 *size, u32 *isdir)
{
	int k;
	SIMREQ->op = op; SIMREQ->off = off; SIMREQ->len = len; SIMREQ->dst = dst;
	for (k = 0; k < 239 && path[k]; k++) SIMREQ->path[k] = path[k];
	SIMREQ->path[k] = 0;
	*(volatile u32 *)0x80003EF8 = 1;                     /* trigger */
	if (size) *size = SIMREQ->size;
	if (isdir) *isdir = SIMREQ->isdir;
	return SIMREQ->res;
}

static u32 cafe_language(void);
/* message archives: only the selected language is loaded in full, the others get a stub
   (same files, no messages) - saves about 12 MB */
static const char *lang_dir(u32 l)
{
	static const char *n[] = { "JpJapanese", "EuEnglish", "EuFrench", "EuGerman", "EuItalian", "EuSpanish",
		"ChSimpChinese", "KrKorean", "EuDutch", "EuPortuguese", "EuRussian", "TwTradChinese" };
	return l < 12 ? n[l] : "EuGerman";
}
static void msg_redirect(char *out, int max)
{
	const char *pre = "wiiu/menu/content/";
	int pl = slen(pre), k, e;
	if (!ci_eq(out, pre, pl) || !ci_eq(out + pl, "Eu", 2)) return;
	for (e = pl; out[e] && out[e] != '/'; e++) ;
	if (!ci_eq(out + e, "/Message/AllMessage.szs", 23) || out[e + 23]) return;
	{
		const char *want = lang_dir(cafe_language());
		int wl = slen(want);
		if (e - pl == wl && ci_eq(out + pl, want, wl)) return;
	}
	{
		const char *stub = "wiiu/menu/content/Common/Message/AllMessageStub.szs";
		for (k = 0; stub[k] && k < max - 1; k++) out[k] = stub[k];
		out[k] = 0;
	}
}

static int map_path(const char *in, char *out, int max)
{
	char full[256];
	const char *p;
	int n = 0;
	if (in[0] != '/') {                                   /* relative to the current directory */
		const char *c = fs_cwd;
		while (*c && n < 200) full[n++] = *c++;
		if (n && full[n - 1] != '/') full[n++] = '/';
	}
	for (p = in; *p && n < 250; p++) full[n++] = *p;
	full[n] = 0;
	{
		static const struct { const char *from, *to; } m[] = {
			{ "/vol/content", "wiiu/menu/content" }, { "/vol/code", "wiiu/menu/code" }, { "/vol/meta", "wiiu/menu/meta" },
			{ "/vol/storage_mlc01", "wiiu/mlc01" }, { "/vol/storage_hfiomlc01", "wiiu/mlc01" },
		};
		int i;
		for (i = 0; i < 5; i++) {
			int l = slen(m[i].from);
			if (ci_eq(full, m[i].from, l) && (full[l] == '/' || full[l] == 0)) {
				int o = 0;
				const char *t = m[i].to;
				while (*t && o < max - 1) out[o++] = *t++;
				p = full + l;
				while (*p && o < max - 1) out[o++] = *p++;
				out[o] = 0;
				msg_redirect(out, max);
				return 1;
			}
		}
	}
	return 0;
}

static int fs_mount_sd(void)
{
	if (fs_ready) return fs_ready > 0;
	if (sim) { fs_ready = 1; return 1; }
	if (!sd_init()) { LOG("!! SD card not found"); fs_ready = -1; return 0; }
	if (!fat_mount()) { LOG("!! SD card: no FAT16/FAT32 partition"); fs_ready = -1; return 0; }
	LOG(fat.fat32 ? "SD card: FAT32 mounted" : "SD card: FAT16 mounted");
	fs_ready = 1;
	return 1;
}

static s32 fs_stat_path(const char *mpath, u32 *size, u32 *isdir, struct fatfile *ff)
{
	if (sim) return sim_call(0, mpath, 0, 0, 0, size, isdir);
	if (!fat_lookup(mpath, ff)) return FS_NOT_FOUND;
	*size = ff->size; *isdir = ff->isdir;
	return FS_OK;
}

static void fill_stat(u32 *st, u32 size, u32 isdir)
{
	mset(st, 0, 0x64);
	st[0] = isdir ? 0x80000000 : 0x01000000;
	st[1] = 0x666;
	st[4] = size;
}

static s32 fs_open(const char *path, s32 *handle, int dir)
{
	char mp[240];
	int i;
	u32 size, isdir;
	struct fatfile ff;
	if (!fs_mount_sd()) return FS_NOT_FOUND;
	if (!map_path(path, mp, sizeof mp)) { logf_("FS: no mapping for ", path, 0, 0, 0); return FS_NOT_FOUND; }
	if (!dir) {
		struct ramf *r = ramf_find(mp);
		if (r) {
			for (i = 0; i < MAXFH; i++) if (!fhs[i].used) break;
			if (i == MAXFH) return -3;
			mset(&fhs[i], 0, sizeof fhs[i]);
			fhs[i].used = 1; fhs[i].ram = (int)(r - ramfs) + 1; fhs[i].f.size = r->size;
			scpy(fhs[i].path, mp, sizeof fhs[i].path);
			*handle = i + 1;
			return FS_OK;
		}
	}
	if (fs_stat_path(mp, &size, &isdir, &ff) != FS_OK || (int)isdir != dir) { logf_("FS: not found ", mp, 0, 0, 0); return FS_NOT_FOUND; }
	for (i = 0; i < MAXFH; i++) if (!fhs[i].used) break;
	if (i == MAXFH) return -3;
	mset(&fhs[i], 0, sizeof fhs[i]);
	fhs[i].used = 1; fhs[i].isdir = isdir; fhs[i].f = ff; fhs[i].f.size = size;
	scpy(fhs[i].path, mp, sizeof fhs[i].path);
	*handle = i + 1;
	logf_(dir ? "FS: opendir " : "FS: open ", mp, 0, size, 2);
	return FS_OK;
}
static struct fh *fh_of(u32 h) { return (h >= 1 && h <= MAXFH && fhs[h - 1].used) ? &fhs[h - 1] : 0; }

static s32 fs_read(struct fh *h, u32 pos, u32 len, u8 *dst)
{
	if (h->ram) {
		struct ramf *r = &ramfs[h->ram - 1];
		if (pos >= r->size) return 0;
		if (pos + len > r->size) len = r->size - pos;
		mcpy(dst, r->data + pos, len);
		return (s32)len;
	}
	if (pos >= h->f.size) return 0;
	if (pos + len > h->f.size) len = h->f.size - pos;
	if (sim) { s32 r = sim_call(1, h->path, pos, len, (u32)dst, 0, 0); return r; }
	return fat_read(&h->f, pos, len, dst, &h->cclus, &h->cidx);
}

/* async helper: FSAsyncParams { callback, context, ioMsgQueue } */
static void fs_async_done(u32 client, u32 block, s32 status, u32 params)
{
	u32 *ap = (u32 *)params;
	if (!ap) return;
	if (ap[0]) call_menu(ap[0], client, block, (u32)status, ap[1], 0, 0);
}

H(FSInit) { UNUSED; return 0; }
H(FSShutdown) { UNUSED; return 0; }
H(FSAddClient) { UNUSED; return R(0); }
H(FSAddClientEx) { UNUSED; return R(0); }
H(FSDelClient) { UNUSED; return R(0); }
H(FSInitCmdBlock) { UNUSED; if (a[0]) mset((void *)a[0], 0, 0xA80); return 0; }
H(FSSetStateChangeNotification) { UNUSED; return 0; }
H(FSGetLastError) { UNUSED; return R(0); }
H(FSGetLastErrorCodeForViewer) { UNUSED; return R(0); }
H(FSGetVolumeState) { UNUSED; return R(1); }
H(FSCancelAllCommands) { UNUSED; return 0; }
static int act_ffl_odb(u8 *db);
H(FSOpenFile)
{
	/* (client, block, path, mode, *handle, errMask) */
	const char *mode = (const char *)a[3];
	UNUSED;
	{	/* the Wii U Mii database: made from the Wii's Mii database on first use */
		static int odb_done;
		const char *pa = (const char *)a[2];
		u32 l = pa ? slen(pa) : 0;
		if (!odb_done && l >= 11 && scmp(pa + l - 11, "FFL_ODB.dat") == 0) {
			char mp[240];
			odb_done = 1;
			if (map_path(pa, mp, sizeof mp) && !ramf_find(mp)) {
				struct ramf *r = ramf_create(mp);
				if (r && ramf_reserve(r, 0x43840)) { if (act_ffl_odb(r->data)) r->size = 0x43840; }
			}
		}
	}
	if (mode && (mode[0] == 'w' || mode[0] == 'a' || (mode[0] && mode[1] == '+'))) {
		char mp[240];
		struct ramf *r;
		s32 hd, res;
		if (!map_path((const char *)a[2], mp, sizeof mp)) return R(FS_NOT_FOUND);
		r = ramf_find(mp);
		if (!r) {                                         /* first write: start from the SD copy, if any */
			r = ramf_create(mp);
			if (!r) return R(-3);
			if (mode[0] != 'w') {
				u32 size, isdir;
				struct fatfile ff;
				if (fs_stat_path(mp, &size, &isdir, &ff) == FS_OK && !isdir && ramf_reserve(r, size)) {
					struct fh tmp;
					mset(&tmp, 0, sizeof tmp); tmp.f = ff; tmp.f.size = size; scpy(tmp.path, mp, sizeof tmp.path);
					if (fs_read(&tmp, 0, size, r->data) == (s32)size) r->size = size;
				}
			}
			logf_("FS: RAM file ", mp, 0, r->size, 2);
		}
		if (mode[0] == 'w') r->size = 0;
		res = fs_open((const char *)a[2], &hd, 0);
		if (res != FS_OK) return R(res);
		if (mode[0] == 'a') fh_of((u32)hd)->pos = r->size;
		*(s32 *)a[4] = hd;
		return R(FS_OK);
	}
	if (sim && *(volatile u32 *)0x80003F40) {           /* harness OPENBT=<substring>: who opens it */
		const char *pat = (const char *)0x80003F40, *q = (const char *)a[2];
		int i, j, hit = 0;
		for (i = 0; q[i] && !hit; i++) { for (j = 0; pat[j] && q[i + j] == pat[j]; j++) continue; if (!pat[j]) hit = 1; }
		if (hit) {
			u32 sp = (u32)stk - 8, k;
			logf_("OPENBT lr", 0, 0, stk[-1], 1);
			for (k = 0; k < 26 && sp >= 0x80000000u && sp < 0xA0000000u; k++) { sp = *(u32 *)sp; if (sp < 0x80000000u || sp >= 0xA0000000u) break; logf_("   bt", 0, 0, *(u32 *)(sp + 4), 1); }
		}
	}
	return R(fs_open((const char *)a[2], (s32 *)a[4], 0));
}
H(FSCloseFile) { struct fh *h = fh_of(a[2]); UNUSED; if (h) h->used = 0; return R(FS_OK); }
H(FSGetStatFile) { struct fh *h = fh_of(a[2]); UNUSED; if (!h) return R(FS_NOT_FOUND); fill_stat((u32 *)a[3], h->f.size, h->isdir); return R(FS_OK); }
H(FSReadFile)
{
	/* (client, block, buf, size, count, handle, flag, errMask) -> count read */
	struct fh *h = fh_of(a[5]);
	s32 n;
	UNUSED;
	if (!h) return R(-17);
	n = fs_read(h, h->pos, a[3] * a[4], (u8 *)a[2]);
	if (n < 0) return R(-17);
	h->pos += (u32)n;
	return R(a[3] ? (u32)n / a[3] : 0);
}
H(FSReadFileWithPos)
{
	/* (client, block, buf, size, count, pos, handle, flag, errMask) - 9 args: errMask on the stack */
	struct fh *h = fh_of(a[6]);
	s32 n;
	UNUSED;
	if (!h) return R(-17);
	n = fs_read(h, a[5], a[3] * a[4], (u8 *)a[2]);
	if (n < 0) return R(-17);
	h->pos = a[5] + (u32)n;
	return R(a[3] ? (u32)n / a[3] : 0);
}
H(FSSetPosFile) { struct fh *h = fh_of(a[2]); UNUSED; if (!h) return R(FS_NOT_FOUND); h->pos = a[3]; return R(FS_OK); }
H(FSGetStat)
{
	char mp[240];
	u32 size, isdir;
	struct fatfile ff;
	UNUSED;
	if (!fs_mount_sd()) return R(FS_NOT_FOUND);
	if (!map_path((const char *)a[2], mp, sizeof mp)) { logf_("FS: stat, no mapping for ", (const char *)a[2], 0, 0, 0); return R(FS_NOT_FOUND); }
	{ struct ramf *r = ramf_find(mp); if (r) { fill_stat((u32 *)a[3], r->size, 0); return R(FS_OK); } }
	if (fs_stat_path(mp, &size, &isdir, &ff) != FS_OK) { logf_("FS: stat missing ", mp, 0, 0, 0); return R(FS_NOT_FOUND); }
	fill_stat((u32 *)a[3], size, isdir);
	return R(FS_OK);
}
H(FSGetStatAsync)
{
	s32 r = (s32)(h_FSGetStat(a, f, stk) >> 32);
	fs_async_done(a[0], a[1], r, a[5]);
	return R(FS_OK);
}
H(FSOpenDir) { UNUSED; return R(fs_open((const char *)a[2], (s32 *)a[3], 1)); }
H(FSCloseDir) { struct fh *h = fh_of(a[2]); UNUSED; if (h) h->used = 0; return R(FS_OK); }
struct rd_ud { u32 want, n; u32 *entry; int found; };
static int readdir_cb(const char *name, const u8 *e, void *ud)
{
	struct rd_ud *r = ud;
	if (name[0] == '.' && (!name[1] || (name[1] == '.' && !name[2]))) return 0;
	if (r->n++ < r->want) return 0;
	fill_stat(r->entry, le32p(e + 28), (e[11] & 0x10) != 0);
	scpy((char *)(r->entry + 0x19), name, 256);
	r->found = 1;
	return 1;
}
H(FSReadDir)
{
	/* (client, block, handle, *FSDirectoryEntry, errMask): stat (0x64) + name[256] */
	struct fh *h = fh_of(a[2]);
	struct rd_ud r;
	UNUSED;
	if (!h || !h->isdir) return R(FS_NOT_FOUND);
	if (sim) {
		u32 size, isdir;
		s32 res = sim_call(2, h->path, h->dirpos, 0, a[3] + 0x64, &size, &isdir);
		if (res) return R(FS_END);
		fill_stat((u32 *)a[3], size, isdir);
		h->dirpos++;
		return R(FS_OK);
	}
	r.want = h->dirpos; r.n = 0; r.entry = (u32 *)a[3]; r.found = 0;
	fat_dir_iter(h->f.first, readdir_cb, &r);
	if (!r.found) return R(FS_END);
	h->dirpos++;
	return R(FS_OK);
}
H(FSChangeDir) { UNUSED; scpy(fs_cwd, (const char *)a[2], sizeof fs_cwd); return R(FS_OK); }
H(FSGetCwd) { UNUSED; scpy((char *)a[2], fs_cwd, a[3]); return R(FS_OK); }
H(FSGetFreeSpaceSize) { UNUSED; if (a[3]) { ((u32 *)a[3])[0] = 0; ((u32 *)a[3])[1] = 0x10000000; } return R(FS_OK); }
H(FSGetFreeSpaceSizeAsync) { UNUSED; if (a[3]) { ((u32 *)a[3])[0] = 0; ((u32 *)a[3])[1] = 0x10000000; } fs_async_done(a[0], a[1], FS_OK, a[5]); return R(FS_OK); }
static s32 fs_write(struct fh *h, u32 pos, u32 len, const u8 *src)
{
	struct ramf *r;
	if (!h || !h->ram) return FS_PERMISSION;
	r = &ramfs[h->ram - 1];
	if (!ramf_reserve(r, pos + len)) return -12;            /* storage full */
	if (pos > r->size) mset(r->data + r->size, 0, pos - r->size);
	mcpy(r->data + pos, src, len);
	if (pos + len > r->size) r->size = pos + len;
	h->f.size = r->size;
	return (s32)len;
}
/* (client, block, buf, size, count, handle, flag, errMask) */
H(FSWriteFile)
{
	struct fh *h = fh_of(a[5]);
	s32 n;
	UNUSED;
	if (!h) return R(-17);
	n = fs_write(h, h->pos, a[3] * a[4], (const u8 *)a[2]);
	if (n < 0) return R(n);
	h->pos += (u32)n;
	return R(a[3] ? (u32)n / a[3] : 0);
}
/* (client, block, buf, size, count, pos, handle, flag, errMask) */
H(FSWriteFileWithPos)
{
	struct fh *h = fh_of(a[6]);
	s32 n;
	UNUSED;
	if (!h) return R(-17);
	n = fs_write(h, a[5], a[3] * a[4], (const u8 *)a[2]);
	if (n < 0) return R(n);
	h->pos = a[5] + (u32)n;
	return R(a[3] ? (u32)n / a[3] : 0);
}
H(FSTruncateFile)
{
	struct fh *h = fh_of(a[2]);
	UNUSED;
	if (!h || !h->ram) return R(FS_PERMISSION);
	if (h->pos < ramfs[h->ram - 1].size) ramfs[h->ram - 1].size = h->pos;
	h->f.size = ramfs[h->ram - 1].size;
	return R(FS_OK);
}
H(FSMakeDir) { UNUSED; return R(FS_OK); }
H(FSRemove)
{
	char mp[240];
	struct ramf *r;
	UNUSED;
	if (!map_path((const char *)a[2], mp, sizeof mp)) return R(FS_NOT_FOUND);
	r = ramf_find(mp);
	if (!r) return R(FS_NOT_FOUND);
	if (r->data) exph_free(heap_rt, r->data);
	r->used = 0;
	return R(FS_OK);
}
H(FSRename)
{
	char a1[240], a2[240];
	struct ramf *r;
	UNUSED;
	if (!map_path((const char *)a[2], a1, sizeof a1) || !map_path((const char *)a[3], a2, sizeof a2)) return R(FS_NOT_FOUND);
	r = ramf_find(a1);
	if (!r) return R(FS_NOT_FOUND);
	{ struct ramf *o = ramf_find(a2); if (o && o != r) { if (o->data) exph_free(heap_rt, o->data); o->used = 0; } }
	scpy(r->path, a2, sizeof r->path);
	return R(FS_OK);
}
H(FSFlushQuota) { UNUSED; return R(FS_OK); }
H(FSBindMount) { UNUSED; return R(FS_OK); }
H(FSBindUnmount) { UNUSED; return R(FS_OK); }

#define FE(n) { #n, h_##n }
static const struct hentry fs_table[] = {
	FE(FSWriteFileWithPos), FE(FSTruncateFile), FE(FSMakeDir), FE(FSRemove), FE(FSRename),
	FE(FSInit), FE(FSShutdown), FE(FSAddClient), FE(FSAddClientEx), FE(FSDelClient), FE(FSInitCmdBlock),
	FE(FSSetStateChangeNotification), FE(FSGetLastError), FE(FSGetLastErrorCodeForViewer), FE(FSGetVolumeState),
	FE(FSCancelAllCommands), FE(FSOpenFile), FE(FSCloseFile), FE(FSGetStatFile), FE(FSReadFile), FE(FSReadFileWithPos),
	FE(FSSetPosFile), FE(FSGetStat), FE(FSGetStatAsync), FE(FSOpenDir), FE(FSCloseDir), FE(FSReadDir), FE(FSChangeDir),
	FE(FSGetCwd), FE(FSGetFreeSpaceSize), FE(FSGetFreeSpaceSizeAsync), FE(FSWriteFile), FE(FSFlushQuota),
	FE(FSBindMount), FE(FSBindUnmount),
};
