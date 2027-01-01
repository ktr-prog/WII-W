#pragma once
#include "processor.h"
static inline u64 gettime(void) { u32 hi, lo, hi2; do { __asm__ volatile("mftbu %0; mftb %1; mftbu %2" : "=r"(hi), "=r"(lo), "=r"(hi2)); } while (hi != hi2); return ((u64)hi << 32) | lo; }
static inline u32 diff_ticks(u64 a, u64 b) { return (u32)(b - a); }
