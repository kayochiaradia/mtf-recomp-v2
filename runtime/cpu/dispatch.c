// Guest address -> host function, and rt_dispatch. doc: docs/dev/reference/loader.md#dispatch
//
// Adapted from mkw-recomp runtime/cpu/dispatch.c @ 6de36c19aea8e8818a0b20ae403e7e72a40a162a (MIT, Copyright (c) 2026
// Adrià; from totk-pc-recomp, MIT): flat tables of 32-bit offsets from an anchor function, one slot per guest
// instruction, the musttail jump, the preemption check on every indirect call. Changed: one table per range of
// adjacent modules (the module window and the host-function window are 4 GiB apart), a miss first tries the guest's
// setjmp owners (a guest longjmp ends in a branch to the middle of the function that called setjmp: sjlj.c), and the
// tables are reserved whole but committed only up to each module's last function (an empty slot is 0, not a filled
// sentinel), so the NRO's 128 MiB slot and the data of a module cost no memory until code is there.
#include "dispatch.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hostfn.h"
#include "platform/platform.h"
#include "sjlj.h"

#define EMPTY 0   // the anchor is not a guest function, so offset 0 is never a real entry; fresh pages read as empty
#define MAX_RANGES 4
#define MAX_MODS 16
#define MERGE_GAP (256ull << 20)   // modules closer than this share one table

// [lo, hi) is what the layout reserved (the table is reserved for all of it); [lo, ext) is what holds functions and is
// committed: ext only grows, and is published after the entries it covers are written (an NRO arrives at run time).
typedef struct { uint64_t lo, hi, ext; int32_t *tab; } Range;
static Range ranges[MAX_RANGES];
static int nranges;
static const RtModule *mods[MAX_MODS];
static int nmods;
static void (*g_fatal_hook)(const char *msg);

static void anchor(void) {}
#define ANCHOR ((intptr_t)(uintptr_t)&anchor)

void rt_set_fatal_hook(void (*fn)(const char *msg)) { g_fatal_hook = fn; }

void rt_fatal(const char *fmt, ...) {
    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    if (g_fatal_hook) g_fatal_hook(msg);   // logs and ends the process; never returns
    fprintf(stderr, "fatal: %s\n", msg);
    fflush(stderr);
    plat_exit(70);
}

static Range *range_in(uint64_t pc) {   // the table reserved for pc, committed or not
    for (int i = 0; i < nranges; i++)
        if (pc - ranges[i].lo < ranges[i].hi - ranges[i].lo) return &ranges[i];
    return NULL;
}

static Range *range_of(uint64_t pc) {   // the table that holds pc's entry: the lookup's range check
    const int n = nranges;                // read once: the acquire load below would make the compiler re-read it
    for (int i = 0; i < n; i++) {
        uint64_t ext = __atomic_load_n(&ranges[i].ext, __ATOMIC_ACQUIRE);
        if (pc - ranges[i].lo < ext - ranges[i].lo) return &ranges[i];
    }
    return NULL;
}

// Commits the table pages m's functions need and returns the extent to publish once fill() has written them.
// doc: docs/dev/reference/loader.md#dispatch
static uint64_t commit_for(const Range *r, const RtModule *m) {
    uint64_t page = plat_page_size();
    uint64_t end = m->addrs[m->count - 1] + 4;   // a table entry covers 4 guest bytes and is 4 bytes: the same offset
    uint64_t ext = r->lo + ((end - r->lo + page - 1) & ~(page - 1));
    if (ext > r->hi) ext = r->hi;
    if (ext <= r->ext) return r->ext;
    uint64_t from = (r->ext - r->lo) & ~(page - 1), to = (ext - r->lo + page - 1) & ~(page - 1);
    if (!plat_mem_commit((uint64_t)(uintptr_t)r->tab + from, to - from))
        rt_fatal("dispatch: cannot commit %llu KiB of table for %s", (unsigned long long)((to - from) >> 10), m->name);
    return ext;
}

static void fill(const RtModule *m) {
    Range *r = range_in(m->base);
    if (!r || m->base + m->size > r->hi) rt_fatal("dispatch: module %s outside every table", m->name);
    for (uint64_t i = 0; i < m->count; i++) {
        uint64_t a = m->addrs[i];
        if (a < m->base || a >= m->base + m->size || (a & 3) || (i && a <= m->addrs[i - 1]))
            rt_fatal("dispatch: %s function %llu at %#llx unsorted or outside [%#llx, +%#llx)", m->name,
                     (unsigned long long)i, (unsigned long long)a, (unsigned long long)m->base,
                     (unsigned long long)m->size);
        intptr_t d = (intptr_t)(uintptr_t)m->fns[i] - ANCHOR;
        if (d == EMPTY || d <= INT32_MIN || d > INT32_MAX) rt_fatal("dispatch: %s function %#llx too far from the anchor", m->name,
                                                      (unsigned long long)a);
        r->tab[(a - r->lo) >> 2] = (int32_t)d;
    }
}

