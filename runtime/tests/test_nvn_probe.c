// Self-tests of the NVN driver probe's parts that need no game: the watched pages of the platform layer, and the
// reading of a driver's procedure table and purity from a made-up image. The probe itself runs on the game's driver
// (tools/survey/nvn_probe_check.py). doc: docs/dev/reference/nvn-objects.md#how-to-test-it
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nvn/nvn_probe_int.h"
#include "platform/platform.h"
#include "selftest.h"

// ---- plat_watch_begin: each access reported with its address and kind, the page closed again after it
typedef struct { uint64_t lo, hi; int n; uint64_t addr[8]; int write[8]; int prot; } WatchLog;

static int on_access(void *ctx, uint64_t addr, int write) {
    WatchLog *w = ctx;
    if (addr < w->lo || addr >= w->hi) return -1;
    if (w->n < 8) w->addr[w->n] = addr, w->write[w->n] = write;
    w->n++;
    return w->prot;
}

static void t_watch(Cpu *c) {
    (void)c;
    volatile uint32_t *p = plat_mem_alloc(0x2000);
    CHECK(p != NULL);
    if (!p) return;
    p[0] = 7, p[0x400] = 9;   // one word on each page
    uint64_t base = (uint64_t)(uintptr_t)p;
    WatchLog w = {base, base + 0x2000, 0, {0}, {0}, PLAT_PROT_NONE};
    CHECK(plat_watch_begin(on_access, &w));
    CHECK(!plat_watch_begin(on_access, &w));   // one watch at a time
    CHECK(plat_mem_protect(base, 0x2000, PLAT_PROT_NONE));
    CHECK_EQ(p[0], 7);         // a read: reported, then allowed
    p[0x400 + 3] = 5;          // a write on the second page
    CHECK_EQ(p[0x400], 9);
    CHECK_EQ(w.n, 3);          // the page closed again after each access: the third faulted too
    CHECK_EQ(w.addr[0], base);
    CHECK_EQ(w.write[0], 0);
    CHECK_EQ(w.addr[1], base + 0x100c);
    CHECK_EQ(w.write[1], 1);
    CHECK_EQ(w.addr[2], base + 0x1000);
    // read-only pages: writes reported, reads free
    w.n = 0, w.prot = PLAT_PROT_READ;
    CHECK(plat_mem_protect(base, 0x2000, PLAT_PROT_READ));
    CHECK_EQ(p[1] + p[0x401], 0);
    p[2] = 11;
    CHECK_EQ(w.n, 1);
    CHECK_EQ(w.addr[0], base + 8);
    CHECK_EQ(w.write[0], 1);
    plat_watch_end();
    CHECK(plat_mem_protect(base, 0x2000, PLAT_PROT_RW));
    CHECK_EQ(p[2], 11);
    CHECK_EQ(p[0x403], 5);
    plat_mem_free((void *)(uintptr_t)p, 0x2000);
}

// ---- nvn_probe_table over a made-up driver: a name pool and its table in rodata; in data a table of trampolines and
// the procedures' pointer table, both referenced by code; procedures whose purity differs by one instruction
#define TEXT 0x4000
#define RODATA 0x4000
#define DATA 0x8000
#define SIZE 0x10000
#define NPROCS 120
#define PROC(i) (0x100u + 0x10u * (uint32_t)(i))
#define TRAMP(i) (0x1000u + 0x10u * (uint32_t)(i))
#define TRAMP_TABLE 0x8000u
#define PROC_TABLE 0x9000u

static uint32_t adrp(unsigned rd, uint64_t pc, uint64_t target) {
    int64_t imm = (int64_t)((target & ~0xFFFull) - (pc & ~0xFFFull)) >> 12;
    return 0x90000000u | (uint32_t)(imm & 3) << 29 | (uint32_t)((imm >> 2) & 0x7FFFF) << 5 | rd;
}
static uint32_t add_imm(unsigned rd, unsigned rn, uint32_t imm) { return 0x91000000u | (imm & 0xFFF) << 10 | rn << 5 | rd; }

static void put32(uint8_t *img, uint64_t off, uint32_t w) { memcpy(img + off, &w, 4); }
static void put64(uint8_t *img, uint8_t *rel, uint64_t off, uint64_t v) {
    memcpy(img + off, &v, 8);
    rel[off >> 3] |= (uint8_t)(1u << (off & 7));
}

