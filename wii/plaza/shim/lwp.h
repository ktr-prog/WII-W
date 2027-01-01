#pragma once
#include "processor.h"
typedef u32 lwp_t;
typedef u32 lwpq_t;
#define LWP_THREAD_NULL 0xffffffff
static inline s32 LWP_InitQueue(lwpq_t *q) { *q = 0; return 0; }
static inline s32 LWP_ThreadSleep(lwpq_t q) { (void)q; return 0; }
static inline void LWP_ThreadBroadcast(lwpq_t q) { (void)q; }
static inline lwp_t LWP_GetSelf(void) { return 1; }
static inline s32 LWP_SuspendThread(lwp_t t) { (void)t; return 0; }
static inline s32 LWP_ResumeThread(lwp_t t) { (void)t; return 0; }
