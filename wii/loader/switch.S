/* HLE entry and thread context switching */
	.text
/* Every imported function stub does: li r11,<id> ; b 0x80400000 ; and 0x80400000 holds "b hle_entry".
   LR still points back into the menu. */
	.globl hle_entry
hle_entry:
	stwu 1, -0x90(1)
	mflr 0
	stw 0, 0x94(1)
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
	addi 6, 1, 0x98          /* caller's parameter area (stack arguments) */
	bl hle_dispatch          /* returns r3:r4 */
	lis 5, hle_fret@ha
	lfd 1, hle_fret@l(5)
	lwz 2, 0x68(1)
	lwz 13, 0x6c(1)
	lwz 0, 0x94(1)
	mtlr 0
	addi 1, 1, 0x90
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
