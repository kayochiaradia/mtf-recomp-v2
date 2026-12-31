// See archive_file.h. doc: docs/dev/reference/mods.md#the-archives-table
#include "archive_file.h"

#include <string.h>

#include "archive42.h"
#include "base/log.h"
#include "romfs.h"

static struct {
    uint64_t at, size;   // in the RomFS image
    uint32_t key;
    int state;           // atomic: published after the rest
} g;

int archive_file_find(uint8_t *nro, uint64_t size, const char *path) {
    A42Table t;
    uint64_t archive, whole;
    int found = 0;
    if (a42_find(&t, nro, size) && romfs_locate("42", &archive, &whole)) {
        char name[600];
        for (int i = 0; i < t.count && !found; i++) {
            uint32_t len, sum;
            uint64_t off;
            if (!a42_name(&t, i, name, sizeof name) || strcmp(name, path)) continue;
            a42_get(&t, i, &len, &off, &sum);
            g.at = archive + off, g.size = len, g.key = a42_key(name), found = 1;
        }
    }
    if (!found) rt_log("fs: %s is not in the game's archive", path);
    __atomic_store_n(&g.state, found ? 1 : -1, __ATOMIC_RELEASE);
    return found;
}

int archive_file_state(void) { return __atomic_load_n(&g.state, __ATOMIC_ACQUIRE); }
uint64_t archive_file_size(void) { return archive_file_state() > 0 ? g.size : 0; }

int archive_file_read(uint64_t off, void *dst, uint64_t n) {
    enum { CHUNK = 4096 };
    uint8_t b[CHUNK], *out = dst;
    uint64_t size = archive_file_size();
    if (off > size || n > size - off) return 0;
    while (n) {   // whole 16-byte blocks, each scrambled by itself
        uint64_t block = off & ~15ull, skip = off - block, take = CHUNK - skip < n ? CHUNK - skip : n;
        uint64_t len = (skip + take + 15) & ~15ull;
        if (!romfs_read(g.at + block, b, len)) return 0;
        a42_unscramble(g.key, b, len / 16);
        memcpy(out, b + skip, take);
        out += take, off += take, n -= take;
    }
    return 1;
}
