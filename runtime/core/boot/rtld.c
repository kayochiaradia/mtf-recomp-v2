// The host's rtld. doc: docs/dev/reference/nro-module.md#the-hosts-rtld
//
// On the console, rtld loads the startup modules, keeps a RoModule object for each on the "auto-load" list, binds
// their jump slots lazily, and hands nn::ro five things through variables of the SDK: the auto-load and manual-load
// list heads, its debug flag, its LookupGlobalAuto(name) and a slot where nn::ro::Initialize installs
// LookupGlobalManual. The SDK's LoadModule then maps an NRO through ldr:ro, fills a RoModule for it, relocates it
// against those lists, runs its DT_INIT and rebinds the earlier modules' variables to it (RoModule::BindVariables).
//
// The RoModule layout is the one 1.1.1's sdk writes in nn::ro::LoadModule for an NRO, read from its lifted code
// (facts, docs/dev/reference/nro-module.md#romodule): the host fills the startup modules' objects the same way. The
// list and lookup conventions follow the same code (insertion at the tail, +0 previous, +8 next; LookupGlobalAuto
// returns an address or 0; the slot function takes the requesting RoModule and the name). Written for mtf-recomp-v2;
// no code copied.
#include "rtld.h"

#include <stdio.h>
#include <string.h>

#include "base/log.h"
#include "hostfn.h"
#include "loader/override.h"
#include "memory/mem.h"

// RoModule fields (byte offsets) and flag bits of the byte at RM_FLAGS
enum { RM_PREV = 0x00, RM_NEXT = 0x08, RM_JMPREL = 0x10, RM_REL = 0x18, RM_BASE = 0x28, RM_DYNAMIC = 0x30,
       RM_PLTRELSZ = 0x38, RM_INIT = 0x40, RM_FINI = 0x48, RM_HASH_A = 0x50, RM_HASH_B = 0x58, RM_STRTAB = 0x60,
       RM_SYMTAB = 0x68, RM_STRSZ = 0x70, RM_PLTGOT = 0x78, RM_RELASZ = 0x80, RM_RELSZ = 0x88, RM_RELCOUNT = 0x90,
       RM_RELACOUNT = 0x98, RM_HASH_C = 0xa0, RM_HASH_D = 0xa8, RM_SONAME = 0xb0, RM_SIZE = 0xb8, RM_KIND = 0xc0,
       RM_FLAGS = 0xc3, RM_PLT0 = 0xc8, RM_BYTES = 0xd0 };
enum { RMF_RELA_PLT = 2, RMF_BIND_NOW = 4, RMF_GNU_HASH = 0x10 };
#define R_AARCH64_JUMP_SLOT 1026
#define MAX_LAZY 64
#define MAX_LAZY_SLOTS 16

typedef struct {
    const char *name;            // in the module's string table (guest memory): the slot function reads it
    uint64_t requester;          // the RoModule of the first module that imports it
    uint64_t got[MAX_LAZY_SLOTS];
    int64_t addend[MAX_LAZY_SLOTS];
    int nslots;
} Lazy;

static uint64_t g_auto_head, g_manual_head, g_debug_flag, g_slot;   // guest addresses, a kernel-region page
static const Module *g_auto;
static int g_nauto;
static Lazy g_lazy[MAX_LAZY];
static int g_nlazy;

static void put64(uint64_t a, uint64_t v) { memcpy((void *)(uintptr_t)a, &v, 8); }
static uint64_t get64(uint64_t a) { uint64_t v; memcpy(&v, (const void *)(uintptr_t)a, 8); return v; }
static uint32_t get32(uint64_t a) { uint32_t v; memcpy(&v, (const void *)(uintptr_t)a, 4); return v; }

static uint64_t ro_module(const Module *m) { return m->mod0 + (uint64_t)(int64_t)(int32_t)get32(m->mod0 + 0x18); }

// The hash part, as LoadModule does it: DT_GNU_HASH when present, else DT_HASH.
static uint8_t fill_hash(uint64_t o, uint64_t gnu, uint64_t sysv) {
    if (gnu) {
        put64(o + RM_HASH_A, gnu + 0x10);   // the bloom words
        uint32_t words = get32(gnu + 8);
        memcpy((void *)(uintptr_t)(o + RM_HASH_B), &words, 4);
        put64(o + RM_HASH_C, get32(gnu + 0xc));   // the bloom shift
        put64(o + RM_HASH_D, gnu);
        return RMF_GNU_HASH;
    }
    if (sysv) {
        uint32_t nbucket = get32(sysv), nchain = get32(sysv + 4);
        put64(o + RM_HASH_A, sysv + 8);
        put64(o + RM_HASH_B, sysv + 8 + 4ull * nbucket);
        put64(o + RM_HASH_C, nchain);
        put64(o + RM_HASH_D, nbucket);
    }
    return 0;
}

