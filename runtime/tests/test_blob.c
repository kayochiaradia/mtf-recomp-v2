// Self-tests of the blob readers (runtime/sdk/fs/blob_file.c, blob_zidx.c) on synthetic files: a range of a file, and
// a block index written here by hand in tools/prepare/zstd_index.py's format with a raw, an RLE and a side block,
// read whole, across block edges, and from several threads; damaged indexes are refused.
// doc: docs/dev/reference/fs.md#blob-readers
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fs/blob.h"
#include "platform/platform.h"
#include "selftest.h"

static void put64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }

// The decoded file: [0, 100) raw from src at 7, [100, 150) RLE of 0x5a, [150, 230) from the side file at 16
#define DECODED 230
static void expected(uint8_t *out, const uint8_t *src, const uint8_t *side) {
    memcpy(out, src + 7, 100);
    memset(out + 100, 0x5a, 50);
    memcpy(out + 150, side + 16, 80);
}

// An index in format 1 (header 0x48, 24-byte records, then the source path) for the three blocks; tweak breaks it
static int write_index(const char *path, const char *src, uint64_t src_size, uint64_t side_size, int tweak) {
    uint32_t len = (uint32_t)strlen(src);
    uint64_t n = 3, size = 0x48 + n * 24 + 4 + len;
    uint8_t *f = calloc(1, size);
    if (!f) return 0;
    memcpy(f, "MTFZIDX1", 8);
    put64(f + 8, 1 | 24ull << 32);
    put64(f + 0x10, 0);                  // the frame inside the source (unused by the reader)
    put64(f + 0x18, src_size);
    put64(f + 0x20, DECODED);
    put64(f + 0x28, n);
    put64(f + 0x30, side_size);
    put64(f + 0x38, src_size);
    put64(f + 0x40, 0x48 + n * 24);
    static const uint64_t REC[3][3] = {{0, 7, 100 | 0ull << 32}, {100, 0x5a, 50 | 1ull << 32}, {150, 16, 80 | 2ull << 32}};
    for (int i = 0; i < 3; i++)
        for (int k = 0; k < 3; k++) put64(f + 0x48 + i * 24 + k * 8, REC[i][k]);
    if (tweak == 1) put64(f + 0x48 + 24, 101);              // a gap between records
    if (tweak == 2) put64(f + 0x48 + 48 + 8, side_size);    // a side block past the side file's end
    if (tweak == 3) put64(f + 0x30, side_size + 1);         // the side file is not the one indexed
    memcpy(f + 0x48 + n * 24, &len, 4);
    memcpy(f + 0x48 + n * 24 + 4, src, len);
    int ok = plat_file_write(path, f, size);
    free(f);
    return ok;
}

typedef struct {
    BlobReader *b;
    const uint8_t *want;
    int bad;
} Reads;

static void reader(void *arg) {
    Reads *r = arg;
    uint8_t buf[DECODED];
    for (unsigned i = 0; i < 2000; i++) {
        uint64_t off = (i * 37u) % DECODED, n = 1 + (i * 53u) % (DECODED - off);
        if (!blob_read(r->b, off, buf, n) || memcmp(buf, r->want + off, n)) r->bad++;
    }
}

static void t_blob_zidx(Cpu *c) {
    (void)c;
    char dir[1100], src[1200], side[1200], idx[1200];
    CHECK(st_folder("blob", dir, sizeof dir));
    CHECK(plat_mkdir_p(dir));
    snprintf(src, sizeof src, "%s/source.bin", dir);
    snprintf(side, sizeof side, "%s/42.side", dir);
    snprintf(idx, sizeof idx, "%s/42.zidx", dir);
    uint8_t s[200], d[100], want[DECODED], got[DECODED];
    for (int i = 0; i < 200; i++) s[i] = (uint8_t)(i * 3 + 1);
    for (int i = 0; i < 100; i++) d[i] = (uint8_t)(0xff - i);
    CHECK(plat_file_write(src, s, sizeof s));
    CHECK(plat_file_write(side, d, sizeof d));
    expected(want, s, d);
    for (int tweak = 1; tweak <= 3; tweak++) {
        CHECK(write_index(idx, src, sizeof s, sizeof d, tweak));
        CHECK(blob_zidx(idx) == NULL);
    }
    CHECK(write_index(idx, src, sizeof s, sizeof d, 0));
    BlobReader *b = blob_zidx(idx);
    CHECK(b != NULL);
    if (!b) return;
    CHECK_EQ(b->size, DECODED);
    CHECK_EQ(blob_read(b, 0, got, DECODED), 1);
    CHECK(!memcmp(got, want, DECODED));
    CHECK_EQ(blob_read(b, 95, got, 60), 1);   // raw, RLE and side in one read
    CHECK(!memcmp(got, want + 95, 60));
    CHECK_EQ(blob_read(b, 229, got, 1), 1);
    CHECK_EQ(got[0], want[229]);
    CHECK_EQ(blob_read(b, 200, got, 31), 0);   // past the end
    Reads r[4];
    PlatThread *t[4];
    for (int i = 0; i < 4; i++) {
        r[i] = (Reads){b, want, 0};
        t[i] = plat_thread_start(reader, &r[i], 1 << 16, "blob-test");
    }
    for (int i = 0; i < 4; i++) {
        CHECK(t[i] != NULL);
        if (t[i]) plat_thread_join(t[i]);
        CHECK_EQ(r[i].bad, 0);
    }
    blob_close(b);
}

static void t_blob_file(Cpu *c) {
    (void)c;
    char dir[1100], path[1200];
    CHECK(st_folder("blob-file", dir, sizeof dir));
    CHECK(plat_mkdir_p(dir));
    snprintf(path, sizeof path, "%s/f.bin", dir);
    uint8_t s[64], got[64];
    for (int i = 0; i < 64; i++) s[i] = (uint8_t)i;
    CHECK(plat_file_write(path, s, sizeof s));
    CHECK(blob_file(path, 32, 33) == NULL);   // longer than the file
    BlobReader *b = blob_file(path, 16, 32);
    CHECK(b != NULL);
    if (!b) return;
    CHECK_EQ(b->size, 32);
    CHECK_EQ(blob_read(b, 4, got, 8), 1);
    CHECK(!memcmp(got, s + 20, 8));
    CHECK_EQ(blob_read(b, 30, got, 4), 0);
    blob_close(b);
}

const SelfTest st_blob[] = {
    {"blob-file", NULL, t_blob_file},
    {"blob-zidx", NULL, t_blob_zidx},
    {NULL, NULL, NULL},
};
