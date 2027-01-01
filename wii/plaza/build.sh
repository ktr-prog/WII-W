#!/bin/bash
# Builds wii/build/plaza/boot.dol: the Wii-native Mii Plaza (docs/plans/wii-native-plaza.md).
# Needs: python3 -m ziglang (pip install ziglang).
set -e
cd "$(dirname "$0")"
B=../build/plaza
mkdir -p $B
Z="python3 -m ziglang"
F="-target powerpc-freestanding-eabihf -mcpu=750 -mhard-float"
C="-O2 -g0 -ffreestanding -fno-builtin -nostdlib -fno-pic -fno-stack-protector -fomit-frame-pointer"
$Z cc $F $C -D__wii__ -Ishim -Iogc -Wno-everything -c ogc/gx.c -o $B/gx.o
$Z cc $F $C -D__wii__ -Ishim -Iogc -Wall -Werror -Wno-unused-function -c main.c -o $B/main.o
$Z cc $F $C -Wall -Werror -Wno-unused-function -Wno-unused-variable -Wno-unused-but-set-variable -c plat.c -o $B/plat.o
$Z cc $F -c crt0.S -o $B/crt0.o 2>/dev/null
$Z ld.lld -T link.ld -o $B/plaza.elf $B/crt0.o $B/main.o $B/plat.o $B/gx.o -static
python3 ../tools/elf2dol.py $B/plaza.elf $B/boot.dol
