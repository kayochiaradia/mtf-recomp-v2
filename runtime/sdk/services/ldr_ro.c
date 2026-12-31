// ldr:ro: the relocatable-object service (nn::ro::detail::IRoInterface). The game registers its NRR and asks it to
// map an NRO. A build that lifted that NRO maps it into its slot (docs/dev/reference/nro-module.md#mapping); a build
// without one captures it there and ends (docs/dev/reference/nro-capture.md), which is setup's first boot.
//
// Written for mtf-recomp-v2 from switchbrew's "RO services" and Atmosphère's ro (ro_service_impl.cpp: the command ids,
// argument order, the order of the checks and their results, ValidateNro; ro_results.hpp: the result values; GPL-2,
// read as a description of the console's behaviour, docs/research/atmosphere-ro.md); the NRR version-1 layout from
// nxnative's notes (docs/dev/reference/nro-capture.md#nrr-version-1, facts only). No code copied.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/log.h"
#include "base/result.h"
#include "base/sha256.h"
#include "fs/archive_file.h"
#include "fs/mods.h"
#include "fs/romfs.h"
#include "boot/boot.h"
#include "memory/mem.h"
#include "platform/platform.h"
#include "ro_checks.h"
#include "services.h"

typedef struct {
    int registered;          // RegisterProcessHandle was called
    uint8_t (*hashes)[32];
    uint32_t nhashes;
    uint8_t loaded_id[32];   // the module id of the NRO mapped (one: the game loads one)
    int loaded;
} RoState;

static void ro_register_process_handle(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    RoState *st = self->state;
    if (rq->ncopy != 1) {
        rs->result = R_RO_INVALID_SESSION;
        return;
    }
    st->registered = 1;
    rt_log("ldr:ro: RegisterProcessHandle (process %#llx, handle %#x)", (unsigned long long)rq->pid, rq->copy[0]);
}

static void ro_register_module_info(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    RoState *st = self->state;
    uint64_t a[3];   // process id placeholder, NRR address, NRR size
    if (!ipc_in(rq, a, 0, 24)) {
        rs->result = R_RO_INVALID_SIZE;
        return;
    }
    if (!st->registered) {
        rs->result = R_RO_INVALID_SESSION;
        return;
    }
    if ((a[1] & 0xfff) || !a[1]) {
        rs->result = R_RO_INVALID_ADDRESS;
        return;
    }
    if ((a[2] & 0xfff) || !a[2] || !mem_guest_ok(a[1], a[2], 0)) {
        rs->result = R_RO_INVALID_SIZE;
        return;
    }
    const uint8_t *table;
    uint32_t n;
    uint64_t program;
    if (!ro_nrr_hashes((const uint8_t *)(uintptr_t)a[1], a[2], &table, &n, &program) || n > RO_MAX_HASHES) {
        rs->result = R_RO_INVALID_NRR;
        return;
    }
    free(st->hashes);
    st->hashes = malloc((size_t)n * 32);
    memcpy(st->hashes, table, (size_t)n * 32);
    st->nhashes = n;
    rt_say("ldr:ro: RegisterModuleInfo: NRR version %u at %#llx, %#llx bytes, program %016llx, %u NRO hash%s",
           ((const uint8_t *)(uintptr_t)a[1])[5], (unsigned long long)a[1], (unsigned long long)a[2],
           (unsigned long long)program, n, n == 1 ? "" : "es");
}

// The capture: the boot stub has built the game's NRO and asks ro to map it; a build without the NRO writes it and
// ends here (setup's first boot). doc: docs/dev/reference/nro-capture.md#the-capture
static void capture(RoState *st, const uint8_t *img, uint32_t nro_size, const uint8_t h[32], const char *hex) {
    int in_registered = st->hashes && ro_has_hash(&st->hashes[0][0], st->nhashes, h);
    // the NRR as the game copy holds it (tools/prepare/romfs.py decoded it with phase 1's reader)
    uint64_t nsize = 0;
    uint8_t *nrr = romfs_file(".nrr/nrr.nrr", &nsize);
    const uint8_t *table;
    uint32_t n = 0;
    uint64_t program = 0;
    int parsed = nrr && ro_nrr_hashes(nrr, nsize, &table, &n, &program);
    int in_romfs = parsed && ro_has_hash(table, n, h);
    if (!in_romfs)
        rt_say("ldr:ro: the RomFS's .nrr/nrr.nrr: %s", !nrr ? "not found in the RomFS map" : !parsed ? "not an NRR" :
               "read, without this hash");
    free(nrr);
    char dir[1100], path[1300];
    snprintf(dir, sizeof dir, "%s/nro", cfg_str("game-dir"));
    snprintf(path, sizeof path, "%s/%s.nro", dir, hex);
    if (!plat_mkdir_p(dir) || !plat_file_write(path, img, nro_size)) {
        rt_say("ldr:ro: cannot write %s", path);
        kern_exit_process(83, "the NRO could not be written");
    }
    rt_say("ldr:ro: NRO captured: %u bytes, SHA-256 %s; in the NRR the game registered: %s; in the RomFS's "
           ".nrr/nrr.nrr: %s; written to %s", nro_size, hex, in_registered ? "yes" : "NO", in_romfs ? "yes" : "NO",
           path);
    char meta[1400];
    snprintf(meta, sizeof meta,
             "{\n  \"sha256\": \"%s\",\n  \"size\": %u,\n  \"in_registered_nrr\": %s,\n  \"in_romfs_nrr\": %s,\n"
             "  \"file\": \"%s.nro\"\n}\n", hex, nro_size, in_registered ? "true" : "false",
             in_romfs ? "true" : "false", hex);
    snprintf(path, sizeof path, "%s/capture.json", dir);
    plat_file_write(path, meta, strlen(meta));
    if (!in_registered || !in_romfs) kern_exit_process(84, "the captured NRO is not one the NRR registers");
    kern_exit_process(0, "the NRO was captured (setup's restricted boot ends here)");
}

