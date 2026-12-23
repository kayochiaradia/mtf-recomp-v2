// platform.h on Windows: what the system says about this process's memory and threads, for the run's reports.
// doc: docs/dev/reference/memory-budget.md#what-the-system-reports
//
// Memory: the commit charge and the working sets from GetProcessMemoryInfo, the committed regions from VirtualQuery,
// the pages of a region that are in RAM from QueryWorkingSetEx (one entry per page: a walk of 8 GiB of committed
// memory takes a few tenths of a second, so reports ask for it only when they are written). Threads: a ToolHelp
// snapshot for the ones alive (their description as the name), and a table of the ones plat_thread_start made that
// have ended, filled by plat_win32.c as each one returns.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
#include <stdio.h>
#include <string.h>
#include <tlhelp32.h>

#include "../platform.h"
#include "plat_win32_int.h"

// PROCESS_MEMORY_COUNTERS_EX2 (Windows 10 22H2 and later) adds the private working set; older headers lack it.
typedef struct {
    DWORD cb, PageFaultCount;
    SIZE_T PeakWorkingSetSize, WorkingSetSize, QuotaPeakPagedPoolUsage, QuotaPagedPoolUsage, QuotaPeakNonPagedPoolUsage,
        QuotaNonPagedPoolUsage, PagefileUsage, PeakPagefileUsage, PrivateUsage, PrivateWorkingSetSize;
    ULONG64 SharedCommitUsage;
} Counters2;

void plat_process_memory_ex(PlatProcMem *m) {
    memset(m, 0, sizeof *m);
    Counters2 c = {.cb = sizeof c};
    if (!K32GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&c, sizeof c)) {
        c.cb = sizeof(PROCESS_MEMORY_COUNTERS_EX);   // a system before the longer structure: no private working set
        c.PrivateWorkingSetSize = 0;
        if (!K32GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&c, c.cb)) return;
    }
    m->commit = c.PrivateUsage, m->commit_peak = c.PeakPagefileUsage;
    m->private_ws = c.PrivateWorkingSetSize, m->ws = c.WorkingSetSize, m->ws_peak = c.PeakWorkingSetSize;
    MEMORYSTATUSEX ms = {.dwLength = sizeof ms};
    if (GlobalMemoryStatusEx(&ms)) {
        m->ram_total = ms.ullTotalPhys, m->ram_free = ms.ullAvailPhys;
        m->commit_limit = ms.ullTotalPageFile, m->commit_used = ms.ullTotalPageFile - ms.ullAvailPageFile;
    }
}

enum { BATCH = 16384 };   // pages asked of QueryWorkingSetEx at a time (256 KiB of entries)

static uint64_t resident_of(uint64_t base, uint64_t size) {
    static PSAPI_WORKING_SET_EX_INFORMATION info[BATCH];
    static SRWLOCK lock = SRWLOCK_INIT;
    uint64_t in_ram = 0;
    AcquireSRWLockExclusive(&lock);
    for (uint64_t at = base; at < base + size;) {
        uint64_t pages = (base + size - at) >> 12;
        DWORD n = pages < BATCH ? (DWORD)pages : BATCH;
        for (DWORD i = 0; i < n; i++) info[i].VirtualAddress = (PVOID)(uintptr_t)(at + ((uint64_t)i << 12));
        if (!K32QueryWorkingSetEx(GetCurrentProcess(), info, n * (DWORD)sizeof info[0])) break;
        for (DWORD i = 0; i < n; i++) in_ram += info[i].VirtualAttributes.Valid ? 4096 : 0;
        at += (uint64_t)n << 12;
    }
    ReleaseSRWLockExclusive(&lock);
    return in_ram;
}

static int kind_of(DWORD type) {
    return type == MEM_IMAGE ? PLAT_MEM_IMAGE : type == MEM_MAPPED ? PLAT_MEM_MAPPED : PLAT_MEM_PRIVATE;
}

