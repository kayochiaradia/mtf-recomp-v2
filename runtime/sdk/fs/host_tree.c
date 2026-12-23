// Host folder trees: copying one (every file flushed to the disk), comparing two, emptying one, removing one. The save data store's
// journal is made of these (save_store.c). doc: docs/dev/reference/saves.md#the-store-on-the-host
// Written for mtf-recomp-v2.
#include "host_tree.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "platform/platform.h"

#define HOST_PATH 2048

// A truncated path could name a different file during cleanup or omit data at commit.
static int child_path(char *out, const char *parent, const char *name) {
    int n = snprintf(out, HOST_PATH, "%s/%s", parent, name);
    return n >= 0 && n < HOST_PATH;
}

typedef struct {
    const char *from, *to;
    int ok;
} TreeOp;

static int remove_entry(void *ctx, const char *name, int is_dir, uint64_t size) {
    (void)size;
    TreeOp *op = ctx;
    char p[HOST_PATH];
    op->ok = child_path(p, op->from, name) && (is_dir ? host_tree_remove(p) : plat_file_delete(p));
    return op->ok;
}

int host_tree_clear(const char *path) {
    TreeOp op = {path, NULL, 1};
    return plat_dir_list(path, remove_entry, &op) >= 0 && op.ok;
}

int host_tree_remove(const char *path) { return host_tree_clear(path) && plat_dir_delete(path); }

static int copy_file(const char *from, const char *to) {
    PlatFile *in = plat_file_open(from), *out = NULL;
    uint8_t *buf = malloc(1 << 20);
    int ok = in && buf && plat_file_create(to, 0) && (out = plat_file_open_rw(to));
    for (uint64_t at = 0; ok;) {
        int64_t n = plat_file_pread(in, buf, 1 << 20, at);
        if (n <= 0) {
            ok = n == 0;
            break;
        }
        ok = plat_file_pwrite(out, buf, (uint64_t)n, at) == n;
        at += (uint64_t)n;
    }
    if (ok) ok = plat_file_flush(out);
    if (in) plat_file_close(in);
    if (out) plat_file_close(out);
    free(buf);
    return ok;
}

static int copy_entry(void *ctx, const char *name, int is_dir, uint64_t size) {
    (void)size;
    TreeOp *op = ctx;
    char a[HOST_PATH], b[HOST_PATH];
    op->ok = child_path(a, op->from, name) && child_path(b, op->to, name) &&
             (is_dir ? host_tree_copy(a, b) : copy_file(a, b));
    return op->ok;
}

int host_tree_copy(const char *from, const char *to) {
    TreeOp op = {from, to, 1};
    return plat_dir_create(to) && plat_dir_list(from, copy_entry, &op) >= 0 && op.ok;
}

static int same_file(const char *a, const char *b) {
    uint64_t na = 0, nb = 0;
    uint8_t *x = plat_file_read(a, &na), *y = plat_file_read(b, &nb);
    int same = x && y && na == nb && !memcmp(x, y, (size_t)na);
    free(x), free(y);
    return same;
}

typedef struct {
    const char *a, *b;
    int ok, n;
} EqualOp;

static int equal_entry(void *ctx, const char *name, int is_dir, uint64_t size) {
    (void)size;
    EqualOp *op = ctx;
    char a[HOST_PATH], b[HOST_PATH];
    op->n++;
    op->ok = child_path(a, op->a, name) && child_path(b, op->b, name) && plat_path_kind(b) == (is_dir ? 2 : 1) &&
             (is_dir ? host_tree_equal(a, b) : same_file(a, b));
    return op->ok;
}

static int count_entry(void *ctx, const char *name, int is_dir, uint64_t size) {
    (void)name, (void)is_dir, (void)size;
    ++*(int *)ctx;
    return 1;
}

int host_tree_equal(const char *a, const char *b) {
    EqualOp op = {a, b, 1, 0};
    int n = 0;
    return plat_dir_list(a, equal_entry, &op) >= 0 && op.ok && plat_dir_list(b, count_entry, &n) >= 0 && n == op.n;
}
