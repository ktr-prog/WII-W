/* HLE entry and thread context switching */
	.text
/* Every imported function stub does: li r11,<id> ; b 0x80400000 ; and 0x80400000 holds "b hle_entry".
   LR still points back into the menu. */
	.globl hle_entry
hle_entry:
	stwu 1, -0x1b0(1)
	mflr 0
	stw 0, 0x1b4(1)
	/* Broadway keeps a second single in every FPR (paired singles). The C runtime may disturb
	   that half of f14-f31, so save both halves (psq_st) and the exact doubles (stfd). The
	   harness has no paired singles: there the step is skipped. */
	lis 12, sim@ha
	lwz 12, sim@l(12)
	cmpwi 12, 0
	bne 1f
	.long 0xf1c10090
	.long 0xf1e10098
	.long 0xf20100a0
	.long 0xf22100a8
	.long 0xf24100b0
	.long 0xf26100b8
	.long 0xf28100c0
	.long 0xf2a100c8
	.long 0xf2c100d0
	.long 0xf2e100d8
	.long 0xf30100e0
	.long 0xf32100e8
	.long 0xf34100f0
	.long 0xf36100f8
	.long 0xf3810100
	.long 0xf3a10108
	.long 0xf3c10110
	.long 0xf3e10118
	stfd 14, 0x120(1)
	stfd 15, 0x128(1)
	stfd 16, 0x130(1)
	stfd 17, 0x138(1)
	stfd 18, 0x140(1)
	stfd 19, 0x148(1)
	stfd 20, 0x150(1)
	stfd 21, 0x158(1)
	stfd 22, 0x160(1)
	stfd 23, 0x168(1)
	stfd 24, 0x170(1)
	stfd 25, 0x178(1)
	stfd 26, 0x180(1)
	stfd 27, 0x188(1)
	stfd 28, 0x190(1)
	stfd 29, 0x198(1)
	stfd 30, 0x1a0(1)
	stfd 31, 0x1a8(1)
1:
	stw 3, 0x08(1)
	stw 4, 0x0c(1)
	stw 5, 0x10(1)
	stw 6, 0x14(1)
	stw 7, 0x18(1)
	stw 8, 0x1c(1)
	stw 9, 0x20(1)
	stw 10, 0x24(1)
	stfd 1, 0x28(1)
	stfd 2, 0x30(1)
	stfd 3, 0x38(1)
	stfd 4, 0x40(1)
	stfd 5, 0x48(1)
	stfd 6, 0x50(1)
	stfd 7, 0x58(1)
	stfd 8, 0x60(1)
	stw 2, 0x68(1)
	stw 13, 0x6c(1)
	mr 3, 11
	addi 4, 1, 0x08
	addi 5, 1, 0x28
	addi 6, 1, 0x1b8         /* caller's parameter area (stack arguments) */
	bl hle_dispatch          /* returns r3:r4 */
	stw 3, 0x70(1)
	stw 4, 0x74(1)
	lis 12, sim@ha
	lwz 12, sim@l(12)
	cmpwi 12, 0
	bne 2f
	.long 0xe1c10090
	.long 0xe1e10098
	.long 0xe20100a0
	.long 0xe22100a8
	.long 0xe24100b0
	.long 0xe26100b8
	.long 0xe28100c0
	.long 0xe2a100c8
	.long 0xe2c100d0
	.long 0xe2e100d8
	.long 0xe30100e0
	.long 0xe32100e8
	.long 0xe34100f0
	.long 0xe36100f8
	.long 0xe3810100
	.long 0xe3a10108
	.long 0xe3c10110
	.long 0xe3e10118
	lfd 14, 0x120(1)
	lfd 15, 0x128(1)
	lfd 16, 0x130(1)
	lfd 17, 0x138(1)
	lfd 18, 0x140(1)
	lfd 19, 0x148(1)
	lfd 20, 0x150(1)
	lfd 21, 0x158(1)
	lfd 22, 0x160(1)
	lfd 23, 0x168(1)
	lfd 24, 0x170(1)
	lfd 25, 0x178(1)
	lfd 26, 0x180(1)
	lfd 27, 0x188(1)
	lfd 28, 0x190(1)
	lfd 29, 0x198(1)
	lfd 30, 0x1a0(1)
	lfd 31, 0x1a8(1)
2:
	lwz 3, 0x70(1)
	lwz 4, 0x74(1)
	lis 5, hle_fret@ha
	lfd 1, hle_fret@l(5)
	lwz 2, 0x68(1)
	lwz 13, 0x6c(1)
	lwz 0, 0x1b4(1)
	mtlr 0
	addi 1, 1, 0x1b0
	blr

/* call_menu(fn, a0..a5): call a menu function with the menu's r2/r13 */
	.globl call_menu
call_menu:
	stwu 1, -0x20(1)
	mflr 0
	stw 0, 0x24(1)
	stw 2, 0x08(1)
	stw 13, 0x0c(1)
	mtctr 3
	mr 3, 4
	mr 4, 5
	mr 5, 6
	mr 6, 7
	mr 7, 8
	mr 8, 9
	lis 11, menu_r2@ha
	lwz 2, menu_r2@l(11)
	lis 11, menu_r13@ha
	lwz 13, menu_r13@l(11)
	bctrl
	lwz 2, 0x08(1)
	lwz 13, 0x0c(1)
	lwz 0, 0x24(1)
	mtlr 0
	addi 1, 1, 0x20
	blr

