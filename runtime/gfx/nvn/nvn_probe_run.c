// The NVN driver probe's runs of the driver's own lifted code: nvnDeviceGetInteger for every item, and the five
// procedures with calls that the runtime still hands out, each over the inputs tools/survey/nvn_driver.py gives them.
// doc: docs/dev/reference/nvn-objects.md#the-probe
//
// What the survey sees through Unicorn's memory hooks the probe sees through watched pages (platform.h
// plat_watch_begin): the device object's pages fault on every access, the argument page and every module's writable
// segments on writes, sdk's .data and .bss on every access; each access is noted and then allowed. The order of the
// calls and their arguments are the survey's (its run_inputs, texture_builder, device_info), so both reach the same
// verdicts and the same device fields. Written for mtf-recomp-v2.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/log.h"
#include "boot/boot.h"
#include "hostfn.h"
#include "nvn_probe_int.h"
#include "platform/platform.h"

#define PAGE 0x10000ull   // each made-up page of the survey (its DEV, ARG, OUT)
#define MAX_WATCH 16
#define MAX_READS 64
#define MAX_BAD 8

typedef struct { uint64_t lo, hi; int prot; int kind; } Watched;   // kind: what an access there means
enum { W_DEVICE, W_ARG, W_SDK_DATA, W_OTHER_DATA };

typedef struct {
    uint64_t dev, arg, out;
    uint64_t bss_lo, bss_hi;            // sdk's .bss (absolute)
    Watched w[MAX_WATCH];
    int nw;
    int recording;
    uint32_t reads[MAX_READS];          // device offsets read by the call being recorded
    int nreads, reads_lost;
    char bad[MAX_BAD][64];              // what the call touched besides what it may
    int nbad, bad_lost;
    const uint32_t *allowed;            // device fields the call may read
    int nallowed;
} Probe;

static Probe g_p;   // the watch's context: one probe per process

static void note_bad(Probe *p, const char *fmt, uint64_t v) {
    for (int i = 0; i < p->nbad; i++) {
        char tmp[64];
        snprintf(tmp, sizeof tmp, fmt, (unsigned long long)v);
        if (!strcmp(tmp, p->bad[i])) return;
    }
    if (p->nbad == MAX_BAD) {
        p->bad_lost++;
        return;
    }
    snprintf(p->bad[p->nbad++], sizeof p->bad[0], fmt, (unsigned long long)v);
}

static void note_read(Probe *p, uint32_t off) {
    for (int i = 0; i < p->nallowed; i++)
        if (p->allowed[i] == off) return;   // a field this call may read: not a finding, as in the survey
    for (int i = 0; i < p->nreads; i++)
        if (p->reads[i] == off) return;
    if (p->nreads == MAX_READS) p->reads_lost++;
    else p->reads[p->nreads++] = off;
}

// The watch's callback: on the faulting thread, before the access is made.
static int on_access(void *ctx, uint64_t addr, int write) {
    Probe *p = ctx;
    for (int i = 0; i < p->nw; i++) {
        const Watched *w = &p->w[i];
        if (addr < (w->lo & ~0xFFFull) || addr >= ((w->hi + 0xFFF) & ~0xFFFull)) continue;
        if (p->recording && addr >= w->lo && addr < w->hi) {
            if (write) note_bad(p, "write %#llx", addr);
            else if (w->kind == W_DEVICE) note_read(p, (uint32_t)(addr - w->lo));
            else if (w->kind == W_SDK_DATA && addr >= p->bss_lo && addr < p->bss_hi)
                note_bad(p, "read .bss sdk+%#llx", addr - p->bss_lo);
        }
        return w->prot;   // the page closes again after this one access
    }
    return -1;
}

static void watch(Probe *p, uint64_t lo, uint64_t hi, int prot, int kind) {
    if (p->nw < MAX_WATCH && hi > lo) p->w[p->nw++] = (Watched){lo, hi, prot, kind};
}

static void close_pages(const Probe *p, int on) {
    for (int i = 0; i < p->nw; i++) {
        uint64_t lo = p->w[i].lo & ~0xFFFull, hi = (p->w[i].hi + 0xFFF) & ~0xFFFull;
        if (!plat_mem_protect(lo, hi - lo, on ? p->w[i].prot : PLAT_PROT_RW))
            rt_fatal("nvn probe: cannot change the protection of %#llx-%#llx", (unsigned long long)lo,
                     (unsigned long long)hi);
    }
}

