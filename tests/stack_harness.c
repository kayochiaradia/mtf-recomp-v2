// The harness of test_win32_stack.py: runtime/platform/win32/plat_win32_stack.c as a whole, against the real Win32. A
// job limits what this process may commit, which refuses a stack page with the same error as a full page file.
// Adapted from mkw-recomp tests/runtime/platform/test_win32_stack.c (MIT, Copyright (c) 2026 Adrià, 5b210b4e).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "win32/plat_win32_stack.c"

static char *ballast[4096];
static int nballast;
static HANDLE full;
static int offset;

static void said(int ms, uint64_t unused, int given) {
    printf("waited %s %s\n", ms >= WAIT_MS ? "all" : ms ? "some" : "none", given ? "given" : unused ? "refused" : "?");
    fflush(stdout);
}

static LONG CALLBACK handler(EXCEPTION_POINTERS *ep) {   // as on_exception: grow, else the report, which needs stack
    if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_STACK_OVERFLOW) return EXCEPTION_CONTINUE_SEARCH;
    if (plat_win32_stack_grow()) return EXCEPTION_CONTINUE_EXECUTION;
    volatile char big[12000];
    memset((char *)big, 1, sizeof big);
    printf("report\n");
    fflush(stdout);
    ExitProcess(71);
}

static __attribute__((noinline)) int deep(int n) {   // frames of nearly a page
    volatile char b[3600];
    b[0] = (char)n;
    return n <= 0 ? b[0] : deep(n - 1) + b[0];
}

static DWORD WINAPI worker(LPVOID forever) {
    plat_win32_stack_thread(64u << 20);
    WaitForSingleObject(full, INFINITE);
    volatile char *shift = __builtin_alloca(offset);   // where in its page the stack runs out
    shift[0] = 0;
    deep(forever ? 1 << 30 : 600);   // 2 MB of stack, or all of it
    printf("done\n");
    fflush(stdout);
    return 0;
}

static DWORD WINAPI giver(LPVOID p) {
    (void)p;
    WaitForSingleObject(full, INFINITE);
    Sleep(300);
    for (int i = 0; i < nballast; i++) VirtualFree(ballast[i], 0, MEM_RELEASE);
    return 0;
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "gives";
    offset = argc > 2 ? atoi(argv[2]) : 16;
    printf("start\n");
    fflush(stdout);
    plat_stack_hook(said);
    AddVectoredExceptionHandler(1, handler);
    SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);
    full = CreateEventW(NULL, TRUE, FALSE, NULL);
    HANDLE w = CreateThread(NULL, 64u << 20, worker, !strcmp(mode, "endless") ? &full : NULL,
                            STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (!strcmp(mode, "gives")) CreateThread(NULL, 0, giver, NULL, 0, NULL);
    Sleep(100);
    if (strcmp(mode, "endless")) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION l = {0};
        l.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_PROCESS_MEMORY;
        l.ProcessMemoryLimit = 128u << 20;
        HANDLE job = CreateJobObjectW(NULL, NULL);
        if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &l, sizeof l) ||
            !AssignProcessToJobObject(job, GetCurrentProcess()))
            return printf("no job %lu\n", GetLastError()), 2;
        for (size_t n = 1u << 20; n >= PAGE; n /= 2)
            while (nballast < 4096 && (ballast[nballast] = VirtualAlloc(NULL, n, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)))
                nballast++;
        if (nballast == 4096) return printf("no limit\n"), 3;
    }
    SetEvent(full);
    WaitForSingleObject(w, INFINITE);
    return 0;
}
