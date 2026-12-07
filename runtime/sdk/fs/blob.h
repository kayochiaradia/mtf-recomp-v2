// BlobReader: a read-only run of bytes served by positioned reads, whatever stores it: a range of a file, or a file
// stored as one zstd frame read through its block index. Every reader is safe to use from several threads at once (no
// shared file position, no decoding at read time). doc: docs/dev/reference/fs.md#blob-readers
#pragma once
#include <stdint.h>

typedef struct BlobReader BlobReader;
struct BlobReader {
    uint64_t size;
    int (*read)(BlobReader *b, uint64_t off, void *dst, uint64_t n);   // [off, off+n) inside size; 1 when all read
    void (*close)(BlobReader *b);
};

// [off, off+size) of the file at path; NULL (logged) when it cannot be opened or is shorter than that.
BlobReader *blob_file(const char *path, uint64_t off, uint64_t size);

// The file a zstd block index describes (tools/prepare/zstd_index.py): raw blocks read in place from the source the
// index names, compressed ones from the side file beside the index. NULL (logged) when the index, the side file or the
// source do not match each other.
BlobReader *blob_zidx(const char *index_path);

// Bounds-checked read: 0 (logged) when [off, off+n) is outside the blob or the read fails.
int blob_read(BlobReader *b, uint64_t off, void *dst, uint64_t n);
void blob_close(BlobReader *b);
