/*
 * AX (snd_core): voices are mixed on the CPU at the Wii U's AX input rate (32 kHz, 96 samples
 * per 3 ms frame) and played through the Wii's audio DMA, which runs at 32 kHz natively.
 * The menu's frame callbacks run every 3 ms like on the Wii U, right before each mix.
 * Formats: DSP ADPCM, PCM16 and PCM8, with looping, sample rate conversion, volume and the
 * TV device's front left/right mix (bus 0). Filters, aux busses and the GamePad mix are ignored.
 * Included from rt.c.
 */

typedef short s16;
typedef signed char s8;

#define AX_VOICES 96
#define AX_VOICE_SIZE 0x100
#define AX_RATE 32000
#define AX_FRAME 96                          /* samples per 3 ms frame */
#define AX_BLOCK (AX_FRAME * 3)              /* samples per DMA block (9 ms, 1152 bytes) */
#define AX_NBLK 6

static u8 ax_voice_mem[AX_VOICES][AX_VOICE_SIZE] __attribute__((aligned(32)));
static u8 ax_voice_used[AX_VOICES];
static int ax_in_cb;

struct axv {
	u32 run, fmt, loop;
	u32 data;                      /* base the offsets count from */
	u32 cur, end, lpos;            /* in samples (PCM) or nibbles (ADPCM) */
	u32 frac, ratio;               /* 16.16 */
	s32 vol, lv, rv;               /* 0x8000 = 1.0 */
	s16 coef[16];
	u32 ps, lps;                   /* ADPCM predictor/scale, loop predictor/scale */
	s32 h1, h2, lh1, lh2, lset;
	s32 s0, s1;                    /* last two output samples for interpolation */
	u32 loops;
};
static struct axv axv[AX_VOICES];
static s16 ax_out[AX_NBLK][AX_BLOCK * 2] __attribute__((aligned(32)));
static u32 ax_wr_blk, ax_wr_pos, ax_play_blk, ax_dma_on, ax_last_left;
static s16 *ax_cap; static u32 ax_cap_len, ax_cap_pos;        /* harness: captured output */

static struct axv *ax_v(u32 voice) { u32 i = voice ? *(u32 *)voice : 0; return i < AX_VOICES ? &axv[i] : &axv[0]; }
static void ax_state(u32 voice, u32 run) { ax_v(voice)->run = run; *(u32 *)(voice + 4) = run; }

static s32 ax_next_sample(struct axv *v)
{
	s32 s;
	if (v->fmt == 0) {                                   /* DSP ADPCM: 8-byte frames, 1 header byte */
		u8 b;
		s32 n, c;
		if ((v->cur & 15) == 0) { v->ps = *(u8 *)(v->data + (v->cur >> 1)); v->cur += 2; }
		b = *(u8 *)(v->data + (v->cur >> 1));
		n = (v->cur & 1) ? (b & 15) : (b >> 4);
		if (n >= 8) n -= 16;
		c = (v->ps >> 4) & 7;
		s = ((n << (v->ps & 15)) << 11) + v->coef[c * 2] * v->h1 + v->coef[c * 2 + 1] * v->h2;
		s = (s + 1024) >> 11;
		if (s > 32767) s = 32767; else if (s < -32768) s = -32768;
		v->h2 = v->h1; v->h1 = s;
	} else if (v->fmt == 0x19) s = (s32)*(s8 *)(v->data + v->cur) << 8;
	else s = *(s16 *)(v->data + v->cur * 2);
	if (v->cur >= v->end) {                              /* that was the last sample */
		if (v->loop) {
			v->cur = v->lpos; v->loops++;
			if (v->fmt == 0 && v->lset) { v->ps = v->lps; v->h1 = v->lh1; v->h2 = v->lh2; }
		} else v->run = 2;                               /* stops after this sample */
	} else v->cur++;
	return s;
}