static void t_table(Cpu *c) {
    (void)c;
    uint8_t *img = calloc(SIZE, 1), *rel = calloc(SIZE / 8, 1);
    static NvnProbeTable t;
    CHECK(img && rel);
    if (!img || !rel) return;
    for (int i = 0; i < NPROCS; i++) {   // every procedure a RET, a trampoline adrp, ldr, add, br x17
        put32(img, PROC(i), 0xD65F03C0u);
        put32(img, TRAMP(i), adrp(16, TRAMP(i), DATA)), put32(img, TRAMP(i) + 12, 0xD61F0220u);
    }
    put32(img, PROC(1), 0x94000010u);                                       // BL: a call
    put32(img, PROC(2), 0x54000040u), put32(img, PROC(2) + 4, 0xD65F0FFFu);   // B.EQ over a RETAB to a RET: pure
    put32(img, PROC(2) + 8, 0xD65F03C0u);
    put32(img, PROC(3), 0xD53BD040u);                                       // MRS: a system register
    put32(img, PROC(4), adrp(0, PROC(4), DATA + 0x100));                     // ADRP into the writable data
    put32(img, PROC(5), 0xB4000040u), put32(img, PROC(5) + 8, 0x94000000u);   // CBZ to a BL
    uint64_t code = 0x2000;   // the lookup: adrp + add of each table
    put32(img, code, adrp(0, code, TRAMP_TABLE)), put32(img, code + 4, add_imm(0, 0, TRAMP_TABLE & 0xFFF));
    put32(img, code + 8, adrp(1, code + 8, PROC_TABLE)), put32(img, code + 12, add_imm(1, 1, PROC_TABLE & 0xFFF));
    put32(img, code + 16, 0xD65F03C0u);
    // the pool: a byte that is not a name before name 0, the names, then the table of their offsets
    uint64_t at = RODATA;
    img[at++] = 0x01;
    uint32_t offs[NPROCS];
    for (int i = 0; i < NPROCS; i++) {
        char name[16];
        if (i == NPROCS - 1) snprintf(name, sizeof name, "QueueFinish");
        else snprintf(name, sizeof name, "Name%03d", i);
        offs[i] = (uint32_t)(at - (RODATA + 1));
        memcpy(img + at, name, strlen(name) + 1);
        at += strlen(name) + 1;
    }
    at = (at + 3) & ~3ull;
    for (int i = 0; i < NPROCS; i++) put32(img, at + 4ull * i, offs[i]);
    put32(img, at + 4ull * NPROCS, 0xFFFFFFFFu);
    for (int i = 0; i < NPROCS; i++) {
        put64(img, rel, TRAMP_TABLE + 8ull * i, TRAMP(i));
        put64(img, rel, PROC_TABLE + 8ull * i, PROC(i));
    }
    NvnImage im = {img, SIZE, TEXT, DATA, rel, 0};
    char why[160] = "";
    CHECK(nvn_probe_table(&im, &t, why, sizeof why));
    CHECK_EQ(t.n, NPROCS);
    CHECK(t.n > 0 && !strcmp(t.names[0], "Name000") && !strcmp(t.names[t.n - 1], "QueueFinish"));
    CHECK_EQ(t.offs[0], PROC(0));   // the procedures' table, not the trampolines' (sorted first)
    CHECK_EQ(t.offs[NPROCS - 1], PROC(NPROCS - 1));
    static const int PURE[6] = {1, 0, 1, 0, 0, 0};
    for (int i = 0; i < 6; i++) CHECK_EQ(t.pure[i], PURE[i]);
    // without the code's reference to the procedures' table there is no table
    put32(img, code + 12, 0xD503201Fu);   // NOP
    CHECK(!nvn_probe_table(&im, &t, why, sizeof why));
    CHECK(strstr(why, "referenced by code") != NULL);
    free(img), free(rel);
}

const SelfTest st_nvn_probe[] = {
    {"nvn-probe-watch", NULL, t_watch},
    {"nvn-probe-table", NULL, t_table},
    {NULL, NULL, NULL},
};
