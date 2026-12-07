// Guest address -> host function, and rt_dispatch. doc: docs/dev/reference/loader.md#dispatch
//
// Adapted from mkw-recomp runtime/cpu/dispatch.c @ 6de36c19aea8e8818a0b20ae403e7e72a40a162a (MIT, Copyright (c) 2026
// Adrià; from totk-pc-recomp, MIT): flat tables of 32-bit offsets from an anchor function, one slot per guest
// instruction, the musttail jump, the preemption check on every indirect call. Changed: one table per range of
// adjacent modules (the module window and the host-function window are 4 GiB apart), a miss first tries the guest's
// setjmp owners (a guest longjmp ends in a branch to the middle of the function that called setjmp: sjlj.c).
#include "dispatch.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hostfn.h"
#include "platform/platform.h"
#include "sjlj.h"

#define EMPTY INT32_MIN
#define MAX_RANGES 4
#define MAX_MODS 16
#define MERGE_GAP (256ull << 20)   // modules closer than this share one table

typedef struct { uint64_t lo, hi; int32_t *tab; } Range;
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

static Range *range_of(uint64_t pc) {
    for (int i = 0; i < nranges; i++)
        if (pc - ranges[i].lo < ranges[i].hi - ranges[i].lo) return &ranges[i];
    return NULL;
}

static void fill(const RtModule *m) {
    Range *r = range_of(m->base);
    if (!r || m->base + m->size > r->hi) rt_fatal("dispatch: module %s outside every table", m->name);
    for (uint64_t i = 0; i < m->count; i++) {
        uint64_t a = m->addrs[i];
        if (a < m->base || a >= m->base + m->size || (a & 3) || (i && a <= m->addrs[i - 1]))
            rt_fatal("dispatch: %s function %llu at %#llx unsorted or outside [%#llx, +%#llx)", m->name,
                     (unsigned long long)i, (unsigned long long)a, (unsigned long long)m->base,
                     (unsigned long long)m->size);
        intptr_t d = (intptr_t)(uintptr_t)m->fns[i] - ANCHOR;
        if (d <= INT32_MIN || d > INT32_MAX) rt_fatal("dispatch: %s function %#llx too far from the anchor", m->name,
                                                      (unsigned long long)a);
        r->tab[(a - r->lo) >> 2] = (int32_t)d;
    }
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
            ranges[nranges++] = (Range){s[i]->base, s[i]->base + s[i]->size, NULL};
        }
        mods[nmods++] = s[i];
    }
    for (int i = 0; i < nranges; i++) {
        uint64_t n = (ranges[i].hi - ranges[i].lo) >> 2;
        ranges[i].tab = plat_mem_alloc(n * sizeof(int32_t));
        if (!ranges[i].tab) rt_fatal("dispatch: no memory for a table of %llu entries", (unsigned long long)n);
        for (uint64_t k = 0; k < n; k++) ranges[i].tab[k] = EMPTY;
    }
    for (int i = 0; i < count; i++) fill(s[i]);
}

void rt_dispatch_add(const RtModule *m) {
    for (int i = 0; i < nmods; i++)
        if (mods[i]->base == m->base && mods[i]->size == m->size && mods[i]->count == 0) {
            mods[i] = m;
            fill(m);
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
    Range *r = range_of(c->pc);
    const char *why = !r ? "outside every module" : (c->pc & 3) ? "misaligned" : "not a function start";
    rt_fatal("dispatch: indirect call to %s (%s), from lr %s", rt_guest_name(c->pc, a, sizeof a), why,
             rt_guest_name(c->x[30], b, sizeof b));
}

void rt_dispatch(Cpu *c) {
    if (__builtin_expect(c->preempt, 0)) rt_preempt(c);
    GuestFn f = rt_dispatch_lookup(c->pc);
    if (__builtin_expect(!f, 0)) miss(c);
    __attribute__((musttail)) return f(c);
}
