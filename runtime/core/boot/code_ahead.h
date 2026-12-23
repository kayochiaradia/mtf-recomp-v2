// The program's own code read from the disk ahead of its first use. doc: docs/dev/reference/loader.md#code-read-ahead
#pragma once
#include <stdint.h>

#include "platform/platform.h"

void code_ahead_start(void);   // once, when the boot's own reads are over; returns at once (--code-ahead)
int code_ahead_fits(const PlatProcMem *m, uint64_t bytes);   // 1: enough RAM is free to read bytes ahead
// Calls prefetch(addr, n) over [base, base + size) in order, in pieces. The bytes done: short when a call answers 0.
uint64_t code_ahead_read(uint64_t base, uint64_t size, int (*prefetch)(uint64_t addr, uint64_t n));
