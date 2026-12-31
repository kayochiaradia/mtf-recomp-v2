// One file of the game's archive `42` read by the runtime itself, from the player's copy: the sound archive, for the
// sounds a controller's speaker plays. A mod's file in its place is what is read then, as the game reads it.
// doc: docs/dev/reference/mods.md#the-archives-table
#pragma once
#include <stdint.h>

// Finds `path` (the archive's own spelling) in the table of the NRO, which is as in its file, before it is mapped, and
// after mods_apply. Once a run, on the thread that maps it; the file can be read from then on.
int archive_file_find(uint8_t *nro, uint64_t size, const char *path);
int archive_file_state(void);        // 0: the NRO has not come yet; 1: found; -1: the archive has no such file
uint64_t archive_file_size(void);
// Its plain bytes; 0: past its end or not readable. Any thread.
int archive_file_read(uint64_t off, void *dst, uint64_t n);