// Commit, fill, then publish, in that order: a thread that sees the new extent finds every entry in place.
static void install(const RtModule *m) {
    if (!m->count) return;   // an empty slot (the NRO's) gets its pages when its functions arrive
    Range *r = range_in(m->base);
    if (!r) rt_fatal("dispatch: module %s outside every table", m->name);
    uint64_t ext = commit_for(r, m);
    fill(m);
    if (ext > r->ext) __atomic_store_n(&r->ext, ext, __ATOMIC_RELEASE);
}

void rt_dispatch_init(const RtModule *list, int count) {
    // sort by base, merge neighbours into ranges
    const RtModule *s[MAX_MODS];
    if (count > MAX_MODS) rt_fatal("dispatch: %d modules (at most %d)", count, MAX_MODS);
    for (int i = 0; i < count; i++) s[i] = &list[i];
    for (int i = 1; i < count; i++)
        for (int j = i; j > 0 && s[j]->base < s[j - 1]->base; j--) {
            const RtModule *t = s[j];
            s[j] = s[j - 1];
            s[j - 1] = t;
        }
    for (int i = 0; i < count; i++) {
        if (i && s[i]->base < s[i - 1]->base + s[i - 1]->size)
            rt_fatal("dispatch: modules %s and %s overlap", s[i - 1]->name, s[i]->name);
        if (nranges && s[i]->base - ranges[nranges - 1].hi < MERGE_GAP) {
            ranges[nranges - 1].hi = s[i]->base + s[i]->size;
        } else {
            if (nranges == MAX_RANGES) rt_fatal("dispatch: too many module ranges");
            ranges[nranges++] = (Range){s[i]->base, s[i]->base + s[i]->size, s[i]->base, NULL};
        }
        mods[nmods++] = s[i];
    }
    for (int i = 0; i < nranges; i++) {
        uint64_t n = (ranges[i].hi - ranges[i].lo) >> 2;
        ranges[i].tab = plat_mem_reserve_any(n * sizeof(int32_t));
        if (!ranges[i].tab) rt_fatal("dispatch: no address space for a table of %llu entries", (unsigned long long)n);
    }
    for (int i = 0; i < count; i++) install(s[i]);
}

void rt_dispatch_add(const RtModule *m) {
    for (int i = 0; i < nmods; i++)
        if (mods[i]->base == m->base && mods[i]->size == m->size && mods[i]->count == 0) {
            mods[i] = m;
            install(m);
            return;
        }
    rt_fatal("dispatch: %s at %#llx is not a slot the layout reserved", m->name, (unsigned long long)m->base);
}

GuestFn rt_dispatch_lookup(uint64_t pc) {
    Range *r = range_of(pc);
    if (!r || (pc & 3)) return NULL;
    int32_t d = r->tab[(pc - r->lo) >> 2];
    return d == EMPTY ? NULL : (GuestFn)(uintptr_t)(ANCHOR + d);
}

static RtSymbolizer symbolizer;
void rt_set_symbolizer(RtSymbolizer fn) { symbolizer = fn; }

const char *rt_guest_name(uint64_t pc, char *buf, int size) {
    const char *h = rt_hostfn_name(pc);
    if (h) {
        snprintf(buf, (size_t)size, "%#llx (host %s)", (unsigned long long)pc, h);
        return buf;
    }
    for (int i = 0; i < nmods; i++)
        if (pc - mods[i]->base < mods[i]->size) {
            uint64_t start = 0;
            const char *sym = symbolizer ? symbolizer(pc, &start) : NULL;
            if (sym)
                snprintf(buf, (size_t)size, "%#llx (%s+%#llx %s+%#llx)", (unsigned long long)pc, mods[i]->name,
                         (unsigned long long)(pc - mods[i]->base), sym, (unsigned long long)(pc - start));
            else
                snprintf(buf, (size_t)size, "%#llx (%s+%#llx)", (unsigned long long)pc, mods[i]->name,
                         (unsigned long long)(pc - mods[i]->base));
            return buf;
        }
    snprintf(buf, (size_t)size, "%#llx", (unsigned long long)pc);
    return buf;
}

static void __attribute__((noreturn, noinline)) miss(Cpu *c) {
    rt_sj_resume(c);   // returns only when no setjmp owner covers c->pc
    char a[80], b[80];
    const char *why = !range_in(c->pc) ? "outside every module" : (c->pc & 3) ? "misaligned" : "not a function start";
    rt_fatal("dispatch: indirect call to %s (%s), from lr %s", rt_guest_name(c->pc, a, sizeof a), why,
             rt_guest_name(c->x[30], b, sizeof b));
}

void rt_dispatch(Cpu *c) {
    if (__builtin_expect(c->preempt, 0)) rt_preempt(c);
    GuestFn f = rt_dispatch_lookup(c->pc);
    if (__builtin_expect(!f, 0)) miss(c);
    __attribute__((musttail)) return f(c);
}
