/*
 * nn::act (accounts): one local user in slot 1, no Nintendo Network ID. The Mii comes later from
 * the Wii's Mii data (RFL_DB.dat on the SD card); without it GetMiiEx fails and the menu uses its default Mii.
 * Included from rt.c.
 */

#define ACT_SLOT 1
#define ACT_RESULT_FAIL 0xC0712C80u          /* a failure nn::Result (level "status") */

static const char act_account_id[] = "WiiUser";

H(act_Ok) { UNUSED; return R(0); }
H(act_True) { UNUSED; return R(1); }
H(act_False) { UNUSED; return R(0); }
H(act_Fail) { UNUSED; return R(ACT_RESULT_FAIL); }
H(act_NumAccounts) { UNUSED; return R(1); }
H(act_Slot) { UNUSED; return R(ACT_SLOT); }
H(act_SlotOccupied) { UNUSED; return R(a[0] == ACT_SLOT); }
H(act_PersistentId) { UNUSED; return R(a[0] == ACT_SLOT || a[0] == 0xFE ? 0x80000001u : 0); }
/* (char *out, slot) */
H(act_AccountId) { UNUSED; if (a[0]) scpy((char *)a[0], act_account_id, 17); return R(0); }
/* (u32 *out, slot) */
H(act_Word0) { UNUSED; if (a[0]) *(u32 *)a[0] = 0; return R(0); }
H(act_ParentalSlot) { UNUSED; if (a[0]) *(u8 *)a[0] = ACT_SLOT; return R(0); }
H(act_TransferableId) { UNUSED; if (a[0]) { ((u32 *)a[0])[0] = 0x12345678; ((u32 *)a[0])[1] = 0x9ABCDEF0; } return R(0); }
/* (ACTUuid *out (16 bytes), slot, unique) */
H(act_Uuid)
{
	u8 *u = (u8 *)a[0];
	int k;
	UNUSED;
	if (u) for (k = 0; k < 16; k++) u[k] = (u8)(0x10 + k);
	return R(0);
}
H(act_UtcOffset) { UNUSED; if (a[0]) { ((u32 *)a[0])[0] = 0; ((u32 *)a[0])[1] = 3600u * 1000000u; } return R(0); }   /* +1 h in us */


/* ---- the account Mii: the first Mii of the Wii's Mii database (wiiu/RFL_DB.dat on the SD card,
   copied by the user from the Wii's NAND, shared2/menu/FaceLib/RFL_DB.dat), converted from the
   Wii format (RFLCharData, 0x4A bytes, big-endian bit fields) to the Wii U one (FFLStoreData,
   0x60 bytes, little-endian bit fields, CRC16 at the end). */
#define RFL_PATH "wiiu/RFL_DB.dat"
static u8 act_mii[0x60];
static int act_mii_state;                                  /* 0 not tried, 1 ok, -1 none */

