// platform.h on Windows: threads, locks, time, faults, process. doc: docs/dev/reference/kernel.md#platform
// Written for mtf-recomp-v2 after mkw-recomp runtime/platform/win32.c @ 6de36c19aea8e8818a0b20ae403e7e72a40a162a
// (MIT, Copyright (c) 2026 Adrià): the same choices (SRW locks and condition variables, QPC time, a high-resolution
// waitable timer for sleeps, a vectored handler for faults).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>
#include <psapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "../plat_profile.h"
#include "../platform.h"
#include "plat_win32_int.h"

_Static_assert(sizeof(SRWLOCK) <= PLAT_SYNC_BYTES, "SRWLOCK");
_Static_assert(sizeof(CONDITION_VARIABLE) <= PLAT_SYNC_BYTES, "CONDITION_VARIABLE");

// ---- threads
// The PlatThread is the caller's (detach frees it at once); the start block is the new thread's, freed by it.
struct PlatThread { HANDLE h; };
typedef struct { PlatThreadFn fn; void *arg; size_t stack; char name[48]; } Start;

// The thread's own high-resolution timer for sleeps (timer_wait), made at its first one, closed when it ends.
static __thread HANDLE t_timer;

static DWORD WINAPI thread_entry(LPVOID p) {
    Start s = *(Start *)p;
    free(p);
    plat_win32_stack_thread(s.stack);
    s.fn(s.arg);
    plat_win32_thread_ended(s.name);   // its CPU time stays in the run's report (plat_threads_list)
    if (t_timer) CloseHandle(t_timer);
    plat_win32_file_thread_ended();
    return 0;
}

PlatThread *plat_thread_start(PlatThreadFn fn, void *arg, size_t stack, const char *name) {
    PlatThread *t = calloc(1, sizeof *t);
    Start *s = malloc(sizeof *s);
    if (!t || !s) {
        free(t);
        free(s);
        return NULL;
    }
    s->fn = fn;
    s->arg = arg;
    s->stack = stack;
    snprintf(s->name, sizeof s->name, "%s", name ? name : "");
    t->h = CreateThread(NULL, stack, thread_entry, s, stack ? STACK_SIZE_PARAM_IS_A_RESERVATION : 0, NULL);
    if (!t->h) {
        free(t);
        free(s);
        return NULL;
    }
    if (name) {
        wchar_t w[64];
        if (MultiByteToWideChar(CP_UTF8, 0, name, -1, w, 64)) SetThreadDescription(t->h, w);
    }
    return t;
}

void plat_thread_join(PlatThread *t) {
    WaitForSingleObject(t->h, INFINITE);
    CloseHandle(t->h);
    free(t);
}

void plat_thread_detach(PlatThread *t) {
    CloseHandle(t->h);
    free(t);
}

uint32_t plat_thread_id(void) { return GetCurrentThreadId(); }
void plat_yield(void) { SwitchToThread(); }
void plat_thread_background(void) { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL); }

void plat_thread_background_io(void) {
    if (!SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN)) plat_thread_background();
    // that mode also marks the pages the thread brings in as the first to be dropped: not wanted for a read ahead
    MEMORY_PRIORITY_INFORMATION m = {MEMORY_PRIORITY_NORMAL};
    SetThreadInformation(GetCurrentThread(), ThreadMemoryPriority, &m, sizeof m);
}

int plat_power_full(void) {
    PROCESS_POWER_THROTTLING_STATE s = {
        .Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION,
        .ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED | PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION};
    return SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &s, sizeof s) != 0;
}

uint32_t plat_cpu_count(void) {
    DWORD n = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    return n ? n : 1;
}

// doc: docs/dev/reference/threads.md#mutex-spin
int plat_has_multiple_cores(void) {
    DWORD_PTR allowed, system;
    DWORD size = 0;
    if (!GetProcessAffinityMask(GetCurrentProcess(), &allowed, &system)) return 0;
    GetLogicalProcessorInformation(NULL, &size);
    SYSTEM_LOGICAL_PROCESSOR_INFORMATION *info = size ? malloc(size) : NULL;
    int cores = 0;
    if (info && GetLogicalProcessorInformation(info, &size))
        for (size_t i = 0; i < size / sizeof *info; i++)
            if (info[i].Relationship == RelationProcessorCore && (info[i].ProcessorMask & allowed)) cores++;
    free(info);
    return cores > 1;
}