// 0 MapManualLoadModuleMemory(pid placeholder, NRO address, NRO size, .bss address, .bss size) -> address
static void ro_map_manual_load_module_memory(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    RoState *st = self->state;
    uint64_t a[5];   // process id placeholder, NRO address, NRO size, .bss address, .bss size
    if (!ipc_in(rq, a, 0, 40)) {
        rs->result = R_RO_INVALID_SIZE;
        return;
    }
    if (!st->registered) {
        rs->result = R_RO_INVALID_SESSION;
        return;
    }
    if ((a[1] & 0xfff) || !a[1] || (a[3] & 0xfff)) {
        rs->result = R_RO_INVALID_ADDRESS;
        return;
    }
    if ((a[2] & 0xfff) || !a[2] || (a[4] & 0xfff) || a[1] + a[2] < a[1] || a[3] + a[4] < a[3] ||
        !mem_guest_ok(a[1], a[2], 1) || !mem_guest_ok(a[3], a[4], 1)) {
        rs->result = R_RO_INVALID_SIZE;
        return;
    }
    const uint8_t *img = (const uint8_t *)(uintptr_t)a[1];
    uint32_t nro_size;
    memcpy(&nro_size, img + 0x18, 4);
    rt_say("ldr:ro: MapManualLoadModuleMemory: NRO at %#llx, %#llx bytes (header size %#x), .bss %#llx bytes at %#llx",
           (unsigned long long)a[1], (unsigned long long)a[2], nro_size, (unsigned long long)a[4],
           (unsigned long long)a[3]);
    uint8_t h[32] = {0};
    char hex[65];
    if (nro_size <= a[2]) sha256(img, nro_size, h);   // the hash of what the header says the NRO is
    for (int i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", h[i]);
    const char *lifted;
    int slot = boot_nro_slot(hex, &lifted);
    if (!lifted) {   // setup's first boot: the NRO is what this run is for
        if (memcmp(img + 0x10, "NRO0", 4) || nro_size > a[2]) kern_exit_process(82, "the NRO handed to ro is not an NRO");
        capture(st, img, nro_size, h, hex);
    }
    uint32_t r = ro_validate_nro(img, a[2], a[4]);
    if (!r && !(st->hashes && ro_has_hash(&st->hashes[0][0], st->nhashes, h))) r = R_RO_NOT_AUTHORIZED;
    if (!r && st->loaded && !memcmp(st->loaded_id, img + 0x40, 32)) r = R_RO_ALREADY_LOADED;
    if (r) {
        rt_say("ldr:ro: MapManualLoadModuleMemory refused: result %#x", r);
        rs->result = r;
        return;
    }
    if (st->loaded)   // the console takes up to 64; the layout reserves one slot, the one NRO 1.1.1 loads
        rt_fatal("ldr:ro: the game maps a second NRO (SHA-256 %s): the layout reserves a slot for one", hex);
    memcpy(st->loaded_id, img + 0x40, 32);   // before the move: the source pages become inaccessible
    if (slot < 0)
        rt_fatal("ldr:ro: the game handed an NRO with SHA-256 %s; this build lifted %s. Build again: setup captures "
                 "and lifts the game's NRO (tools/build/build.py)", hex, lifted);
    mods_apply((uint8_t *)(uintptr_t)a[1], a[2]);   // checked above; still the game's own copy
    archive_file_find((uint8_t *)(uintptr_t)a[1], a[2], "snd/-oco-.bfsar");   // the sounds of the controller's speaker
    uint64_t base = boot_map_nro(slot, a[1], a[2], a[3], a[4]);
    if (!base) rt_fatal("ldr:ro: the NRO could not be mapped into its slot (the log says why)");
    st->loaded = 1;
    IPC_OUT(rs, base);
}

static void ro_destroy(IpcObject *self) {
    RoState *st = self->state;
    free(st->hashes);
    free(st);
}

static const IpcCommand RO_CMDS[] = {
    {0, "MapManualLoadModuleMemory", ro_map_manual_load_module_memory},
    {2, "RegisterModuleInfo", ro_register_module_info},
    {4, "RegisterProcessHandle", ro_register_process_handle},
};
static const IpcInterface RO = {"ldr:ro (nn::ro::detail::IRoInterface)", RO_CMDS, COUNT(RO_CMDS), 0, 0, ro_destroy};

IpcObject *ldr_ro_new(void) { return ipc_object_new(&RO, calloc(1, sizeof(RoState))); }
