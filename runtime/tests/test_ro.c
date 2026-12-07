// Self-tests of what nn::ro's NRO goes through before it runs: ldr:ro's checks of an NRR and an NRO header
// (ro_checks.c), its session's order of calls and argument checks, and the code-memory move (mem_map_code) that puts
// the NRO's pages into a module slot. The mapping of the game's own NRO into its lifted slot needs the game; the
// boot's log shows it (docs/dev/reference/nro-module.md#mapping).
#include <string.h>

#include "memory/mem.h"
#include "selftest.h"
#include "services/ro_checks.h"
#include "services/services.h"

extern const uint64_t synth_base;
#define WINDOW 0x100000ull   // selftest.c: the synthetic module's slot, then a free one

// An NRR of 0x1000 bytes, version v, naming two hashes (0x11.. and 0x22..) at 0x600
static void make_nrr(uint8_t *nrr, int v) {
    memset(nrr, 0, 0x1000);
    memcpy(nrr, "NRR0", 4);
    nrr[5] = (uint8_t)v;
    uint32_t base = v == 1 ? 0x180 : 0, off = 0x600, n = 2;
    uint64_t program = 0x0100000000001000ull;
    memcpy(nrr + 0x330 + base, &program, 8);
    memcpy(nrr + 0x340 + base, &off, 4);
    memcpy(nrr + 0x344 + base, &n, 4);
    memset(nrr + 0x600, 0x11, 32);
    memset(nrr + 0x620, 0x22, 32);
}

// An NRO header for text, rodata and data of a page each, and a page of .bss
static void make_nro(uint8_t *h) {
    memset(h, 0, 0x80);
    memcpy(h + 0x10, "NRO0", 4);
    uint32_t size = 0x3000, bss = 0x1000, seg[6] = {0, 0x1000, 0x1000, 0x1000, 0x2000, 0x1000};
    memcpy(h + 0x18, &size, 4);
    memcpy(h + 0x20, seg, sizeof seg);
    memcpy(h + 0x38, &bss, 4);
}

static void t_ro_checks(Cpu *c) {
    (void)c;
    static uint8_t nrr[0x1000];
    const uint8_t *table;
    uint32_t n = 0;
    uint64_t program = 0;
    uint8_t h1[32], h3[32];
    memset(h1, 0x22, 32);
    memset(h3, 0x33, 32);
    for (int v = 0; v <= 1; v++) {
        make_nrr(nrr, v);
        CHECK_EQ(ro_nrr_hashes(nrr, sizeof nrr, &table, &n, &program), 1);
        CHECK_EQ(n, 2);
        CHECK_EQ(program, 0x0100000000001000ull);
        CHECK(table == nrr + 0x600);
        CHECK_EQ(ro_has_hash(table, n, h1), 1);
        CHECK_EQ(ro_has_hash(table, n, h3), 0);
    }
    CHECK_EQ(ro_nrr_hashes(nrr, 0x4ff, &table, &n, &program), 0);   // shorter than a header
    CHECK_EQ(ro_nrr_hashes(nrr, 0x610, &table, &n, &program), 0);   // the table runs past the end
    nrr[0] = 'X';
    CHECK_EQ(ro_nrr_hashes(nrr, sizeof nrr, &table, &n, &program), 0);
    uint8_t h[0x80];
    make_nro(h);
    CHECK_EQ(ro_validate_nro(h, 0x3000, 0x1000), 0);
    CHECK_EQ(ro_validate_nro(h, 0x4000, 0x1000), R_RO_INVALID_NRO);        // not the size the header gives
    CHECK_EQ(ro_validate_nro(h, 0x3000, 0x2000), R_RO_INVALID_BSS_SIZE);
    h[0x24] = 0x10;                                                         // text size not page-aligned
    CHECK_EQ(ro_validate_nro(h, 0x3000, 0x1000), R_RO_INVALID_NRO);
    make_nro(h);
    uint32_t ro_off = 0x2000;                                               // rodata not right after text
    memcpy(h + 0x28, &ro_off, 4);
    CHECK_EQ(ro_validate_nro(h, 0x3000, 0x1000), R_RO_INVALID_NRO);
    make_nro(h);
    h[0x10] = 'X';
    CHECK_EQ(ro_validate_nro(h, 0x3000, 0x1000), R_RO_INVALID_NRO);
}

