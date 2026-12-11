// mtf-recomp --nvn-probe: the NVN driver's procedure table and device answers (procs.tsv, devinfo.tsv), made by the
// game's own lifted driver code, for a player's preparation that has no Python package and no emulator.
// doc: docs/dev/reference/nvn-objects.md#the-probe
//
// How it starts without the tables it makes: main.c does not register the NVN front end in this mode, so no
// registrar reads them; the boot loads, links and seals the modules as for the game (core/boot/boot.h boot_run) and
// the main guest thread runs nvn_probe's entry instead of nn::init::Start, so no game code but the driver's runs.
// Written for mtf-recomp-v2: tools/survey/nvn_driver.py's survey (its Unicorn runs) done by the runtime itself; the
// files are byte for byte the survey's (header included, so either can stand for the other).
#include "nvn_probe.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/log.h"
#include "boot/boot.h"
#include "kernel/kernel.h"
#include "nvn_front.h"
#include "nvn_probe_int.h"
#include "platform/platform.h"

#define R_AARCH64_RELATIVE 1027
#define EXIT_PROBE 70   // build.md#running: a fatal runtime error, the log names it (here: the check that failed)

static char g_out[1100];

static void fail(const char *why) { kern_exit_process(EXIT_PROBE, why); }

static const Module *module_named(const char *name) {
    for (int i = 0; i < boot_module_count(); i++)
        if (!strcmp(boot_module(i)->name, name)) return boot_module(i);
    return NULL;
}

static void mark(uint8_t *rel, uint64_t size, uint64_t off) {
    if (off + 8 <= size) rel[off >> 3] |= (uint8_t)(1u << (off & 7));
}

// Every RELATIVE relocation's offset (RELR, RELA and the PLT's RELA), read from the module's own tables in memory:
// bit off of rel set (the loader has already put base + addend there).
static uint8_t *relative_offsets(const Module *m) {
    uint8_t *rel = calloc((size_t)(m->size >> 3) + 1, 1);
    if (!rel) return NULL;
    const uint64_t *r = (const uint64_t *)(uintptr_t)m->relr;
    uint64_t where = 0;
    for (uint64_t i = 0; r && i < m->relrsz / 8; i++) {
        if (!(r[i] & 1)) {
            where = r[i];
            mark(rel, m->size, where);
            where += 8;
        } else {
            for (int b = 1; b < 64; b++)
                if (r[i] >> b & 1) mark(rel, m->size, where + 8ull * (b - 1));
            where += 63 * 8;
        }
    }
    const uint64_t *tabs[2] = {(const uint64_t *)(uintptr_t)m->rela, (const uint64_t *)(uintptr_t)m->jmprel};
    uint64_t sizes[2] = {m->relasz, m->pltrelsz};
    for (int t = 0; t < 2; t++)
        for (uint64_t k = 0; tabs[t] && k < sizes[t] / 24; k++)
            if ((uint32_t)tabs[t][3 * k + 1] == R_AARCH64_RELATIVE) mark(rel, m->size, tabs[t][3 * k]);
    return rel;
}

static void build_id_hex(const Module *m, char *out) {   // trailing zero bytes dropped, as the survey writes it
    int n = 32;
    while (n > 0 && !m->build_id[n - 1]) n--;
    for (int i = 0; i < n; i++) snprintf(out + 2 * i, 3, "%02x", m->build_id[i]);
    out[2 * n] = 0;
}

// One file written whole, then put in place (a reader never sees half of it)
static int write_file(const char *name, const char *text, size_t n) {
    char path[1200];
    snprintf(path, sizeof path, "%s/%s", g_out, name);
    if (!plat_file_replace(path, text, n)) {
        rt_say("nvn probe: cannot write %s", path);
        return 0;
    }
    rt_say("nvn probe: wrote %s", path);
    return 1;
}

