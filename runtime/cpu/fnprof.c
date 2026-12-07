// The function-entry profiler the generated C calls (FN_ENTER) when g_fnprof is on: every guest function entered,
// with its entry count and the order of first entry. Lock-free open addressing, safe from any thread.
// doc: docs/dev/reference/kernel.md#boot-report
#include "fnprof.h"

#include <stdlib.h>

#include "platform/platform.h"

volatile int g_fnprof;

#define SLOTS (1u << 20)
typedef struct { uint64_t addr, count, first; } Slot;
static Slot *g_tab;
static uint64_t g_seq;

void fnprof_enable(void) {
    if (!g_tab) g_tab = plat_mem_alloc(SLOTS * sizeof(Slot));
    if (g_tab) g_fnprof = 1;
}

void fnprof_hit(uint64_t addr, uint64_t lr, uint64_t x0) {
    (void)lr;
    (void)x0;
    if (!g_tab) return;
    uint32_t h = (uint32_t)((addr >> 2) * 0x9E3779B1u) & (SLOTS - 1);
    for (uint32_t i = 0; i < SLOTS; i++, h = (h + 1) & (SLOTS - 1)) {
        uint64_t a = __atomic_load_n(&g_tab[h].addr, __ATOMIC_ACQUIRE);
        if (a == addr) {
            __atomic_fetch_add(&g_tab[h].count, 1, __ATOMIC_RELAXED);
            return;
        }
        if (a == 0) {
            uint64_t zero = 0;
            if (__atomic_compare_exchange_n(&g_tab[h].addr, &zero, addr, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                __atomic_store_n(&g_tab[h].first, __atomic_add_fetch(&g_seq, 1, __ATOMIC_RELAXED), __ATOMIC_RELAXED);
                __atomic_fetch_add(&g_tab[h].count, 1, __ATOMIC_RELAXED);
                return;
            }
            if (zero == addr) {
                __atomic_fetch_add(&g_tab[h].count, 1, __ATOMIC_RELAXED);
                return;
            }
        }
    }
}

static int by_first(const void *a, const void *b) {
    const FnProfEntry *x = a, *y = b;
    return x->first < y->first ? -1 : x->first > y->first;
}

int fnprof_entries(FnProfEntry **out) {
    *out = NULL;
    if (!g_tab) return 0;
    int n = 0;
    for (uint32_t i = 0; i < SLOTS; i++) n += g_tab[i].addr != 0;
    FnProfEntry *e = malloc((size_t)(n ? n : 1) * sizeof *e);
    if (!e) return 0;
    int k = 0;
    for (uint32_t i = 0; i < SLOTS && k < n; i++)
        if (g_tab[i].addr) e[k++] = (FnProfEntry){g_tab[i].addr, g_tab[i].count, g_tab[i].first};
    qsort(e, (size_t)k, sizeof *e, by_first);
    *out = e;
    return k;
}
