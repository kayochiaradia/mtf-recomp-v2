// BlobReader over a file stored as one zstd frame, through the block index tools/prepare/zstd_index.py wrote: raw
// blocks are read in place from the source, compressed blocks from the side file their decoded bytes were written to,
// RLE blocks filled with their byte. Nothing is decoded at read time. doc: docs/dev/reference/archive-42.md#reading
// Written for mtf-recomp-v2; the index format is tools/prepare/zstd_index.py's (its docstring).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/log.h"
#include "blob.h"
#include "platform/platform.h"

enum { K_RAW, K_RLE, K_SIDE };
#define HEADER_SIZE 0x48
#define RECORD_SIZE 24

typedef struct {
    uint64_t off, loc;
    uint32_t size, kind;
} Rec;

typedef struct {
    BlobReader base;
    PlatFile *src, *side;
    Rec *rec;
    uint64_t n;
} ZBlob;

static uint64_t rd64(const uint8_t *p) {
    uint64_t v;
    memcpy(&v, p, 8);
    return v;
}

// The last record that starts at or before off (records are sorted and cover [0, size) without gaps).
static uint64_t find(const ZBlob *z, uint64_t off) {
    uint64_t lo = 0, hi = z->n;
    while (hi - lo > 1) {
        uint64_t mid = lo + (hi - lo) / 2;
        if (z->rec[mid].off <= off) lo = mid;
        else hi = mid;
    }
    return lo;
}

static int zidx_read(BlobReader *b, uint64_t off, void *dst, uint64_t n) {
    ZBlob *z = (ZBlob *)b;
    uint8_t *out = dst;
    for (uint64_t i = find(z, off); n; i++) {
        const Rec *r = &z->rec[i];
        uint64_t at = off - r->off, take = r->size - at < n ? r->size - at : n;
        if (r->kind == K_RLE) memset(out, (int)r->loc, take);
        else if (plat_file_pread(r->kind == K_RAW ? z->src : z->side, out, take, r->loc + at) != (int64_t)take) return 0;
        out += take;
        off += take;
        n -= take;
    }
    return 1;
}

static void zidx_close(BlobReader *b) {
    ZBlob *z = (ZBlob *)b;
    plat_file_close(z->src);
    plat_file_close(z->side);
    free(z->rec);
    free(z);
}

// Records in order and without gaps, each inside the file it points into; 0 with the reason logged otherwise.
static int check(const ZBlob *z, uint64_t size, uint64_t src_size, uint64_t side_size, const char *path) {
    uint64_t at = 0;
    for (uint64_t i = 0; i < z->n; i++) {
        const Rec *r = &z->rec[i];
        uint64_t lim = r->kind == K_RAW ? src_size : r->kind == K_SIDE ? side_size : 256;
        if (r->off != at || !r->size || r->kind > K_SIDE || r->loc > lim || (r->kind != K_RLE && r->size > lim - r->loc)) {
            rt_say("zidx: %s record %llu is not valid (damaged index: run tools/prepare/romfs.py --force)", path,
                   (unsigned long long)i);
            return 0;
        }
        at += r->size;
    }
    if (at != size) rt_say("zidx: %s records cover %#llx bytes, not %#llx", path, (unsigned long long)at,
                           (unsigned long long)size);
    return at == size;
}

// The side file: the index's path with its suffix replaced by ".side"
static void side_name(const char *index, char *out, size_t cap) {
    const char *dot = strrchr(index, '.'), *sep = strrchr(index, '/'), *bs = strrchr(index, '\\');
    if (bs > sep) sep = bs;
    size_t n = dot && (!sep || dot > sep) ? (size_t)(dot - index) : strlen(index);
    snprintf(out, cap, "%.*s.side", (int)n, index);
}

static ZBlob *load(const uint8_t *f, uint64_t fsize, const char *path) {
    if (fsize < HEADER_SIZE || memcmp(f, "MTFZIDX1", 8) || rd64(f + 8) != (1ull | (uint64_t)RECORD_SIZE << 32)) {
        rt_say("zidx: %s is not a block index of format 1", path);
        return NULL;
    }
    uint64_t size = rd64(f + 0x20), n = rd64(f + 0x28), side_size = rd64(f + 0x30), src_size = rd64(f + 0x38);
    uint64_t name_at = rd64(f + 0x40);
    uint32_t len = 0;
    if (!n || n > (fsize - HEADER_SIZE) / RECORD_SIZE || name_at != HEADER_SIZE + n * RECORD_SIZE ||
        name_at + 4 > fsize || (memcpy(&len, f + name_at, 4), len > fsize - name_at - 4) || len >= 1024) {
        rt_say("zidx: %s is cut short or damaged", path);
        return NULL;
    }
    char src[1024], side[1100];
    memcpy(src, f + name_at + 4, len);
    src[len] = 0;
    side_name(path, side, sizeof side);
    ZBlob *z = calloc(1, sizeof *z);
    if (z) z->rec = malloc(n * sizeof *z->rec);
    if (!z || !z->rec) {
        rt_say("zidx: out of host memory for %llu records", (unsigned long long)n);
        free(z);
        return NULL;
    }
    for (uint64_t i = 0; i < n; i++) {
        const uint8_t *p = f + HEADER_SIZE + i * RECORD_SIZE;
        z->rec[i] = (Rec){rd64(p), rd64(p + 8), (uint32_t)rd64(p + 16), (uint32_t)(rd64(p + 16) >> 32)};
    }
    z->n = n;
    z->base = (BlobReader){size, zidx_read, zidx_close};
    z->src = plat_file_open(src);
    z->side = plat_file_open(side);
    int ok = z->src && z->side && plat_file_size(z->src) == (int64_t)src_size &&
             plat_file_size(z->side) == (int64_t)side_size;
    if (!ok) rt_say("zidx: %s names %s (%llu bytes) and %s (%llu bytes), which are missing or of another size: run "
                    "tools/prepare/romfs.py --force", path, src, (unsigned long long)src_size, side,
                    (unsigned long long)side_size);
    if (!ok || !check(z, size, src_size, side_size, path)) {
        zidx_close(&z->base);
        return NULL;
    }
    return z;
}

BlobReader *blob_zidx(const char *index_path) {
    uint64_t fsize;
    uint8_t *f = plat_file_read(index_path, &fsize);
    if (!f) {
        rt_say("zidx: cannot read %s (run tools/prepare/romfs.py)", index_path);
        return NULL;
    }
    ZBlob *z = load(f, fsize, index_path);
    free(f);
    if (z) rt_log("zidx: %s: %#llx bytes in %llu records", index_path, (unsigned long long)z->base.size,
                  (unsigned long long)z->n);
    return z ? &z->base : NULL;
}