// A growing text buffer for one file
typedef struct { char *p; size_t n, cap; } Text;
static void add(Text *t, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void add(Text *t, const char *fmt, ...) {
    for (;;) {
        va_list ap;
        va_start(ap, fmt);
        int k = vsnprintf(t->p ? t->p + t->n : NULL, t->p ? t->cap - t->n : 0, fmt, ap);
        va_end(ap);
        if (k < 0) fail("nvn probe: a line of a table cannot be formatted");
        if (t->p && t->n + (size_t)k < t->cap) {
            t->n += (size_t)k;
            return;
        }
        size_t cap = t->cap ? 2 * t->cap : 65536;
        while (cap < t->n + (size_t)k + 1) cap *= 2;
        char *p = realloc(t->p, cap);
        if (!p) fail("nvn probe: out of memory writing a table");
        t->p = p, t->cap = cap;
    }
}

// The runtime's list (nvn_names.inc) against the driver's: the runtime refuses to start when they differ
static int same_names(const NvnProbeTable *t) {
    int n = nvn_proc_count(), bad = 0;
    for (int i = 0; i < t->n; i++) {
        int found = 0;
        for (int k = 0; k < n && !found; k++) found = !strcmp(nvn_proc_name(k) + 3, t->names[i]);
        if (!found) rt_say("nvn probe: the driver has nvn%s, which nvn_names.inc lacks", t->names[i]), bad++;
    }
    if (n != t->n) rt_say("nvn probe: nvn_names.inc lists %d procedures, the driver %d", n, t->n), bad++;
    return !bad;
}

static void probe_entry(Cpu *c) {
    static NvnProbeTable t;
    static NvnDevRow rows[NVN_PROBE_ITEMS];
    char why[256], id[65];
    const Module *sdk = module_named("sdk");
    if (!sdk) fail("nvn probe: no sdk module is loaded (the NVN2 driver is part of it)");
    uint8_t *rel = relative_offsets(sdk);
    if (!rel) fail("nvn probe: out of memory");
    NvnImage im = {(const uint8_t *)(uintptr_t)sdk->base, sdk->size, sdk->text_size, sdk->data_off, rel, sdk->base};
    if (!nvn_probe_table(&im, &t, why, sizeof why)) fail(why);
    free(rel);
    int pure = 0;
    for (int i = 0; i < t.n; i++) pure += t.pure[i] == 1;
    rt_say("nvn probe: %d procedures, %d pure accessors", t.n, pure);
    if (!nvn_probe_pages(sdk, why, sizeof why)) fail(why);
    int failed = nvn_probe_run_checks(c, &t, sdk);
    int dev_ok = nvn_probe_device_info(c, &t, sdk, rows, why, sizeof why);
    nvn_probe_pages_end();
    if (!dev_ok) fail(why);
    build_id_hex(sdk, id);
    Text p = {0}, d = {0};
    add(&p, "# NVN2 procedures of sdk %s (tools/survey/nvn_driver.py)\n"
            "# name\toffset\tpure (1: no call, no global data; 2: has calls, run here on its arguments only)\n", id);
    for (int i = 0; i < t.n; i++) add(&p, "nvn%s\t0x%llx\t%d\n", t.names[i], (unsigned long long)t.offs[i], t.pure[i]);
    add(&d, "# nvnDeviceGetInteger of sdk %s (tools/survey/nvn_driver.py)\n# item\tvalue\tsource\n", id);
    int fields = 0;
    for (int i = 0; i < NVN_PROBE_ITEMS; i++) {
        add(&d, "0x%02x\t%d\t", i, rows[i].value);
        if (!rows[i].nfields) {
            add(&d, "driver constant\n");
            continue;
        }
        add(&d, "device field");
        for (int k = 0; k < rows[i].nfields; k++) add(&d, "%s +0x%x", k ? "," : "", rows[i].fields[k]);
        add(&d, ": NVN1 value\n");
        fields++;
    }
    if (!plat_mkdir_p(g_out)) {
        snprintf(why, sizeof why, "nvn probe: cannot make the folder %s", g_out);
        fail(why);
    }
    int ok = write_file("procs.tsv", p.p, p.n) && write_file("devinfo.tsv", d.p, d.n);
    free(p.p), free(d.p);
    if (!ok) fail("nvn probe: the tables cannot be written (the log names the file)");
    int checked = 0;
    for (int i = 0; i < t.n; i++) checked += t.pure[i] == 2;
    rt_say("nvn probe: procs.tsv: %d procedures, %d pure accessors, %d checked by run; devinfo.tsv: %d items, API "
           "%d.%d, %d device fields with NVN1 values", t.n, pure, checked, NVN_PROBE_ITEMS, rows[0].value,
           rows[1].value, fields);
    if (failed) fail("nvn probe: a driver function the runtime runs depends on more than it may (the log names it)");
    if (!same_names(&t)) fail("nvn probe: the runtime's procedure list differs from the driver's (the log names them)");
    kern_exit_process(0, "nvn probe: done");
}

void nvn_probe_main(const GameGlue *g, const char *game_dir, const char *out_dir) {
    if (out_dir && out_dir[0]) snprintf(g_out, sizeof g_out, "%s", out_dir);
    else snprintf(g_out, sizeof g_out, "%s/nvn", game_dir);
    rt_say("nvn probe: the driver of %s/exefs/sdk, tables into %s", game_dir, g_out);
    boot_run(g, game_dir, "<nvn probe>", probe_entry);
}