void plat_mem_walk(PlatMemWalkFn fn, void *ctx, int want_resident) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    uint64_t at = (uint64_t)(uintptr_t)si.lpMinimumApplicationAddress, end = (uint64_t)(uintptr_t)si.lpMaximumApplicationAddress;
    MEMORY_BASIC_INFORMATION mi;
    while (at < end && VirtualQuery((void *)(uintptr_t)at, &mi, sizeof mi) == sizeof mi) {
        uint64_t base = (uint64_t)(uintptr_t)mi.BaseAddress, size = mi.RegionSize;
        if (mi.State == MEM_COMMIT) {
            PlatMemRegion r = {base, size, want_resident ? resident_of(base, size) : 0,
                               (uint64_t)(uintptr_t)mi.AllocationBase, kind_of(mi.Type)};
            if (!fn(ctx, &r)) return;
        }
        at = base + size;
    }
}

int plat_mem_usage(uint64_t addr, uint64_t n, uint64_t *committed, uint64_t *resident) {
    *committed = *resident = 0;
    uint64_t at = addr & ~0xfffull, end = (addr + n + 0xfff) & ~0xfffull;
    MEMORY_BASIC_INFORMATION mi;
    while (at < end) {
        if (VirtualQuery((void *)(uintptr_t)at, &mi, sizeof mi) != sizeof mi) return 0;
        uint64_t stop = (uint64_t)(uintptr_t)mi.BaseAddress + mi.RegionSize;
        if (stop > end) stop = end;
        if (mi.State == MEM_COMMIT) *committed += stop - at, *resident += resident_of(at, stop - at);
        at = stop;
    }
    return 1;
}

int plat_exe_image(uint64_t *base, uint64_t *size) {
    MODULEINFO mi;
    HMODULE exe = GetModuleHandleW(NULL);
    if (!exe || !K32GetModuleInformation(GetCurrentProcess(), exe, &mi, sizeof mi)) return 0;
    *base = (uint64_t)(uintptr_t)mi.lpBaseOfDll, *size = mi.SizeOfImage;
    return 1;
}

int plat_exe_code(uint64_t *base, uint64_t *size) {
    const char *exe = (const char *)GetModuleHandleW(NULL);
    const IMAGE_NT_HEADERS *nt = (const void *)(exe + ((const IMAGE_DOS_HEADER *)exe)->e_lfanew);
    const IMAGE_SECTION_HEADER *s = IMAGE_FIRST_SECTION(nt);
    *size = 0;
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++)   // the largest: the lifted code and the runtime's, .text
        if ((s[i].Characteristics & IMAGE_SCN_MEM_EXECUTE) && s[i].Misc.VirtualSize > *size)
            *base = (uint64_t)(uintptr_t)(exe + s[i].VirtualAddress), *size = s[i].Misc.VirtualSize;
    return *size != 0;
}

int plat_thread_stack(uint64_t *lo, uint64_t *hi) {
    ULONG_PTR l, h;
    GetCurrentThreadStackLimits(&l, &h);
    *lo = l, *hi = h;
    return 1;
}

// ---- threads
enum { MAX_ENDED = 512 };
static struct { uint32_t id; uint64_t user_ns, kernel_ns, cycles; char name[48]; } g_ended[MAX_ENDED];
static int g_nended;
static SRWLOCK g_ended_lock = SRWLOCK_INIT;

static uint64_t ft_ns(FILETIME f) { return (((uint64_t)f.dwHighDateTime << 32) | f.dwLowDateTime) * 100; }

