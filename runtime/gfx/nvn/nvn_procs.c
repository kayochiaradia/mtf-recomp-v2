// How the game gets NVN: nvnBootstrapLoader and nvnDeviceGetProcAddress, over the list of every procedure the game's
// driver has (nvn_names.inc). doc: docs/dev/reference/nvn-objects.md#procedures
//
// Each name has a kind:
//   D  the driver's own lifted function in sdk (its address from build/game/<v>/nvn/procs.tsv): plain-data procedures
//      that only read and write the object the game passes (the probe, nvn_probe.c, checks they are pure);
//   H  a host function of this front end (nvn_h_<name>), counted per call;
//   T  a trap: a host function that ends the run naming the procedure, for paths not implemented.
// Written for mtf-recomp-v2; mkw-recomp hands out a host function for every name (procs/nvn_procs.c, weak traps).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "boot/boot.h"
#include "dispatch.h"
#include "hostfn.h"
#include "loader/override.h"
#include "nvn_front.h"
#include "nvn_ids.h"
#include "nvn_stream.h"
#include "nvn_work.h"

#define NVN_NPROCS NVN_ID_COUNT

static uint64_t g_calls[NVN_NPROCS];
static uint8_t g_asked[NVN_NPROCS];
static void trap(Cpu *c, int id);

