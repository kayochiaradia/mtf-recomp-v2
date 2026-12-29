// Windows: a thread's stack that cannot grow because the PC is out of commit (RAM plus the page file) waits for it.
// doc: docs/dev/reference/memory.md#a-stack-that-cannot-grow
//
// Adapted from mkw-recomp's win32_stack.c (MIT, Copyright (c) 2026 Adrià, a6734383 and 5b210b4e); THIRD_PARTY_NOTICES.md.
// A stack is reserved whole (256 MiB for a guest thread) and committed page by page. When Windows cannot commit the next
// page it raises a stack overflow with the stack nearly unused, and no call of ours was refused, so mem_wait never sees
// it. Changed: the bound is the caller's, and the log line goes through a hook, as the platform does not know the log.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>

#include "../platform.h"
#include "plat_win32_int.h"

#define PAGE 0x1000u
#define ROOM 0x10000u       // committed at once below the stack; under twice this left of the reservation, it is used up
#define SPARE (1u << 20)    // committed at the start, given back for the ROOM of a report when no memory came
#define STEP_MS 50
#define WAIT_MS 5000
// Kept below each stack for the exception itself: Windows writes the registers on the stack before any handler runs.
#define GUARANTEE 0x8000u
#define SMALLEST 0x40000u   // a stack under 256 KiB (the self-tests') keeps all of it

static void *volatile g_spare;
static void (*g_said)(int ms, uint64_t unused, int given);

void plat_win32_stack_thread(size_t reserved) {
    ULONG n = GUARANTEE;
    if (!reserved || reserved >= SMALLEST) SetThreadStackGuarantee(&n);
}

void plat_stack_hook(void (*said)(int ms, uint64_t unused, int given)) {
    g_said = said;
    if (!g_spare) g_spare = VirtualAlloc(NULL, SPARE, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
}

// Until ROOM is committed there may be little stack left: only system calls here, no log line. The pages are committed
// as guard pages, which Windows turns into stack one by one, moving the thread's limit itself.
int plat_win32_stack_grow(void) {
    MEMORY_BASIC_INFORMATION m;
    char *low = (char *)((uintptr_t)&m & ~(uintptr_t)(PAGE - 1));   // down to the last committed page
    for (;; low -= PAGE) {
        if (!VirtualQuery(low - PAGE, &m, sizeof m)) return 0;
        if (m.State != MEM_COMMIT) break;
    }
    size_t left = (size_t)(low - (char *)m.AllocationBase);
    if (m.State != MEM_RESERVE || left < 2 * ROOM) return 0;   // a stack really used up
    int ms = 0, gave_up = 0;
    while (!VirtualAlloc(low - ROOM, ROOM, MEM_COMMIT, PAGE_READWRITE | PAGE_GUARD)) {
        DWORD e = GetLastError();
        if (gave_up || (e != ERROR_COMMITMENT_LIMIT && e != ERROR_NOT_ENOUGH_MEMORY)) return 0;
        if (ms < WAIT_MS) {
            Sleep(STEP_MS);
            ms += STEP_MS;
            continue;
        }
        void *s = InterlockedExchangePointer(&g_spare, NULL);
        if (!s) return 0;
        VirtualFree(s, 0, MEM_RELEASE);
        gave_up = 1;
    }
    if (g_said) g_said(ms, left, !gave_up);
    return !gave_up;   // given up: the crash report, which has room now
}
