// platform.h on Linux: threads, locks, time, faults, process. doc: docs/dev/reference/kernel.md#platform
// Written for mtf-recomp-v2 after mkw-recomp runtime/platform/linux.c @ 6de36c19aea8e8818a0b20ae403e7e72a40a162a
// (MIT, Copyright (c) 2026 Adrià): pthreads, CLOCK_MONOTONIC, a SIGSEGV handler on an alternate stack for faults.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE   // also set by tools/build/build.py
#endif
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/random.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

#include "../plat_profile.h"
#include "../platform.h"
#include "plat_linux_int.h"

_Static_assert(sizeof(pthread_mutex_t) <= PLAT_SYNC_BYTES, "pthread_mutex_t");
_Static_assert(sizeof(pthread_cond_t) <= PLAT_SYNC_BYTES, "pthread_cond_t");
// glibc's PTHREAD_MUTEX_INITIALIZER and PTHREAD_COND_INITIALIZER are all zero bytes, so PLAT_*_INIT match them

// ---- threads
// The PlatThread is the caller's (detach frees it at once); the start block is the new thread's, freed by it.
struct PlatThread { pthread_t t; };
typedef struct { PlatThreadFn fn; void *arg; char name[48]; } Start;

static void *thread_entry(void *p) {
    Start s = *(Start *)p;
    free(p);
    // The kernel may end a thread's timed waits this many ns late, to wake several together: 50 us unless set. As
    // mkw-recomp's plat_timer_1ms (linux_sync.c, MIT), here per thread; refused, the waits are only later.
    prctl(PR_SET_TIMERSLACK, 1000ul, 0, 0, 0);
    s.fn(s.arg);
    plat_linux_thread_ended(s.name);   // its CPU time stays in the run's report (plat_threads_list)
    return NULL;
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
    snprintf(s->name, sizeof s->name, "%s", name ? name : "");
    pthread_attr_t a;
    pthread_attr_init(&a);
    if (stack) pthread_attr_setstacksize(&a, stack);
    int r = pthread_create(&t->t, &a, thread_entry, s);
    pthread_attr_destroy(&a);
    if (r) {
        free(t);
        free(s);
        return NULL;
    }
    if (name) {
        char n[16];
        snprintf(n, sizeof n, "%s", name);
        pthread_setname_np(t->t, n);
    }
    return t;
}

void plat_thread_join(PlatThread *t) {
    pthread_join(t->t, NULL);
    free(t);
}

void plat_thread_detach(PlatThread *t) {
    pthread_detach(t->t);
    free(t);
}

uint32_t plat_thread_id(void) { return (uint32_t)syscall(SYS_gettid); }
void plat_yield(void) { sched_yield(); }
// Linux's nice value is per thread (a task): 10 is below the process's default 0, as Windows' BELOW_NORMAL.
void plat_thread_background(void) { setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 10); }
void plat_thread_background_io(void) {
    plat_thread_background();
    syscall(SYS_ioprio_set, 1 /* IOPRIO_WHO_PROCESS */, 0, 3 << 13 /* IOPRIO_CLASS_IDLE */);
}
// Linux does not slow a process for its window.
int plat_power_full(void) { return 1; }
// A nice value under 0 needs a privilege an ordinary user does not have, so nothing is asked for.
int plat_priority_policy(PlatPriority when) { return when == PLAT_PRIORITY_NORMAL; }
int plat_priority_raised(void) { return 0; }

uint32_t plat_cpu_count(void) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (uint32_t)n : 1;
}

// CPUs on the same physical core report the same sibling list, including across SMT configurations.
// doc: docs/dev/reference/threads.md#mutex-spin
int plat_has_multiple_cores(void) {
    cpu_set_t allowed;
    if (sched_getaffinity(0, sizeof allowed, &allowed)) return 0;
    char first[4096] = "";
    for (int cpu = 0; cpu < CPU_SETSIZE; cpu++) {
        if (!CPU_ISSET(cpu, &allowed)) continue;
        char path[128], siblings[sizeof first];
        snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/topology/thread_siblings_list", cpu);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        int valid = fgets(siblings, sizeof siblings, f) && strchr(siblings, '\n');
        fclose(f);
        if (!valid) continue;
        if (!first[0]) strcpy(first, siblings);
        else if (strcmp(first, siblings)) return 1;
    }
    return 0;
}

int plat_cpu_name(char *out, size_t n) {
    char line[256];
    if (n) out[0] = 0;
    FILE *f = n ? fopen("/proc/cpuinfo", "r") : NULL;
    if (!f) return 0;
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, "model name", 10)) continue;
        const char *v = strchr(line, ':');
        if (!v) continue;
        for (v++; *v == ' ' || *v == '\t'; v++) {}
        snprintf(out, n, "%s", v);
        size_t k = strlen(out);
        while (k && (out[k - 1] == '\n' || out[k - 1] == ' ')) out[--k] = 0;
        break;
    }
    fclose(f);
    return out[0] != 0;
}

