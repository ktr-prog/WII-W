/*
 * System settings the menu asks Cafe OS for: user config (UC*), product settings (MCP_*).
 * Language and region come from the Wii's own SYSCONF on the NAND. Included from rt.c.
 */

/* ---- IOS read ---- */
static s32 ios_read_sync(s32 fd, void *buf, u32 len)
{
	req_clear(SLOT_SYNC);
	M->s[SLOT_SYNC].req.cmd = 3;                     /* IOS_READ */
	M->s[SLOT_SYNC].req.fd = (u32)fd;
	M->s[SLOT_SYNC].req.arg[0] = PHYS(buf);
	M->s[SLOT_SYNC].req.arg[1] = len;
	dc_flush_range(buf, len);
	if (ipc_send(SLOT_SYNC)) return -1000;
	{
		s32 r = ipc_wait(SLOT_SYNC, 2000);
		inval_range((u32)buf, len);
		return r;
	}
}

/* ---- Wii SYSCONF ---- */
static u8 sysconf[0x4000] __attribute__((aligned(32)));
static int sysconf_ok;

static void sysconf_load(void)
{
	s32 fd;
	if (sysconf_ok || sim) return;
	fd = ios_open_file_rw("/shared2/sys/SYSCONF", 1);
	if (fd < 0) { sysconf_ok = -1; return; }
	sysconf_ok = ios_read_sync(fd, sysconf, sizeof sysconf) == (s32)sizeof sysconf && sysconf[0] == 'S' && sysconf[1] == 'C' ? 1 : -1;
	ios_close_sync(fd);
}

/* first data byte of a SYSCONF item (byte/short/long items), or -1 */
static int sysconf_byte(const char *name)
{
	int cnt, i, nl = 0;
	sysconf_load();
	if (sysconf_ok != 1) return -1;
	while (name[nl]) nl++;
	cnt = (sysconf[4] << 8) | sysconf[5];
	for (i = 0; i < cnt && i < 0x400; i++) {
		int off = (sysconf[6 + 2 * i] << 8) | sysconf[7 + 2 * i];
		int l, k;
		if (off <= 0 || off >= (int)sizeof sysconf - 0x40) continue;
		l = (sysconf[off] & 0x1F) + 1;
		if (l != nl) continue;
		for (k = 0; k < l && sysconf[off + 1 + k] == (u8)name[k]; k++) ;
		if (k == l) return sysconf[off + 1 + l];
	}
	return -1;
}

/* Wii language -> Cafe language (Cafe: 0 JA 1 EN 2 FR 3 DE 4 IT 5 ES 6 ZH 7 KO 8 NL 9 PT 10 RU 11 TW) */
static u32 cafe_language(void)
{
	static const u8 map[] = { 0, 1, 3, 2, 5, 4, 8, 6, 6, 7 };
	int l = sysconf_byte("IPL.LNG");
	return l >= 0 && l < (int)sizeof map ? map[l] : 3;
}

/* product area bit: 1 JPN, 2 USA, 4 EUR (from the Wii's region in SYSCONF IPL.SADR is not needed:
   the menu's own region is EUR in this dump) */
static u32 cafe_region(void) { return 4; }

/* ---- UC (user config) ---- */
struct ucitem { const char *name; u32 value; };
static u32 uc_lookup(const char *n, int *found)
{
	static const struct ucitem items[] = {
		{ "cafe.cntry_reg", 0x4E },            /* Germany */
		{ "cafe.eco", 0 },
		{ "cafe.version", 0x8 },
		{ "cafe.initial_launch", 2 },          /* setup done */
		{ "cafe.eula_agree", 1 },
		{ "cafe.eula_version", 0x100 },
		{ "parent.enable", 0 },
		{ "parent.rating_flag", 0 },
		{ "p_acct1.enable", 0 },
		{ "wii_acct.parent.enable", 0 },
		{ "spotpass.enable", 0 },
		{ "spotpass.auto_dl_app", 0 },
		{ "spotpass.upload_console_info1", 0 },
		{ "spotpass.upload_console_info2", 0 },
		{ "tvremo.tv_maker", 0 },
		{ "tvremo.drc_disp", 0 },
		{ "avm_cec.tv_first", 0 },
		{ "avmflg.tv_check", 0 },
		{ "avm_cec.enable", 0 },
		{ "btStd.mode", 0 },
	};
	unsigned k;
	if (!scmp(n, "cafe.language")) { *found = 1; return cafe_language(); }
	for (k = 0; k < sizeof items / sizeof items[0]; k++)
		if (!scmp(n, items[k].name)) { *found = 1; return items[k].value; }
	*found = 0;
	return 0;
}

