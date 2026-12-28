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

struct fh { int used, isdir; struct fatfile f; u32 pos, cclus, cidx; char path[200]; u32 dirpos; };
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
			{ "/vol/storage_mlc01", "wiiu/mlc01" },
		};
		int i;
		for (i = 0; i < 4; i++) {
			int l = slen(m[i].from);
			if (ci_eq(full, m[i].from, l) && (full[l] == '/' || full[l] == 0)) {
				int o = 0;
				const char *t = m[i].to;
				while (*t && o < max - 1) out[o++] = *t++;
				p = full + l;
				while (*p && o < max - 1) out[o++] = *p++;
				out[o] = 0;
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
H(FSOpenFile)
{
	/* (client, block, path, mode, *handle, errMask) */
	const char *mode = (const char *)a[3];
	UNUSED;
	if (mode && (mode[0] == 'w' || mode[0] == 'a' || (mode[0] && mode[1] == '+'))) { logf_("FS: write refused ", (const char *)a[2], 0, 0, 0); return R(FS_PERMISSION); }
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
	if (!fs_mount_sd() || !map_path((const char *)a[2], mp, sizeof mp)) return R(FS_NOT_FOUND);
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
H(FSWriteFile) { UNUSED; return R(FS_PERMISSION); }
H(FSFlushQuota) { UNUSED; return R(FS_OK); }
H(FSBindMount) { UNUSED; return R(FS_OK); }
H(FSBindUnmount) { UNUSED; return R(FS_OK); }

#define FE(n) { #n, h_##n }
static const struct hentry fs_table[] = {
	FE(FSInit), FE(FSShutdown), FE(FSAddClient), FE(FSAddClientEx), FE(FSDelClient), FE(FSInitCmdBlock),
	FE(FSSetStateChangeNotification), FE(FSGetLastError), FE(FSGetLastErrorCodeForViewer), FE(FSGetVolumeState),
	FE(FSCancelAllCommands), FE(FSOpenFile), FE(FSCloseFile), FE(FSGetStatFile), FE(FSReadFile), FE(FSReadFileWithPos),
	FE(FSSetPosFile), FE(FSGetStat), FE(FSGetStatAsync), FE(FSOpenDir), FE(FSCloseDir), FE(FSReadDir), FE(FSChangeDir),
	FE(FSGetCwd), FE(FSGetFreeSpaceSize), FE(FSGetFreeSpaceSizeAsync), FE(FSWriteFile), FE(FSFlushQuota),
	FE(FSBindMount), FE(FSBindUnmount),
};