/* ctx_switch(save, load): callee-saved state only */
	.globl ctx_switch
ctx_switch:
	mflr 0
	stw 0, 0(3)
	stw 1, 4(3)
	stw 2, 8(3)
	mfcr 0
	stw 0, 12(3)
	stmw 13, 16(3)            /* r13..r31 -> 16..91 */
	stfd 14, 96(3)
	stfd 15, 104(3)
	stfd 16, 112(3)
	stfd 17, 120(3)
	stfd 18, 128(3)
	stfd 19, 136(3)
	stfd 20, 144(3)
	stfd 21, 152(3)
	stfd 22, 160(3)
	stfd 23, 168(3)
	stfd 24, 176(3)
	stfd 25, 184(3)
	stfd 26, 192(3)
	stfd 27, 200(3)
	stfd 28, 208(3)
	stfd 29, 216(3)
	stfd 30, 224(3)
	stfd 31, 232(3)
	/* Broadway: the second paired-single halves too (the menu keeps vectors in f14-f31) */
	.long 0xf1c300f0            /* psq_st f14, 240(r3), 0, 0 */
	.long 0xf1e300f8            /* psq_st f15, 248(r3), 0, 0 */
	.long 0xf2030100            /* psq_st f16, 256(r3), 0, 0 */
	.long 0xf2230108            /* psq_st f17, 264(r3), 0, 0 */
	.long 0xf2430110            /* psq_st f18, 272(r3), 0, 0 */
	.long 0xf2630118            /* psq_st f19, 280(r3), 0, 0 */
	.long 0xf2830120            /* psq_st f20, 288(r3), 0, 0 */
	.long 0xf2a30128            /* psq_st f21, 296(r3), 0, 0 */
	.long 0xf2c30130            /* psq_st f22, 304(r3), 0, 0 */
	.long 0xf2e30138            /* psq_st f23, 312(r3), 0, 0 */
	.long 0xf3030140            /* psq_st f24, 320(r3), 0, 0 */
	.long 0xf3230148            /* psq_st f25, 328(r3), 0, 0 */
	.long 0xf3430150            /* psq_st f26, 336(r3), 0, 0 */
	.long 0xf3630158            /* psq_st f27, 344(r3), 0, 0 */
	.long 0xf3830160            /* psq_st f28, 352(r3), 0, 0 */
	.long 0xf3a30168            /* psq_st f29, 360(r3), 0, 0 */
	.long 0xf3c30170            /* psq_st f30, 368(r3), 0, 0 */
	.long 0xf3e30178            /* psq_st f31, 376(r3), 0, 0 */
	.long 0xe1c400f0            /* psq_l f14, 240(r4), 0, 0 */
	.long 0xe1e400f8            /* psq_l f15, 248(r4), 0, 0 */
	.long 0xe2040100            /* psq_l f16, 256(r4), 0, 0 */
	.long 0xe2240108            /* psq_l f17, 264(r4), 0, 0 */
	.long 0xe2440110            /* psq_l f18, 272(r4), 0, 0 */
	.long 0xe2640118            /* psq_l f19, 280(r4), 0, 0 */
	.long 0xe2840120            /* psq_l f20, 288(r4), 0, 0 */
	.long 0xe2a40128            /* psq_l f21, 296(r4), 0, 0 */
	.long 0xe2c40130            /* psq_l f22, 304(r4), 0, 0 */
	.long 0xe2e40138            /* psq_l f23, 312(r4), 0, 0 */
	.long 0xe3040140            /* psq_l f24, 320(r4), 0, 0 */
	.long 0xe3240148            /* psq_l f25, 328(r4), 0, 0 */
	.long 0xe3440150            /* psq_l f26, 336(r4), 0, 0 */
	.long 0xe3640158            /* psq_l f27, 344(r4), 0, 0 */
	.long 0xe3840160            /* psq_l f28, 352(r4), 0, 0 */
	.long 0xe3a40168            /* psq_l f29, 360(r4), 0, 0 */
	.long 0xe3c40170            /* psq_l f30, 368(r4), 0, 0 */
	.long 0xe3e40178            /* psq_l f31, 376(r4), 0, 0 */
	lfd 14, 96(4)
	lfd 15, 104(4)
	lfd 16, 112(4)
	lfd 17, 120(4)
	lfd 18, 128(4)
	lfd 19, 136(4)
	lfd 20, 144(4)
	lfd 21, 152(4)
	lfd 22, 160(4)
	lfd 23, 168(4)
	lfd 24, 176(4)
	lfd 25, 184(4)
	lfd 26, 192(4)
	lfd 27, 200(4)
	lfd 28, 208(4)
	lfd 29, 216(4)
	lfd 30, 224(4)
	lfd 31, 232(4)
	lmw 13, 16(4)
	lwz 0, 12(4)
	mtcr 0
	lwz 2, 8(4)
	lwz 1, 4(4)
	lwz 0, 0(4)
	mtlr 0
	blr

/* first run of a new thread: r14 = entry, r15 = argc, r16 = argv (menu SDA already in r2/r13) */
	.globl thread_trampoline
thread_trampoline:
	mtctr 14
	mr 3, 15
	mr 4, 16
	bctrl
	bl thread_exit_c
1:	b 1b
