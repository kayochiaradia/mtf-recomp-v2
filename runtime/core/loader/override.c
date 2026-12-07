// The SDK-override registry. doc: docs/dev/reference/loader.md#sdk-overrides
// Written for mtf-recomp-v2; mkw-recomp keeps its overrides in a linker section per object file (host.h RT_OVERRIDE),
// here they are tables the composition root adds, so a test can see every entry with its reason and test.
#include "override.h"

#include <string.h>

#include "base/log.h"
#include "hostfn.h"

#define MAX_TABLES 32
#define MAX_REGISTRARS 16
#define MAX_ENTRIES 512

static const OvrEntry *g_tables[MAX_TABLES];
static int g_table_n[MAX_TABLES], g_ntables;
static OvrRegistrar g_registrars[MAX_REGISTRARS];
static int g_nregistrars;
static const OvrEntry *g_entry[MAX_ENTRIES];
static uint64_t g_addr[MAX_ENTRIES], g_binds[MAX_ENTRIES];
static int g_nentries, g_bound;

static int find(const char *name) {
    for (int i = 0; i < g_nentries; i++)
        if (!strcmp(g_entry[i]->symbol, name)) return i;
    return -1;
}

void ovr_add(const OvrEntry *entries, int n) {
    if (g_bound) rt_fatal("override: a table added after the boot bound them (%s)", n ? entries[0].symbol : "empty");
    if (g_ntables == MAX_TABLES) rt_fatal("override: more than %d tables", MAX_TABLES);
    for (int i = 0; i < n; i++) {
        if (!entries[i].symbol || !entries[i].fn || !entries[i].why || !entries[i].test)
            rt_fatal("override: entry %d of a table lacks its symbol, function, reason or test", i);
        if (find(entries[i].symbol) >= 0) rt_fatal("override: %s registered twice", entries[i].symbol);
        if (g_nentries == MAX_ENTRIES) rt_fatal("override: more than %d entries", MAX_ENTRIES);
        g_entry[g_nentries++] = &entries[i];
    }
    g_tables[g_ntables] = entries, g_table_n[g_ntables++] = n;
}

void ovr_add_registrar(OvrRegistrar r) {
    if (g_bound) rt_fatal("override: a registrar added after the boot bound them");
    if (g_nregistrars == MAX_REGISTRARS) rt_fatal("override: more than %d registrars", MAX_REGISTRARS);
    g_registrars[g_nregistrars++] = r;
}

void ovr_bind(void) {
    if (g_bound++) return;
    for (int i = 0; i < g_nentries; i++) g_addr[i] = rt_hostfn_register(g_entry[i]->symbol, g_entry[i]->fn);
    for (int i = 0; i < g_nregistrars; i++) g_registrars[i]();
    rt_log("override: %d SDK names taken over by host functions, %d registrars run", g_nentries, g_nregistrars);
}

uint64_t ovr_lookup(const char *name) {
    int i = find(name);
    if (i < 0 || !g_addr[i]) return 0;
    __atomic_fetch_add(&g_binds[i], 1, __ATOMIC_RELAXED);
    return g_addr[i];
}

int ovr_has(const char *name) { return find(name) >= 0; }

int ovr_count(void) { return g_nentries; }
const OvrEntry *ovr_entry(int i) { return i >= 0 && i < g_nentries ? g_entry[i] : NULL; }
uint64_t ovr_binds(int i) { return i >= 0 && i < g_nentries ? __atomic_load_n(&g_binds[i], __ATOMIC_RELAXED) : 0; }

void ovr_report(void) {
    for (int i = 0; i < g_nentries; i++)
        rt_log("override: %s bound %llu time%s", g_entry[i]->symbol, (unsigned long long)ovr_binds(i),
               ovr_binds(i) == 1 ? "" : "s");
}
