/*
 * AX (snd_core) for now: silent voices. The menu's sound library gets voices, sets them up and
 * sees them finish at once; its frame callbacks run every 3 ms like on the Wii U, so its sound
 * thread keeps going. Real output through the Wii's DSP comes later. Included from rt.c.
 */

#define AX_VOICES 96
#define AX_VOICE_SIZE 0x100
static u8 ax_voice_mem[AX_VOICES][AX_VOICE_SIZE] __attribute__((aligned(32)));
static u8 ax_voice_used[AX_VOICES];
static int ax_in_cb;

static void ax_tick(u64 now)
{
	int i;
	if (ax_in_cb || !ax_frame_cb[0]) return;
	if (now < ax_next) return;
	ax_next = now + 3 * (TICKS_PER_SEC / 1000);
	ax_in_cb = 1;
	for (i = 0; i < 4; i++) if (ax_frame_cb[i]) call_menu(ax_frame_cb[i], 0, 0, 0, 0, 0, 0);
	ax_in_cb = 0;
}

H(AXInit) { UNUSED; return 0; }
H(AXIsInit) { UNUSED; return R(1); }
H(AXQuit) { UNUSED; return 0; }
H(AXIsAudioOutReady) { UNUSED; return R(1); }
H(AXRegisterAppFrameCallback)
{
	int i;
	UNUSED;
	for (i = 0; i < 4; i++) if (!ax_frame_cb[i] || ax_frame_cb[i] == a[0]) { ax_frame_cb[i] = a[0]; break; }
	return R(0);
}
H(AXDeregisterAppFrameCallback)
{
	int i;
	UNUSED;
	for (i = 0; i < 4; i++) if (ax_frame_cb[i] == a[0]) ax_frame_cb[i] = 0;
	return R(0);
}
H(AXGetDeviceMode) { UNUSED; if (a[1]) *(u32 *)a[1] = 0; return R(0); }
H(AXGetDeviceFinalMixCallback) { UNUSED; if (a[1]) *(u32 *)a[1] = 0; return R(0); }

/* AXVoice: index @0, state @4, volume @8, ... priority @0x24 (only the index matters to callers) */
static u64 ax_acquire(u32 prio)
{
	int i;
	for (i = 0; i < AX_VOICES; i++) if (!ax_voice_used[i]) {
		u32 *v = (u32 *)ax_voice_mem[i];
		ax_voice_used[i] = 1;
		mset(v, 0, AX_VOICE_SIZE);
		v[0] = (u32)i;
		v[9] = prio;
		return R(v);
	}
	return R(0);
}
H(AXAcquireVoice) { UNUSED; return ax_acquire(a[0]); }
H(AXAcquireVoiceEx) { UNUSED; return ax_acquire(a[0]); }
H(AXFreeVoice)
{
	u32 v = a[0];
	UNUSED;
	if (v >= (u32)ax_voice_mem && v < (u32)ax_voice_mem + sizeof ax_voice_mem) ax_voice_used[(v - (u32)ax_voice_mem) / AX_VOICE_SIZE] = 0;
	return 0;
}
H(AXIsVoiceRunning) { UNUSED; return R(0); }
H(AXGetVoiceOffsets) { UNUSED; if (a[1]) mset((void *)a[1], 0, 0x14); return 0; }
H(AXGetVoiceCurrentOffsetEx) { UNUSED; return R(0); }
H(AXGetVoiceLoopCount) { UNUSED; return R(0); }
H(AXRmtGetSamplesLeft) { UNUSED; return R(0); }
H(AXRmtGetSamples) { UNUSED; return R(0); }
H(AXRmtAdvancePtr) { UNUSED; return R(0); }
H(AXUserIsProtected) { UNUSED; return R(0); }
H(AXGetSwapProfile) { UNUSED; return R(0); }

static const struct hentry ax_table[] = {
	E(AXInit), E(AXIsInit), E(AXQuit), E(AXIsAudioOutReady), E(AXRegisterAppFrameCallback),
	E(AXDeregisterAppFrameCallback), E(AXGetDeviceMode), E(AXGetDeviceFinalMixCallback),
	E(AXAcquireVoice), E(AXAcquireVoiceEx), E(AXFreeVoice), E(AXIsVoiceRunning), E(AXGetVoiceOffsets),
	E(AXGetVoiceCurrentOffsetEx), E(AXGetVoiceLoopCount), E(AXRmtGetSamplesLeft), E(AXRmtGetSamples),
	E(AXRmtAdvancePtr), E(AXUserIsProtected), E(AXGetSwapProfile),
};