static int cmp_u32(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

// ---- calls by the driver's own names
static uint64_t proc_addr(const NvnProbeTable *t, const Module *sdk, const char *name) {
    for (int i = 0; i < t->n; i++)
        if (!strcmp(t->names[i], name + 3)) return sdk->base + t->offs[i];   // the table's names lack "nvn"
    rt_fatal("nvn probe: the driver has no %s", name);
}

#define CALL(name, ...) rt_call(c, proc_addr(t, sdk, name), __VA_ARGS__)

// Records one call of fn with the watched pages closed; the findings stay in g_p.
static void recorded(Cpu *c, uint64_t fn, int n, uint64_t a0, uint64_t a1, uint64_t a2) {
    g_p.nreads = g_p.reads_lost = g_p.nbad = g_p.bad_lost = 0;
    g_p.recording = 1;
    close_pages(&g_p, 1);
    rt_call(c, fn, n, a0, a1, a2);
    close_pages(&g_p, 0);
    g_p.recording = 0;
}

static void put32s(uint64_t at, const int32_t *v, int n) { memcpy((void *)(uintptr_t)at, v, 4 * (size_t)n); }

// the survey's texture_builder: the driver's defaults, then the device and the fields the storage questions read
static uint64_t texture_builder(Cpu *c, const NvnProbeTable *t, const Module *sdk, int32_t flags, int32_t target,
                                int32_t fmt) {
    CALL("nvnTextureBuilderSetDefaults", 1, g_p.arg);
    memcpy((void *)(uintptr_t)(g_p.arg + 8), &g_p.dev, 8);
    int32_t f[8] = {flags, target, 300, 200, 4, 3, fmt, target == 5 || target == 6 ? 4 : 0};
    put32s(g_p.arg + 0x20, f, 8);
    return g_p.arg;
}

typedef struct { const char *name; uint32_t allowed[5]; int nallowed; int bad; } RunFn;

static void check_one(Cpu *c, RunFn *r, uint64_t fn, int n, uint64_t a0, uint64_t a1, uint64_t a2) {
    g_p.allowed = r->allowed, g_p.nallowed = r->nallowed;
    recorded(c, fn, n, a0, a1, a2);
    g_p.allowed = NULL, g_p.nallowed = 0;
    for (int i = 0; i < g_p.nreads; i++) note_bad(&g_p, "read device+%#llx", g_p.reads[i]);
    if (!g_p.nbad && !g_p.bad_lost && !g_p.reads_lost) return;
    r->bad = 1;
    char line[600];
    int k = snprintf(line, sizeof line, "nvn probe: run check %s TOUCHES", r->name);
    for (int i = 0; i < g_p.nbad && k < (int)sizeof line; i++)
        k += snprintf(line + k, sizeof line - (size_t)k, " %s", g_p.bad[i]);
    rt_say("%s%s", line, g_p.bad_lost || g_p.reads_lost ? " (and more)" : "");
}

// doc: docs/dev/reference/nvn-objects.md#driver-code-the-runtime-runs
int nvn_probe_run_checks(Cpu *c, NvnProbeTable *t, const Module *sdk) {
    RunFn fns[5] = {
        {"nvnMultisampleStateGetSampleLocationsGrid", {0}, 0, 0},
        {"nvnTextureBuilderGetRawStorageClass", {0}, 0, 0},
        {"nvnTextureBuilderGetZCullStorageSize", {0}, 0, 0},
        {"nvnTextureBuilderGetSparseTileLayout", {0}, 0, 0},
        {"nvnQueueBuilderGetQueueMemorySize", {0x8, 0xB4, 0xBC, 0x10C, 0x1DC0}, 5, 0},
    };
    static const int32_t SAMPLES[5] = {0, 2, 4, 8, 16};
    for (int i = 0; i < 5; i++) {
        CALL("nvnMultisampleStateSetDefaults", 1, g_p.arg);
        CALL("nvnMultisampleStateSetSamples", 2, g_p.arg, (uint64_t)(int64_t)SAMPLES[i]);
        check_one(c, &fns[0], proc_addr(t, sdk, fns[0].name), 3, g_p.arg, g_p.out, g_p.out + 4);
    }
    static const int32_t TEX[5][3] = {{0x80, 0x37, 1}, {0x20, 0x25, 1}, {0x8, 0x25, 4}, {0x50, 0x25, 1},
                                      {0x200, 0x42, 2}};   // flags, format, target
    for (int i = 0; i < 5; i++)
        for (int k = 1; k <= 3; k++) {
            uint64_t b = texture_builder(c, t, sdk, TEX[i][0], TEX[i][2], TEX[i][1]);
            check_one(c, &fns[k], proc_addr(t, sdk, fns[k].name), 2, b, g_p.out, 0);
        }
    static const uint64_t QUEUE[4][2] = {{0, 0}, {0x20000, 0}, {0x40000, 1}, {0, 8}};   // command memory, flags
    for (int i = 0; i < 4; i++) {
        CALL("nvnQueueBuilderSetDefaults", 1, g_p.arg);
        memcpy((void *)(uintptr_t)(g_p.arg + 8), &g_p.dev, 8);
        CALL("nvnQueueBuilderSetCommandMemorySize", 2, g_p.arg, QUEUE[i][0]);
        CALL("nvnQueueBuilderSetFlags", 2, g_p.arg, QUEUE[i][1]);
        check_one(c, &fns[4], proc_addr(t, sdk, fns[4].name), 1, g_p.arg, 0, 0);
    }
    int failed = 0;
    for (int i = 0; i < 5; i++) {
        for (int k = 0; k < t->n; k++)
            if (!strcmp(t->names[k], fns[i].name + 3)) t->pure[k] = fns[i].bad ? 0 : 2;
        rt_log("nvn probe: run check %s: %s", fns[i].name, fns[i].bad ? "TOUCHES more than it may" : "as expected");
        failed += fns[i].bad;
    }
    return failed;
}

// The items NVN1 answered for what NVN2 reads from its device object (the survey's NVN1_DEVICE_ITEMS: the Tegra
// X1's; no Switch 2 value is known for them).
static const struct { uint8_t item; int32_t value; } NVN1[] = {
    {0x17, 2},     {0x18, 256},   {0x2B, 262144}, {0x2D, 2048},      {0x37, 128},  {0x38, 32},
    {0x3A, 65536}, {0x3D, 16384}, {0x3E, 134217728}, {0x3F, 2048},   {0x40, 16384}, {0x41, 16384},
    {0x62, 0},     {0x7D, 0},     {0x87, 0},      {0x99, 0},         {0x9A, 0},
};

// doc: docs/dev/reference/nvn-objects.md#device-information
int nvn_probe_device_info(Cpu *c, const NvnProbeTable *t, const Module *sdk, NvnDevRow *rows, char *why, size_t cap) {
    uint64_t fn = proc_addr(t, sdk, "nvnDeviceGetInteger");
    for (int item = 0; item < NVN_PROBE_ITEMS; item++) {
        memset((void *)(uintptr_t)g_p.out, 0, 4);
        recorded(c, fn, 3, g_p.dev, (uint64_t)item, g_p.out);
        NvnDevRow *r = &rows[item];
        memset(r, 0, sizeof *r);
        memcpy(&r->value, (const void *)(uintptr_t)g_p.out, 4);
        if (g_p.reads_lost || g_p.nreads > 8) {
            snprintf(why, cap, "item %#x reads more device fields than the probe keeps", item);
            return 0;
        }
        if (!g_p.nreads) continue;   // a driver constant
        qsort(g_p.reads, (size_t)g_p.nreads, sizeof g_p.reads[0], cmp_u32);
        r->nfields = g_p.nreads;
        memcpy(r->fields, g_p.reads, sizeof g_p.reads[0] * (size_t)g_p.nreads);
        size_t k = 0;
        while (k < sizeof NVN1 / sizeof NVN1[0] && NVN1[k].item != item) k++;
        if (k == sizeof NVN1 / sizeof NVN1[0]) {
            snprintf(why, cap, "item %#x reads the device (+%#x first) and has no NVN1 value", item, r->fields[0]);
            return 0;
        }
        r->value = NVN1[k].value;
    }
    return 1;
}

// The probe's pages and what it watches: the device, the argument and result pages (host memory, as the survey's
// made-up pages), sdk's data and .bss, every other module's writable segments.
int nvn_probe_pages(const Module *sdk, char *why, size_t cap) {
    memset(&g_p, 0, sizeof g_p);
    void *dev = plat_mem_alloc(PAGE), *arg = plat_mem_alloc(PAGE), *out = plat_mem_alloc(PAGE);
    if (!dev || !arg || !out) {
        snprintf(why, cap, "out of memory for the probe's pages");
        return 0;
    }
    memset(dev, 0, PAGE), memset(arg, 0, PAGE), memset(out, 0, PAGE);
    g_p.dev = (uint64_t)(uintptr_t)dev, g_p.arg = (uint64_t)(uintptr_t)arg, g_p.out = (uint64_t)(uintptr_t)out;
    g_p.bss_lo = sdk->base + sdk->data_off + sdk->data_size, g_p.bss_hi = sdk->base + sdk->size;
    watch(&g_p, g_p.dev, g_p.dev + PAGE, PLAT_PROT_NONE, W_DEVICE);
    watch(&g_p, g_p.arg, g_p.arg + PAGE, PLAT_PROT_READ, W_ARG);
    watch(&g_p, sdk->base + sdk->data_off, sdk->base + sdk->size, PLAT_PROT_NONE, W_SDK_DATA);
    for (int i = 0; i < boot_module_count(); i++) {
        const Module *m = boot_module(i);
        if (m != sdk) watch(&g_p, m->base + m->data_off, m->base + m->size, PLAT_PROT_READ, W_OTHER_DATA);
    }
    if (!plat_watch_begin(on_access, &g_p)) {
        snprintf(why, cap, "the platform cannot watch pages (plat_watch_begin)");
        return 0;
    }
    return 1;
}

void nvn_probe_pages_end(void) { plat_watch_end(); }
