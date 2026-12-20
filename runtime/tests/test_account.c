// Self-tests of the memory and CPU accounts: rows and parts, a range measured by the report's walk, the system's
// figures, a thread's CPU time kept after it ended, a wait site's counts. doc: docs/dev/reference/memory-budget.md#how-to-test-it
#include <stdio.h>
#include <string.h>

#include "base/cpu_account.h"
#include "base/log.h"
#include "base/mem_account.h"
#include "kernel/kernel.h"
#include "platform/platform.h"
#include "selftest.h"

enum { MIB = 1 << 20 };

// The rows of other tests' ranges stay (the guest's regions are registered once): this test uses names of its own.
static void t_mem_account(Cpu *c) {
    (void)c;
    MaRow counted = ma_row(MA_HOST, "test: counted", MA_OTHER);
    CHECK(counted > 0);
    CHECK_EQ(ma_row(MA_HOST, "test: counted", MA_OTHER), counted);   // the same name under the same parent: one row
    CHECK(ma_row(MA_HOST, "test: counted", NULL) != counted);        // under another parent: another row
    ma_add(counted, 5 * MIB);
    ma_add(counted, -2 * MIB);
    CHECK_EQ(ma_bytes(counted), 3 * MIB);
    ma_add(counted, -3 * MIB);
    ma_add(0, 123), ma_set(0, 1, 1);   // no row: nothing happens
    CHECK_EQ(ma_bytes(0), 0);

    // a GPU heap's rows are apart from the host's
    MaRow tex = ma_row(3, "test: texture", NULL);
    ma_add(tex, 7 * MIB);
    CHECK(tex != counted);
    CHECK_EQ(ma_bytes(tex), 7 * MIB);
    ma_add(tex, -7 * MIB);

    // a range: 8 MiB committed, 2 MiB of it written; the system tells both
    uint8_t *p = plat_mem_alloc(8 * MIB);
    CHECK(p != NULL);
    if (!p) return;
    memset(p, 1, 2 * MIB);
    uint64_t com = 0, res = 0;
    CHECK(plat_mem_usage((uint64_t)(uintptr_t)p, 8 * MIB, &com, &res));
    CHECK_EQ(com, 8 * MIB);
    CHECK(res >= 2 * MIB && res < 8 * MIB);
    MaRow ranged = ma_row(MA_HOST, "test: a range", NULL);
    ma_range(ranged, (uint64_t)(uintptr_t)p, 8 * MIB);
    ma_report("self-test");
    CHECK_EQ(ma_bytes(ranged), 8 * MIB);
    ma_range_gone((uint64_t)(uintptr_t)p);
    plat_mem_free(p, 8 * MIB);
    ma_report("self-test, after");
    CHECK_EQ(ma_bytes(ranged), 0);

    // A reservation can straddle accessible and inaccessible pages. Only its middle page is committed.
    uint64_t page = plat_page_size();
    uint8_t *block = plat_mem_reserve_any(3 * page);
    CHECK(block != NULL);
    if (block) {
        uint64_t base = (uint64_t)(uintptr_t)block;
        int ok = plat_mem_commit(base + page, page);
        CHECK(ok);
        if (ok) {
            block[page] = 1;
            CHECK(plat_mem_usage(base, 3 * page, &com, &res));
            CHECK_EQ(com, page);
            CHECK_EQ(res, page);
            CHECK(plat_mem_decommit(base + page, page));
            CHECK(plat_mem_usage(base, 3 * page, &com, &res));
            CHECK(!com && !res);
        }
        plat_mem_free(block, 3 * page);
    }

    PlatProcMem m;
    plat_process_memory_ex(&m);
    CHECK(m.commit > 0 && m.ws > 0 && m.private_ws > 0 && m.private_ws <= m.ws + 64 * MIB);
    CHECK(m.ram_total > m.ram_free && m.ram_free > 0);
    uint64_t base = 0, size = 0;
    CHECK(plat_exe_image(&base, &size) && size > 0);
    uint64_t lo = 0, hi = 0, here = (uint64_t)(uintptr_t)&lo;
    CHECK(plat_thread_stack(&lo, &hi) && lo < here && here < hi);
    uint64_t scom = 0, sres = 0;   // a stack is a reservation committed from its top: both figures are part of it
    CHECK(plat_mem_usage(lo, hi - lo, &scom, &sres));
    CHECK(scom >= 4096 && scom <= hi - lo && sres >= 4096 && sres <= scom);
    rt_log("self-test: this thread's stack: %llu KiB reserved, %llu committed, %llu in RAM",
           (unsigned long long)((hi - lo) >> 10), (unsigned long long)(scom >> 10), (unsigned long long)(sres >> 10));
}

static volatile uint64_t g_spin;
static void burn(void *arg) {
    (void)arg;
    uint64_t end = plat_now_ns() + 150000000ull;   // 150 ms of CPU
    while (plat_now_ns() < end) g_spin++;
}

static void t_cpu_account(Cpu *c) {
    (void)c;
    PlatThread *t = plat_thread_start(burn, NULL, 0, "account-burn");
    CHECK(t != NULL);
    if (!t) return;
    plat_thread_join(t);
    static PlatThreadInfo list[1024];
    int n = plat_threads_list(list, 1024), found = 0, self = 0;
    CHECK(n > 0);
    for (int i = 0; i < n; i++) {
        if (!strcmp(list[i].name, "account-burn")) {   // it ended: its time was kept
            found = 1;
            CHECK(!list[i].alive);
            CHECK(list[i].user_ns + list[i].kernel_ns >= 100000000ull || list[i].run_ns >= 100000000ull);
            CHECK(!list[i].run_ns || (list[i].run_ns >= 100000000ull && list[i].run_ns < 400000000ull));   // 150 ms burnt
        }
        if (list[i].id == plat_thread_id()) self = list[i].alive;
    }
    CHECK(found);
    CHECK(self);

    char label[200] = "";   // this test runs on a guest thread: the kernel names it, with its host stack's use
    CHECK(kern_thread_label(plat_thread_id(), label, sizeof label));
    CHECK(strstr(label, "game thread") && strstr(label, "host stack") && !strstr(label, "host stack 0 KiB"));
    rt_log("self-test: %s", label);

    CaSite s = ca_site("test: a wait");
    CHECK(s > 0);
    CHECK_EQ(ca_site("test: a wait"), s);
    uint64_t w0 = 0, i0 = 0, w1 = 0, i1 = 0;
    ca_counts(s, &w0, &i0);
    ca_wake(s, 1), ca_wake(s, 0), ca_wake(s, 0);
    ca_counts(s, &w1, &i1);
    CHECK_EQ(w1 - w0, 3);
    CHECK_EQ(i1 - i0, 2);
    ca_report();
}

const SelfTest st_account[] = {
    {"mem-account", NULL, t_mem_account},
    {"cpu-account", NULL, t_cpu_account},
    {NULL, NULL, NULL},
};