static u32 rfl_bits(const u8 *p, int bytes, int from, int n)      /* big-endian field, from = bit offset from the MSB */
{
	u32 v = 0; int k;
	for (k = 0; k < bytes; k++) v = (v << 8) | p[k];
	return (v >> (bytes * 8 - from - n)) & ((1u << n) - 1);
}
static void ffl_put(u8 *d, int bytes, int lsb, int n, u32 v)      /* little-endian field at bit lsb */
{
	u32 w = 0; int k;
	for (k = 0; k < bytes; k++) w |= (u32)d[k] << (8 * k);
	w = (w & ~(((1u << n) - 1) << lsb)) | ((v & ((1u << n) - 1)) << lsb);
	for (k = 0; k < bytes; k++) d[k] = (u8)(w >> (8 * k));
}
static u16 ffl_crc16(const u8 *p, int n)                    /* CRC-16/CCITT, initial 0 */
{
	u32 c = 0; int k, b;
	for (k = 0; k < n; k++) { c ^= (u32)p[k] << 8; for (b = 0; b < 8; b++) c = (c & 0x8000) ? (c << 1) ^ 0x1021 : c << 1; }
	return (u16)c;
}
static void rfl_to_ffl(const u8 *r, u8 *f)
{
	static const u8 nose[12] = { 1, 10, 2, 3, 6, 0, 5, 4, 8, 9, 7, 11 };
	static const u8 wrinkle[12] = { 0, 0, 0, 0, 5, 1, 2, 3, 0, 0, 6, 7 };
	static const u8 makeup[12] = { 0, 1, 6, 9, 0, 1, 0, 0, 7, 10, 0, 0 };
	int k;
	u32 feat;
	mset(f, 0, 0x60);
	f[0] = 3;                                               /* version 3 */
	f[1] = 0x01;                                            /* copying allowed */
	f[3] = 0x10;                                            /* made on a Wii */
	for (k = 0; k < 4; k++) { f[0x0C + k] = r[0x18 + k]; f[0x04 + k] = r[0x1C + k]; }   /* Mii id, system id */
	f[0x0C] |= 0x80;                                        /* a normal (not special) Mii */
	ffl_put(f + 0x18, 2, 0, 1, rfl_bits(r, 2, 1, 1));       /* gender */
	ffl_put(f + 0x18, 2, 1, 4, rfl_bits(r, 2, 2, 4));       /* birth month */
	ffl_put(f + 0x18, 2, 5, 5, rfl_bits(r, 2, 6, 5));       /* birth day */
	ffl_put(f + 0x18, 2, 10, 4, rfl_bits(r, 2, 11, 4));     /* favourite colour */
	ffl_put(f + 0x18, 2, 14, 1, rfl_bits(r, 2, 15, 1));     /* favourite */
	for (k = 0; k < 10; k++) { f[0x1A + 2 * k] = r[0x03 + 2 * k]; f[0x1B + 2 * k] = r[0x02 + 2 * k]; }       /* name UTF-16BE -> LE */
	for (k = 0; k < 10; k++) { f[0x48 + 2 * k] = r[0x37 + 2 * k]; f[0x49 + 2 * k] = r[0x36 + 2 * k]; }       /* creator */
	f[0x2E] = r[0x16]; f[0x2F] = r[0x17];                   /* height, build */
	ffl_put(f + 0x30, 1, 1, 4, rfl_bits(r + 0x20, 2, 0, 3));                /* face type */
	ffl_put(f + 0x30, 1, 5, 3, rfl_bits(r + 0x20, 2, 3, 3));                /* skin colour */
	feat = rfl_bits(r + 0x20, 2, 6, 4); if (feat > 11) feat = 0;
	ffl_put(f + 0x31, 1, 0, 4, wrinkle[feat]); ffl_put(f + 0x31, 1, 4, 4, makeup[feat]);
	f[0x32] = (u8)rfl_bits(r + 0x22, 2, 0, 7);                              /* hair type */
	ffl_put(f + 0x33, 1, 0, 3, rfl_bits(r + 0x22, 2, 7, 3));                /* hair colour */
	ffl_put(f + 0x33, 1, 3, 1, rfl_bits(r + 0x22, 2, 10, 1));               /* hair flip */
	ffl_put(f + 0x34, 4, 0, 6, rfl_bits(r + 0x28, 4, 0, 6));                /* eye type */
	ffl_put(f + 0x34, 4, 6, 3, rfl_bits(r + 0x28, 4, 16, 3));               /* eye colour */
	ffl_put(f + 0x34, 4, 9, 4, rfl_bits(r + 0x28, 4, 20, 4));               /* eye scale */
	ffl_put(f + 0x34, 4, 13, 3, 3);                                         /* eye aspect */
	ffl_put(f + 0x34, 4, 16, 5, rfl_bits(r + 0x28, 4, 8, 3));               /* eye rotation */
	ffl_put(f + 0x34, 4, 21, 4, rfl_bits(r + 0x28, 4, 24, 4));              /* eye x */
	ffl_put(f + 0x34, 4, 25, 5, rfl_bits(r + 0x28, 4, 11, 5));              /* eye y */
	ffl_put(f + 0x38, 4, 0, 5, rfl_bits(r + 0x24, 4, 0, 5));                /* eyebrow type */
	ffl_put(f + 0x38, 4, 5, 3, rfl_bits(r + 0x24, 4, 16, 3));               /* eyebrow colour */
	ffl_put(f + 0x38, 4, 8, 4, rfl_bits(r + 0x24, 4, 19, 4));               /* eyebrow scale */
	ffl_put(f + 0x38, 4, 12, 3, 3);                                         /* eyebrow aspect */
	ffl_put(f + 0x38, 4, 16, 4, rfl_bits(r + 0x24, 4, 6, 4));               /* eyebrow rotation */
	ffl_put(f + 0x38, 4, 21, 4, rfl_bits(r + 0x24, 4, 28, 4));              /* eyebrow x */
	ffl_put(f + 0x38, 4, 25, 5, rfl_bits(r + 0x24, 4, 23, 5));              /* eyebrow y */
	ffl_put(f + 0x3C, 2, 0, 5, nose[rfl_bits(r + 0x2C, 2, 0, 4) % 12]);     /* nose type */
	ffl_put(f + 0x3C, 2, 5, 4, rfl_bits(r + 0x2C, 2, 4, 4));                /* nose scale */
	ffl_put(f + 0x3C, 2, 9, 5, rfl_bits(r + 0x2C, 2, 8, 5));                /* nose y */
	ffl_put(f + 0x3E, 2, 0, 6, rfl_bits(r + 0x2E, 2, 0, 5));                /* mouth type */
	ffl_put(f + 0x3E, 2, 6, 3, rfl_bits(r + 0x2E, 2, 5, 2));                /* mouth colour */
	ffl_put(f + 0x3E, 2, 9, 4, rfl_bits(r + 0x2E, 2, 7, 4));                /* mouth scale */
	ffl_put(f + 0x3E, 2, 13, 3, 3);                                         /* mouth aspect */
	ffl_put(f + 0x40, 2, 0, 5, rfl_bits(r + 0x2E, 2, 11, 5));               /* mouth y */
	ffl_put(f + 0x40, 2, 5, 3, rfl_bits(r + 0x32, 2, 0, 2));                /* mustache type */
	ffl_put(f + 0x42, 2, 0, 3, rfl_bits(r + 0x32, 2, 2, 2));                /* beard type */
	ffl_put(f + 0x42, 2, 3, 3, rfl_bits(r + 0x32, 2, 4, 3));                /* beard colour */
	ffl_put(f + 0x42, 2, 6, 4, rfl_bits(r + 0x32, 2, 7, 4));                /* mustache scale */
	ffl_put(f + 0x42, 2, 10, 5, rfl_bits(r + 0x32, 2, 11, 5));              /* mustache y */
	ffl_put(f + 0x44, 2, 0, 4, rfl_bits(r + 0x30, 2, 0, 4));                /* glasses type */
	ffl_put(f + 0x44, 2, 4, 3, rfl_bits(r + 0x30, 2, 4, 3));                /* glasses colour */
	ffl_put(f + 0x44, 2, 7, 4, rfl_bits(r + 0x30, 2, 8, 3));                /* glasses scale */
	ffl_put(f + 0x44, 2, 11, 5, rfl_bits(r + 0x30, 2, 11, 5));              /* glasses y */
	ffl_put(f + 0x46, 2, 0, 1, rfl_bits(r + 0x34, 2, 0, 1));                /* mole */
	ffl_put(f + 0x46, 2, 1, 4, rfl_bits(r + 0x34, 2, 1, 4));                /* mole scale */
	ffl_put(f + 0x46, 2, 5, 5, rfl_bits(r + 0x34, 2, 10, 5));               /* mole x */
	ffl_put(f + 0x46, 2, 10, 5, rfl_bits(r + 0x34, 2, 5, 5));               /* mole y */
	{ u16 c = ffl_crc16(f, 0x5E); f[0x5E] = (u8)(c >> 8); f[0x5F] = (u8)c; }
}
static void act_mii_load(void)
{
	static u8 db[4 + 0x4A * 100] __attribute__((aligned(32)));
	u32 size = 0, isdir = 0, k, j;
	struct fatfile ff;
	act_mii_state = -1;
	if (fs_stat_path(RFL_PATH, &size, &isdir, &ff) != FS_OK || isdir || size < 4 + 0x4A) { LOG("account Mii: no " RFL_PATH " on the SD card"); return; }
	if (size > sizeof db) size = sizeof db;
	if (sim) { if (sim_call(1, RFL_PATH, 0, size, (u32)db, 0, 0) < (s32)size) return; }
	else { u32 cc = 0, ci = 0; if (fat_read(&ff, 0, size, db, &cc, &ci) < (int)size) return; }
	if (db[0] != 'R' || db[1] != 'N' || db[2] != 'O' || db[3] != 'D') { LOG("account Mii: RFL_DB.dat has no RNOD header"); return; }
	for (k = 0; 4 + (k + 1) * 0x4A <= size; k++) {                        /* first Mii with a name */
		const u8 *r = db + 4 + k * 0x4A;
		for (j = 0; j < 20 && !r[2 + j]; j++) ;
		if (j == 20) continue;
		rfl_to_ffl(r, act_mii);
		act_mii_state = 1;
		if (sim) sim_dump("act_mii.bin", (u32)act_mii, 0x60);              /* harness: tools/ffl_check.py */
		logf_("account Mii: Wii Mii", 0, 0, k, 2);
		return;
	}
	LOG("account Mii: RFL_DB.dat holds no Mii");
}
/* Store data (0x60 bytes each) of the first named Miis of RFL_DB.dat, for the plaza's Mii list. */
int act_plaza_miis(u8 *out, int max)
{
	static u8 rfl[4 + 0x4A * 100] __attribute__((aligned(32)));
	u32 size = 0, isdir = 0, k, j;
	int n = 0;
	struct fatfile ff;
	if (fs_stat_path(RFL_PATH, &size, &isdir, &ff) != FS_OK || isdir || size < 4 + 0x4A) return 0;
	if (size > sizeof rfl) size = sizeof rfl;
	if (sim) { if (sim_call(1, RFL_PATH, 0, size, (u32)rfl, 0, 0) < (s32)size) return 0; }
	else { u32 cc = 0, ci = 0; if (fat_read(&ff, 0, size, rfl, &cc, &ci) < (int)size) return 0; }
	if (rfl[0] != 'R' || rfl[1] != 'N' || rfl[2] != 'O' || rfl[3] != 'D') return 0;
	for (k = 0; 4 + (k + 1) * 0x4A <= size && n < max; k++) {
		const u8 *r = rfl + 4 + k * 0x4A;
		for (j = 0; j < 20 && !r[2 + j]; j++) ;
		if (j == 20) continue;
		rfl_to_ffl(r, out + n * 0x60);
		n++;
	}
	return n;
}
/* The Wii U Mii database (user/common/db/FFL_ODB.dat, 0x43840 bytes): "FFOC", a zero word,
   3000 entries of 0x5C bytes (store data without its padding and CRC) from offset 8, and a
   CRC16-CCITT over everything in the last two bytes (big-endian, the whole file then sums to 0).
   Built from the Wii's RFL_DB.dat: every named Mii becomes an entry. */
