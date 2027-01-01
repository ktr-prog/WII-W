/* shim for libogc processor.h / asm.h: only what gx.c needs (no interrupts in this app) */
#pragma once
#include <gctypes.h>
#define _SHIFTL(v, s, w) ((u32)(((u32)(v) & ((0x01 << (w)) - 1)) << (s)))
#define _SHIFTR(v, s, w) ((u32)(((u32)(v) >> (s)) & ((0x01 << (w)) - 1)))
#define _CPU_ISR_Disable(l) do { (l) = 0; } while (0)
#define _CPU_ISR_Restore(l) do { (void)(l); } while (0)
#define _CPU_ISR_Flash(l) do { (void)(l); } while (0)
#define ppcsync() __asm__ volatile("sync" ::: "memory")
#define _sync() __asm__ volatile("sync" ::: "memory")
#define mfspr(r) ({ u32 _v; __asm__ volatile("mfspr %0," #r : "=r"(_v)); _v; })
#define mtspr(r, v) __asm__ volatile("mtspr " #r ",%0" :: "r"((u32)(v)))
#define mfhid2() mfspr(920)
#define mthid2(v) mtspr(920, v)
#define mfwpar() mfspr(921)
#define mtwpar(v) mtspr(921, v)
#define cntlzw(v) ({ u32 _r; __asm__("cntlzw %0,%1" : "=r"(_r) : "r"((u32)(v))); _r; })
#define MEM_VIRTUAL_TO_PHYSICAL(p) ((u32)(p) & ~0xC0000000)
#define MEM_PHYSICAL_TO_K0(p) ((void *)((u32)(p) | 0x80000000))
#define MEM_K0_TO_PHYSICAL(p) ((u32)(p) & ~0x80000000)
#define TB_BUS_CLOCK 243000000u
#ifndef TRUE
#define TRUE 1
#define FALSE 0
#endif
typedef int BOOL;
