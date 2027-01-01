#pragma once
#include "processor.h"
typedef void (*raw_irq_handler_t)(u32 irq, void *ctx);
#define IRQ_PI_CP 0
#define IRQ_PI_PETOKEN 1
#define IRQ_PI_PEFINISH 2
#define IRQMASK(i) (0)
static inline raw_irq_handler_t IRQ_Request(u32 n, raw_irq_handler_t h, void *c) { (void)n; (void)h; (void)c; return 0; }
static inline void __UnmaskIrq(u32 m) { (void)m; }