// ---- locks
void plat_mutex_lock(PlatMutex *m) { pthread_mutex_lock((pthread_mutex_t *)m->o); }
void plat_mutex_unlock(PlatMutex *m) { pthread_mutex_unlock((pthread_mutex_t *)m->o); }
int plat_mutex_trylock(PlatMutex *m) { return pthread_mutex_trylock((pthread_mutex_t *)m->o) == 0; }
void plat_cond_wait(PlatCond *c, PlatMutex *m) { pthread_cond_wait((pthread_cond_t *)c->o, (pthread_mutex_t *)m->o); }

int plat_cond_wait_ns(PlatCond *c, PlatMutex *m, uint64_t ns) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t t = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec + ns;
    ts.tv_sec = (time_t)(t / 1000000000ull);
    ts.tv_nsec = (long)(t % 1000000000ull);
    return pthread_cond_clockwait((pthread_cond_t *)c->o, (pthread_mutex_t *)m->o, CLOCK_MONOTONIC, &ts) != ETIMEDOUT;
}

void plat_cond_signal(PlatCond *c) { pthread_cond_signal((pthread_cond_t *)c->o); }
void plat_cond_broadcast(PlatCond *c) { pthread_cond_broadcast((pthread_cond_t *)c->o); }

// glibc's PTHREAD_RWLOCK_INITIALIZER is all zero bytes too (the default kind, readers first)
_Static_assert(sizeof(pthread_rwlock_t) <= PLAT_RWLOCK_BYTES, "pthread_rwlock_t");
void plat_rw_lock_shared(PlatRwLock *l) { pthread_rwlock_rdlock((pthread_rwlock_t *)l->o); }
void plat_rw_unlock_shared(PlatRwLock *l) { pthread_rwlock_unlock((pthread_rwlock_t *)l->o); }
void plat_rw_lock(PlatRwLock *l) { pthread_rwlock_wrlock((pthread_rwlock_t *)l->o); }
int plat_rw_trylock(PlatRwLock *l) { return pthread_rwlock_trywrlock((pthread_rwlock_t *)l->o) == 0; }
void plat_rw_unlock(PlatRwLock *l) { pthread_rwlock_unlock((pthread_rwlock_t *)l->o); }

// ---- time
uint64_t plat_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

uint64_t plat_unix_time_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

// doc: docs/dev/reference/threads.md#sleepthread
int plat_sleep_timer(uint64_t deadline) {
    struct timespec ts = {(time_t)(deadline / 1000000000ull), (long)(deadline % 1000000000ull)};
    int r;
    while ((r = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL)) == EINTR) {}
    return r == 0;
}

void plat_sleep_ns(uint64_t ns) {
    if (!ns) sched_yield();
    else plat_sleep_timer(plat_now_ns() + ns);
}

// doc: docs/dev/reference/kernel.md#sleeping-until-a-deadline
// An absolute clock_nanosleep on plat_now_ns's own clock (CLOCK_MONOTONIC) to SPIN_NS before the deadline: Linux's
// high-resolution timers wake within tens of microseconds, and the rest is spun. The approach of the old project's
// sleep_until and totk-pc-recomp's PLAT_WAIT_LATE_NS (read; the code is new).
enum { SPIN_NS = 100000 };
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
        plat_sleep_timer(deadline - SPIN_NS);
    }
    while (plat_now_ns() < deadline) {
#if defined(__x86_64__) || defined(__i386__)
        __builtin_ia32_pause();
#endif
    }
}

// ---- faults: SIGSEGV / SIGBUS / SIGILL / SIGFPE on an alternate stack per thread
static int (*g_retry)(const PlatFault *);
static void (*g_crash)(const PlatFault *);
static __thread char *alt_stack;

static void on_signal(int sig, siginfo_t *si, void *uc_) {
    ucontext_t *uc = uc_;
    PlatFault f = {.addr = (uint64_t)(uintptr_t)si->si_addr, .pc = (uint64_t)uc->uc_mcontext.gregs[REG_RIP],
                   .write = (uc->uc_mcontext.gregs[REG_ERR] & 2) != 0, .os_code = (uint32_t)sig};
    if ((sig == SIGSEGV || sig == SIGBUS) && g_retry && g_retry(&f)) return;
    if (g_crash) g_crash(&f);
    signal(sig, SIG_DFL);
    raise(sig);
}

static void ensure_alt_stack(void) {
    if (alt_stack) return;
    alt_stack = malloc(64 * 1024);
    if (!alt_stack) return;
    stack_t ss = {.ss_sp = alt_stack, .ss_size = 64 * 1024};
    sigaltstack(&ss, NULL);
}

