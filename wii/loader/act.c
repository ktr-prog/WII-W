/*
 * nn::act (accounts): one local user in slot 1, no Nintendo Network ID. The Mii comes later from
 * the Wii's Mii data; until then GetMiiEx fails and the menu uses its default Mii.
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
	{ "GetMiiEx__Q2_2nn3actFP12FFLStoreDataUc", h_act_Fail },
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