int plat_cpu_name(char *out, size_t n) {
    wchar_t w[128];
    DWORD size = sizeof w;
    if (n) out[0] = 0;
    if (!n || RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                           L"ProcessorNameString", RRF_RT_REG_SZ, NULL, w, &size) != ERROR_SUCCESS)
        return 0;
    const wchar_t *s = w;
    while (*s == L' ') s++;   // some processors pad their name at the front
    if (!WideCharToMultiByte(CP_UTF8, 0, s, -1, out, (int)n, NULL, NULL)) out[0] = 0;
    size_t k = strlen(out);
    while (k && out[k - 1] == ' ') out[--k] = 0;
    return out[0] != 0;
}

// ---- locks
void plat_mutex_lock(PlatMutex *m) { AcquireSRWLockExclusive((PSRWLOCK)m->o); }
void plat_mutex_unlock(PlatMutex *m) { ReleaseSRWLockExclusive((PSRWLOCK)m->o); }
int plat_mutex_trylock(PlatMutex *m) { return TryAcquireSRWLockExclusive((PSRWLOCK)m->o) != 0; }
void plat_cond_wait(PlatCond *c, PlatMutex *m) {
    SleepConditionVariableSRW((PCONDITION_VARIABLE)c->o, (PSRWLOCK)m->o, INFINITE, 0);
}

int plat_cond_wait_ns(PlatCond *c, PlatMutex *m, uint64_t ns) {
    // SleepConditionVariableSRW counts whole milliseconds: round up so a wait never ends early
    uint64_t ms = (ns + 999999) / 1000000;
    if (ms >= INFINITE) ms = INFINITE - 1;
    if (SleepConditionVariableSRW((PCONDITION_VARIABLE)c->o, (PSRWLOCK)m->o, (DWORD)ms, 0)) return 1;
    return GetLastError() != ERROR_TIMEOUT;
}

void plat_cond_signal(PlatCond *c) { WakeConditionVariable((PCONDITION_VARIABLE)c->o); }
void plat_cond_broadcast(PlatCond *c) { WakeAllConditionVariable((PCONDITION_VARIABLE)c->o); }

_Static_assert(sizeof(SRWLOCK) <= PLAT_RWLOCK_BYTES, "SRWLOCK (shared)");
void plat_rw_lock_shared(PlatRwLock *l) { AcquireSRWLockShared((PSRWLOCK)l->o); }
void plat_rw_unlock_shared(PlatRwLock *l) { ReleaseSRWLockShared((PSRWLOCK)l->o); }
void plat_rw_lock(PlatRwLock *l) { AcquireSRWLockExclusive((PSRWLOCK)l->o); }
int plat_rw_trylock(PlatRwLock *l) { return TryAcquireSRWLockExclusive((PSRWLOCK)l->o) != 0; }
void plat_rw_unlock(PlatRwLock *l) { ReleaseSRWLockExclusive((PSRWLOCK)l->o); }

// ---- time
static uint64_t qpc_hz;

uint64_t plat_now_ns(void) {
    LARGE_INTEGER v;
    if (!qpc_hz) {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        qpc_hz = (uint64_t)f.QuadPart;
    }
    QueryPerformanceCounter(&v);
    uint64_t q = (uint64_t)v.QuadPart;
    return q / qpc_hz * 1000000000ull + q % qpc_hz * 1000000000ull / qpc_hz;
}

uint64_t plat_unix_time_ns(void) {
    FILETIME ft;
    GetSystemTimePreciseAsFileTime(&ft);
    uint64_t t = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;   // 100 ns since 1601
    return (t - 116444736000000000ull) * 100;
}

static void local_time_fields(const struct tm *tm, PlatLocalTime *o) {
    o->year = tm->tm_year + 1900;
    o->month = tm->tm_mon + 1;
    o->day = tm->tm_mday;
    o->hour = tm->tm_hour;
    o->minute = tm->tm_min;
    o->second = tm->tm_sec;
    o->weekday = tm->tm_wday;
    o->yearday = tm->tm_yday;
    o->dst = tm->tm_isdst > 0;
}