#define FFL_ODB_SIZE 0x43840
static int act_ffl_odb(u8 *db)
{
	static u8 rfl[4 + 0x4A * 100] __attribute__((aligned(32)));
	u32 size = 0, isdir = 0, k, j, n = 0;
	struct fatfile ff;
	u8 one[0x60];
	if (fs_stat_path(RFL_PATH, &size, &isdir, &ff) != FS_OK || isdir || size < 4 + 0x4A) return 0;
	if (size > sizeof rfl) size = sizeof rfl;
	if (sim) { if (sim_call(1, RFL_PATH, 0, size, (u32)rfl, 0, 0) < (s32)size) return 0; }
	else { u32 cc = 0, ci = 0; if (fat_read(&ff, 0, size, rfl, &cc, &ci) < (int)size) return 0; }
	if (rfl[0] != 'R' || rfl[1] != 'N' || rfl[2] != 'O' || rfl[3] != 'D') return 0;
	mset(db, 0, FFL_ODB_SIZE);
	db[0] = 'F'; db[1] = 'F'; db[2] = 'O'; db[3] = 'C';
	for (k = 0; 4 + (k + 1) * 0x4A <= size && n < 3000; k++) {
		const u8 *r = rfl + 4 + k * 0x4A;
		for (j = 0; j < 20 && !r[2 + j]; j++) ;
		if (j == 20) continue;
		rfl_to_ffl(r, one);
		mcpy(db + 8 + n * 0x5C, one, 0x5C);
		n++;
	}
	{ u16 c = ffl_crc16(db, FFL_ODB_SIZE - 2); db[FFL_ODB_SIZE - 2] = (u8)(c >> 8); db[FFL_ODB_SIZE - 1] = (u8)c; }
	logf_("Mii database: Wii Miis", 0, 0, n, 2);
	return (int)n;
}
H(act_Mii)
{
	UNUSED;
	if (!act_mii_state) act_mii_load();
	if (act_mii_state < 0 || !a[0]) return R(ACT_RESULT_FAIL);
	mcpy((void *)a[0], act_mii, 0x60);
	return R(0);
}

