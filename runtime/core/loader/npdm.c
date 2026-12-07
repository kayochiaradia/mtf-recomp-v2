// The main module's NPDM: what the kernel needs to create the process (main thread priority, core and stack, the
// thread capabilities, the handle table size, the program id). doc: docs/dev/reference/kernel.md#the-process
// Written for mtf-recomp-v2 from the format switchbrew documents (META header, ACI0, kernel capabilities); mkw-recomp
// (runtime/core/boot/boot.c, check_npdm) only compared three fields to constants.
#include "npdm.h"

#include <stdlib.h>
#include <string.h>

#include "base/log.h"
#include "platform/platform.h"

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static void caps(const uint8_t *k, uint32_t n, KProcessInfo *p) {
    for (uint32_t i = 0; i + 4 <= n; i += 4) {
        uint32_t w = rd32(k + i);
        if (w == 0xffffffffu) continue;
        int type = __builtin_ctz(~w);   // the number of trailing ones names the capability
        if (type == 3) {                // ThreadInfo: lowest priority, highest priority, min core, max core
            p->prio_lo = (int)(w >> 4 & 0x3f);
            p->prio_hi = (int)(w >> 10 & 0x3f);
            uint32_t lo = w >> 16 & 0xff, hi = w >> 24 & 0xff;
            p->core_mask = 0;
            for (uint32_t c = lo; c <= hi && c < 64; c++) p->core_mask |= 1ull << c;
        } else if (type == 15) {        // HandleTableSize
            p->handle_table_size = (int)(w >> 16 & 0x3ff);
        }
    }
}

int npdm_read(const char *path, KProcessInfo *p) {
    uint64_t n;
    uint8_t *d = plat_file_read(path, &n);
    if (!d) {
        rt_say("npdm: cannot read %s", path);
        return 0;
    }
    int ok = 0;
    memset(p, 0, sizeof *p);
    if (n < 0x80 || memcmp(d, "META", 4)) {
        rt_say("npdm: %s has no META header", path);
        goto done;
    }
    p->main_priority = d[0xE];
    p->main_core = d[0xF];
    p->main_stack_size = rd32(d + 0x1C);
    uint32_t aci_off = rd32(d + 0x70), aci_size = rd32(d + 0x74);
    if ((uint64_t)aci_off + aci_size > n || aci_size < 0x40 || memcmp(d + aci_off, "ACI0", 4)) {
        rt_say("npdm: %s has no ACI0", path);
        goto done;
    }
    const uint8_t *aci = d + aci_off;
    p->program_id = (uint64_t)rd32(aci + 0x10) | (uint64_t)rd32(aci + 0x14) << 32;
    uint32_t koff = rd32(aci + 0x30), ksize = rd32(aci + 0x34);
    if ((uint64_t)koff + ksize > aci_size) {
        rt_say("npdm: %s kernel capabilities out of bounds", path);
        goto done;
    }
    caps(aci + koff, ksize, p);
    ok = p->core_mask && p->prio_lo >= p->prio_hi && p->handle_table_size > 0;
    if (!ok) rt_say("npdm: %s lacks the ThreadInfo or HandleTableSize capability", path);
    else rt_log("npdm: program %016llx, main thread priority %d core %d stack %#llx; priorities %d..%d, cores %#llx, "
                "%d handles", (unsigned long long)p->program_id, p->main_priority, p->main_core,
                (unsigned long long)p->main_stack_size, p->prio_hi, p->prio_lo, (unsigned long long)p->core_mask,
                p->handle_table_size);
done:
    free(d);
    return ok;
}

// The service access list (ACI0's SAC): the names sm lets the process connect to. doc: docs/dev/reference/services.md#sm
int npdm_services(const char *path, char (*names)[9], int max) {
    uint64_t n;
    uint8_t *d = plat_file_read(path, &n);
    if (!d) return -1;
    int count = -1;
    uint32_t aci_off = n >= 0x78 ? rd32(d + 0x70) : 0, aci_size = n >= 0x78 ? rd32(d + 0x74) : 0;
    if (aci_off && (uint64_t)aci_off + aci_size <= n && aci_size >= 0x38 && !memcmp(d + aci_off, "ACI0", 4)) {
        const uint8_t *aci = d + aci_off;
        uint32_t off = rd32(aci + 0x28), size = rd32(aci + 0x2C);
        if ((uint64_t)off + size <= aci_size) {
            count = 0;
            for (uint32_t i = 0; i < size && count < max;) {
                uint8_t ctl = aci[off + i];
                uint32_t len = (ctl & 7u) + 1;
                if (i + 1 + len > size) break;
                if (!(ctl & 0x80)) {   // a client entry (bit 7 marks a service the process hosts)
                    memcpy(names[count], aci + off + i + 1, len);
                    names[count][len] = 0;
                    count++;
                }
                i += 1 + len;
            }
        }
    }
    free(d);
    return count;
}
