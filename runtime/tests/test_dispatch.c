// Self-tests of the dispatch table (guest address -> host function): every function start resolves to its function,
// every other address (misaligned, between starts, in an empty slot, past the last function, outside every module)
// gives NULL without touching an uncommitted page, and a module added at run time (the NRO's way) is found while the
// rest of its slot stays empty. doc: docs/dev/reference/loader.md#dispatch
#include "dispatch.h"
#include "hostfn.h"
#include "selftest.h"

extern const uint64_t synth_base;
extern const uint64_t synth_fn_addrs[];
extern const GuestFn synth_fn_ptrs[];
extern const uint64_t synth_fn_count;
#define WINDOW 0x100000ull   // selftest.c: the synthetic module's slot, then the empty slot this test fills

static void late_a(Cpu *c) { (void)c; }
static void late_b(Cpu *c) { (void)c; }
static void late_c(Cpu *c) { (void)c; }

// Walks every 4-aligned address of [lo, hi): a start (one of addrs) resolves to its fn, anything else to NULL.
static void sweep(uint64_t lo, uint64_t hi, const uint64_t *addrs, const GuestFn *fns, uint64_t n) {
    uint64_t k = 0;
    for (uint64_t pc = lo; pc < hi; pc += 4) {
        while (k < n && addrs[k] < pc) k++;
        GuestFn want = k < n && addrs[k] == pc ? fns[k] : NULL;
        if (rt_dispatch_lookup(pc) != want) {
            CHECK_EQ(pc, 0);   // reports the first wrong address
            return;
        }
    }
    st_checks++;
}

static void t_dispatch_lookup(Cpu *c) {
    (void)c;
    CHECK(synth_fn_count > 0);
    sweep(synth_base, synth_base + WINDOW, synth_fn_addrs, synth_fn_ptrs, synth_fn_count);
    for (uint64_t i = 0; i < synth_fn_count; i++) {
        CHECK(rt_dispatch_lookup(synth_fn_addrs[i]) == synth_fn_ptrs[i]);
        CHECK(rt_dispatch_lookup(synth_fn_addrs[i] + 1) == NULL);   // misaligned
        CHECK(rt_dispatch_lookup(synth_fn_addrs[i] + 2) == NULL);
    }
    RtModule host = rt_hostfn_module();
    for (uint64_t i = 0; i < host.count; i++) CHECK(rt_dispatch_lookup(host.addrs[i]) == host.fns[i]);
    CHECK(rt_dispatch_lookup(host.base + host.size - 4) == NULL);   // the host window's far end holds nothing
    CHECK(rt_dispatch_lookup(0) == NULL);
    CHECK(rt_dispatch_lookup(synth_base - 4) == NULL);
    CHECK(rt_dispatch_lookup(synth_base + 2 * WINDOW) == NULL);
    CHECK(rt_dispatch_lookup(~0ull & ~3ull) == NULL);
}

static void t_dispatch_add(Cpu *c) {
    (void)c;
    uint64_t slot = synth_base + WINDOW;
    // before the module arrives the whole slot is empty, its far end included (never committed)
    sweep(slot, slot + 0x10000, NULL, NULL, 0);
    CHECK(rt_dispatch_lookup(slot + WINDOW - 4) == NULL);
    // one function at the start, one on the next page, one at the very end of the slot: the table grows over all of it
    static const uint64_t addrs[] = {0x0, 0x1004, 0xffffc};
    static const GuestFn fns[] = {late_a, late_b, late_c};
    static uint64_t g_at[3];
    for (int i = 0; i < 3; i++) g_at[i] = slot + addrs[i];
    const uint64_t *at = g_at;
    static RtModule m;
    m = (RtModule){"selftest-slot", slot, WINDOW, g_at, fns, 3};
    rt_dispatch_add(&m);
    for (int i = 0; i < 3; i++) {
        CHECK(rt_dispatch_lookup(at[i]) == fns[i]);
        CHECK(rt_dispatch_lookup(at[i] + 1) == NULL);
        CHECK(rt_dispatch_lookup(at[i] + 4) == NULL);
    }
    sweep(slot, slot + 0x3000, g_at, fns, 3);
    sweep(slot + WINDOW - 0x3000, slot + WINDOW, g_at, fns, 3);
    CHECK(rt_dispatch_lookup(slot + 0x80000) == NULL);   // inside the grown table, no function there
    CHECK(rt_dispatch_lookup(slot + WINDOW) == NULL);    // past the slot
    char name[80];
    CHECK(rt_guest_name(slot + 0x1004, name, sizeof name) == name);
    // the synthetic module is unchanged by the arrival
    sweep(synth_base, synth_base + 0x4000, synth_fn_addrs, synth_fn_ptrs, synth_fn_count);
}

const SelfTest st_dispatch[] = {
    {"dispatch-lookup", NULL, t_dispatch_lookup},
    {"dispatch-add", NULL, t_dispatch_add},
    {NULL, NULL, NULL},
};
