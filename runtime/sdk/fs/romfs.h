// The game's RomFS as one storage, the way fsp-srv hands it to the game: served from the image tools/prepare/romfs.py
// described (build/game/<version>/romfs/map.tsv). doc: docs/dev/reference/fs.md#the-romfs-image
#pragma once
#include <stdint.h>

int romfs_open(const char *dir);             // reads <dir>/map.tsv; 1 on success, else logs why
uint64_t romfs_size(void);
// Copies [off, off+n) of the image to dst (gaps between files read as zeros); safe from several threads at once. A
// piece marked `unread` is a fatal error naming it. 1 on success, 0 on an I/O error (logged).
int romfs_read(uint64_t off, void *dst, uint64_t n);
// Where the file at a RomFS path (no leading slash) lies in the image; 0 when absent.
int romfs_locate(const char *path, uint64_t *off, uint64_t *size);
// The whole file at a RomFS path (no leading slash), malloc'd; NULL when absent.
uint8_t *romfs_file(const char *path, uint64_t *size);
