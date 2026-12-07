// --bench-romfs: the RomFS reader measured on the real copy, without booting: how long the image and the archive's
// block index take to open, random reads inside the largest file (one thread, then four at once) and one sequential
// pass. It also prints the SHA-256 of three fixed ranges, which tools/prepare/zstd_index.py's reader can recompute
// (docs/dev/reference/archive-42.md#measurements). Written for mtf-recomp-v2.
#include "bench.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/log.h"
#include "base/sha256.h"
#include "fs/romfs.h"
#include "platform/platform.h"

#define READS 4000
#define THREADS 4
#define SEQ (256ull << 20)

typedef struct {
    uint64_t base, size, seed, bytes;
    int ok;
} Job;

static uint64_t next(uint64_t *s) {   // splitmix64: reproducible offsets
    uint64_t z = (*s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

// READS reads of 4 KiB to 1 MiB at random places of [base, base+size)
static void random_reads(void *arg) {
    Job *j = arg;
    uint8_t *buf = malloc(1 << 20);
    j->ok = buf != NULL;
    for (int i = 0; i < READS && j->ok; i++) {
        uint64_t n = 4096 + next(&j->seed) % ((1 << 20) - 4096);
        uint64_t off = next(&j->seed) % (j->size - n);
        j->ok = romfs_read(j->base + off, buf, n);
        j->bytes += n;
    }
    free(buf);
}

static double mib_s(uint64_t bytes, uint64_t ns) { return ns ? bytes / 1048576.0 / (ns / 1e9) : 0; }

static int run_threads(int n, uint64_t base, uint64_t size) {
    Job jobs[THREADS];
    PlatThread *t[THREADS];
    uint64_t t0 = plat_now_ns(), total = 0;
    for (int i = 0; i < n; i++) {
        jobs[i] = (Job){base, size, 1234567 + (uint64_t)i * 7919, 0, 0};
        t[i] = plat_thread_start(random_reads, &jobs[i], 1 << 20, "bench");
    }
    int ok = 1;
    for (int i = 0; i < n; i++) {
        plat_thread_join(t[i]);
        ok &= jobs[i].ok;
        total += jobs[i].bytes;
    }
    uint64_t ns = plat_now_ns() - t0;
    rt_say("bench: %d thread(s), %d random reads each (4 KiB..1 MiB): %.1f MiB in %.2f s, %.0f MiB/s%s", n, READS,
           total / 1048576.0, ns / 1e9, mib_s(total, ns), ok ? "" : " (A READ FAILED)");
    return ok;
}

static void print_hash(uint64_t base, uint64_t off, uint64_t n) {
    uint8_t *b = malloc(n), h[32];
    if (!b || !romfs_read(base + off, b, n)) {
        rt_say("bench: read of [%#llx, +%#llx) failed", (unsigned long long)off, (unsigned long long)n);
        free(b);
        return;
    }
    sha256(b, n, h);
    char hex[65];
    for (int i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", h[i]);
    rt_say("bench: sha256 of 42[%#llx, +%#llx) = %s", (unsigned long long)off, (unsigned long long)n, hex);
    free(b);
}

int bench_romfs(const char *romfs_dir, const char *file) {
    uint64_t t0 = plat_now_ns();
    if (!romfs_open(romfs_dir)) return 2;
    uint64_t base, size;
    if (!romfs_locate(file, &base, &size)) {
        rt_say("bench: the RomFS has no file %s", file);
        return 2;
    }
    uint8_t probe[16];
    if (!romfs_read(base, probe, sizeof probe)) return 1;   // opens the file's reader (its index, for a zidx piece)
    rt_say("bench: image and %s (%llu bytes) open in %.3f s", file, (unsigned long long)size,
           (plat_now_ns() - t0) / 1e9);
    int ok = run_threads(1, base, size) && run_threads(THREADS, base, size);
    uint8_t *buf = malloc(1 << 20);
    t0 = plat_now_ns();
    for (uint64_t at = 0; buf && ok && at < SEQ && at < size; at += 1 << 20)
        ok = romfs_read(base + at, buf, size - at < (1 << 20) ? size - at : 1 << 20);
    uint64_t ns = plat_now_ns() - t0;
    rt_say("bench: sequential %llu MiB in 1 MiB reads: %.0f MiB/s", (unsigned long long)(SEQ >> 20), mib_s(SEQ, ns));
    free(buf);
    print_hash(base, 0, 1 << 20);
    print_hash(base, size / 2 + 12345, 3 << 20);
    print_hash(base, size - (1 << 20), 1 << 20);
    return ok ? 0 : 1;
}
