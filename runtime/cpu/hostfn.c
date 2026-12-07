// Host functions callable from guest code, and host calls into guest code. doc: docs/dev/reference/loader.md#host-functions
// Adapted from mkw-recomp runtime/cpu/hostfn.c @ 6de36c19aea8e8818a0b20ae403e7e72a40a162a (MIT, Copyright (c) 2026
// Adrià): synthetic guest addresses 16 bytes apart in a window nothing maps, found by rt_dispatch like lifted code;
// rt_call. Changed: no "original" chaining or per-call profiling (a later phase adds them when an override needs to
// call the code it replaces), and the window comes from the memory layout.
#include "hostfn.h"

#include <stdarg.h>
#include <string.h>

#define MAX_HOSTFN 4096
#define STRIDE 16

static uint64_t g_base, g_size;
static uint64_t g_addrs[MAX_HOSTFN];
static GuestFn g_fns[MAX_HOSTFN];
static const char *g_names[MAX_HOSTFN];
static int g_n;

void rt_hostfn_window(uint64_t base, uint64_t size) {
    g_base = base;
    g_size = size;
}

uint64_t rt_hostfn_register(const char *name, GuestFn fn) {
    uint64_t have = rt_hostfn_find(name);
    if (have) return have;
    if (!g_base || g_n == MAX_HOSTFN || (uint64_t)(g_n + 1) * STRIDE > g_size)
        rt_fatal("host functions: cannot register %s (window %#llx+%#llx, %d registered)", name,
                 (unsigned long long)g_base, (unsigned long long)g_size, g_n);
    g_addrs[g_n] = g_base + (uint64_t)g_n * STRIDE;
    g_fns[g_n] = fn;
    g_names[g_n] = name;
    return g_addrs[g_n++];
}

uint64_t rt_hostfn_find(const char *name) {
    for (int i = 0; i < g_n; i++)
        if (!strcmp(g_names[i], name)) return g_addrs[i];
    return 0;
}

const char *rt_hostfn_name(uint64_t addr) {
    if (addr - g_base >= g_size || (addr - g_base) % STRIDE) return NULL;
    uint64_t i = (addr - g_base) / STRIDE;
    return i < (uint64_t)g_n ? g_names[i] : NULL;
}

RtModule rt_hostfn_module(void) {
    return (RtModule){"host", g_base, g_size, g_addrs, g_fns, (uint64_t)g_n};
}

uint64_t rt_call(Cpu *c, uint64_t fn, int n, ...) {
    va_list ap;
    va_start(ap, n);
    for (int i = 0; i < n && i < 8; i++) c->x[i] = va_arg(ap, uint64_t);
    va_end(ap);
    uint64_t lr = c->x[30];
    c->x[30] = 0;   // a guest RET is a C return; nothing reads this
    c->pc = fn;
    rt_dispatch(c);
    c->x[30] = lr;
    return c->x[0];
}
