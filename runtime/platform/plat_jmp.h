// setjmp / longjmp without unwinding, for leaving guest code (ExitThread, a guest longjmp, process exit paths).
// doc: docs/dev/reference/threads.md#leaving-guest-code
//
// The compiler's own __builtin_setjmp / __builtin_longjmp save and restore only the frame, stack and resume address:
// no unwinder runs, so they jump over generated C (which has no unwind tables of interest) on Windows and Linux alike.
// mkw-recomp needed its own assembly (runtime/platform/win32_jmp.c) because ucrtbase's longjmp unwinds and fast-fails
// over frames without SEH data; the builtins avoid the problem without assembly. Rules: plat_longjmp never from the
// function that called plat_setjmp, and the jump returns 1.
#pragma once

typedef void *PlatJmpBuf[5];
#define plat_setjmp(b) __builtin_setjmp(b)
#define plat_longjmp(b) __builtin_longjmp(b, 1)
