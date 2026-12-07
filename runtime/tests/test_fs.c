// Self-tests of the RomFS storage (runtime/sdk/fs/romfs.c) on a small map written here: the pieces, a gap read as
// zeros, a side file, and an `unread` piece whose source field is empty (two tabs in a row); then the same image
// served by fsp-srv as the game opens it (SetCurrentProcess, GetGlobalAccessLogMode, OpenDataStorageByCurrentProcess
// and the storage's Read and GetSize).
// doc: docs/dev/reference/fs.md#the-romfs-image
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "fs/fs_results.h"
#include "fs/romfs.h"
#include "platform/platform.h"
#include "selftest.h"
#include "services/services.h"

static int put(const char *dir, const char *name, const void *data, size_t n) {
    char path[1200];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    return plat_file_write(path, data, n);
}

static const uint8_t *g_meta, *g_nrr;

// The image of tools/prepare/romfs.py's layout under dir: 0x240 bytes, the NRR at 0x200.
static int make_image(const char *dir) {
    static uint8_t meta[0x60], nrr[0x10];
    for (int i = 0; i < 0x60; i++) meta[i] = (uint8_t)(0x80 + i);
    for (int i = 0; i < 0x10; i++) nrr[i] = (uint8_t)(0x10 + i);
    g_meta = meta;
    g_nrr = nrr;
    char files[1200];
    snprintf(files, sizeof files, "%s/files", dir);
    if (!plat_mkdir_p(files) || !put(dir, "meta.bin", meta, sizeof meta) || !put(dir, "files/0", nrr, sizeof nrr))
        return 0;
    // the layout tools/prepare/romfs.py writes: header, the files from 0x200 (one unread, no source), the tables
    static const char MAP[] = "# mtf-recomp RomFS map v1: offset\tsize\tkind\tsource offset\tsource\tpath\n"
                              "image\t0x240\n"
                              "0x0\t0x50\tmeta\t0x0\tmeta.bin\t(header)\n"
                              "0x200\t0x10\tside\t0x0\tfiles/0\t.nrr/nrr.nrr\n"
                              "0x210\t0x20\tunread\t0x0\t\t42\n"
                              "0x230\t0x10\tmeta\t0x50\tmeta.bin\t(tables)\n";
    return put(dir, "map.tsv", MAP, sizeof MAP - 1);
}

static void t_romfs(Cpu *c) {
    (void)c;
    char dir[1100];
    CHECK(plat_exe_dir(dir, 1000));
    strcat(dir, "/selftest-romfs");
    CHECK(make_image(dir));
    const uint8_t *meta = g_meta, *nrr = g_nrr;
    CHECK_EQ(romfs_open(dir), 1);
    CHECK_EQ(romfs_size(), 0x240);
    uint64_t n = 0;
    uint8_t *f = romfs_file(".nrr/nrr.nrr", &n);   // the line after it has an empty field: it must not run into it
    CHECK(f != NULL);
    CHECK_EQ(n, 0x10);
    CHECK(f && !memcmp(f, nrr, 0x10));
    free(f);
    CHECK(romfs_file("42", &n) == NULL);           // unread: not served as a file
    CHECK(romfs_file("missing", &n) == NULL);
    uint8_t buf[0x40];
    CHECK_EQ(romfs_read(0x40, buf, 0x20), 1);      // the header's end, then the gap up to 0x200 (zeros)
    CHECK(!memcmp(buf, meta + 0x40, 0x10));
    CHECK_EQ(buf[0x10], 0);
    CHECK_EQ(buf[0x1f], 0);
    CHECK_EQ(romfs_read(0x1f8, buf, 0x10), 1);     // across the gap into the side file
    CHECK_EQ(buf[7], 0);
    CHECK_EQ(buf[8], 0x10);
    CHECK_EQ(romfs_read(0x230, buf, 0x10), 1);     // the tables come from meta.bin at 0x50
    CHECK(!memcmp(buf, meta + 0x50, 0x10));
}

// fsp-srv serves <game-dir>/romfs as the game's data storage. The image is opened once per process (the first
// OpenDataStorageByCurrentProcess); this test points game-dir at an image of its own first.
static void t_data_storage(Cpu *c) {
    (void)c;
    char game[1100], dir[1200];
    CHECK(plat_exe_dir(game, 1000));
    strcat(game, "/selftest-game");
    snprintf(dir, sizeof dir, "%s/romfs", game);
    CHECK(make_image(dir));
    char was[1100];
    snprintf(was, sizeof was, "%s", cfg_str("game-dir"));
    cfg_set("game-dir", game, "self-tests");
    IpcObject *fsp = ipc_service_open("fsp-srv");
    IpcRequest rq = {.pid = 0x51};
    IpcResponse rs;
    CHECK_EQ(st_call(fsp, 1, &rq, &rs), 0);   // SetCurrentProcess
    CHECK_EQ(st_call(fsp, 1005, &rq, &rs), 0);   // GetGlobalAccessLogMode: 0, a retail console logs nothing
    CHECK(rs.out_size == 4 && !rs.out[0] && !rs.out[1] && !rs.out[2] && !rs.out[3]);
    CHECK_EQ(st_call(fsp, 200, &rq, &rs), 0);   // OpenDataStorageByCurrentProcess
    IpcObject *st = rs.nobjects ? rs.objects[0] : NULL;
    cfg_set("game-dir", was, "self-tests");
    ipc_object_unref(fsp);
    if (!st) return;
    CHECK_EQ(st_call(st, 4, &rq, &rs), 0);   // GetSize
    int64_t size = 0;
    memcpy(&size, rs.out, 8);
    CHECK_EQ(size, 0x240);
    uint64_t buf = st_alloc(0x1000);
    int64_t in[2] = {0x200, 0x10};
    IpcRequest rd = {.in = (const uint8_t *)in, .in_size = 16, .b = {{buf, 0x10}}, .nb = 1};
    CHECK_EQ(st_call(st, 0, &rd, &rs), 0);   // Read: the NRR's bytes
    CHECK(!memcmp((const void *)(uintptr_t)buf, g_nrr, 0x10));
    in[0] = 0x238;   // past the end: OutOfRange, nothing read
    CHECK_EQ(st_call(st, 0, &rd, &rs), R_FS_OUT_OF_RANGE);
    in[0] = -1;
    CHECK_EQ(st_call(st, 0, &rd, &rs), R_FS_INVALID_OFFSET);
    ipc_object_unref(st);
}

const SelfTest st_fs[] = {
    {"fs-romfs-map", NULL, t_romfs},
    {"fs-data-storage", NULL, t_data_storage},
    {NULL, NULL, NULL},
};
