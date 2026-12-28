/* Wii U Menu, converted by wii/tools/rpx2wii.py, linked at its run address */
	.section .menuimg,"awx"
	.globl menu_image
menu_image:
	.incbin "../build/menu.img"
	.section .rodata
	.balign 4
	.globl menu_meta
menu_meta:
	.incbin "../build/menu.img.meta"
	.globl menu_meta_end
menu_meta_end:
