// The memory account. doc: docs/dev/reference/memory-budget.md
//
// Host RAM: a report walks every committed region of the process (plat_mem_walk) and gives each to the row whose
// registered address range holds it (the guest's regions, thread stacks, the back end's mapped device memory), else
// to a row by its kind: the program's image, other images, mapped files and sections, and "other private memory",
// the bucket of everything malloc'd or allocated by a driver. Counted rows that are parts of that bucket (what the
// runtime knows it malloc'd) are set against it, and the rest is "unaccounted", listed by its largest allocations.
// GPU memory: per heap, the rows the back end counts beside the driver's own usage and budget.
#include "mem_account.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "log.h"
#include "platform/platform.h"

enum { MAX_ROWS = 128, MAX_PROBES = 16, TOP = 10 };
typedef struct {
    char name[64];
    int group, parent;                 // parent: the row this is a part of (0: a row of its own)
    int64_t counted;                   // ma_add (atomic)
    uint64_t committed, resident;      // ma_set, or filled from the walk for a row with ranges
    int measured, ranged;
} Row;
typedef struct { uint64_t base, size; int row; } Range;
typedef struct { uint64_t base, committed, resident; int kind; } Top;

static Row g_rows[MAX_ROWS + 1];       // [0] unused
static int g_nrows;
static Range *g_ranges;
static int g_nranges, g_ranges_cap;
static void (*g_probes[MAX_PROBES])(void);
static int g_nprobes;
static int (*g_heaps)(MaHeap *, int);
static PlatMutex g_lock = PLAT_MUTEX_INIT;      // rows' names, ranges, probes
static PlatMutex g_report = PLAT_MUTEX_INIT;    // one report at a time
static FILE *g_tsv;
static uint64_t g_t0;
static MaRow g_exe, g_images, g_mapped, g_other;

static MaRow row_locked(int group, const char *name, const char *part_of) {
    int parent = 0;
    if (part_of) {   // the parent first (made when missing, so a part can be registered before it)
        parent = row_locked(group, part_of, NULL);
        if (!parent) return 0;
    }
    for (int i = 1; i <= g_nrows; i++)   // the same name under two parents is two rows
        if (g_rows[i].group == group && g_rows[i].parent == parent && !strcmp(g_rows[i].name, name)) return i;
    if (g_nrows == MAX_ROWS) return 0;
    Row *r = &g_rows[++g_nrows];
    memset(r, 0, sizeof *r);
    snprintf(r->name, sizeof r->name, "%s", name);
    r->group = group, r->parent = parent;
    return g_nrows;
}

MaRow ma_row(int group, const char *name, const char *part_of) {
    plat_mutex_lock(&g_lock);
    MaRow r = row_locked(group, name, part_of);
    plat_mutex_unlock(&g_lock);
    return r;
}

void ma_add(MaRow r, int64_t bytes) {
    if (r > 0 && r <= MAX_ROWS) __atomic_add_fetch(&g_rows[r].counted, bytes, __ATOMIC_RELAXED);
}

void ma_set(MaRow r, uint64_t committed, uint64_t resident) {
    if (r <= 0 || r > MAX_ROWS) return;
    g_rows[r].committed = committed, g_rows[r].resident = resident, g_rows[r].measured = 1;
}

static uint64_t committed_of(const Row *r) {
    int64_t c = __atomic_load_n(&r->counted, __ATOMIC_RELAXED);
    return r->measured || r->ranged ? r->committed : c > 0 ? (uint64_t)c : 0;
}
static uint64_t resident_of(const Row *r) { return r->measured || r->ranged ? r->resident : committed_of(r); }

uint64_t ma_bytes(MaRow r) { return r > 0 && r <= MAX_ROWS ? committed_of(&g_rows[r]) : 0; }

void ma_range(MaRow r, uint64_t base, uint64_t size) {
    if (r <= 0 || r > MAX_ROWS || !size) return;
    plat_mutex_lock(&g_lock);
    if (g_nranges == g_ranges_cap) {
        int cap = g_ranges_cap ? g_ranges_cap * 2 : 64;
        Range *n = realloc(g_ranges, (size_t)cap * sizeof *n);
        if (!n) {
            plat_mutex_unlock(&g_lock);
            return;
        }
        g_ranges = n, g_ranges_cap = cap;
    }
    g_ranges[g_nranges++] = (Range){base, size, r};
    g_rows[r].ranged = 1;
    plat_mutex_unlock(&g_lock);
}

void ma_range_gone(uint64_t base) {
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < g_nranges; i++)
        if (g_ranges[i].base == base) {
            g_ranges[i] = g_ranges[--g_nranges];
            break;
        }
    plat_mutex_unlock(&g_lock);
}

void ma_probe(void (*fn)(void)) {
    plat_mutex_lock(&g_lock);
    int have = 0;
    for (int i = 0; i < g_nprobes; i++) have |= g_probes[i] == fn;
    if (!have && g_nprobes < MAX_PROBES) g_probes[g_nprobes++] = fn;
    plat_mutex_unlock(&g_lock);
}

void ma_heaps(int (*fn)(MaHeap *, int)) { __atomic_store_n(&g_heaps, fn, __ATOMIC_RELEASE); }

// doc: docs/dev/reference/perf-monitor.md#the-sources
int ma_gpu_memory(uint64_t *used, uint64_t *budget) {
    int (*fn)(MaHeap *, int) = __atomic_load_n(&g_heaps, __ATOMIC_ACQUIRE);
    MaHeap heaps[MA_HEAPS];
    int n = fn ? fn(heaps, MA_HEAPS) : 0, told = 0;
    *used = *budget = 0;
    for (int h = 0; h < n && h < MA_HEAPS; h++)
        if (heaps[h].device_local && heaps[h].budget) *used += heaps[h].usage, *budget += heaps[h].budget, told = 1;
    return told;
}

void ma_reset(void) {
    plat_mutex_lock(&g_lock);
    g_nrows = g_nranges = g_nprobes = 0;
    __atomic_store_n(&g_heaps, NULL, __ATOMIC_RELEASE);
    g_exe = g_images = g_mapped = g_other = 0;
    plat_mutex_unlock(&g_lock);
}

// ---- the report
typedef struct { Top top[2][TOP]; uint64_t exe_lo, exe_hi; } Walk;

static void top_add(Top *t, const PlatMemRegion *r) {
    int at = -1, least = 0;
    for (int i = 0; i < TOP; i++) {
        if (t[i].committed && t[i].base == r->alloc_base) at = i;
        if (t[i].committed < t[least].committed) least = i;
    }
    if (at >= 0) {
        t[at].committed += r->size, t[at].resident += r->resident;
    } else if (r->size > t[least].committed) {
        // an allocation seen in pieces enters with its first piece larger than the least: good enough to name the
        // largest ones, which is what the list is for
        t[least] = (Top){r->alloc_base, r->size, r->resident, r->kind};
    }
}

static int on_region(void *ctx, const PlatMemRegion *r) {   // g_lock held
    Walk *w = ctx;
    int row = 0;
    for (int i = 0; i < g_nranges && !row; i++)
        if (r->base >= g_ranges[i].base && r->base - g_ranges[i].base < g_ranges[i].size) row = g_ranges[i].row;
    if (!row) {
        if (r->base >= w->exe_lo && r->base < w->exe_hi) row = g_exe;
        else if (r->kind == PLAT_MEM_IMAGE) row = g_images;
        else if (r->kind == PLAT_MEM_MAPPED) row = g_mapped, top_add(w->top[1], r);
        else row = g_other, top_add(w->top[0], r);
    }
    g_rows[row].committed += r->size, g_rows[row].resident += r->resident;
    return 1;
}

static double mib(uint64_t b) { return (double)b / 1048576.0; }

static void tsv(const char *when, const char *table, const Row *r, int part) {
    if (g_tsv)
        fprintf(g_tsv, "%s\t%.1f\t%s\t%s%s\t%llu\t%llu\n", when, (double)(plat_now_ns() - g_t0) / 1e9, table,
                part ? "  " : "", r->name, (unsigned long long)committed_of(r), (unsigned long long)resident_of(r));
}

