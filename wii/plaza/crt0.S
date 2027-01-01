	.section .text.start,"ax"
	.globl _start
_start:
	/* Kanalstart: Wii startet uns im Realmodus ohne BATs -> selbst einrichten */
	bl 90f
90:	mflr 3
	addi 3, 3, (91f - 90b)
	clrlwi 3, 3, 2
	mfmsr 4
	rlwinm 4, 4, 0, 28, 25
	mtsrr0 3
	mtsrr1 4
	rfi
91:	li 0, 0
	mtspr 528, 0
	mtspr 530, 0
	mtspr 532, 0
	mtspr 534, 0
	mtspr 536, 0
	mtspr 538, 0
	mtspr 540, 0
	mtspr 542, 0
	isync
	lis 3, 0x8000
	ori 3, 3, 0x1fff
	li 4, 2
	mtspr 529, 4
	mtspr 528, 3
	mtspr 537, 4
	mtspr 536, 3
	lis 3, 0xC000
	ori 3, 3, 0x1fff
	li 4, 0x2a
	mtspr 539, 4
	mtspr 538, 3
	lis 3, 0x9000
	ori 3, 3, 0x1fff
	lis 4, 0x1000
	ori 4, 4, 2
	mtspr 533, 4
	mtspr 532, 3
	mtspr 541, 4
	mtspr 540, 3
	lis 3, 0xD000
	ori 3, 3, 0x1fff
	lis 4, 0x1000
	ori 4, 4, 0x2a
	mtspr 543, 4
	mtspr 542, 3
	isync
	mfspr 3, 1008
	ori 3, 3, 0x0c00
	mtspr 1008, 3
	isync
	mfspr 3, 1008
	ori 3, 3, 0xc000
	mtspr 1008, 3
	isync
	mfspr 3, 920
	oris 3, 3, 0xa000
	mtspr 920, 3
	isync
	lis 3, 92f@ha
	addi 3, 3, 92f@l
	mfmsr 4
	ori 4, 4, 0x2032
	rlwinm 4, 4, 0, 17, 15
	rlwinm 4, 4, 0, 26, 24
	mtsrr0 3
	mtsrr1 4
	rfi
92:
	/* Interrupts aus, FPU an */
	mfmsr 3
	rlwinm 3, 3, 0, 17, 15
	ori 3, 3, 0x2000
	mtmsr 3
	isync
	lis 1, __stack_top@ha
	addi 1, 1, __stack_top@l
	li 0, 0
	stwu 0, -16(1)
	/* BSS leeren */
	lis 3, __bss_start@ha
	addi 3, 3, __bss_start@l
	lis 4, __bss_end@ha
	addi 4, 4, __bss_end@l
1:	cmplw 3, 4
	bge 2f
	stw 0, 0(3)
	addi 3, 3, 4
	b 1b
2:	bl rt_main
3:	b 3b
