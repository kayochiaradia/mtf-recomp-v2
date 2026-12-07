// ldr:ro's checks of an NRR and an NRO. doc: docs/dev/reference/nro-module.md#mapping
//
// Written for mtf-recomp-v2 from Atmosphère's ro (ro_service_impl.cpp: ValidateNro's order of checks and results;
// GPL-2, read as a description of the console's behaviour, docs/research/atmosphere-ro.md) and nxnative's notes (the
// NRR version-1 layout, facts only: docs/dev/reference/nro-capture.md#nrr-version-1). No code copied.
#include "ro_checks.h"

#include <string.h>

int ro_nrr_hashes(const uint8_t *nrr, uint64_t size, const uint8_t **table, uint32_t *count, uint64_t *program) {
    if (size < 0x500 || memcmp(nrr, "NRR0", 4)) return 0;
    uint32_t base = nrr[5] == 1 ? 0x180 : 0;
    uint32_t off, n;
    memcpy(program, nrr + 0x330 + base, 8);
    memcpy(&off, nrr + 0x340 + base, 4);
    memcpy(&n, nrr + 0x344 + base, 4);
    if (!n || (uint64_t)off + (uint64_t)n * 32 > size) return 0;
    *table = nrr + off;
    *count = n;
    return 1;
}

int ro_has_hash(const uint8_t *table, uint32_t n, const uint8_t h[32]) {
    for (uint32_t i = 0; i < n; i++)
        if (!memcmp(table + 32 * i, h, 32)) return 1;
    return 0;
}

uint32_t ro_validate_nro(const uint8_t *h, uint64_t nro_size, uint64_t bss_size) {
    uint32_t seg[6], size, bss;
    memcpy(seg, h + 0x20, sizeof seg);
    memcpy(&size, h + 0x18, 4);
    memcpy(&bss, h + 0x38, 4);
    if (memcmp(h + 0x10, "NRO0", 4)) return R_RO_INVALID_NRO;
    if ((seg[1] | seg[3] | seg[5] | bss) & 0xfff) return R_RO_INVALID_NRO;
    if (size != nro_size) return R_RO_INVALID_NRO;
    if (bss != bss_size) return R_RO_INVALID_BSS_SIZE;
    if (seg[0] != 0 || seg[2] != seg[1] || seg[4] != seg[2] + seg[3]) return R_RO_INVALID_NRO;
    if ((uint64_t)seg[4] + seg[5] != nro_size) return R_RO_INVALID_NRO;
    return 0;
}
