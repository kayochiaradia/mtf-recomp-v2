// The player's mods: folders of loose files that stand in for files of the archive `42`.
// doc: docs/dev/reference/mods.md
#pragma once
#include <stdint.h>

// Reads <mods-dir>: every folder in it but those its off.txt names, a line each. Their files get places one after another from
// image offset `at` on; returns the bytes they take, 0 when there is none. file_at: where `42` starts in the image.
uint64_t mods_open(uint64_t at, uint64_t file_at);
// Fills [off, off+n) of the image where a mod's file lies in it, as the archive would hold it.
int mods_read(uint64_t off, uint8_t *dst, uint64_t n);
// The bytes of a block of a music file (.bfstm) from its first n bytes; 0: not such a file, or the place is past them.
uint32_t mods_stream_block(const uint8_t *head, uint64_t n);
// Points the table in the game's NRO (not mapped yet) at the mods' files; how many of the game's files are replaced.
int mods_apply(uint8_t *nro, uint64_t size);
// How many of the mods' files are open now (a process may have few: 1,024 on most Linux systems).
int mods_files_open(void);
