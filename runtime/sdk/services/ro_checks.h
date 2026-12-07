// ldr:ro's checks of what the game hands it: the NRR's hash table and an NRO's header, as the console's ro service
// makes them (ro_checks.c). doc: docs/dev/reference/nro-module.md#mapping
#pragma once
#include <stdint.h>

#include "base/result.h"

// Atmosphère's ro_results.hpp (module 22; docs/research/atmosphere-ro.md). Phase 3 used 52, 53, 81, 82 and 97, which
// are not ro's values.
#define R_RO_ALREADY_LOADED R_RO(3)
#define R_RO_INVALID_NRO R_RO(4)
#define R_RO_INVALID_NRR R_RO(6)
#define R_RO_TOO_MANY_NRO R_RO(7)
#define R_RO_NOT_AUTHORIZED R_RO(9)
#define R_RO_INVALID_BSS_SIZE R_RO(11)
#define R_RO_INVALID_ADDRESS R_RO(1025)
#define R_RO_INVALID_SIZE R_RO(1026)
#define R_RO_NOT_REGISTERED R_RO(1029)
#define R_RO_INVALID_SESSION R_RO(1030)
#define RO_MAX_HASHES 4096

// The hash table of an NRR of size bytes (version 0, or version 1, the Switch 2's, whose header is 0x180 bytes
// longer): 1 with the table, its count and the NRR's program id; 0 when it is not an NRR or the table is outside it.
int ro_nrr_hashes(const uint8_t *nrr, uint64_t size, const uint8_t **table, uint32_t *count, uint64_t *program);
int ro_has_hash(const uint8_t *table, uint32_t n, const uint8_t h[32]);   // 1 when h is one of the n hashes

// Atmosphère's ValidateNro for an uncompressed NRO whose header is h: magic, page-aligned segments, the size the
// header gives, .bss, segment order, the data's end. 0 or the ro result; the hash (NotAuthorized) and the module id
// (AlreadyLoaded) are the caller's checks.
uint32_t ro_validate_nro(const uint8_t *h, uint64_t nro_size, uint64_t bss_size);