H(UCOpen) { UNUSED; return R(1); }
H(UCClose) { UNUSED; return R(0); }

/* UCSysConfig: name[64], access, dataType, error, dataSize, data (0x54 bytes) */
H(UCReadSysConfig)
{
	u32 cnt = a[1], i;
	u8 *s = (u8 *)a[2];
	UNUSED;
	for (i = 0; i < cnt && s; i++, s += 0x54) {
		u32 *w = (u32 *)(s + 64);
		u32 type = w[1], size = w[3];
		u8 *d = (u8 *)w[4];
		int found;
		u32 v = uc_lookup((const char *)s, &found);
		w[2] = 0;
		if (!d || !size) continue;
		mset(d, 0, size);
		if (type == 1 || size == 1) d[0] = (u8)v;
		else if (type == 2 || size == 2) *(u16 *)d = (u16)v;
		else if (size >= 4 && type != 7 && type != 8) *(u32 *)d = v;
		if (!found) logf_("UC read (default 0) ", (const char *)s, 0, size, 2);
	}
	return R(0);
}
H(UCWriteSysConfig) { UNUSED; return R(0); }
H(UCDeleteSysConfig) { UNUSED; return R(0); }

/* ---- MCP ---- */
H(MCP_Open) { UNUSED; return R(1); }
H(MCP_Close) { UNUSED; return R(0); }

/* MCPSysProdSettings (0x46 bytes): product_area @0, eeprom_version @4, game_region @8,
   ntsc_pal[5] @0x10, code_id[3] @0x15, serial_id[12] @0x18, model_number[16] @0x24 */
H(MCP_GetSysProdSettings)
{
	u8 *p = (u8 *)a[1];
	UNUSED;
	if (!p) return R(-1);
	mset(p, 0, 0x46);
	*(u32 *)(p + 0) = cafe_region();
	*(u16 *)(p + 4) = 1;
	*(u32 *)(p + 8) = cafe_region();
	mcpy(p + 0x10, "PAL", 4);
	mcpy(p + 0x15, "FEH", 3);
	mcpy(p + 0x18, "000000000", 10);
	mcpy(p + 0x24, "WUP-101(03)", 12);
	return R(0);
}

/* ---- SAVE: shared data titles (FFL Mii resources live in 0005001B-10056000) ---- */
static u64 save_path(u32 *a, const char *mid)
{
	char *o = (char *)a[3], b[256], *p;
	u32 n = a[4], k;
	p = fmt_str(b, "/vol/storage_mlc01/sys/");
	p = fmt_str(p, mid);
	p = fmt_hex(p, a[0], 8); *p++ = '/';
	p = fmt_hex(p, a[1], 8);
	p = fmt_str(p, mid[0] == 't' ? "/content/" : "/user/common/");
	p = fmt_str(p, a[2] ? (const char *)a[2] : "");
	*p = 0;
	if (!o || !n) return R(-1);
	for (k = 0; k + 1 < n && b[k]; k++) o[k] = b[k];
	o[k] = 0;
	return R(0);
}
/* (u64 titleId in r3:r4, dir, buf, size) */
H(SAVEGetSharedDataTitlePath) { UNUSED; return save_path(a, "title/"); }
H(SAVEGetSharedSaveDataPath) { UNUSED; return save_path(a, "save/"); }