// The C runtime converts in the zone Windows is set to (or TZ when set). Windows names zones in words ("E. South
// America Standard Time"), not abbreviations: the numeric form the IANA database itself uses for zones without one.
int plat_zone_name(char out[36]) {
    DYNAMIC_TIME_ZONE_INFORMATION info;
    if (GetDynamicTimeZoneInformation(&info) == TIME_ZONE_ID_INVALID) return 0;
    HMODULE icu = LoadLibraryExW(L"icu.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!icu) return 0;
    typedef int32_t (*Lookup)(const WCHAR *, int32_t, const char *, WCHAR *, int32_t, int32_t *);
    Lookup lookup = (Lookup)(void *)GetProcAddress(icu, "ucal_getTimeZoneIDForWindowsID");
    WCHAR result[36];
    int32_t error = 0;
    int n = lookup ? lookup(info.TimeZoneKeyName, -1, NULL, result, 36, &error) : 0;
    FreeLibrary(icu);
    if (error > 0 || n <= 0 || n >= 36) return 0;
    for (int i = 0; i < n; i++) out[i] = (char)result[i];
    out[n] = 0;
    return 1;
}

int plat_local_time(int64_t unix_s, PlatLocalTime *o) {
    __time64_t t = unix_s;
    struct tm tm;
    if (_localtime64_s(&tm, &t)) return 0;
    struct tm copy = tm;
    __time64_t as_utc = _mkgmtime64(&copy);
    if (as_utc == -1) return 0;
    local_time_fields(&tm, o);
    o->utc_offset = (int32_t)(as_utc - t);
    int32_t a = o->utc_offset < 0 ? -o->utc_offset : o->utc_offset;
    char sign = o->utc_offset < 0 ? '-' : '+';
    if (a % 3600 / 60)
        snprintf(o->zone, sizeof o->zone, "%c%02d%02d", sign, (int)(a / 3600 % 100), (int)(a % 3600 / 60));
    else
        snprintf(o->zone, sizeof o->zone, "%c%02d", sign, (int)(a / 3600 % 100));
    return 1;
}

// Waits ns on the calling thread's timer. 0: this Windows has none (before Windows 10 1803), or the wait failed.
static int timer_wait(uint64_t ns) {
    if (!t_timer) t_timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    LARGE_INTEGER due;
    due.QuadPart = -(LONGLONG)((ns + 99) / 100);   // relative, in 100 ns units
    return t_timer && SetWaitableTimerEx(t_timer, &due, 0, NULL, NULL, NULL, 0) &&
           WaitForSingleObject(t_timer, INFINITE) == WAIT_OBJECT_0;
}

// doc: docs/dev/reference/threads.md#sleepthread
int plat_sleep_timer(uint64_t deadline) {
    enum { EARLY_NS = 50000 };   // a timer that fired this little early: less than another wait would be late by
    uint64_t now = plat_now_ns();
    if (deadline <= now) return 1;
    do {
        if (!timer_wait(deadline - now)) return 0;
        while ((now = plat_now_ns()) < deadline && deadline - now < EARLY_NS) YieldProcessor();
    } while (now < deadline);
    return 1;
}

void plat_sleep_ns(uint64_t ns) {
    if (!ns) {
        SwitchToThread();
        return;
    }
    uint64_t end = plat_now_ns() + ns;
    if (plat_sleep_timer(end)) return;
    while (plat_now_ns() < end) Sleep(ns > 2000000 ? 1 : 0);   // no timer
}

// doc: docs/dev/reference/kernel.md#sleeping-until-a-deadline
// A high-resolution waitable timer wakes its waiter a few tens of microseconds after its due time, and up to about
// half a millisecond under load; the last SPIN_NS before the deadline are spun (YieldProcessor) so the waiter returns
// within microseconds of it. The timer is the thread's own (timer_wait). The approach of the old project's
// sleep_until and totk-pc-recomp's PLAT_WAIT_LATE_NS (a timer to a margin before the deadline, then a
// spin; read, the code is new).
enum { SPIN_NS = 500000 };
static int g_precise = 1;

void plat_sleep_precise(int on) { __atomic_store_n(&g_precise, on != 0, __ATOMIC_RELAXED); }
int plat_sleep_is_precise(void) { return __atomic_load_n(&g_precise, __ATOMIC_RELAXED); }

void plat_sleep_until(uint64_t deadline) {
    uint64_t now = plat_now_ns();
    if (deadline <= now) return;
    if (!plat_sleep_is_precise()) {
        plat_sleep_ns(deadline - now);
        return;
    }
    if (deadline - now > SPIN_NS) {
        if (!timer_wait(deadline - SPIN_NS - now) && deadline - now > 2000000)
            Sleep((DWORD)((deadline - now - SPIN_NS) / 1000000));   // no timer
    }
    while (plat_now_ns() < deadline) YieldProcessor();
}

// ---- faults
static int (*g_retry)(const PlatFault *);
static void (*g_crash)(const PlatFault *);

static LONG CALLBACK on_exception(PEXCEPTION_POINTERS e) {
    DWORD code = e->ExceptionRecord->ExceptionCode;
    if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_ILLEGAL_INSTRUCTION &&
        code != EXCEPTION_INT_DIVIDE_BY_ZERO && code != EXCEPTION_STACK_OVERFLOW && code != EXCEPTION_PRIV_INSTRUCTION)
        return EXCEPTION_CONTINUE_SEARCH;
    if (code == EXCEPTION_STACK_OVERFLOW && plat_win32_stack_grow()) return EXCEPTION_CONTINUE_EXECUTION;
    PlatFault f = {.pc = (uint64_t)e->ContextRecord->Rip, .os_code = code};
    if (code == EXCEPTION_ACCESS_VIOLATION && e->ExceptionRecord->NumberParameters >= 2) {
        f.write = e->ExceptionRecord->ExceptionInformation[0] == 1;
        f.addr = (uint64_t)e->ExceptionRecord->ExceptionInformation[1];
        if (g_retry && g_retry(&f)) return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (g_crash) g_crash(&f);
    return EXCEPTION_CONTINUE_SEARCH;
}

void plat_fault_hooks(int (*retry)(const PlatFault *f), void (*crash)(const PlatFault *f)) {
    g_retry = retry;
    g_crash = crash;
    static int installed;
    if (!installed) {
        installed = 1;
        AddVectoredExceptionHandler(1, on_exception);
        // a stack overflow needs stack for the handler to run on
        ULONG guarantee = 64 * 1024;
        SetThreadStackGuarantee(&guarantee);
    }
}

// ---- process
uint32_t plat_process_id(void) { return GetCurrentProcessId(); }
int plat_env_set(const char *name, const char *value) { return SetEnvironmentVariableA(name, value) != 0; }

int plat_user_language(char *out, size_t cap) {
    wchar_t w[LOCALE_NAME_MAX_LENGTH];
    if (!GetUserDefaultLocaleName(w, LOCALE_NAME_MAX_LENGTH)) return 0;
    return WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL) > 1;
}