static const struct hentry act_table[] = {
	{ "Initialize__Q2_2nn3actFv", h_act_Ok },
	{ "Finalize__Q2_2nn3actFv", h_act_Ok },
	{ "GetNumOfAccounts__Q2_2nn3actFv", h_act_NumAccounts },
	{ "GetSlotNo__Q2_2nn3actFv", h_act_Slot },
	{ "GetDefaultAccount__Q2_2nn3actFv", h_act_Slot },
	{ "IsSlotOccupied__Q2_2nn3actFUc", h_act_SlotOccupied },
	{ "GetPersistentIdEx__Q2_2nn3actFUc", h_act_PersistentId },
	{ "GetAccountIdEx__Q2_2nn3actFPcUc", h_act_AccountId },
	{ "GetPrincipalIdEx__Q2_2nn3actFPUiUc", h_act_Word0 },
	{ "GetSimpleAddressIdEx__Q2_2nn3actFPUiUc", h_act_Word0 },
	{ "GetParentalControlSlotNoEx__Q2_2nn3actFPUcUc", h_act_ParentalSlot },
	{ "GetTransferableIdEx__Q2_2nn3actFPULUiUc", h_act_TransferableId },
	{ "GetUuidEx__Q2_2nn3actFP7ACTUuidUcUi", h_act_Uuid },
	{ "GetUtcOffsetEx__Q2_2nn3actFPLUc", h_act_UtcOffset },
	{ "GetMiiEx__Q2_2nn3actFP12FFLStoreDataUc", h_act_Mii },
	{ "GetMiiImageEx__Q2_2nn3actFPUiPvUi15ACTMiiImageTypeUc", h_act_Fail },
	{ "IsNetworkAccountEx__Q2_2nn3actFUc", h_act_False },
	{ "IsServerAccountActiveEx__Q2_2nn3actFUc", h_act_False },
	{ "IsPasswordCacheEnabledEx__Q2_2nn3actFUc", h_act_False },
	{ "IsMiiUpdatedEx__Q2_2nn3actFUc", h_act_False },
	{ "HasStickyAccountIdEx__Q2_2nn3actFUc", h_act_False },
	{ "IsMailAddressValidated__Q2_2nn3actFv", h_act_False },
	{ "LoadConsoleAccount__Q2_2nn3actFUc13ACTLoadOptionPCcb", h_act_Ok },
	{ "UnloadConsoleAccount__Q2_2nn3actFv", h_act_Ok },
	{ "SetDefaultAccount__Q2_2nn3actFUc", h_act_Ok },
	{ "EnableParentalControlCheck__Q2_2nn3actFb", h_act_Ok },
	{ "EnableAccountPasswordCache__Q2_2nn3actFb", h_act_Ok },
};