/* ---- shared fonts: OSGetSharedData(type, flags, *ptr, *size). Every type gets CafeStd.ttf,
   the Latin font (the Chinese/Korean/Taiwanese fonts would not fit and are not needed). ---- */
static u32 font_ptr, font_size;
H(OSGetSharedData)
{
	UNUSED;
	if (!font_ptr) {
		s32 h;
		if (fs_open("/vol/storage_mlc01/sys/title/0005001B/10042400/content/CafeStd.ttf", &h, 0) == FS_OK) {
			struct fh *fh = fh_of((u32)h);
			u32 n = fh->f.size;
			u8 *p = (u8 *)exph_alloc(heap_rt1, n, 0x100);
			if (p && fs_read(fh, 0, n, p) == (s32)n) { font_ptr = (u32)p; font_size = n; flush_range((u32)p, n); }
			fh->used = 0;
		}
		if (!font_ptr) { LOG("!! shared font CafeStd.ttf missing"); return R(0); }
		logf_("shared font loaded, bytes", 0, 0, font_size, 2);
	}
	if (a[2]) *(u32 *)a[2] = font_ptr;
	if (a[3]) *(u32 *)a[3] = font_size;
	return R(1);
}

/* ---- locked cache (LC*): plain memory here. (Broadway has a locked-cache mode too; using it is a
   later speed-up.) The menu streams sound/effect data through it with DMA block copies. ---- */
static u8 lc_mem[0x4000] __attribute__((aligned(64)));
static u32 lc_used;
static int lc_dma;
H(LCHardwareIsAvailable) { UNUSED; return R(1); }
H(LCIsDMAEnabled) { UNUSED; return R(lc_dma); }
H(LCEnableDMA) { UNUSED; lc_dma = 1; return R(1); }
H(LCDisableDMA) { UNUSED; lc_dma = 0; return 0; }
H(LCGetUnallocated) { UNUSED; return R(sizeof lc_mem - lc_used); }
H(LCGetAllocatableSize) { UNUSED; return R(sizeof lc_mem - lc_used); }
H(LCAlloc) { u32 n = (a[0] + 511) & ~511u; UNUSED; if (lc_used + n > sizeof lc_mem) return R(0); lc_used += n; return R((u32)lc_mem + lc_used - n); }
H(LCDealloc) { UNUSED; lc_used = 0; return 0; }
H(LCGetDMAQueueLength) { UNUSED; return R(0); }
H(LCWaitDMAQueue) { UNUSED; return 0; }
/* (dst, src, blocks of 32 bytes; 0 = 128) */
H(LCLoadDMABlocks) { u32 n = (a[2] ? a[2] : 128) * 32; UNUSED; mcpy((void *)a[0], (void *)a[1], n); return 0; }
H(LCStoreDMABlocks) { u32 n = (a[2] ? a[2] : 128) * 32; UNUSED; mcpy((void *)a[0], (void *)a[1], n); return 0; }

/* ---- nn::spm (storage manager): no USB storage attached ---- */
H(spm_Initialize) { UNUSED; return R(0); }
H(spm_GetStorageList) { UNUSED; return R(0); }                    /* (list, max) -> number of storages */
H(spm_NeedsManual) { UNUSED; return R(0); }
H(spm_GetDefaultVolume) { UNUSED; return R(0); }
/* WaitStateUpdated(u64 *state): the storage state counter; it never changes here */
H(spm_WaitStateUpdated) { UNUSED; if (a[0]) { ((u32 *)a[0])[0] = 0; ((u32 *)a[0])[1] = 1; } return R(0); }
H(spm_GetExtendedStorageIndex) { UNUSED; return R(0xFFFFFFFF); }

/* ---- nn::ndm (network daemons): all suspended, nothing runs ---- */
H(ndm_GetDaemonStatus) { UNUSED; if (a[0]) *(u32 *)a[0] = 3; return R(0); }