static void host_report(const char *when) {
    uint64_t exe_base = 0, exe_size = 0;
    plat_exe_image(&exe_base, &exe_size);
    Walk w = {.exe_lo = exe_base, .exe_hi = exe_base + exe_size};
    plat_mutex_lock(&g_lock);
    if (!g_exe) {
        g_exe = row_locked(MA_HOST, "the program's own image", NULL);
        g_images = row_locked(MA_HOST, "other images (libraries, drivers)", NULL);
        g_mapped = row_locked(MA_HOST, "mapped files and shared sections", NULL);
        g_other = row_locked(MA_HOST, MA_OTHER, NULL);
    }
    g_rows[g_exe].ranged = g_rows[g_images].ranged = g_rows[g_mapped].ranged = g_rows[g_other].ranged = 1;
    for (int i = 1; i <= g_nrows; i++)
        if (g_rows[i].ranged) g_rows[i].committed = g_rows[i].resident = 0;
    plat_mem_walk(on_region, &w, 1);
    plat_mutex_unlock(&g_lock);
    PlatProcMem pm;
    plat_process_memory_ex(&pm);
    rt_log("mem account [%s]: host RAM, MiB: committed / in RAM now", when);
    uint64_t sum_c = 0, sum_r = 0, parts_c = 0;
    for (int i = 1; i <= g_nrows; i++) {
        const Row *r = &g_rows[i];
        if (r->group != MA_HOST || r->parent) continue;
        rt_log("mem account:   %-44s %9.1f %9.1f", r->name, mib(committed_of(r)), mib(resident_of(r)));
        tsv(when, "host", r, 0);
        sum_c += committed_of(r), sum_r += resident_of(r);
        for (int k = 1; k <= g_nrows; k++) {
            const Row *p = &g_rows[k];
            if (p->group != MA_HOST || p->parent != i) continue;
            rt_log("mem account:     of it: %-37s %9.1f %9.1f", p->name, mib(committed_of(p)), mib(resident_of(p)));
            tsv(when, "host", p, 1);
            if (i == g_other) parts_c += committed_of(p);
        }
        if (i == g_other) {
            uint64_t all = committed_of(r);
            rt_log("mem account:     of it: %-37s %9.1f", "unaccounted (no row claims it)",
                   mib(all > parts_c ? all - parts_c : 0));
            if (g_tsv)
                fprintf(g_tsv, "%s\t%.1f\thost\t  unaccounted\t%llu\t0\n", when, (double)(plat_now_ns() - g_t0) / 1e9,
                        (unsigned long long)(all > parts_c ? all - parts_c : 0));
        }
    }
    rt_log("mem account:   %-44s %9.1f %9.1f", "sum of the rows", mib(sum_c), mib(sum_r));
    rt_log("mem account:   the system: private commit %.1f (peak %.1f), private working set %.1f, working set %.1f "
           "(peak %.1f); the computer: %.0f of %.0f MiB of RAM free, commit %.0f of %.0f",
           mib(pm.commit), mib(pm.commit_peak), mib(pm.private_ws), mib(pm.ws), mib(pm.ws_peak), mib(pm.ram_free),
           mib(pm.ram_total), mib(pm.commit_used), mib(pm.commit_limit));
    if (g_tsv)
        fprintf(g_tsv, "%s\t%.1f\tsystem\tprivate commit\t%llu\t%llu\n%s\t%.1f\tsystem\tworking set\t%llu\t%llu\n"
                "%s\t%.1f\tsystem\tpeaks (commit, working set)\t%llu\t%llu\n",
                when, (double)(plat_now_ns() - g_t0) / 1e9, (unsigned long long)pm.commit, (unsigned long long)pm.private_ws,
                when, (double)(plat_now_ns() - g_t0) / 1e9, (unsigned long long)pm.ws, (unsigned long long)pm.ws,
                when, (double)(plat_now_ns() - g_t0) / 1e9, (unsigned long long)pm.commit_peak, (unsigned long long)pm.ws_peak);
    for (int k = 0; k < 2; k++)
        for (int n = 0; n < 6; n++) {   // the largest allocations no row claims, largest first
            int best = -1;
            for (int i = 0; i < TOP; i++)
                if (w.top[k][i].committed && (best < 0 || w.top[k][i].committed > w.top[k][best].committed)) best = i;
            if (best < 0 || w.top[k][best].committed < (8u << 20)) break;
            rt_log("mem account:     unclaimed %s allocation at %#llx: %.1f committed, %.1f in RAM",
                   k ? "mapped" : "private", (unsigned long long)w.top[k][best].base, mib(w.top[k][best].committed),
                   mib(w.top[k][best].resident));
            w.top[k][best].committed = 0;
        }
}