void plat_stack_hook(void (*said)(int ms, uint64_t unused, int given)) { (void)said; }
int plat_env_set(const char *name, const char *value) { return !(value ? setenv(name, value, 1) : unsetenv(name)); }

void plat_fault_hooks(int (*retry)(const PlatFault *f), void (*crash)(const PlatFault *f)) {
    g_retry = retry;
    g_crash = crash;
    ensure_alt_stack();
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_signal;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGILL, &sa, NULL);
    sigaction(SIGFPE, &sa, NULL);
}

// ---- process
uint32_t plat_process_id(void) { return (uint32_t)getpid(); }

// LANGUAGE, LC_ALL, LC_MESSAGES, LANG in the order the C library reads them; "pt_BR.UTF-8" becomes "pt-BR"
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

int plat_zone_name(char out[36]) {
    const char *name = getenv("TZ");
    char path[512];
    if (!name || !*name) {
        ssize_t n = readlink("/etc/localtime", path, sizeof path - 1);
        if (n <= 0) return 0;
        path[n] = 0;
        name = path;
    }
    if (*name == ':') name++;
    const char *start = strstr(name, "zoneinfo/");
    if (start) name = start + 9;
    if (*name == '/' || !*name || strlen(name) >= 36) return 0;
    memcpy(out, name, strlen(name) + 1);
    return 1;
}

int plat_local_time(int64_t unix_s, PlatLocalTime *o) {
    time_t t = (time_t)unix_s;
    struct tm tm;
    if (!localtime_r(&t, &tm)) return 0;
    local_time_fields(&tm, o);
    o->utc_offset = (int32_t)tm.tm_gmtoff;
    snprintf(o->zone, sizeof o->zone, "%s", tm.tm_zone ? tm.tm_zone : "UTC");
    return 1;
}

int plat_user_language(char *out, size_t cap) {
    static const char *const vars[] = {"LANGUAGE", "LC_ALL", "LC_MESSAGES", "LANG"};
    for (size_t i = 0; i < sizeof vars / sizeof vars[0]; i++) {
        const char *v = getenv(vars[i]);
        if (!v || !*v || !strcmp(v, "C") || !strcmp(v, "POSIX")) continue;
        size_t n = strcspn(v, ".@:");
        if (!n || n >= cap) continue;
        for (size_t k = 0; k < n; k++) out[k] = v[k] == '_' ? '-' : v[k];
        out[n] = 0;
        return 1;
    }
    return 0;
}

int plat_random(void *out, size_t n) {
    size_t done = 0;
    while (done < n) {
        ssize_t r = getrandom((char *)out + done, n - done, 0);
        if (r < 0 && errno != EINTR) return 0;
        if (r > 0) done += (size_t)r;
    }
    return 1;
}

void plat_exit(int code) {
    fflush(NULL);
    plat_profile_write();   // the training build only (plat_profile.h)
    _exit(code);
}

// ---- CPU time and memory, for the run's reports
static uint64_t clock_ns(clockid_t id) {
    struct timespec ts;
    return clock_gettime(id, &ts) ? 0 : (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

uint64_t plat_thread_cpu_ns(void) { return clock_ns(CLOCK_THREAD_CPUTIME_ID); }
uint64_t plat_thread_run_ns(void) { return clock_ns(CLOCK_THREAD_CPUTIME_ID); }
uint64_t plat_process_cpu_ns(void) { return clock_ns(CLOCK_PROCESS_CPUTIME_ID); }

int plat_machine_cpu_ns(uint64_t *busy, uint64_t *total) {   // the first line of /proc/stat, in clock ticks
    FILE *f = fopen("/proc/stat", "r");
    if (!f) return 0;
    unsigned long long v[8] = {0};   // user nice system idle iowait irq softirq steal
    int n = fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6],
                   &v[7]);
    fclose(f);
    long hz = sysconf(_SC_CLK_TCK);
    if (n < 4 || hz <= 0) return 0;
    uint64_t all = 0;
    for (int i = 0; i < 8; i++) all += v[i];
    *total = all * (1000000000ull / (uint64_t)hz);
    *busy = (all - v[3] - v[4]) * (1000000000ull / (uint64_t)hz);
    return 1;
}

void plat_process_memory(uint64_t *now, uint64_t *peak) {   // VmRSS and VmHWM of /proc/self/status
    *now = *peak = 0;
    FILE *f = fopen("/proc/self/status", "r");
    if (!f) return;
    char line[256];
    unsigned long long kb;
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "VmRSS: %llu kB", &kb) == 1) *now = kb * 1024;
        else if (sscanf(line, "VmHWM: %llu kB", &kb) == 1) *peak = kb * 1024;
    }
    fclose(f);
}
