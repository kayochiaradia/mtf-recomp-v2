// platform.h on Linux: what the system says about this process's memory and threads, for the run's reports.
// doc: docs/dev/reference/memory-budget.md#what-the-system-reports
//
// Memory: /proc/self/status for the process's figures, /proc/self/smaps for the mappings (a mapping's Rss is its
// bytes in RAM; one that is not PROT_NONE counts as committed: Linux charges nothing for a page until it is touched,
// so "committed" here is what could be touched, the nearest thing to Windows' commit), mincore for a range. Threads:
// /proc/self/task for the ones alive, and a table of the ones plat_thread_start made that have ended.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dirent.h>
#include <link.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include "../platform.h"
#include "plat_linux_int.h"

void plat_process_memory_ex(PlatProcMem *m) {
    memset(m, 0, sizeof *m);
    char line[256];
    unsigned long long kb;
    FILE *f = fopen("/proc/self/status", "r");
    if (f) {
        while (fgets(line, sizeof line, f)) {
            if (sscanf(line, "VmRSS: %llu kB", &kb) == 1) m->ws = kb * 1024;
            else if (sscanf(line, "VmHWM: %llu kB", &kb) == 1) m->ws_peak = kb * 1024;
            else if (sscanf(line, "RssAnon: %llu kB", &kb) == 1) m->private_ws = kb * 1024;
            else if (sscanf(line, "VmData: %llu kB", &kb) == 1) m->commit += kb * 1024;
            else if (sscanf(line, "VmStk: %llu kB", &kb) == 1) m->commit += kb * 1024;
        }
        fclose(f);
    }
    m->commit_peak = m->commit;   // the system keeps no peak of it
    if ((f = fopen("/proc/meminfo", "r"))) {
        while (fgets(line, sizeof line, f)) {
            if (sscanf(line, "MemTotal: %llu kB", &kb) == 1) m->ram_total = kb * 1024;
            else if (sscanf(line, "MemAvailable: %llu kB", &kb) == 1) m->ram_free = kb * 1024;
            else if (sscanf(line, "CommitLimit: %llu kB", &kb) == 1) m->commit_limit = kb * 1024;
            else if (sscanf(line, "Committed_AS: %llu kB", &kb) == 1) m->commit_used = kb * 1024;
        }
        fclose(f);
    }
}

void plat_mem_walk(PlatMemWalkFn fn, void *ctx, int want_resident) {
    FILE *f = fopen(want_resident ? "/proc/self/smaps" : "/proc/self/maps", "r");
    if (!f) return;
    char line[512], perms[8], path[256];
    PlatMemRegion r = {0};
    int have = 0, accessible = 0;
    unsigned long long lo, hi, off, ino, kb;
    while (fgets(line, sizeof line, f)) {
        path[0] = 0;
        if (sscanf(line, "%llx-%llx %7s %llx %*s %llu %255[^\n]", &lo, &hi, perms, &off, &ino, path) >= 5) {
            if (have && accessible && !fn(ctx, &r)) {
                fclose(f);
                return;
            }
            const char *name = path + strspn(path, " ");
            r = (PlatMemRegion){lo, hi - lo, 0, lo, !ino ? PLAT_MEM_PRIVATE : strstr(name, ".so") || perms[2] == 'x' ? PLAT_MEM_IMAGE
                                                                                                                  : PLAT_MEM_MAPPED};
            have = 1, accessible = perms[0] == 'r' || perms[1] == 'w';
        } else if (sscanf(line, "Rss: %llu kB", &kb) == 1) {
            r.resident = kb * 1024;
        }
    }
    if (have && accessible) fn(ctx, &r);
    fclose(f);
}

// Use the same accessible mappings as the full report. An untouched 8 MiB allocation with 2 MiB
// written is still 8 MiB accessible. mincore alone only tells us the second number.
// doc: docs/dev/reference/memory-budget.md#what-the-system-reports
int plat_mem_usage(uint64_t addr, uint64_t n, uint64_t *committed, uint64_t *resident) {
    *committed = *resident = 0;
    if (!n) return 1;
    uint64_t page = plat_page_size();
    if (n > UINT64_MAX - addr || addr + n > UINT64_MAX - (page - 1)) return 0;
    uint64_t end = (addr + n + page - 1) & ~(page - 1);
    addr &= ~(page - 1);
    FILE *f = fopen("/proc/self/maps", "r");
    if (!f) return 0;
    uint64_t total = 0, in_ram = 0;
    char *line = NULL;
    size_t cap = 0;
    unsigned char vec[1024];
    int ok = 1;
    while (ok && getline(&line, &cap, f) >= 0) {
        char *p;
        uint64_t lo = strtoull(line, &p, 16);
        if (p == line || *p != '-') continue;
        if (lo >= end) break;
        uint64_t hi = strtoull(p + 1, &p, 16);
        if (hi <= addr || *p != ' ' || (p[1] != 'r' && p[2] != 'w')) continue;
        if (lo < addr) lo = addr;
        if (hi > end) hi = end;
        total += hi - lo;
        for (uint64_t at = lo; at < hi;) {
            uint64_t len = hi - at < sizeof vec * page ? hi - at : sizeof vec * page;
            if (mincore((void *)(uintptr_t)at, len, vec)) {
                ok = 0;
                break;
            }
            for (uint64_t i = 0; i < len / page; i++) in_ram += (vec[i] & 1) * page;
            at += len;
        }
        if (hi == end) break;
    }
    ok = ok && !ferror(f);
    free(line);
    fclose(f);
    if (ok) *committed = total, *resident = in_ram;
    return ok;
}

