// The game's archive `42`: its file table, compiled into the game's NRO, and the scrambling of each file.
// doc: docs/dev/reference/mods.md#the-archives-table
//
// The format is described in tools/survey/cra.py (this project's reader; facts from nxnative's notes).
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t *nro;       // the NRO as it is in its file, before it is mapped
    uint64_t size;
    uint64_t table, sums, suffixes;   // offsets in it; suffixes 0: none
    int count;
} A42Table;

int a42_find(A42Table *t, uint8_t *nro, uint64_t size);          // 0: no table of the known layout
int a42_name(const A42Table *t, int i, char *out, size_t cap);   // file i's path; 0: an empty record or a damaged one
void a42_get(const A42Table *t, int i, uint32_t *size, uint64_t *off, uint32_t *sum);
void a42_set(A42Table *t, int i, uint32_t size, uint64_t off, uint32_t sum);

uint32_t a42_key(const char *path);
// n whole 16-byte blocks, in place, from the plain bytes to the archive's and back.
void a42_scramble(uint32_t key, uint8_t *b, uint64_t n);
void a42_unscramble(uint32_t key, uint8_t *b, uint64_t n);
// The checksum of a file: a42_sum over its plain blocks, starting from 0, then a42_sum_end.
uint64_t a42_sum(uint64_t sum, uint32_t key, const uint8_t *plain, uint64_t n);
uint32_t a42_sum_end(uint64_t sum);