static void ax_mix_frame(s16 *out)
{
	static s32 acc[AX_FRAME * 2];
	int i, k;
	mset(acc, 0, sizeof acc);
	for (k = 0; k < AX_VOICES; k++) {
		struct axv *v = &axv[k];
		s32 l, r;
		if (v->run != 1 || !v->data) continue;
		l = (s32)(((s64)v->vol * v->lv) >> 15); r = (s32)(((s64)v->vol * v->rv) >> 15);
		for (i = 0; i < AX_FRAME && v->run == 1; i++) {
			s32 s = v->s0 + (s32)(((s64)(v->s1 - v->s0) * (s32)(v->frac & 0xffff)) >> 16);
			acc[i * 2] += (s * l) >> 15; acc[i * 2 + 1] += (s * r) >> 15;
			v->frac += v->ratio;
			while (v->frac >= 0x10000 && v->run == 1) { v->frac -= 0x10000; v->s0 = v->s1; v->s1 = ax_next_sample(v); }
		}
		if (v->run == 2) { v->run = 0; *(u32 *)((u32)ax_voice_mem[k] + 4) = 0; }
	}
	for (i = 0; i < AX_FRAME * 2; i++) out[i] = acc[i] > 32767 ? 32767 : acc[i] < -32768 ? -32768 : (s16)acc[i];
}

/* Wii audio DMA (DSP interface): start address, length in 32-byte units | enable, blocks left */
#define DSP_DMA_H   (*(volatile u16 *)0xCC005030)
#define DSP_DMA_L   (*(volatile u16 *)0xCC005032)
#define DSP_DMA_LEN (*(volatile u16 *)0xCC005036)
#define DSP_DMA_LEFT (*(volatile u16 *)0xCC00503A)
#define AI_CR       (*(volatile u32 *)0xCD006C00)

static void ax_dma_set(u32 blk)
{
	u32 pa = (u32)ax_out[blk] & 0x1FFFFFFF;
	DSP_DMA_H = pa >> 16; DSP_DMA_L = pa & 0xFFFF;
	DSP_DMA_LEN = 0x8000 | (sizeof ax_out[0] / 32);
}

static void ax_hw_start(void)
{
	AI_CR = (AI_CR & ~0x0000001Eu) | 0x40;        /* no AI interrupts, DSP DMA at 32 kHz */
	ax_play_blk = 0; ax_dma_set(0);
	ax_dma_set(1);                                 /* latched: plays after block 0 */
	ax_play_blk = 0; ax_last_left = DSP_DMA_LEFT;
	ax_dma_on = 1;
}

/* the DMA reloads its address registers when a block ends: then the block we set is playing and
   the next one can be queued */
static void ax_hw_poll(void)
{
	u32 left = DSP_DMA_LEFT;
	if (left > ax_last_left) {
		ax_play_blk = (ax_play_blk + 1) % AX_NBLK;
		ax_dma_set((ax_play_blk + 1) % AX_NBLK);
	}
	ax_last_left = left;
}

static void ax_tick(u64 now)
{
	int i;
	if (ax_in_cb || !ax_frame_cb[0]) return;
	if (now < ax_next) return;
	ax_next = (ax_next && now - ax_next < TICKS_PER_SEC / 10 ? ax_next : now) + 3 * (TICKS_PER_SEC / 1000);
	ax_in_cb = 1;
	for (i = 0; i < 4; i++) if (ax_frame_cb[i]) call_menu(ax_frame_cb[i], 0, 0, 0, 0, 0, 0);
	ax_in_cb = 0;
	if (!sim && ax_dma_on) ax_hw_poll();
	/* don't write into the block that plays now */
	if (!sim && ax_dma_on && ax_wr_blk == ax_play_blk) return;
	ax_mix_frame(&ax_out[ax_wr_blk][ax_wr_pos * 2]);
	if (sim && (scene_big || bigmem)) {       /* harness audio capture: not in real-memory runs (the Wii has no room for it) */
		if (!ax_cap) { ax_cap_len = AX_RATE * 2 * 12; ax_cap = (s16 *)exph_alloc(heap_rt, ax_cap_len * 2, 32); }
		if (ax_cap && ax_cap_pos + AX_FRAME * 2 <= ax_cap_len) {
			mcpy(ax_cap + ax_cap_pos, &ax_out[ax_wr_blk][ax_wr_pos * 2], AX_FRAME * 4);
			ax_cap_pos += AX_FRAME * 2;
			if (ax_cap_pos + AX_FRAME * 2 > ax_cap_len) { sim_dump("audio.raw", (u32)ax_cap, ax_cap_len * 2); LOG("AX: 12 s of output dumped (audio.raw, s16 BE stereo 32 kHz)"); }
		}
	}
	ax_wr_pos += AX_FRAME;
	if (ax_wr_pos == AX_BLOCK) {
		flush_range((u32)ax_out[ax_wr_blk], sizeof ax_out[0]);
		ax_wr_pos = 0; ax_wr_blk = (ax_wr_blk + 1) % AX_NBLK;
		if (!sim && !ax_dma_on && ax_wr_blk == 2) ax_hw_start();
	}
}

