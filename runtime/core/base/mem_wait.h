// A refused allocation waits for memory before the run ends. doc: docs/dev/reference/memory.md#waiting-for-memory
#pragma once
#include <stdint.h>

enum { MEM_TRY_FAILED = -1, MEM_TRY_SHORT, MEM_TRY_OK };   // refused for another reason; for want of memory; done
// Runs attempt(arg), again every 10 ms while it answers MEM_TRY_SHORT, for at most the time mem_wait_set gave. 1 when
// it was done, 0 when it was refused: the caller fails as it would have without the wait. Any thread, a fault handler
// included; the caller's locks stay held. One log line per wait, when it is over.
int mem_wait(const char *what, uint64_t bytes, int (*attempt)(void *arg), void *arg);
void mem_wait_set(int seconds);      // --mem-wait; 0: no wait. Until the first call: 30
uint64_t mem_wait_count(void);       // waits so far, whatever their end
