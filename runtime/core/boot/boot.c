// The boot: the process the console's loader would create, from the ExeFS modules and the lifted code, up to the
// main thread entering nn::init::Start. doc: docs/dev/reference/loader.md#boot-sequence
//
// Adapted from mkw-recomp runtime/core/boot/boot.c @ 6de36c19aea8e8818a0b20ae403e7e72a40a162a (MIT, Copyright (c)
// 2026 Adrià): the main thread calls nn::init::Start(handle, 0, three callbacks for rtld's work) and the module
// initializers run in load order. Changed: the process (priorities, cores, stack, handle table) comes from the NPDM
// instead of constants; a name no module defines gets a trap of its own that names it (mkw-recomp: one shared trap).
#include "boot.h"

#include <stdio.h>
#include <string.h>

#include "base/log.h"
#include "code_ahead.h"
#include "hostfn.h"
#include "kernel/kernel.h"
#include "loader/module.h"
#include "loader/npdm.h"
#include "loader/override.h"
#include "memory/mem.h"
#include "rtld.h"

#define SYM_INIT_START "_ZN2nn4init5StartEmmPFvvES2_S2_"
#define MAX_LOADED 8

static Module g_mods[MAX_LOADED];   // the startup modules (the first g_nauto), then those nn::ro loaded
static int g_nmods, g_nauto;
static const GameGlue *g_glue;
static RtModule g_rows[MAX_LOADED + 2];   // the dispatch rows: an NRO slot without functions until it is mapped
static uint64_t g_cb[3];
static int g_inits_done;

int boot_module_count(void) { return g_nmods; }
const Module *boot_module(int i) { return i >= 0 && i < g_nmods ? &g_mods[i] : NULL; }

const char *boot_symbol_at(uint64_t addr, uint64_t *start) {
    for (int i = 0; i < g_nmods; i++)
        if (addr - g_mods[i].base < g_mods[i].size) return ldr_symbol_at(&g_mods[i], addr, start);
    return NULL;
}

uint64_t boot_symbol(const char *name) {
    for (int i = 0; i < g_nmods; i++) {
        uint64_t a = ldr_symbol(&g_mods[i], name);
        if (a) return a;
    }
    return 0;
}

// ---- the three callbacks nn::init::Start takes (rtld's work on the console)
static void cb_loader_ready(Cpu *c) {
    (void)c;
    rt_log("boot: rtld callback: modules linked");
}

static void cb_module_inits(Cpu *c) {
    if (g_inits_done++) rt_fatal("boot: module initializers requested twice");
    for (int i = 0; i < g_nmods; i++) {
        Module *m = &g_mods[i];
        if (!m->init) {
            rt_log("boot: %s has no DT_INIT", m->name);
            continue;
        }
        rt_log("boot: %s DT_INIT (%llu init_array entries)", m->name, (unsigned long long)(m->init_array_size / 8));
        rt_call(c, m->init, 0);
    }
    rt_log("boot: module initializers done");
}

static void cb_module_finis(Cpu *c) {
    char lr[96];
    rt_say("boot: the game asked for its module finalizers (from %s): it is ending", rt_guest_name(c->x[30], lr, sizeof lr));
}

// A strong import that no startup module defines: rtld binds it lazily on the console and fails only if the call
// happens and nothing (the modules nn::ro loads included) defines it then (main imports one such name, _Z6Abort_v,
// which the NRO exports). Each gets a lazy-binding entry of its own (rtld.c).
// doc: docs/dev/reference/loader.md#relocations-and-import-binding
static void bind_lazy(int unresolved) {
    for (int i = 0; i < g_nmods; i++) {
        Module *m = &g_mods[i];
        const uint64_t *tabs[2] = {(const uint64_t *)(uintptr_t)m->rela, (const uint64_t *)(uintptr_t)m->jmprel};
        uint64_t sizes[2] = {m->relasz, m->pltrelsz};
        for (int t = 0; t < 2; t++)
            for (uint64_t k = 0; tabs[t] && k < sizes[t] / 24; k++) {
                const uint64_t *r = tabs[t] + 3 * k;
                uint32_t type = (uint32_t)r[1], si = (uint32_t)(r[1] >> 32);
                if (type == 1027 || !si) continue;
                const ElfSym *s = &m->syms[si];
                if ((s->st_info >> 4) != 1 || s->st_shndx) continue;   // strong and undefined only
                const char *name = m->strtab + s->st_name;
                int found = ovr_has(name);   // bound to its override by ldr_link
                for (int j = 0; j < g_nmods && !found; j++) found = ldr_symbol(&g_mods[j], name) != 0;
                if (found) continue;
                *(uint64_t *)(uintptr_t)(m->base + r[0]) = rtld_lazy_entry(m, name, m->base + r[0], (int64_t)r[2]);
            }
    }
    rt_say("boot: %d import%s name%s nothing a startup module defines: bound lazily, resolved when first called",
           unresolved, unresolved == 1 ? "" : "s", unresolved == 1 ? "s" : "");
}