H(AXInit) { UNUSED; return 0; }
H(AXIsInit) { UNUSED; return R(1); }
H(AXQuit) { UNUSED; return 0; }
H(AXIsAudioOutReady) { UNUSED; return R(1); }
H(AXGetInputSamplesPerSec) { UNUSED; return R(AX_RATE); }
H(AXGetInputSamplesPerFrame) { UNUSED; return R(AX_FRAME); }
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

/* AXVoice: index @0, state @4, ... priority @0x24 */
static u64 ax_acquire(u32 prio)
{
	int i;
	for (i = 0; i < AX_VOICES; i++) if (!ax_voice_used[i]) {
		u32 *v = (u32 *)ax_voice_mem[i];
		ax_voice_used[i] = 1;
		mset(v, 0, AX_VOICE_SIZE);
		mset(&axv[i], 0, sizeof axv[i]);
		axv[i].ratio = 0x10000; axv[i].vol = 0x8000; axv[i].lv = axv[i].rv = 0;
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
	UNUSED;
	if (a[0]) { u32 i = *(u32 *)a[0]; if (i < AX_VOICES) { ax_voice_used[i] = 0; axv[i].run = 0; } }
	return 0;
}

/* AXVoiceOffsets: u16 format, u16 loop, u32 loop offset, u32 end offset, u32 current offset, ptr data */
H(AXSetVoiceOffsets)
{
	struct axv *v = ax_v(a[0]);
	u8 *o = (u8 *)a[1];
	UNUSED;
	v->fmt = *(u16 *)o; v->loop = *(u16 *)(o + 2);
	v->lpos = *(u32 *)(o + 4); v->end = *(u32 *)(o + 8); v->cur = *(u32 *)(o + 12); v->data = *(u32 *)(o + 16);
	return 0;
}
H(AXGetVoiceOffsets)
{
	struct axv *v = ax_v(a[0]);
	u8 *o = (u8 *)a[1];
	UNUSED;
	if (!o) return 0;
	*(u16 *)o = v->fmt; *(u16 *)(o + 2) = v->loop;
	*(u32 *)(o + 4) = v->lpos; *(u32 *)(o + 8) = v->end; *(u32 *)(o + 12) = v->cur; *(u32 *)(o + 16) = v->data;
	return 0;
}
/* the ...Ex calls give offsets relative to another base address */
static u32 ax_units(struct axv *v, u32 bytes) { return v->fmt == 0 ? bytes * 2 : v->fmt == 0x19 ? bytes : bytes / 2; }
static u32 ax_rebase(struct axv *v, u32 off, u32 base) { return off + ax_units(v, base) - ax_units(v, v->data); }
H(AXSetVoiceCurrentOffset) { UNUSED; ax_v(a[0])->cur = a[1]; return 0; }
H(AXSetVoiceEndOffset) { UNUSED; ax_v(a[0])->end = a[1]; return 0; }
H(AXSetVoiceLoopOffset) { UNUSED; ax_v(a[0])->lpos = a[1]; return 0; }
H(AXSetVoiceCurrentOffsetEx) { struct axv *v = ax_v(a[0]); UNUSED; v->cur = ax_rebase(v, a[1], a[2]); return 0; }
H(AXSetVoiceEndOffsetEx) { struct axv *v = ax_v(a[0]); UNUSED; v->end = ax_rebase(v, a[1], a[2]); return 0; }
H(AXSetVoiceLoopOffsetEx) { struct axv *v = ax_v(a[0]); UNUSED; v->lpos = ax_rebase(v, a[1], a[2]); return 0; }
H(AXGetVoiceCurrentOffsetEx) { struct axv *v = ax_v(a[0]); UNUSED; return R(v->cur + ax_units(v, v->data) - ax_units(v, a[1])); }
H(AXSetVoiceLoop) { UNUSED; ax_v(a[0])->loop = a[1]; return 0; }
H(AXGetVoiceLoopCount) { UNUSED; return R(ax_v(a[0])->loops); }
H(AXSetVoiceState)
{
	struct axv *v = ax_v(a[0]);
	UNUSED;
	if (a[1] && v->run != 1) { v->s0 = v->s1 = 0; v->frac = 0x10000; }   /* first sample is read at once */
	ax_state(a[0], a[1] ? 1 : 0);
	return 0;
}
H(AXIsVoiceRunning) { UNUSED; return R(ax_v(a[0])->run == 1); }
/* AXVoiceVeData: u16 volume, s16 delta */
H(AXSetVoiceVe) { UNUSED; ax_v(a[0])->vol = *(u16 *)a[1]; return 0; }
H(AXSetVoiceVeDelta) { UNUSED; return 0; }
/* AXVoiceSrc: u16 ratio integer part, u16 ratio fraction, ... */
H(AXSetVoiceSrc) { UNUSED; ax_v(a[0])->ratio = ((u32)*(u16 *)a[1] << 16) | *(u16 *)(a[1] + 2); return 0; }
H(AXSetVoiceSrcRatio)
{
	union { float f; u32 u; } x;
	UNUSED;
	x.f = (float)f[1];
	ax_v(a[0])->ratio = x.f > 0 && x.f < 16 ? (u32)(x.f * 65536.0f) : 0x10000;
	return R(0);
}
H(AXSetVoiceSrcType) { UNUSED; return 0; }
/* AXVoiceAdpcm: u16 coefficients[16], u16 gain, u16 predictor/scale, s16 history[2] */
H(AXSetVoiceAdpcm)
{
	struct axv *v = ax_v(a[0]);
	u16 *p = (u16 *)a[1];
	int i;
	UNUSED;
	for (i = 0; i < 16; i++) v->coef[i] = (s16)p[i];
	v->ps = p[17]; v->h1 = (s16)p[18]; v->h2 = (s16)p[19];
	return 0;
}
/* AXVoiceAdpcmLoopData: u16 predictor/scale, s16 history[2] */
H(AXSetVoiceAdpcmLoop)
{
	struct axv *v = ax_v(a[0]);
	u16 *p = (u16 *)a[1];
	UNUSED;
	v->lps = p[0]; v->lh1 = (s16)p[1]; v->lh2 = (s16)p[2]; v->lset = 1;
	return 0;
}
/* AXSetVoiceDeviceMix(voice, device, id, mix): mix = per channel 4 busses of {u16 volume, s16 delta};
   the TV's front left/right on the main bus feed the output */
H(AXSetVoiceDeviceMix)
{
	struct axv *v = ax_v(a[0]);
	UNUSED;
	if (a[1] == 0 && a[2] == 0 && a[3]) { v->lv = *(u16 *)a[3]; v->rv = *(u16 *)(a[3] + 16); }
	return 0;
}
H(AXRmtGetSamplesLeft) { UNUSED; return R(0); }
H(AXRmtGetSamples) { UNUSED; return R(0); }
H(AXRmtAdvancePtr) { UNUSED; return R(0); }
H(AXUserIsProtected) { UNUSED; return R(0); }
H(AXGetSwapProfile) { UNUSED; return R(0); }

static const struct hentry ax_table[] = {
	E(AXInit), E(AXIsInit), E(AXQuit), E(AXIsAudioOutReady), E(AXRegisterAppFrameCallback),
	E(AXDeregisterAppFrameCallback), E(AXGetDeviceMode), E(AXGetDeviceFinalMixCallback),
	E(AXGetInputSamplesPerSec), E(AXGetInputSamplesPerFrame),
	E(AXAcquireVoice), E(AXAcquireVoiceEx), E(AXFreeVoice), E(AXIsVoiceRunning), E(AXGetVoiceOffsets),
	E(AXSetVoiceOffsets), E(AXSetVoiceCurrentOffset), E(AXSetVoiceEndOffset), E(AXSetVoiceLoopOffset),
	E(AXSetVoiceCurrentOffsetEx), E(AXSetVoiceEndOffsetEx), E(AXSetVoiceLoopOffsetEx),
	E(AXGetVoiceCurrentOffsetEx), E(AXSetVoiceLoop), E(AXGetVoiceLoopCount), E(AXSetVoiceState),
	E(AXSetVoiceVe), E(AXSetVoiceVeDelta), E(AXSetVoiceSrc), E(AXSetVoiceSrcRatio), E(AXSetVoiceSrcType),
	E(AXSetVoiceAdpcm), E(AXSetVoiceAdpcmLoop), E(AXSetVoiceDeviceMix),
	E(AXRmtGetSamplesLeft), E(AXRmtGetSamples), E(AXRmtAdvancePtr), E(AXUserIsProtected), E(AXGetSwapProfile),
};
