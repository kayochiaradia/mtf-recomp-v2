// The program's own code read from the disk ahead of its first use. doc: docs/dev/reference/loader.md#code-read-ahead
//
// Adapted from SavageWindRecomp runtime/gamelib.c (warm_thread) @ a1dbf05a6cf2c54882dba41ea5572589e33629c6 (MIT,
// Copyright (c) 2026 Revivedx and the Savage Wind Recomp contributors): the lifted code is about 100 MiB and the
// system reads it page by page as each function first runs, ~10 ms a time on a hard drive on whatever thread runs it.
// Kept: a thread reads it in file order, 4 MiB a call so that the game's own reads get their turn, into the system's
// file cache. Changed: the code section alone (not the debug data beside it), at background disk priority, only with
// RAM to spare, and madvise on Linux instead of reading the file.
#include "code_ahead.h"

#include "base/cfg.h"
#include "base/log.h"

#define PIECE (4ull << 20)
#define SPARE (2ull << 30)   // RAM left for the game's own memory after the code

int code_ahead_fits(const PlatProcMem *m, uint64_t bytes) { return m->ram_free >= bytes && m->ram_free - bytes >= SPARE; }

uint64_t code_ahead_read(uint64_t base, uint64_t size, int (*prefetch)(uint64_t addr, uint64_t n)) {
    uint64_t done = 0;
    while (done < size) {
        uint64_t n = size - done < PIECE ? size - done : PIECE;
        if (!prefetch(base + done, n)) break;
        done += n;
    }
    return done;
}

static void read_code(void *arg) {
    (void)arg;
    uint64_t base, size, t0 = plat_now_ns();
    if (!plat_exe_code(&base, &size)) {
        rt_log("code ahead: this system does not say where the program's code is: read as it runs");
        return;
    }
    plat_thread_background_io();
    uint64_t done = code_ahead_read(base, size, plat_mem_prefetch);
    rt_log("code ahead: %.1f of %.1f MiB of the program's code read ahead in %.0f ms", done / 1048576.0,
           size / 1048576.0, (plat_now_ns() - t0) / 1e6);
}

void code_ahead_start(void) {
    if (!cfg_bool("code-ahead")) return;
    uint64_t base, size;
    PlatProcMem m;
    plat_process_memory_ex(&m);
    if (plat_exe_code(&base, &size) && !code_ahead_fits(&m, size)) {
        rt_log("code ahead: %llu MiB of RAM free: the program's code (%llu MiB) is read as it runs",
               (unsigned long long)(m.ram_free >> 20), (unsigned long long)(size >> 20));
        return;
    }
    PlatThread *t = plat_thread_start(read_code, NULL, 1 << 20, "code-ahead");
    if (t) plat_thread_detach(t);
    else rt_log("code ahead: no thread: the program's code is read as it runs");
}
