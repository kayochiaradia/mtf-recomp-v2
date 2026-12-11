// platform.h on Windows: watched pages (plat_watch_begin). doc: docs/dev/reference/nvn-objects.md#the-probe
//
// A vectored handler ahead of the runtime's own (plat_win32.c): an access violation on a page the caller watches is
// reported, the page opened read-write and the trap flag set, so the instruction runs once; the single-step exception
// that follows closes the page again and clears the flag. Written for mtf-recomp-v2 (the debugger's way of watching
// memory without a debugger).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "../platform.h"

#define TRAP_FLAG 0x100u
#define MAX_OPEN 8   // pages one instruction may touch (a string move across a page and its source)

static PlatWatchFn g_fn;
static void *g_ctx;
static PVOID g_handler;
static struct { uint64_t page; int prot; } g_open[MAX_OPEN];   // opened for the instruction under way
static int g_nopen;

static DWORD win_prot(int prot) {
    return prot == PLAT_PROT_RW ? PAGE_READWRITE : prot == PLAT_PROT_READ ? PAGE_READONLY : PAGE_NOACCESS;
}

static LONG CALLBACK on_watch(PEXCEPTION_POINTERS e) {
    DWORD code = e->ExceptionRecord->ExceptionCode;
    DWORD old;
    if (code == EXCEPTION_ACCESS_VIOLATION && e->ExceptionRecord->NumberParameters >= 2 && g_nopen < MAX_OPEN) {
        uint64_t addr = (uint64_t)e->ExceptionRecord->ExceptionInformation[1];
        int prot = g_fn(g_ctx, addr, e->ExceptionRecord->ExceptionInformation[0] == 1);
        if (prot < 0) return EXCEPTION_CONTINUE_SEARCH;
        uint64_t page = addr & ~0xFFFull;
        if (!VirtualProtect((void *)(uintptr_t)page, 0x1000, PAGE_READWRITE, &old)) return EXCEPTION_CONTINUE_SEARCH;
        g_open[g_nopen].page = page, g_open[g_nopen].prot = prot, g_nopen++;
        e->ContextRecord->EFlags |= TRAP_FLAG;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (code == EXCEPTION_SINGLE_STEP && g_nopen) {
        for (int i = 0; i < g_nopen; i++)
            VirtualProtect((void *)(uintptr_t)g_open[i].page, 0x1000, win_prot(g_open[i].prot), &old);
        g_nopen = 0;
        e->ContextRecord->EFlags &= ~TRAP_FLAG;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

int plat_watch_begin(PlatWatchFn fn, void *ctx) {
    if (g_handler || !fn) return 0;
    g_fn = fn, g_ctx = ctx, g_nopen = 0;
    g_handler = AddVectoredExceptionHandler(1, on_watch);   // first: ahead of the runtime's fault hooks
    return g_handler != NULL;
}

void plat_watch_end(void) {
    if (g_handler) RemoveVectoredExceptionHandler(g_handler);
    g_handler = NULL;
    g_fn = NULL;
}
