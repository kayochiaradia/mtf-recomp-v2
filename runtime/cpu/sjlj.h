// Guest setjmp / longjmp across lifted functions. doc: docs/dev/reference/threads.md#leaving-guest-code
#pragma once
#include "cpu.h"

// A guest longjmp restores the registers and branches to setjmp's return address, inside the function that called
// setjmp. When c->pc falls in one of this thread's live setjmp owners (rt_sj_owner), the host stack is unwound to it
// and its body resumes at c->pc; otherwise this returns and the caller reports the bad branch.
void rt_sj_resume(Cpu *c);
