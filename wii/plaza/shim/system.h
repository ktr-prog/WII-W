#pragma once
#include "processor.h"
typedef struct { void *node[2]; void *fn; u32 prio; } sys_resetinfo;
static inline void SYS_RegisterResetFunc(sys_resetinfo *r) { (void)r; }
