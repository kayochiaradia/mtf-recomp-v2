// NRO mapping: the game's NRO, handed to ldr:ro at run time, moved into the slot the layout reserved for it (the
// fixed address its lifted code was generated for). doc: docs/dev/reference/nro-module.md#mapping
//
// Written for mtf-recomp-v2 from the NRO format as switchbrew documents it ("NRO": the start block, the NroHeader's
// segment table at +0x20 and .bss size at +0x38, the module id at +0x40) and from Atmosphère's ro (MapNro and
// SetNroPerms: the NRO, then the .bss buffer right after it, then text RX, rodata R, data and .bss RW). No code copied.
#include <stdio.h>
#include <string.h>

#include "base/log.h"
#include "base/result.h"
#include "memory/mem.h"
#include "module.h"

int ldr_map_nro(const char *name, uint64_t slot, uint64_t slot_size, uint64_t nro, uint64_t nro_size, uint64_t bss,
                uint64_t bss_size, Module *out) {
    memset(out, 0, sizeof *out);
    if (nro_size + bss_size > slot_size || nro_size + bss_size < nro_size) {
        rt_say("loader: the NRO needs %#llx bytes with its .bss, its slot %s has %#llx", (unsigned long long)(nro_size +
               bss_size), name, (unsigned long long)slot_size);
        return 0;
    }
    uint32_t r = mem_map_code(slot, nro, nro_size);
    if (!r && bss_size) r = mem_map_code(slot + nro_size, bss, bss_size);
    if (r) {
        rt_say("loader: the NRO at %#llx (+%#llx, .bss %#llx+%#llx) cannot move into %s: result %#x",
               (unsigned long long)nro, (unsigned long long)nro_size, (unsigned long long)bss,
               (unsigned long long)bss_size, name, r);
        return 0;
    }
    const uint8_t *h = (const uint8_t *)(uintptr_t)slot;
    uint32_t seg[6];   // text, rodata, data as (offset, size): checked by ldr:ro (contiguous, text at 0)
    memcpy(seg, h + 0x20, sizeof seg);
    *out = (Module){.base = slot, .size = nro_size + bss_size, .text_size = seg[1], .ro_off = seg[2], .ro_size = seg[3],
                    .data_off = seg[4], .data_size = seg[5], .bss_size = bss_size};
    snprintf(out->name, sizeof out->name, "%s", name);
    memcpy(out->build_id, h + 0x40, 32);
    if (!ldr_dynamic(out)) return 0;
    mem_module_seal(out->name, slot, out->text_size, out->data_off, out->size, 1);
    rt_log("loader: %s mapped at %#llx size %#llx (text %#llx, rodata %#llx+%#llx, data %#llx+%#llx, .bss %#llx), "
           "%u symbols, init %#llx", name, (unsigned long long)slot, (unsigned long long)out->size,
           (unsigned long long)out->text_size, (unsigned long long)out->ro_off, (unsigned long long)out->ro_size,
           (unsigned long long)out->data_off, (unsigned long long)out->data_size, (unsigned long long)bss_size,
           out->nsyms, (unsigned long long)out->init);
    return 1;
}