// The session: RegisterProcessHandle first, then the NRR, with the console's argument checks
static void t_ldr_ro_session(Cpu *c) {
    (void)c;
    IpcObject *ro = ipc_service_open("ldr:ro");
    CHECK(ro != NULL);
    if (!ro) return;
    uint64_t nrr = st_alloc(0x1000), a[5] = {0, nrr, 0x1000, 0, 0};
    make_nrr((uint8_t *)(uintptr_t)nrr, 1);
    IpcRequest rq = {.in = (const uint8_t *)a, .in_size = 24};
    IpcResponse rs;
    CHECK_EQ(st_call(ro, 2, &rq, &rs), R_RO_INVALID_SESSION);   // RegisterModuleInfo before the process handle
    IpcRequest reg = {0};
    CHECK_EQ(st_call(ro, 4, &reg, &rs), R_RO_INVALID_SESSION);   // RegisterProcessHandle without the handle
    reg.ncopy = 1;
    reg.copy[0] = 0xffff8001;
    CHECK_EQ(st_call(ro, 4, &reg, &rs), 0);
    a[1] = nrr + 0x10;
    CHECK_EQ(st_call(ro, 2, &rq, &rs), R_RO_INVALID_ADDRESS);
    a[1] = nrr;
    a[2] = 0x800;
    CHECK_EQ(st_call(ro, 2, &rq, &rs), R_RO_INVALID_SIZE);
    a[2] = 0x1000;
    ((uint8_t *)(uintptr_t)nrr)[0] = 'X';
    CHECK_EQ(st_call(ro, 2, &rq, &rs), R_RO_INVALID_NRR);
    make_nrr((uint8_t *)(uintptr_t)nrr, 1);
    CHECK_EQ(st_call(ro, 2, &rq, &rs), 0);
    uint64_t m[5] = {0, nrr + 0x800, 0x3000, 0, 0};
    IpcRequest map = {.in = (const uint8_t *)m, .in_size = 40};
    CHECK_EQ(st_call(ro, 0, &map, &rs), R_RO_INVALID_ADDRESS);   // MapManualLoadModuleMemory: unaligned NRO
    m[1] = nrr;
    m[2] = 0x3010;
    CHECK_EQ(st_call(ro, 0, &map, &rs), R_RO_INVALID_SIZE);
    map.in_size = 32;
    CHECK_EQ(st_call(ro, 0, &map, &rs), R_RO_INVALID_SIZE);      // arguments cut short
    ipc_object_unref(ro);
}

static MemInfo query(Cpu *c, uint64_t addr) {
    uint64_t out = st_alloc(0x1000);
    MemInfo mi;
    CHECK_EQ(st_svc(c, 0x06, 3, out, (uint64_t)0, addr), 0);
    memcpy(&mi, (void *)(uintptr_t)out, sizeof mi);
    return mi;
}

// ro's MapProcessCodeMemory: heap pages appear in a free module slot; the source is locked, without permission
static void t_map_code(Cpu *c) {
    uint64_t src = st_alloc(0x2000), slot = synth_base + WINDOW;
    for (int i = 0; i < 0x2000; i++) ((uint8_t *)(uintptr_t)src)[i] = (uint8_t)(i * 7);
    CHECK_EQ(mem_map_code(slot + 0x10, src, 0x2000), R_INVALID_ADDRESS);
    CHECK_EQ(mem_map_code(slot, src, 0x1800), R_INVALID_SIZE);
    CHECK_EQ(mem_map_code(synth_base, src, 0x2000), R_INVALID_MEMORY_REGION);   // a module is there
    CHECK_EQ(mem_map_code(slot, src, 0x2000), 0);
    CHECK_EQ(((uint8_t *)(uintptr_t)slot)[0x1fff], (uint8_t)(0x1fff * 7));
    MemInfo s = query(c, src);
    CHECK_EQ(s.attr & MEM_ATTR_LOCKED, MEM_ATTR_LOCKED);
    CHECK_EQ(s.perm, MEM_PERM_NONE);
    CHECK_EQ(mem_map_code(slot + 0x2000, src, 0x2000), R_INVALID_CURRENT_MEMORY);   // the source is moved already
}

const SelfTest st_ro[] = {
    {"ro-checks", NULL, t_ro_checks},
    {"ro-session", NULL, t_ldr_ro_session},
    {"ro-map-code", NULL, t_map_code},
    {NULL, NULL, NULL},
};