#define NVN_DECL_D(n)
#define NVN_DECL_H(n)                                                                                                    \
    NVN_HOST(n);                                                                                                         \
    static void w_##n(Cpu *c) {                                                                                          \
        __atomic_fetch_add(&g_calls[NVN_ID_##n], 1, __ATOMIC_RELAXED);                                                      \
        nvn_h_##n(c);                                                                                                    \
    }
#define NVN_DECL_T(n) static void w_##n(Cpu *c) { trap(c, NVN_ID_##n); }
#define NVN_NAME(n, k) NVN_DECL_##k(n)
#include "nvn_names.inc"
#undef NVN_NAME

#define NVN_FN_D(n) NULL
#define NVN_FN_H(n) w_##n
#define NVN_FN_T(n) w_##n
typedef struct { const char *name; char kind; GuestFn host; } ProcRow;
static const ProcRow PROCS[NVN_NPROCS] = {
#define NVN_NAME(n, k) {#n, #k[0], NVN_FN_##k(n)},
#include "nvn_names.inc"
#undef NVN_NAME
};
static uint64_t g_addr[NVN_NPROCS];   // the guest address handed out

static void trap(Cpu *c, int id) {
    __atomic_fetch_add(&g_calls[id], 1, __ATOMIC_RELAXED);
    char at[160];
    nvn_fail(PROCS[id].name, "not implemented in this runtime (a trap: nvn_names.inc kind T), called from %s",
             rt_guest_name(c->x[30], at, sizeof at));
}

// ---- the survey's tables
static int32_t g_devinfo[0x100];
static uint8_t g_devinfo_set[0x100];

static FILE *survey_open(const char *file, char *path, size_t n) {
    snprintf(path, n, "%s/nvn/%s", cfg_str("game-dir"), file);
    FILE *f = fopen(path, "r");
    if (!f)
        rt_fatal("nvn: %s is missing: prepare the game again (its NVN step runs `mtf-recomp --nvn-probe`; in a checkout "
                 "tools/build/build.py does; docs/dev/reference/nvn-objects.md#the-probe)", path);
    return f;
}

static const Module *sdk_module(void) {
    for (int i = 0; i < boot_module_count(); i++)
        if (!strcmp(boot_module(i)->name, "sdk")) return boot_module(i);
    rt_fatal("nvn: no sdk module is loaded: the NVN2 driver is part of it");
}

// The header names the sdk build the survey read; a table of another build would give wrong addresses.
static void check_build(const char *path, const char *line, const Module *sdk) {
    char hex[41];
    for (int i = 0; i < 20; i++) snprintf(hex + 2 * i, 3, "%02x", sdk->build_id[i]);
    if (!strstr(line, hex))
        rt_fatal("nvn: %s was made from another sdk build (this one is %s): prepare the game again (its NVN step, "
                 "`mtf-recomp --nvn-probe`)", path, hex);
}

static int by_name(const void *k, const void *e) { return strcmp(k, ((const ProcRow *)e)->name); }
static int proc_index(const char *name) {
    const ProcRow *r = bsearch(name, PROCS, NVN_NPROCS, sizeof *PROCS, by_name);
    return r ? (int)(r - PROCS) : -1;
}

static void load_procs(const Module *sdk) {
    char path[1200], line[256], name[128];
    FILE *f = survey_open("procs.tsv", path, sizeof path);
    int n = 0, lineno = 0;
    while (fgets(line, sizeof line, f)) {
        if (!lineno++) check_build(path, line, sdk);
        unsigned long long off;
        int pure;
        if (line[0] == '#' || sscanf(line, "%127s %llx %d", name, &off, &pure) != 3) continue;
        int i = proc_index(name);
        if (i < 0) rt_fatal("nvn: the driver has %s, which nvn_names.inc lacks", name);
        if (PROCS[i].kind == 'D') {
            if (!pure) rt_fatal("nvn: %s is kind D but the survey did not find it pure", name);
            if (off >= sdk->size) rt_fatal("nvn: %s at sdk+%#llx is outside sdk", name, off);
            g_addr[i] = sdk->base + off;
        }
        n++;
    }
    fclose(f);
    if (n != NVN_NPROCS) rt_fatal("nvn: %s lists %d procedures, nvn_names.inc %d", path, n, NVN_NPROCS);
}

static void load_devinfo(const Module *sdk) {
    char path[1200], line[256];
    FILE *f = survey_open("devinfo.tsv", path, sizeof path);
    int lineno = 0, n = 0;
    while (fgets(line, sizeof line, f)) {
        if (!lineno++) check_build(path, line, sdk);
        unsigned item;
        long long v;
        if (line[0] == '#' || sscanf(line, "%x %lld", &item, &v) != 2) continue;
        if (item >= 0x100 || v < INT32_MIN || v > INT32_MAX) rt_fatal("nvn: %s: bad row: %s", path, line);
        g_devinfo[item] = (int32_t)v, g_devinfo_set[item] = 1, n++;
    }
    fclose(f);
    if (n < 0xB0) rt_fatal("nvn: %s holds %d items, the driver answers 0xb0 or more", path, n);
}

int nvn_devinfo(int item, int32_t *out) {
    if (item < 0 || item >= 0x100 || !g_devinfo_set[item]) return 0;
    *out = g_devinfo[item];
    return 1;
}

uint64_t nvn_driver_proc(const char *name) {
    int i = proc_index(name);
    if (i < 0 || PROCS[i].kind != 'D' || !g_addr[i]) nvn_fail(name, "not a driver procedure of the survey");
    return g_addr[i];
}

void nvn_procs_register_hosts(void) {
    int counts[3] = {0};
    for (int i = 0; i < NVN_NPROCS; i++) {
        if (PROCS[i].kind != 'D') g_addr[i] = rt_hostfn_register(PROCS[i].name, PROCS[i].host);
        counts[PROCS[i].kind == 'D' ? 0 : PROCS[i].kind == 'H' ? 1 : 2]++;
    }
    rt_log("nvn: %d procedures: %d the driver's own (sdk), %d host, %d traps", NVN_NPROCS, counts[0], counts[1],
           counts[2]);
}

// The registrar (core/loader/override.h): the driver's addresses from the survey, then the host functions, before
// the dispatch table exists.
static void register_procs(void) {
    const Module *sdk = sdk_module();
    load_procs(sdk);
    load_devinfo(sdk);
    nvn_procs_register_hosts();
}

// The address the game gets for a name: 0 for a name the driver does not have (the console's answer).
static uint64_t proc_address(const char *name, const char *proc) {
    int i = name ? proc_index(name) : -1;
    if (i < 0) {
        nvn_note(proc, "unknown procedure \"%s\": NULL", name ? name : "(null)");
        return 0;
    }
    if (!__atomic_exchange_n(&g_asked[i], 1, __ATOMIC_RELAXED) && PROCS[i].kind == 'D' && !rt_dispatch_lookup(g_addr[i]))
        nvn_fail(proc, "the driver's %s at %#llx was not lifted as a function", name, (unsigned long long)g_addr[i]);
    return g_addr[i];
}

// PFNNVNGENERICFUNCPTRPROC nvnDeviceGetProcAddress(const NVNdevice *device, const char *name)
NVN_HOST(nvnDeviceGetProcAddress) { ret_x(c, proc_address(arg_p(c, 1), "nvnDeviceGetProcAddress")); }

// void *nvnBootstrapLoader(const char *name): the SDK's entry to the driver; it answers every procedure name.
static void bootstrap_loader(Cpu *c) { ret_x(c, proc_address(arg_p(c, 0), "nvnBootstrapLoader")); }

static const OvrEntry OVERRIDES[] = {
    {"nvnBootstrapLoader", bootstrap_loader,
     "the NVN2 driver is not emulated: the runtime is the driver (docs/decisions/0007-graphics-at-nvn2.md)", "test_gfx"},
};

void nvn_front_register(void) {
    ovr_add(OVERRIDES, (int)(sizeof OVERRIDES / sizeof *OVERRIDES));
    ovr_add_registrar(register_procs);
}

// ---- the end-of-run report: every procedure, its kind, whether the game asked for it, its host calls
void nvn_front_report(void) {
    char path[1200];
    snprintf(path, sizeof path, "%s", log_path());
    char *dot = strrchr(path, '.');
    snprintf(dot ? dot : path + strlen(path), 32, "-nvn.tsv");
    FILE *f = fopen(path, "w");
    int asked = 0, called = 0, traps_called = 0;
    if (f) fprintf(f, "# name\tkind\tasked\thost calls\n");
    for (int i = 0; i < NVN_NPROCS; i++) {
        asked += g_asked[i] != 0, called += g_calls[i] != 0;
        traps_called += PROCS[i].kind == 'T' && g_calls[i];
        if (f) fprintf(f, "%s\t%c\t%d\t%llu\n", PROCS[i].name, PROCS[i].kind, g_asked[i] != 0,
                       (unsigned long long)g_calls[i]);
    }
    if (f) fclose(f);
    rt_log("nvn: %d of %d procedures asked for, %d host procedures called, %d traps hit; table %s", asked,
           NVN_NPROCS, called, traps_called, path);
    nvn_notes_report();
    nvn_shader_report();
    nvn_window_report();
    nvn_stream_report();
    rt_log("nvn: %u texture views and %u sampler states interned", nvn_texdesc_count(), nvn_samplerdesc_count());
    uint64_t w_used, w_high, w_reused;
    nvn_window_counts(&w_used, &w_high, &w_reused);
    rt_log("nvn: GPU window: high-water mark %.1f MiB of %llu, %.1f in use at the end, %llu ranges of finalized pools "
           "used again", w_high / 1048576.0, NVN_GPU_WINDOW_SIZE >> 20, w_used / 1048576.0, (unsigned long long)w_reused);
    uint64_t hw_in, hw_out;
    nvn_host_writes(&hw_in, &hw_out);
    rt_log("nvn: host writes (decoded pictures): %llu inside memory pools (to the back end), %llu outside any pool",
           (unsigned long long)hw_in, (unsigned long long)hw_out);
    const GfxBackend *b = gfx_backend_if_set();
    if (b) b->finish();
}

int nvn_proc_count(void) { return NVN_NPROCS; }
const char *nvn_proc_name(int i) { return i >= 0 && i < NVN_NPROCS ? PROCS[i].name : NULL; }
char nvn_proc_kind(int i) { return i >= 0 && i < NVN_NPROCS ? PROCS[i].kind : 0; }
uint64_t nvn_proc_calls(int i) { return i >= 0 && i < NVN_NPROCS ? g_calls[i] : 0; }
GuestFn nvn_proc_host(const char *name) {
    int i = proc_index(name);
    return i >= 0 ? PROCS[i].host : NULL;
}
