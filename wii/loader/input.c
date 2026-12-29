/*
 * Controllers. The Wii Remote plays the GamePad: its pointer becomes the touch screen and its
 * buttons the GamePad buttons (VPAD). Wii U Remotes (WPAD/KPAD) report "nothing connected".
 * The Wii Remote driver feeds vpad_state; until it is wired, the GamePad is idle.
 * Included from rt.c.
 */

/* VPAD button bits (Wii U) */
#define VPAD_A 0x8000
#define VPAD_B 0x4000
#define VPAD_X 0x2000
#define VPAD_Y 0x1000
#define VPAD_LEFT 0x0800
#define VPAD_RIGHT 0x0400
#define VPAD_UP 0x0200
#define VPAD_DOWN 0x0100
#define VPAD_ZL 0x0080
#define VPAD_ZR 0x0040
#define VPAD_L 0x0020
#define VPAD_R 0x0010
#define VPAD_PLUS 0x0008
#define VPAD_MINUS 0x0004
#define VPAD_HOME 0x0002

static struct {
	u32 hold, prev;
	int touch;                 /* pointer on screen and A held: touching */
	u16 tx, ty;                /* touch position in GamePad pixels (854x480 scaled to 1280x720 like the real panel) */
} vpad_state;

/* VPADStatus (0xAC): hold @0, trigger @4, release @8, sticks @0x0C/0x14, accelerometer @0x1C,
   gyro @0x40, angle @0x4C, error @0x58, tpNormal @0x5A, tpFiltered1 @0x62, tpFiltered2 @0x6A,
   mag @0x74, slideVolume @0x80, battery @0x81, micStatus @0x82, slideVolumeEx @0x83 */
static void vpad_fill(u8 *s)
{
	u32 hold = vpad_state.hold, prev = vpad_state.prev;
	float one = 1.0f;
	int k;
	mset(s, 0, 0xAC);
	*(u32 *)(s + 0x00) = hold;
	*(u32 *)(s + 0x04) = hold & ~prev;
	*(u32 *)(s + 0x08) = prev & ~hold;
	mcpy(s + 0x20, &one, 4);                       /* accelerometer: gravity along y, at rest */
	for (k = 0; k < 3; k++) {
		u8 *tp = s + 0x5A + 8 * k;
		*(u16 *)(tp + 0) = vpad_state.tx;
		*(u16 *)(tp + 2) = vpad_state.ty;
		*(u16 *)(tp + 4) = (u16)vpad_state.touch;
		*(u16 *)(tp + 6) = 0;                      /* valid */
	}
	s[0x81] = 6;                                   /* battery full */
	s[0x83] = 0;
}

/* VPADRead(chan, VPADStatus *buf, count, s32 *err) -> samples */
H(VPADRead)
{
	UNUSED;
	if (a[0] != 0 || !a[1] || !a[2]) { if (a[3]) *(s32 *)a[3] = -2; return R(0); }
	vpad_fill((u8 *)a[1]);
	vpad_state.prev = vpad_state.hold;
	if (a[3]) *(s32 *)a[3] = 0;
	return R(1);
}
/* touch positions are already calibrated: copy */
H(VPADGetTPCalibratedPoint) { UNUSED; if (a[1] && a[2]) mcpy((void *)a[1], (void *)a[2], 8); return 0; }
H(VPADGetTPCalibrationParam) { UNUSED; if (a[1]) mset((void *)a[1], 0, 0x10); return R(0); }
H(VPADBASEGetHeadphoneStatus) { UNUSED; return R(0); }

/* Wii U Remotes: none connected (the Wii Remote is used as the GamePad) */
H(KPADReadEx) { UNUSED; if (a[3]) *(s32 *)a[3] = -2; return R(0); }
H(WPADProbe) { UNUSED; if (a[1]) *(u32 *)a[1] = 0xFD; return R(-1); }
H(WPADRead) { UNUSED; return 0; }
H(WPADGetStatus) { UNUSED; return R(0); }

static const struct hentry input_table[] = {
	E(VPADRead), E(VPADGetTPCalibratedPoint), E(VPADGetTPCalibrationParam), E(VPADBASEGetHeadphoneStatus),
	E(KPADReadEx), E(WPADProbe), E(WPADRead), E(WPADGetStatus),
};