// The main thread's entry: what rtld's start does after loading the modules.
static void guest_main(Cpu *c) {
    uint64_t handle = c->x[1], start = 0;
    for (int i = 0; i < g_nmods && !start; i++) start = ldr_symbol(&g_mods[i], SYM_INIT_START);
    if (!start) rt_fatal("boot: no module defines %s", SYM_INIT_START);
    code_ahead_start();   // the modules and the shaders are read by now
    rt_log("boot: main thread enters nn::init::Start (handle %#llx)", (unsigned long long)handle);
    rt_call(c, start, 5, handle, (uint64_t)0, g_cb[0], g_cb[1], g_cb[2]);
    rt_say("boot: nn::init::Start returned");
    kern_exit_process(0, "nn::init::Start returned");
}

static int load(const char *dir, const RtModule *slot, Module *out) {
    char path[1024];
    snprintf(path, sizeof path, "%s/exefs/%s", dir, slot->name);
    return ldr_load_nso(path, slot->name, slot->base, slot->size, out);
}

// ---- the NRO slots (ldr:ro). doc: docs/dev/reference/nro-module.md#mapping
int boot_nro_slot(const char *sha, const char **lifted) {
    *lifted = NULL;
    for (int i = 0; g_glue && i < g_glue->nmods; i++) {
        if (!g_glue->is_nro[i] || !g_glue->nro_sha[i]) continue;
        if (!*lifted) *lifted = g_glue->nro_sha[i];
        if (!strcmp(g_glue->nro_sha[i], sha)) return i;
    }
    return -1;
}

uint64_t boot_map_nro(int slot, uint64_t nro, uint64_t nro_size, uint64_t bss, uint64_t bss_size) {
    const RtModule *row = &g_glue->mods[slot];
    if (g_nmods == MAX_LOADED) rt_fatal("boot: no room for another module (%d loaded)", g_nmods);
    for (int i = g_nauto; i < g_nmods; i++)
        if (g_mods[i].base == row->base) rt_fatal("boot: the NRO slot %s is already mapped", row->name);
    Module *m = &g_mods[g_nmods];
    if (!ldr_map_nro(row->name, row->base, row->size, nro, nro_size, bss, bss_size, m)) return 0;
    g_nmods++;
    rt_dispatch_add(row);   // its lifted code becomes callable only now, as its pages appear only now
    kern_ipc_unpacking(0);
    rt_say("boot: %s: the game's NRO mapped at %#llx, %llu lifted functions", row->name, (unsigned long long)row->base,
           (unsigned long long)row->count);
    return row->base;
}

void boot_game(const GameGlue *g, const char *game_dir) {
    kern_ipc_unpacking(1);
    boot_run(g, game_dir, "<rtld: main thread start>", guest_main);
}

void boot_run(const GameGlue *g, const char *game_dir, const char *entry_name, GuestFn entry_fn) {
    char path[1024];
    KProcessInfo p;
    g_glue = g;
    snprintf(path, sizeof path, "%s/exefs/main.npdm", game_dir);
    if (!npdm_read(path, &p)) kern_exit_process(2, "the game's main.npdm cannot be read (run tools/prepare/extract.py)");
    kern_init(&p);
    for (int i = 0; i < g->nmods; i++) {
        if (g->is_nro[i]) continue;   // filled at run time by nn::ro (the NRO slot)
        if (g_nmods == MAX_LOADED || !load(game_dir, &g->mods[i], &g_mods[g_nmods]))
            kern_exit_process(2, "a module of the ExeFS cannot be loaded");
        g_nmods++;
    }
    g_nauto = g_nmods;
    MemRange hf = mem_region("hostfn");
    rt_hostfn_window(hf.base, hf.size);
    g_cb[0] = rt_hostfn_register("<rtld: modules linked>", cb_loader_ready);
    g_cb[1] = rt_hostfn_register("<rtld: module initializers>", cb_module_inits);
    g_cb[2] = rt_hostfn_register("<rtld: module finalizers>", cb_module_finis);
    uint64_t entry = rt_hostfn_register(entry_name, entry_fn);
    ovr_bind();   // the SDK overrides and the host functions their areas hand out (core/loader/override.h)
    rtld_prepare(g_mods, g_nmods);
    int unresolved = ldr_link(g_mods, g_nmods, ovr_lookup);
    if (unresolved) bind_lazy(unresolved);
    rtld_publish(g_mods, g_nmods);
    for (int i = 0; i < g_nmods; i++) ldr_seal(&g_mods[i]);
    int n = 0;
    for (int i = 0; i < g->nmods; i++) {
        g_rows[n] = g->mods[i];
        if (g->is_nro[i]) g_rows[n].addrs = NULL, g_rows[n].fns = NULL, g_rows[n].count = 0;
        n++;
    }
    g_rows[n++] = rt_hostfn_module();
    rt_dispatch_init(g_rows, n);
    rt_set_symbolizer(boot_symbol_at);
    uint64_t fns = 0;
    for (int i = 0; i < g->nmods; i++) fns += g->is_nro[i] ? 0 : g->mods[i].count;
    rt_log("boot: %d modules loaded and linked, %llu lifted functions in the tables", g_nmods, (unsigned long long)fns);
    kern_run_main(entry);
}