int plat_exe_image(uint64_t *base, uint64_t *size) {
    extern char __executable_start, _end;   // the linker's: the first and the past-the-last byte of the image
    *base = (uint64_t)(uintptr_t)&__executable_start, *size = (uint64_t)(&_end - &__executable_start);
    return 1;
}

typedef struct { uint64_t base, size; } Code;
static int code_of(struct dl_phdr_info *info, size_t n, void *arg) {   // the first object listed is the program
    (void)n;
    Code *c = arg;
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *p = &info->dlpi_phdr[i];
        if (p->p_type == PT_LOAD && (p->p_flags & PF_X) && p->p_filesz > c->size)
            c->base = info->dlpi_addr + p->p_vaddr, c->size = p->p_filesz;
    }
    return 1;
}

int plat_exe_code(uint64_t *base, uint64_t *size) {
    Code c = {0, 0};
    dl_iterate_phdr(code_of, &c);
    *base = c.base, *size = c.size;
    return c.size != 0;
}

int plat_thread_stack(uint64_t *lo, uint64_t *hi) {
    pthread_attr_t a;
    void *addr;
    size_t size;
    if (pthread_getattr_np(pthread_self(), &a)) return 0;
    int ok = !pthread_attr_getstack(&a, &addr, &size);
    pthread_attr_destroy(&a);
    if (ok) *lo = (uint64_t)(uintptr_t)addr, *hi = *lo + size;
    return ok;
}

// ---- threads
enum { MAX_ENDED = 512 };
static struct { uint32_t id; uint64_t ns; char name[48]; } g_ended[MAX_ENDED];
static int g_nended;
static pthread_mutex_t g_ended_lock = PTHREAD_MUTEX_INITIALIZER;

void plat_linux_thread_ended(const char *name) {
    struct timespec ts;
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts)) return;
    uint64_t ns = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
    pthread_mutex_lock(&g_ended_lock);
    // past the table's room the last row gathers the rest (a run starts a few hundred threads at most)
    int i = g_nended < MAX_ENDED ? g_nended++ : MAX_ENDED - 1;
    if (i == MAX_ENDED - 1 && g_ended[i].id) {
        g_ended[i].ns += ns;
        snprintf(g_ended[i].name, sizeof g_ended[i].name, "(more ended threads)");
    } else {
        g_ended[i].id = (uint32_t)syscall(SYS_gettid), g_ended[i].ns = ns;
        snprintf(g_ended[i].name, sizeof g_ended[i].name, "%s", name && *name ? name : "(unnamed)");
    }
    pthread_mutex_unlock(&g_ended_lock);
}

int plat_threads_list(PlatThreadInfo *out, int cap) {
    DIR *d = opendir("/proc/self/task");
    if (!d) return -1;
    long hz = sysconf(_SC_CLK_TCK);
    int n = 0;
    for (struct dirent *e; n < cap && (e = readdir(d));) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        char path[80], buf[1024];
        snprintf(path, sizeof path, "/proc/self/task/%s/stat", e->d_name);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        size_t got = fread(buf, 1, sizeof buf - 1, f);
        fclose(f);
        buf[got] = 0;
        char *open = strchr(buf, '('), *close = strrchr(buf, ')');   // "pid (comm) state ..." : comm may hold spaces
        unsigned long long ut = 0, st = 0;
        if (!open || !close || sscanf(close + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu", &ut, &st) != 2)
            continue;
        PlatThreadInfo *t = &out[n++];
        memset(t, 0, sizeof *t);
        t->id = (uint32_t)strtoul(e->d_name, NULL, 10), t->alive = 1;
        t->user_ns = ut * 1000000000ull / (uint64_t)hz, t->kernel_ns = st * 1000000000ull / (uint64_t)hz;
        snprintf(t->name, sizeof t->name, "%.*s", (int)(close - open - 1), open + 1);
    }
    closedir(d);
    pthread_mutex_lock(&g_ended_lock);
    for (int i = 0; i < g_nended && n < cap; i++) {
        PlatThreadInfo *t = &out[n++];
        memset(t, 0, sizeof *t);
        t->id = g_ended[i].id, t->user_ns = g_ended[i].ns;
        snprintf(t->name, sizeof t->name, "%s", g_ended[i].name);
    }
    pthread_mutex_unlock(&g_ended_lock);
    return n;
}