static void fill(const Module *m, uint64_t o) {
    memset((void *)(uintptr_t)o, 0, RM_BYTES);
    uint64_t b = m->base, gnu = 0, sysv = 0;
    uint8_t flags = 0;
    for (const int64_t *d = (const int64_t *)(uintptr_t)m->dynamic; d[0]; d += 2) {
        uint64_t v = (uint64_t)d[1];
        switch (d[0]) {
        case 2: put64(o + RM_PLTRELSZ, v); break;
        case 3: put64(o + RM_PLTGOT, b + v); break;
        case 4: sysv = b + v; break;
        case 5: put64(o + RM_STRTAB, b + v); break;
        case 6: put64(o + RM_SYMTAB, b + v); break;
        case 7: case 17: put64(o + RM_REL, b + v); break;     // DT_RELA / DT_REL
        case 8: put64(o + RM_RELASZ, v); break;
        case 10: put64(o + RM_STRSZ, v); break;
        case 12: put64(o + RM_INIT, b + v); break;
        case 13: put64(o + RM_FINI, b + v); break;
        case 14: put64(o + RM_SONAME, v); break;
        case 18: put64(o + RM_RELSZ, v); break;
        case 20: flags |= v == 7 ? RMF_RELA_PLT : 0; break;   // DT_PLTREL: RELA
        case 23: put64(o + RM_JMPREL, b + v); break;
        case 24: flags |= RMF_BIND_NOW; break;
        case 30: flags |= v & 8 ? RMF_BIND_NOW : 0; break;     // DT_FLAGS DF_BIND_NOW
        case 0x6ffffef5: gnu = b + v; break;
        case 0x6ffffff9: put64(o + RM_RELACOUNT, v); break;
        case 0x6ffffffa: put64(o + RM_RELCOUNT, v); break;
        case 0x6ffffffb: flags |= v & 1 ? RMF_BIND_NOW : 0; break;   // DT_FLAGS_1 DF_1_NOW
        default: break;
        }
    }
    flags |= fill_hash(o, gnu, sysv);
    put64(o + RM_BASE, b);
    put64(o + RM_DYNAMIC, m->dynamic);
    put64(o + RM_SIZE, m->size);
    *(uint8_t *)(uintptr_t)(o + RM_KIND) = 0x14;   // the value LoadModule writes; its meaning is not known
    *(uint8_t *)(uintptr_t)(o + RM_FLAGS) = flags;
    // the lazy-binding entry every jump slot starts at (read before the host binds them)
    for (uint64_t k = 0; m->jmprel && k < m->pltrelsz / 24; k++) {
        const uint64_t *r = (const uint64_t *)(uintptr_t)(m->jmprel + 24 * k);
        if ((uint32_t)r[1] == R_AARCH64_JUMP_SLOT) {
            put64(o + RM_PLT0, b + get64(b + r[0]));
            break;
        }
    }
}

static void link_tail(uint64_t head, uint64_t o) {
    uint64_t last = get64(head + RM_PREV);
    put64(o + RM_PREV, last);
    put64(o + RM_NEXT, head);
    put64(last + RM_NEXT, o);
    put64(head + RM_PREV, o);
}

void rtld_prepare(const Module *mods, int n) {
    uint64_t page = mem_kernel_alloc(0x40);
    g_auto_head = page, g_manual_head = page + 0x10, g_debug_flag = page + 0x20, g_slot = page + 0x28;
    for (uint64_t h = g_auto_head; h <= g_manual_head; h += 0x10) put64(h + RM_PREV, h), put64(h + RM_NEXT, h);
    for (int i = 0; i < n; i++) {
        uint64_t o = ro_module(&mods[i]);
        fill(&mods[i], o);
        link_tail(g_auto_head, o);
        rt_log("rtld: %s's RoModule at %#llx on the auto-load list", mods[i].name, (unsigned long long)o);
    }
    g_auto = mods, g_nauto = n;
}