int plat_random(void *out, size_t n) {
    return BCryptGenRandom(NULL, out, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
}

void plat_exit(int code) {
    fflush(NULL);
    plat_profile_write();   // the training build only (plat_profile.h)
    TerminateProcess(GetCurrentProcess(), (UINT)code);
    _Exit(code);
}

// ---- CPU time and memory, for the run's reports
static uint64_t filetime_ns(FILETIME a, FILETIME b) {
    return ((((uint64_t)a.dwHighDateTime << 32) | a.dwLowDateTime) + (((uint64_t)b.dwHighDateTime << 32) | b.dwLowDateTime)) * 100;
}

uint64_t plat_thread_cpu_ns(void) {
    FILETIME c, e, k, u;
    return GetThreadTimes(GetCurrentThread(), &c, &e, &k, &u) ? filetime_ns(k, u) : 0;
}

uint64_t plat_process_cpu_ns(void) {
    FILETIME c, e, k, u;
    return GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u) ? filetime_ns(k, u) : 0;
}

int plat_machine_cpu_ns(uint64_t *busy, uint64_t *total) {
    FILETIME idle, k, u, none = {0};
    if (!GetSystemTimes(&idle, &k, &u)) return 0;
    *total = filetime_ns(k, u);   // the kernel's time holds the idle time
    *busy = *total - filetime_ns(idle, none);
    return 1;
}

void plat_process_memory(uint64_t *now, uint64_t *peak) {
    PROCESS_MEMORY_COUNTERS_EX m = {.cb = sizeof m};
    int ok = K32GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&m, sizeof m);
    *now = ok ? m.PrivateUsage : 0;
    *peak = ok ? m.PeakPagefileUsage : 0;
}
