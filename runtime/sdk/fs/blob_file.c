// BlobReader over a range of a file: positioned reads of [off, off+size). doc: docs/dev/reference/fs.md#blob-readers
// Written for mtf-recomp-v2.
#include <stdlib.h>

#include "base/log.h"
#include "blob.h"
#include "platform/platform.h"

typedef struct {
    BlobReader base;
    PlatFile *f;
    uint64_t off;
} FileBlob;

static int file_read(BlobReader *b, uint64_t off, void *dst, uint64_t n) {
    FileBlob *fb = (FileBlob *)b;
    return plat_file_pread(fb->f, dst, n, fb->off + off) == (int64_t)n;
}

static void file_close(BlobReader *b) {
    plat_file_close(((FileBlob *)b)->f);
    free(b);
}

BlobReader *blob_file(const char *path, uint64_t off, uint64_t size) {
    PlatFile *f = plat_file_open(path);
    if (!f) {
        rt_say("blob: cannot open %s", path);
        return NULL;
    }
    int64_t have = plat_file_size(f);
    FileBlob *fb = have >= 0 && off <= (uint64_t)have && size <= (uint64_t)have - off ? calloc(1, sizeof *fb) : NULL;
    if (!fb) {
        rt_say("blob: %s holds %lld bytes, not [%#llx, +%#llx)", path, (long long)have, (unsigned long long)off,
               (unsigned long long)size);
        plat_file_close(f);
        return NULL;
    }
    *fb = (FileBlob){{size, file_read, file_close}, f, off};
    return &fb->base;
}

int blob_read(BlobReader *b, uint64_t off, void *dst, uint64_t n) {
    if (off > b->size || n > b->size - off) {
        rt_say("blob: read of [%#llx, +%#llx) past the end (%#llx)", (unsigned long long)off, (unsigned long long)n,
               (unsigned long long)b->size);
        return 0;
    }
    return !n || b->read(b, off, dst, n);
}

void blob_close(BlobReader *b) {
    if (b) b->close(b);
}