// rtld's LookupGlobalAuto(name): a registered SDK override, else the first startup module, in load order, that
// defines name; 0 when none does.
static void lookup_global_auto(Cpu *c) {
    const char *name = (const char *)(uintptr_t)c->x[0];
    uint64_t a = ovr_lookup(name);   // a registered SDK override binds first, as in ldr_link
    for (int i = 0; i < g_nauto && !a; i++) a = ldr_symbol(&g_auto[i], name);
    c->x[0] = a;
}

void rtld_publish(const Module *mods, int n) {
    static const struct { const char *sym; int what; } VARS[] = {
        {"_ZN2nn2ro6detail15g_pAutoLoadListE", 0}, {"_ZN2nn2ro6detail17g_pManualLoadListE", 1},
        {"_ZN2nn2ro6detail14g_pRoDebugFlagE", 2}, {"_ZN2nn2ro6detail34g_pLookupGlobalAutoFunctionPointerE", 3},
        {"_ZN2nn2ro6detail36g_pLookupGlobalManualFunctionPointerE", 4},
    };
    uint64_t value[5] = {g_auto_head, g_manual_head, g_debug_flag,
                         rt_hostfn_register("<rtld: LookupGlobalAuto>", lookup_global_auto), g_slot};
    for (int i = 0; i < n; i++)
        for (int k = 0; k < 5; k++) {
            uint64_t var = ldr_symbol(&mods[i], VARS[k].sym);
            if (!var) continue;
            put64(var, value[VARS[k].what]);
            rt_log("rtld: %s's %s -> %#llx", mods[i].name, VARS[k].sym, (unsigned long long)value[VARS[k].what]);
        }
}

// ---- lazy binding of the names no startup module defines
static Lazy *lazy_of(const char *name) {
    for (int i = 0; i < g_nlazy; i++)
        if (!strcmp(g_lazy[i].name, name)) return &g_lazy[i];
    return NULL;
}

static void lazy_bind(Cpu *c) {
    const char *hname = rt_hostfn_name(c->pc);
    Lazy *z = hname ? lazy_of(hname) : NULL;
    char lr[96];
    if (!z) rt_fatal("rtld: lazy-binding entry %#llx without a name", (unsigned long long)c->pc);
    uint64_t fn = get64(g_slot), addr = 0;
    if (fn) {   // the console's resolver keeps the argument registers (x0-x8, q0-q7) across the lookup
        uint64_t x[9], lrv = c->x[30];
        __uint128_t v[8];
        memcpy(x, c->x, sizeof x);
        memcpy(v, c->v, sizeof v);
        addr = rt_call(c, fn, 2, z->requester, (uint64_t)(uintptr_t)z->name);
        memcpy(c->x, x, sizeof x);
        memcpy(c->v, v, sizeof v);
        c->x[30] = lrv;
    }
    if (!addr)
        rt_fatal("rtld: the guest called %s (from %s): no startup module defines it%s", z->name,
                 rt_guest_name(c->x[30], lr, sizeof lr),
                 fn ? " and no module nn::ro loaded does" : ", and nn::ro has not installed its lookup yet");
    for (int k = 0; k < z->nslots; k++) put64(z->got[k], addr + (uint64_t)z->addend[k]);
    rt_log("rtld: %s bound to %#llx (%d slot%s)", z->name, (unsigned long long)addr, z->nslots,
           z->nslots == 1 ? "" : "s");
    c->pc = addr + (uint64_t)z->addend[0];
    rt_dispatch(c);   // the call the guest made, with its own arguments; returns to its caller
}

uint64_t rtld_lazy_entry(const Module *m, const char *name, uint64_t got, int64_t addend) {
    Lazy *z = lazy_of(name);
    if (!z) {
        if (g_nlazy == MAX_LAZY) rt_fatal("rtld: more than %d names no startup module defines", MAX_LAZY);
        z = &g_lazy[g_nlazy++];
        *z = (Lazy){.name = name, .requester = ro_module(m)};
    }
    if (z->nslots == MAX_LAZY_SLOTS) rt_fatal("rtld: %s is imported by more than %d slots", name, MAX_LAZY_SLOTS);
    z->got[z->nslots] = got;
    z->addend[z->nslots++] = addend;
    return rt_hostfn_register(z->name, lazy_bind);
}