// QueryThreadCycleTime counts in the processor's time stamp counter: its rate is measured against the performance
// counter from the program's start to the moment of asking (a run lasts seconds at least).
static uint64_t g_tsc0, g_qpc0;
__attribute__((constructor)) static void cycles_start(void) {
    LARGE_INTEGER q;
    QueryPerformanceCounter(&q);
    g_tsc0 = __builtin_ia32_rdtsc(), g_qpc0 = (uint64_t)q.QuadPart;
}
double plat_win32_ns_per_cycle(void) {
    LARGE_INTEGER q, f;
    QueryPerformanceCounter(&q), QueryPerformanceFrequency(&f);
    uint64_t dt = __builtin_ia32_rdtsc() - g_tsc0, dq = (uint64_t)q.QuadPart - g_qpc0;
    return dt && dq ? (double)dq * 1e9 / (double)f.QuadPart / (double)dt : 0;
}

uint64_t plat_thread_run_ns(void) {
    ULONG64 cycles = 0;
    if (!QueryThreadCycleTime(GetCurrentThread(), &cycles)) return 0;
    return (uint64_t)((double)cycles * plat_win32_ns_per_cycle());
}

void plat_win32_thread_ended(const char *name) {
    FILETIME c, e, k, u;
    if (!GetThreadTimes(GetCurrentThread(), &c, &e, &k, &u)) return;
    ULONG64 cycles = 0;
    QueryThreadCycleTime(GetCurrentThread(), &cycles);
    AcquireSRWLockExclusive(&g_ended_lock);
    // past the table's room the last row gathers the rest (a run starts a few hundred threads at most)
    int i = g_nended < MAX_ENDED ? g_nended++ : MAX_ENDED - 1;
    if (i == MAX_ENDED - 1 && g_ended[i].id) {
        g_ended[i].user_ns += ft_ns(u), g_ended[i].kernel_ns += ft_ns(k), g_ended[i].cycles += cycles;
        snprintf(g_ended[i].name, sizeof g_ended[i].name, "(more ended threads)");
    } else {
        g_ended[i].id = GetCurrentThreadId(), g_ended[i].user_ns = ft_ns(u), g_ended[i].kernel_ns = ft_ns(k);
        g_ended[i].cycles = cycles;
        snprintf(g_ended[i].name, sizeof g_ended[i].name, "%s", name && *name ? name : "(unnamed)");
    }
    ReleaseSRWLockExclusive(&g_ended_lock);
}

int plat_threads_list(PlatThreadInfo *out, int cap) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return -1;
    DWORD pid = GetCurrentProcessId();
    double per = plat_win32_ns_per_cycle();
    THREADENTRY32 te = {.dwSize = sizeof te};
    int n = 0;
    for (BOOL ok = Thread32First(snap, &te); ok && n < cap; ok = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != pid) continue;
        HANDLE h = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, te.th32ThreadID);
        if (!h) continue;
        FILETIME c, e, k, u;
        if (GetThreadTimes(h, &c, &e, &k, &u)) {
            PlatThreadInfo *t = &out[n++];
            memset(t, 0, sizeof *t);
            t->id = te.th32ThreadID, t->alive = 1, t->user_ns = ft_ns(u), t->kernel_ns = ft_ns(k);
            ULONG64 cycles = 0;
            if (QueryThreadCycleTime(h, &cycles)) t->run_ns = (uint64_t)((double)cycles * per);
            PWSTR w = NULL;
            if (SUCCEEDED(GetThreadDescription(h, &w)) && w) {
                WideCharToMultiByte(CP_UTF8, 0, w, -1, t->name, sizeof t->name - 1, NULL, NULL);
                LocalFree(w);
            }
        }
        CloseHandle(h);
    }
    CloseHandle(snap);
    AcquireSRWLockExclusive(&g_ended_lock);
    for (int i = 0; i < g_nended && n < cap; i++) {
        PlatThreadInfo *t = &out[n++];
        memset(t, 0, sizeof *t);
        t->id = g_ended[i].id, t->user_ns = g_ended[i].user_ns, t->kernel_ns = g_ended[i].kernel_ns;
        t->run_ns = (uint64_t)((double)g_ended[i].cycles * per);
        snprintf(t->name, sizeof t->name, "%s", g_ended[i].name);
    }
    ReleaseSRWLockExclusive(&g_ended_lock);
    return n;
}
