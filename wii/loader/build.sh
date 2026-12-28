#!/bin/bash
# Builds wii/build/wiiumenu.dol: runtime + converted Wii U Menu image.
# Needs: python3 -m ziglang (pip install ziglang), wii/vanilla/men.rpx (from your dump).
set -e
cd "$(dirname "$0")"
B=../build
mkdir -p $B
[ -f $B/menu.img ] && [ $B/menu.img -nt ../vanilla/men.rpx ] || python3 ../tools/rpx2wii.py ../vanilla/men.rpx $B/menu.img
Z="python3 -m ziglang"
F="-target powerpc-freestanding-eabihf -mcpu=750 -mhard-float"
$Z cc $F -O2 -g0 -ffreestanding -fno-builtin -nostdlib -fno-pic -fno-stack-protector -fomit-frame-pointer \
   -Wall -Werror -Wno-unused-function -Wno-unused-variable -Wno-unused-but-set-variable -c rt.c -o $B/rt.o
$Z cc $F -c crt0.S -o $B/crt0.o 2>/dev/null
$Z cc $F -c switch.S -o $B/switch.o 2>/dev/null
$Z cc $F -c menuimg.S -o $B/menuimg.o 2>/dev/null
$Z ld.lld -T link.ld -o $B/wiiumenu.elf $B/crt0.o $B/rt.o $B/switch.o $B/menuimg.o -static
python3 ../tools/elf2dol.py $B/wiiumenu.elf $B/wiiumenu.dol