static void gpu_report(const char *when) {
    MaHeap heaps[MA_HEAPS];
    int (*fn)(MaHeap *, int) = __atomic_load_n(&g_heaps, __ATOMIC_ACQUIRE);
    int n = fn ? fn(heaps, MA_HEAPS) : 0;
    for (int h = 0; h < n && h < MA_HEAPS; h++) {
        uint64_t sum = 0;
        int rows = 0;
        for (int i = 1; i <= g_nrows; i++) rows += g_rows[i].group == h;
        if (!rows && !heaps[h].usage) continue;
        char table[16];
        snprintf(table, sizeof table, "gpu%d", h);
        rt_log("mem account [%s]: GPU memory heap %d (%s, %.0f MiB), MiB:", when, h,
               heaps[h].device_local ? "device-local: the GPU's own" : "host: shared system memory", mib(heaps[h].size));
        for (int i = 1; i <= g_nrows; i++) {
            const Row *r = &g_rows[i];
            if (r->group != h || r->parent) continue;
            rt_log("mem account:   %-44s %9.1f", r->name, mib(committed_of(r)));
            tsv(when, table, r, 0);
            sum += committed_of(r);
            for (int k = 1; k <= g_nrows; k++)
                if (g_rows[k].group == h && g_rows[k].parent == i) {
                    rt_log("mem account:     of it: %-37s %9.1f", g_rows[k].name, mib(committed_of(&g_rows[k])));
                    tsv(when, table, &g_rows[k], 1);
                }
        }
        if (heaps[h].budget)
            rt_log("mem account:   the back end holds %.1f; the driver counts %.1f in use by this process (budget "
                   "%.1f): %.1f unaccounted (the driver's own: swapchain, pipelines, descriptor and command pools)",
                   mib(sum), mib(heaps[h].usage), mib(heaps[h].budget),
                   mib(heaps[h].usage > sum ? heaps[h].usage - sum : 0));
        else
            rt_log("mem account:   the back end holds %.1f; the driver does not report its usage "
                   "(no VK_EXT_memory_budget)", mib(sum));
        if (g_tsv)
            fprintf(g_tsv, "%s\t%.1f\t%s\tdriver usage, budget\t%llu\t%llu\n%s\t%.1f\t%s\theld by the back end\t%llu\t0\n",
                    when, (double)(plat_now_ns() - g_t0) / 1e9, table, (unsigned long long)heaps[h].usage,
                    (unsigned long long)heaps[h].budget, when, (double)(plat_now_ns() - g_t0) / 1e9, table,
                    (unsigned long long)sum);
    }
}

void ma_report(const char *when) {
    plat_mutex_lock(&g_report);
    uint64_t t0 = plat_now_ns();
    if (!g_t0) g_t0 = t0;
    if (!g_tsv && *log_path()) {
        char path[1200];
        snprintf(path, sizeof path, "%s", log_path());
        char *dot = strrchr(path, '.');
        snprintf(dot ? dot : path + strlen(path), 32, "-mem.tsv");
        if ((g_tsv = fopen(path, "w"))) fprintf(g_tsv, "when\tseconds\ttable\trow\tcommitted\tresident\n");
    }
    void (*probes[MAX_PROBES])(void);
    plat_mutex_lock(&g_lock);
    int np = g_nprobes;
    memcpy(probes, g_probes, sizeof probes);
    plat_mutex_unlock(&g_lock);
    for (int i = 0; i < np; i++) probes[i]();
    host_report(when);
    gpu_report(when);
    if (g_tsv) fflush(g_tsv);
    rt_log("mem account [%s]: written in %.1f ms", when, (double)(plat_now_ns() - t0) / 1e6);
    plat_mutex_unlock(&g_report);
}

static int g_period;
static void periodic(void *arg) {
    (void)arg;
    for (uint64_t n = 1;; n++) {
        plat_sleep_ns((uint64_t)g_period * 1000000000ull);
        char when[32];
        snprintf(when, sizeof when, "%llu s", (unsigned long long)(n * (uint64_t)g_period));
        ma_report(when);
    }
}

void ma_start(int period_s) {
    g_t0 = plat_now_ns();
    if (period_s <= 0 || g_period) return;
    g_period = period_s;
    PlatThread *t = plat_thread_start(periodic, NULL, 1 << 20, "mem-account");
    if (t) plat_thread_detach(t);
}