/* ---- nn::pdm (play diary): sizes the menu checks, no entries ---- */
H(pdm_DiaryMax) { UNUSED; if (a[0]) *(u32 *)a[0] = 0x200; return R(0); }   /* play log pools shrunk to 0x200 entries in rt.c */
H(pdm_StatsMax) { UNUSED; if (a[0]) *(u32 *)a[0] = 0x100; return R(0); }
H(pdm_Count0) { UNUSED; if (a[0]) *(u32 *)a[0] = 0; return R(0); }

/* ---- sysapp: started as the system menu after a normal boot, no arguments ---- */
H(SYS_LauncherArgs) { UNUSED; if (a[0]) mset((void *)a[0], 0, 0x28); return R(0); }       /* SysLauncherArgs: 0x28 bytes */
H(SYS_AccountArgs) { UNUSED; if (a[0]) mset((void *)a[0], 0, 0x18); return R(0); }        /* SysAccountArgs: 0x18 bytes */
H(SYS_StandardResult) { UNUSED; if (a[0]) *(u32 *)a[0] = 0; return R(0); }

static const struct hentry sys_table[] = {
	{ "_SYSGetLauncherArgs", h_SYS_LauncherArgs },
	{ "_SYSGetAccountArgs", h_SYS_AccountArgs },
	{ "SYSGetStandardResult", h_SYS_StandardResult },
	{ "GetPlayDiaryMaxLength__Q2_2nn3pdmFPi", h_pdm_DiaryMax },
	{ "GetPlayStatsMaxLength__Q2_2nn3pdmFPi", h_pdm_StatsMax },
	{ "GetPlayDiary__Q2_2nn3pdmFPiPQ3_2nn3pdm9PlayDiaryiT3", h_pdm_Count0 },
	{ "GetPlayStats__Q2_2nn3pdmFPiPQ3_2nn3pdm9PlayStatsiT3", h_pdm_Count0 },
	{ "GetDaemonStatus__Q2_2nn3ndmFPQ4_2nn3ndm7IDaemon6StatusQ4_2nn3ndm4Cafe10DaemonName", h_ndm_GetDaemonStatus },
	{ "Initialize__Q2_2nn3spmFv", h_spm_Initialize },
	{ "Finalize__Q2_2nn3spmFv", h_spm_Initialize },
	{ "SetAutoFatal__Q2_2nn3spmFb", h_spm_Initialize },
	{ "GetStorageList__Q2_2nn3spmFPQ3_2nn3spm15StorageListItemUi", h_spm_GetStorageList },
	{ "NeedsManualExtendedStorageResolution__Q2_2nn3spmFv", h_spm_NeedsManual },
	{ "GetDefaultExtendedStorageVolumeId__Q2_2nn3spmFv", h_spm_GetDefaultVolume },
	{ "WaitStateUpdated__Q2_2nn3spmFPUL", h_spm_WaitStateUpdated },
	{ "GetExtendedStorageIndex__Q2_2nn3spmFPQ3_2nn3spm12StorageIndex", h_spm_GetExtendedStorageIndex },
	E(LCHardwareIsAvailable), E(LCIsDMAEnabled), E(LCEnableDMA), E(LCDisableDMA), E(LCGetUnallocated),
	E(LCGetAllocatableSize), E(LCAlloc), E(LCDealloc), E(LCGetDMAQueueLength), E(LCWaitDMAQueue),
	E(LCLoadDMABlocks), E(LCStoreDMABlocks),
	E(OSGetSharedData),
	E(SAVEGetSharedDataTitlePath), E(SAVEGetSharedSaveDataPath),
	E(UCOpen), E(UCClose), E(UCReadSysConfig), E(UCWriteSysConfig), E(UCDeleteSysConfig),
	E(MCP_Open), E(MCP_Close), E(MCP_GetSysProdSettings),
};
