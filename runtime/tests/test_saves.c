// Self-tests of save data: the platform's read-write file and folder calls and its atomic replace, the save store
// (paths, the fs results, the journal: Commit, a close without Commit, a crash's leftovers) and fsp-srv's
// OpenSaveDataFileSystem with the IFileSystem, IFile and IDirectory it hands out. doc: docs/dev/reference/saves.md
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "fs/save_backup.h"
#include "fs/host_tree.h"
#include "fs/save_store.h"
#include "kernel/kernel.h"
#include "platform/platform.h"
#include "selftest.h"
#include "services/services.h"

static int count_cb(void *ctx, const char *name, int is_dir, uint64_t size) {
    (void)name;
    (void)is_dir;
    (void)size;
    ++*(int *)ctx;
    return 1;
}

static int entries(const char *dir) {
    int n = 0;
    plat_dir_list(dir, count_cb, &n);
    return n;
}

// platform.h: create, positioned write, resize, flush, rename without replacing, kinds, listing, the atomic replace
static void t_plat_files(Cpu *c) {
    (void)c;
    char dir[1100], a[1200], b[1200], sub[1200];
    CHECK(st_folder("files", dir, sizeof dir));
    CHECK(plat_dir_create(dir));
    CHECK_EQ(plat_dir_create(dir), 0);   // already there
    snprintf(a, sizeof a, "%s/a.bin", dir);
    snprintf(b, sizeof b, "%s/b.bin", dir);
    snprintf(sub, sizeof sub, "%s/sub", dir);
    CHECK(plat_file_create(a, 0x10));
    CHECK_EQ(plat_file_create(a, 0), 0);   // exists: not replaced
    PlatFile *f = plat_file_open_rw(a);
    CHECK(f != NULL);
    if (!f) return;
    CHECK_EQ(plat_file_size(f), 0x10);
    CHECK_EQ(plat_file_pwrite(f, "hello", 5, 0x2000), 5);   // past the end: grows, the gap reads as zeros
    CHECK_EQ(plat_file_size(f), 0x2005);
    uint8_t buf[8] = {1, 1, 1, 1, 1, 1, 1, 1};
    CHECK_EQ(plat_file_pread(f, buf, 8, 0x1ffd), 8);
    CHECK(!memcmp(buf, "\0\0\0hello", 8));
    CHECK(plat_file_set_size(f, 3));
    CHECK_EQ(plat_file_size(f), 3);
    CHECK(plat_file_flush(f));
    plat_file_close(f);
    CHECK_EQ(plat_path_kind(a), 1);
    CHECK_EQ(plat_path_kind(dir), 2);
    CHECK_EQ(plat_path_kind(b), 0);
    CHECK(plat_file_replace(b, "first", 5));
    CHECK(plat_file_replace(b, "2nd", 3));   // replaces as one step: no temporary file is left beside it
    uint64_t n = 0;
    char *t = (char *)plat_file_read(b, &n);
    CHECK(t && n == 3 && !memcmp(t, "2nd", 3));
    free(t);
    CHECK_EQ(entries(dir), 2);
    CHECK_EQ(plat_rename(a, b), 0);   // never over an existing file
    CHECK(plat_dir_create(sub));
    char moved[1300];
    snprintf(moved, sizeof moved, "%s/a.bin", sub);
    CHECK(plat_rename(a, moved));
    CHECK_EQ(plat_path_kind(moved), 1);
    CHECK_EQ(plat_dir_delete(sub), 0);   // not empty
    CHECK(plat_file_delete(moved));
    CHECK(plat_dir_delete(sub));
    CHECK_EQ(entries(dir), 1);
    CHECK_EQ(plat_dir_list(sub, count_cb, &(int){0}), -1);   // gone
}

static void t_save_paths(Cpu *c) {
    (void)c;
    char out[SAVE_PATH_MAX + 1], long_path[SAVE_PATH_MAX + 8];
    CHECK_EQ(save_path_ok("/a/b/", out), 0);
    CHECK(!strcmp(out, "/a/b"));
    CHECK_EQ(save_path_ok("/", out), 0);
    CHECK(!strcmp(out, "/"));
    CHECK_EQ(save_path_ok("a/b", out), R_FS_INVALID_PATH_FORMAT);
    CHECK_EQ(save_path_ok("/a//b", out), R_FS_NOT_NORMALIZED);
    CHECK_EQ(save_path_ok("/a/./b", out), R_FS_NOT_NORMALIZED);
    CHECK_EQ(save_path_ok("/a/../b", out), R_FS_NOT_NORMALIZED);
    CHECK_EQ(save_path_ok("/a:b", out), R_FS_INVALID_CHARACTER);
    CHECK_EQ(save_path_ok("/a\\b", out), R_FS_INVALID_CHARACTER);
    memset(long_path, 'x', sizeof long_path - 1);
    long_path[0] = '/';
    long_path[sizeof long_path - 1] = 0;
    CHECK_EQ(save_path_ok(long_path, out), R_FS_TOO_LONG_PATH);
}

// Files, folders and the results of misuse, in one open save
static void save_files(SaveFs *s) {
    CHECK_EQ(save_create_dir(s, "/d"), 0);
    CHECK_EQ(save_create_dir(s, "/d"), R_FS_PATH_ALREADY_EXISTS);
    CHECK_EQ(save_create_file(s, "/x/f", 1), R_FS_PATH_NOT_FOUND);   // no parent
    CHECK_EQ(save_create_file(s, "/d/f", 4), 0);
    uint32_t type = 9;
    CHECK_EQ(save_entry_type(s, "/d", &type), 0);
    CHECK_EQ(type, 0);
    CHECK_EQ(save_entry_type(s, "/d/f", &type), 0);
    CHECK_EQ(type, 1);
    CHECK_EQ(save_entry_type(s, "/d/g", &type), R_FS_PATH_NOT_FOUND);
    SaveFile *r, *w;
    CHECK_EQ(save_file_open(s, "/d/f", 0, &r), R_FS_INVALID_OPEN_MODE);
    CHECK_EQ(save_file_open(s, "/d/f", SAVE_OPEN_READ, &r), 0);
    CHECK_EQ(save_file_write(r, 0, "ab", 2, 0), R_FS_WRITE_NOT_PERMITTED);
    CHECK_EQ(save_file_open(s, "/d/f", SAVE_OPEN_READ | SAVE_OPEN_WRITE, &w), 0);
    CHECK_EQ(save_file_write(w, 0, "ab", 2, 1), 0);
    CHECK_EQ(save_file_write(w, 3, "cd", 2, 0), R_FS_FILE_EXTENSION_WITHOUT_APPEND);
    uint8_t buf[8] = {0};
    uint64_t got = 0, size = 0;
    CHECK_EQ(save_file_read(r, 0, buf, 8, &got), 0);   // seen through the other open file: the same host file
    CHECK_EQ(got, 4);
    CHECK(!memcmp(buf, "ab\0\0", 4));
    CHECK_EQ(save_file_read(r, 5, buf, 1, &got), R_FS_OUT_OF_RANGE);
    CHECK_EQ(save_file_read(r, 4, buf, 1, &got), 0);
    CHECK_EQ(got, 0);
    CHECK_EQ(save_delete_file(s, "/d/f"), R_FS_TARGET_LOCKED);
    CHECK_EQ(save_rename(s, "/d", "/e", 1), R_FS_TARGET_LOCKED);   // holds an open file
    CHECK_EQ(save_commit(s), R_FS_WRITE_MODE_FILE_NOT_CLOSED);
    CHECK_EQ(save_file_set_size(w, 6), 0);
    CHECK_EQ(save_file_size(r, &size), 0);
    CHECK_EQ(size, 6);
    save_file_close(w);
    save_file_close(r);
    CHECK_EQ(save_file_open(s, "/d/f", SAVE_OPEN_WRITE | SAVE_OPEN_APPEND, &w), 0);
    CHECK_EQ(save_file_write(w, 6, "gh", 2, 0), 0);   // append mode: grows
    save_file_close(w);
    CHECK_EQ(save_create_dir(s, "/d/sub"), 0);
    CHECK_EQ(save_delete_dir(s, "/d", 0), R_FS_DIRECTORY_NOT_EMPTY);
    CHECK_EQ(save_rename(s, "/d/f", "/d/sub", 0), R_FS_PATH_ALREADY_EXISTS);
    CHECK_EQ(save_rename(s, "/d/f", "/g", 0), 0);
    CHECK_EQ(save_rename(s, "/g", "/h", 1), R_FS_PATH_NOT_FOUND);   // a file, renamed as a folder
    SaveEntry *e = NULL;
    int64_t n = 0;
    CHECK_EQ(save_list(s, "/", 3, &e, &n), 0);   // sorted by name
    CHECK_EQ(n, 2);
    if (n == 2) {
        CHECK(!strcmp(e[0].name, "d") && e[0].type == 0);
        CHECK(!strcmp(e[1].name, "g") && e[1].type == 1 && e[1].size == 8);
    }
    free(e);
    CHECK_EQ(save_list(s, "/", 1, &e, &n), 0);   // folders only
    CHECK_EQ(n, 1);
    free(e);
    CHECK_EQ(save_clean_dir(s, "/d"), 0);
    CHECK_EQ(save_delete_dir(s, "/d", 0), 0);
    CHECK_EQ(save_delete_dir(s, "/", 1), R_FS_PATH_NOT_FOUND);
}

// The journal: what is not committed is gone when the save closes; a commit survives; a crash's leftovers go
static void t_save_store(Cpu *c) {
    (void)c;
    char dir[1100], stray[1200];
    CHECK(st_folder("save-store", dir, sizeof dir));
    SaveFs *s = NULL, *again = NULL;
    CHECK_EQ(save_open(dir, &s), 0);
    if (!s) return;
    CHECK_EQ(save_open(dir, &again), R_FS_TARGET_LOCKED);   // mounted once
    int taken = 0;
    snprintf(stray, sizeof stray, "%s.lock", dir);   // another process: refused while this one has the save open
    CHECK(!plat_file_lock(stray, &taken));
    CHECK_EQ(taken, 1);
    save_files(s);
    CHECK_EQ(save_commit(s), 0);
    CHECK_EQ(save_create_file(s, "/uncommitted", 1), 0);
    save_close(s);
    // a crash's leftovers beside the commit: an old commit, a half-written `current`
    snprintf(stray, sizeof stray, "%s/c0", dir);
    CHECK(plat_dir_create(stray));
    snprintf(stray, sizeof stray, "%s/current.tmp", dir);
    CHECK(plat_file_write(stray, "c9", 2));
    CHECK_EQ(save_open(dir, &s), 0);
    if (!s) return;
    uint32_t type;
    CHECK_EQ(save_entry_type(s, "/g", &type), 0);
    CHECK_EQ(save_entry_type(s, "/uncommitted", &type), R_FS_PATH_NOT_FOUND);
    CHECK_EQ(plat_path_kind(stray), 0);
    snprintf(stray, sizeof stray, "%s/c0", dir);
    CHECK_EQ(plat_path_kind(stray), 0);
    CHECK_EQ(entries(dir), 3);   // current, c1, working
    SaveFile *f;
    uint8_t buf[8];
    uint64_t got = 0;
    CHECK_EQ(save_file_open(s, "/g", SAVE_OPEN_READ, &f), 0);
    CHECK_EQ(save_file_read(f, 0, buf, 8, &got), 0);
    CHECK_EQ(got, 8);
    CHECK(!memcmp(buf, "ab\0\0\0\0gh", 8));
    save_file_close(f);
    CHECK_EQ(save_delete_file(s, "/g"), 0);
    CHECK_EQ(save_commit(s), 0);
    save_close(s);
    CHECK_EQ(save_open(dir, &s), 0);
    CHECK_EQ(save_entry_type(s, "/g", &type), R_FS_PATH_NOT_FOUND);
    save_close(s);
    // and this one is refused while another has it, with nothing of the save touched
    snprintf(stray, sizeof stray, "%s.lock", dir);
    PlatFile *other = plat_file_lock(stray, &taken);
    CHECK(other != NULL);
    CHECK_EQ(save_open(dir, &s), SAVE_IN_USE);
    CHECK(s == NULL);
    plat_file_close(other);
    CHECK_EQ(save_open(dir, &s), 0);
    save_close(s);
}

// A missing or damaged pointer must not make a populated save look new.
static void t_save_reopen(Cpu *c) {
    (void)c;
    char dir[1100], marker[1200], data[1200], backup[1200], work[1200];
    CHECK(st_folder("save-reopen", dir, sizeof dir));
    SaveFs *s = NULL;
    CHECK_EQ(save_open(dir, &s), 0);
    if (!s) return;
    CHECK_EQ(save_create_file(s, "/keep", 4), 0);
    CHECK_EQ(save_commit(s), 0);
    save_close(s);
    snprintf(marker, sizeof marker, "%s/current", dir);
    snprintf(data, sizeof data, "%s/c1/keep", dir);
    snprintf(backup, sizeof backup, "%s/c1.backup", dir);
    snprintf(work, sizeof work, "%s/working/keep", dir);
    CHECK(plat_dir_create(backup));
    const char *bad[] = {"c1junk", "c01", "c+1", "c4294967297", "c2", "c", ""};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        CHECK(plat_file_write(marker, bad[i], strlen(bad[i])));
        uint32_t result = save_open(dir, &s);
        CHECK_EQ(result, R_FS_TARGET_NOT_FOUND);
        if (!result) {
            save_close(s);
            return;
        }
        CHECK_EQ(plat_path_kind(data), 1);
        CHECK_EQ(plat_path_kind(work), 1);
    }
    CHECK(plat_file_write(marker, "c1\0", 3));
    CHECK_EQ(save_open(dir, &s), R_FS_TARGET_NOT_FOUND);
    CHECK(plat_file_delete(marker));
    CHECK_EQ(save_open(dir, &s), R_FS_TARGET_NOT_FOUND);
    CHECK_EQ(plat_path_kind(marker), 0);
    CHECK(plat_dir_create(marker));
    CHECK_EQ(save_open(dir, &s), R_FS_TARGET_NOT_FOUND);
    CHECK(plat_dir_delete(marker));
    CHECK(plat_file_write(marker, "c1", 2));
    CHECK_EQ(save_open(dir, &s), 0);
    CHECK_EQ(plat_path_kind(data), 1);
    CHECK_EQ(plat_path_kind(work), 1);
    CHECK_EQ(plat_path_kind(backup), 2);
    save_close(s);
}

// ---- fsp-srv over IPC objects
static IpcRequest path_request(const char *path, const void *in, uint32_t in_size) {
    IpcRequest rq = {0};
    uint64_t g = st_alloc(0x1000);
    strcpy((char *)(uintptr_t)g, path);
    rq.x[0] = (IpcBuf){g, strlen(path) + 1};
    rq.nx = 1;
    rq.in = in;
    rq.in_size = in_size;
    return rq;
}

static IpcObject *open_save(const uint8_t uid[16], uint8_t space, uint32_t *result) {
    IpcObject *fsp = ipc_service_open("fsp-srv");
    uint8_t in[0x48] = {0};
    in[0] = space;
    memcpy(in + 8 + 8, uid, 16);   // SaveDataAttribute: program id 0 (the caller's), the UserId
    in[8 + 0x20] = 1;              // type Account
    IpcRequest rq = {.in = in, .in_size = sizeof in};
    IpcResponse rs;
    *result = st_call(fsp, 51, &rq, &rs);
    ipc_object_unref(fsp);
    return rs.nobjects ? rs.objects[0] : NULL;
}

static void fsp_file(IpcObject *fs) {
    int64_t size = 16;
    uint8_t in[16] = {0};
    memcpy(in + 8, &size, 8);
    IpcRequest rq = path_request("/a.bin", in, sizeof in);
    IpcResponse rs;
    CHECK_EQ(st_call(fs, 0, &rq, &rs), 0);   // CreateFile(option, size, path)
    CHECK_EQ(st_call(fs, 0, &rq, &rs), R_FS_PATH_ALREADY_EXISTS);
    uint32_t mode = SAVE_OPEN_READ | SAVE_OPEN_WRITE;
    rq = path_request("/a.bin", &mode, 4);
    CHECK_EQ(st_call(fs, 8, &rq, &rs), 0);   // OpenFile
    IpcObject *file = rs.nobjects ? rs.objects[0] : NULL;
    if (!file) return;
    uint8_t args[24] = {0};
    int64_t off = 2, n = 3;
    memcpy(args + 8, &off, 8);
    memcpy(args + 16, &n, 8);
    uint64_t g = st_alloc(0x1000);
    memcpy((void *)(uintptr_t)g, "xyz", 3);
    IpcRequest w = {.in = args, .in_size = sizeof args, .a = {{g, 3}}, .na = 1};
    CHECK_EQ(st_call(file, 1, &w, &rs), 0);   // Write(option, offset, size, A buffer)
    IpcRequest r = {.in = args, .in_size = sizeof args, .b = {{g + 0x100, 3}}, .nb = 1};
    CHECK_EQ(st_call(file, 0, &r, &rs), 0);   // Read(option, offset, size, B buffer) -> bytes read
    uint64_t got = 0;
    memcpy(&got, rs.out, 8);
    CHECK_EQ(got, 3);
    CHECK(!memcmp((void *)(uintptr_t)(g + 0x100), "xyz", 3));
    CHECK_EQ(st_call(file, 4, &r, &rs), 0);   // GetSize
    memcpy(&got, rs.out, 8);
    CHECK_EQ(got, 16);
    CHECK_EQ(st_call(fs, 10, &r, &rs), R_FS_WRITE_MODE_FILE_NOT_CLOSED);   // Commit with a write-mode file open
    ipc_object_unref(file);                                                  // closes it
    CHECK_EQ(st_call(fs, 10, &r, &rs), 0);
}

static void fsp_dir(IpcObject *fs) {
    uint32_t mode = 3;
    IpcRequest rq = path_request("/", &mode, 4);
    IpcResponse rs;
    CHECK_EQ(st_call(fs, 9, &rq, &rs), 0);   // OpenDirectory(mode, path)
    IpcObject *d = rs.nobjects ? rs.objects[0] : NULL;
    if (!d) return;
    CHECK_EQ(st_call(d, 1, &rq, &rs), 0);    // GetEntryCount
    CHECK_EQ(rs.out[0], 1);
    uint64_t g = st_alloc(0x1000);
    IpcRequest r = {.b = {{g, 2 * 0x310}}, .nb = 1};
    CHECK_EQ(st_call(d, 0, &r, &rs), 0);     // Read: the entries that fit, then 0
    CHECK_EQ(rs.out[0], 1);
    const uint8_t *e = (const uint8_t *)(uintptr_t)g;
    CHECK(!strcmp((const char *)e, "a.bin"));
    CHECK_EQ(e[0x304], 1);
    CHECK_EQ(e[0x308], 16);
    CHECK_EQ(st_call(d, 0, &r, &rs), 0);
    CHECK_EQ(rs.out[0], 0);
    ipc_object_unref(d);
    rq = path_request("a.bin", &mode, 4);
    CHECK_EQ(st_call(fs, 9, &rq, &rs), R_FS_INVALID_PATH_FORMAT);
}

static void t_fsp_save(Cpu *c) {
    (void)c;
    const uint8_t *uid = account_user()->uid;
    uint8_t nobody[16] = {1};
    uint32_t r;
    CHECK(open_save(uid, 0, &r) == NULL);   // the System space: not the application's
    CHECK_EQ(r, R_FS_INVALID_SAVE_DATA_SPACE_ID);
    CHECK(open_save(nobody, 1, &r) == NULL);
    CHECK_EQ(r, R_FS_TARGET_NOT_FOUND);
    IpcObject *fs = open_save(uid, 1, &r);
    CHECK_EQ(r, 0);
    if (!fs) return;
    CHECK(open_save(uid, 1, &r) == NULL);   // mounted once
    CHECK_EQ(r, R_FS_TARGET_LOCKED);
    // the pointer buffer holds RenameFile's two paths (2 x 0x310), or the SDK's fs client refuses with 2011-0141
    IpcObject *fsp = ipc_service_open("fsp-srv");
    CHECK(fsp->iface->pointer_buffer_size >= 0x620);
    CHECK(fs->iface->pointer_buffer_size >= 0x620);
    ipc_object_unref(fsp);
    fsp_file(fs);
    fsp_dir(fs);
    ipc_object_unref(fs);
    fs = open_save(uid, 1, &r);   // again after the close: the commit is there
    CHECK_EQ(r, 0);
    if (!fs) return;
    uint32_t mode = SAVE_OPEN_READ;
    IpcRequest rq = path_request("/a.bin", &mode, 4);
    IpcResponse rs;
    CHECK_EQ(st_call(fs, 7, &rq, &rs), 0);   // GetEntryType: a file
    CHECK_EQ(rs.out[0], 1);
    ipc_object_unref(fs);
    char dir[1300], hex[33];
    for (int i = 0; i < 16; i++) snprintf(hex + 2 * i, 3, "%02x", uid[i]);
    snprintf(dir, sizeof dir, "%s/%016llX/account-%s/current", cfg_str("save-dir"),
             (unsigned long long)kern_process()->program_id, hex);
    CHECK_EQ(plat_path_kind(dir), 1);   // where the host keeps it
}

// ---- closing the window waits for a commit under way (window.md#closing): none answers at once; one held, the wait
// gives up after its time; released from another thread, the wait ends then; a real commit leaves none under way
static void release_later(void *arg) {
    (void)arg;
    plat_sleep_ns(100000000ull);
    save_commit_hold(-1);
}

static void t_commit_wait(Cpu *c) {
    (void)c;
    CHECK_EQ(save_commit_wait(0), 1);
    save_commit_hold(1);
    uint64_t t0 = plat_now_ns();
    CHECK_EQ(save_commit_wait(50000000ull), 0);
    CHECK(plat_now_ns() - t0 >= 50000000ull);
    PlatThread *t = plat_thread_start(release_later, NULL, 0, "release-later");
    CHECK(t != NULL);
    if (!t) save_commit_hold(-1);
    t0 = plat_now_ns();
    CHECK_EQ(save_commit_wait(3000000000ull), t ? 2 : 1);
    uint64_t took = plat_now_ns() - t0;
    CHECK(took < 2000000000ull);
    if (t) plat_thread_join(t);
    char dir[1100];
    CHECK(st_folder("save-commit-wait", dir, sizeof dir));
    SaveFs *s = NULL;
    CHECK_EQ(save_open(dir, &s), 0);
    if (s) {
        CHECK_EQ(save_commit(s), 0);
        save_close(s);
    }
    CHECK_EQ(save_commit_wait(0), 1);
}

// ---- backups (saves.md#backups): one copy per run that changed the save, none of an empty or unchanged one, the
// player's own folders kept, the oldest ones deleted past the limit
static void put(SaveFs *s, const char *text) {
    SaveFile *f = NULL;
    uint32_t type;
    if (save_entry_type(s, "/a.bin", &type)) CHECK_EQ(save_create_file(s, "/a.bin", 4), 0);
    CHECK_EQ(save_file_open(s, "/a.bin", SAVE_OPEN_WRITE, &f), 0);
    if (!f) return;
    CHECK_EQ(save_file_write(f, 0, text, 4, 1), 0);
    save_file_close(f);
    CHECK_EQ(save_commit(s), 0);
}

static int newest_cb(void *ctx, const char *name, int is_dir, uint64_t size) {
    (void)size;
    char *best = ctx;
    if (is_dir && name[0] == '2' && strcmp(name, best) > 0) snprintf(best, 64, "%s", name);
    return 1;
}

static int newest_is(const char *dir, const char *text) {
    char name[64] = "", p[1400];
    plat_dir_list(dir, newest_cb, name);
    snprintf(p, sizeof p, "%s/%s/a.bin", dir, name);
    uint64_t n = 0;
    char *t = (char *)plat_file_read(p, &n);
    int same = t && n == 4 && !memcmp(t, text, 4);
    free(t);
    return same;
}

typedef struct { const char *dir, *text; int found; } Holds;
static int holds_cb(void *ctx, const char *name, int is_dir, uint64_t size) {
    (void)size;
    Holds *h = ctx;
    char p[1400];
    snprintf(p, sizeof p, "%s/%s/a.bin", h->dir, name);
    uint64_t n = 0;
    char *t = is_dir && name[0] == '2' ? (char *)plat_file_read(p, &n) : NULL;
    h->found |= t && n == 4 && !memcmp(t, h->text, 4);
    free(t);
    return 1;
}
static int holds(const char *dir, const char *text) {
    Holds h = {dir, text, 0};
    plat_dir_list(dir, holds_cb, &h);
    return h.found;
}

// The host refuses the commit (`current` cannot be replaced: a full folder has its name): the game gets the console's
// "no space", the player is told once, the last commit stays, and the next commit that can be made has everything.
static int g_told;
static void told(const char *dir) { g_told += dir[0] != 0; }
static void t_unwritten(Cpu *c) {
    (void)c;
    char dir[1100], cur[1200], in[1300];
    CHECK(st_folder("save-unwritten", dir, sizeof dir));
    SaveFs *s = NULL;
    save_watch_failure(told);
    CHECK_EQ(save_open(dir, &s), 0);
    if (!s) return;
    put(s, "one1");
    snprintf(cur, sizeof cur, "%s/current", dir), snprintf(in, sizeof in, "%s/x", cur);
    CHECK(plat_file_delete(cur) && plat_dir_create(cur) && plat_file_write(in, "x", 1));
    SaveFile *f = NULL;
    CHECK_EQ(save_file_open(s, "/a.bin", SAVE_OPEN_WRITE, &f), 0);
    CHECK_EQ(save_file_write(f, 0, "two2", 4, 1), 0);
    save_file_close(f);
    CHECK_EQ(save_commit(s), R_FS_USABLE_SPACE_NOT_ENOUGH);
    CHECK_EQ(save_commit(s), R_FS_USABLE_SPACE_NOT_ENOUGH);
    CHECK_EQ(g_told, 1);
    snprintf(in, sizeof in, "%s/c1", dir);
    CHECK_EQ(plat_path_kind(in), 2);
    CHECK(host_tree_remove(cur));
    CHECK_EQ(save_commit(s), 0);
    save_close(s);
    CHECK_EQ(save_open(dir, &s), 0);
    char got[4] = "";
    uint64_t n = 0;
    CHECK_EQ(save_file_open(s, "/a.bin", SAVE_OPEN_READ, &f), 0);
    CHECK_EQ(save_file_read(f, 0, got, 4, &n), 0);
    CHECK(n == 4 && !memcmp(got, "two2", 4));
    save_file_close(f);
    save_close(s);
    save_watch_failure(NULL);
}

static void t_backups(Cpu *c) {
    (void)c;
    char dir[1100], keep[1200], own[1300];
    CHECK(st_folder("save-backups", dir, sizeof dir));
    snprintf(keep, sizeof keep, "%s/keep", dir);
    snprintf(own, sizeof own, "%s/keep/my copy", dir);
    snprintf(dir + strlen(dir), sizeof dir - strlen(dir), "/save");
    SaveFs *s = NULL;
    CHECK_EQ(save_open(dir, &s), 0);
    if (!s) return;
    save_keep_backups(s, keep);
    CHECK_EQ(plat_path_kind(keep), 0);   // an empty save: nothing to keep
    put(s, "one1");
    CHECK_EQ(entries(keep), 1);
    put(s, "two2");                      // the same run: its copy is replaced
    CHECK_EQ(entries(keep), 1);
    CHECK(newest_is(keep, "two2"));
    CHECK(plat_dir_create(own));
    for (int i = 0; i < SAVE_BACKUPS + 3; i++) {
        char text[8];
        snprintf(text, sizeof text, "r%03d", i);
        save_close(s), s = NULL;
        CHECK_EQ(save_open(dir, &s), 0);
        if (!s) return;
        save_keep_backups(s, keep);      // as the last run left it: no copy more
        if (!i) CHECK_EQ(entries(keep), 2);
        plat_sleep_ns(110000000ull);     // names go by the second; ten of them share at most "-2" to "-9"
        put(s, text);
    }
    CHECK_EQ(entries(keep), SAVE_BACKUPS + 1);
    CHECK_EQ(plat_path_kind(own), 2);
    save_close(s), s = NULL;             // the refusal is a run's first read, before it saves anything
    CHECK_EQ(save_open(dir, &s), 0);
    if (!s) return;
    save_keep_backups(s, keep);
    plat_sleep_ns(1100000000ull);        // its name is a later second
    // the game does not take the save it read: that state is kept under a name the limit does not count, once
    char where[1400], again[1400];
    CHECK(save_keep_unreadable(where, sizeof where) && strstr(where, "/keep/unreadable-"));
    CHECK_EQ(entries(keep), SAVE_BACKUPS + 2);
    CHECK(save_keep_unreadable(again, sizeof again) && !strcmp(where, again));
    CHECK_EQ(entries(keep), SAVE_BACKUPS + 2);
    put(s, "next");                      // the game writes its new one: another state, another copy
    CHECK_EQ(plat_path_kind(where), 2);
    CHECK(save_keep_unreadable(again, sizeof again) && strcmp(where, again));
    // the last state before the refused one outlives the limit; the one before it does not
    CHECK(holds(keep, "r011") && holds(keep, "r010"));
    for (int i = 0; i < SAVE_BACKUPS + 2; i++) {
        char text[8];
        snprintf(text, sizeof text, "n%03d", i);
        save_close(s), s = NULL;
        CHECK_EQ(save_open(dir, &s), 0);
        if (!s) return;
        save_keep_backups(s, keep);
        plat_sleep_ns(110000000ull);
        put(s, text);
    }
    CHECK(holds(keep, "r011"));
    CHECK(!holds(keep, "r010"));
    CHECK(holds(keep, "n011"));
    save_close(s);
    CHECK(!save_keep_unreadable(where, sizeof where));   // no save open
    // without a folder for copies: beside the save
    CHECK_EQ(save_open(dir, &s), 0);
    if (!s) return;
    CHECK(save_keep_unreadable(where, sizeof where) && strstr(where, "/save.unreadable/unreadable-"));
    save_close(s);
}

#ifdef _WIN32
// A leftover the host will not delete (a file open without FILE_SHARE_DELETE, as fopen's are) is worked beside, never
// mixed with the save's own files, and goes once it can.
static void t_save_leftover(Cpu *c) {
    (void)c;
    char dir[1100], path[1200];
    CHECK(st_folder("save-leftover", dir, sizeof dir));
    SaveFs *s = NULL;
    CHECK_EQ(save_open(dir, &s), 0);
    if (!s) return;
    CHECK_EQ(save_create_file(s, "/keep", 4), 0);
    CHECK_EQ(save_commit(s), 0);
    CHECK_EQ(save_create_file(s, "/dropped", 4), 0);
    save_close(s);
    snprintf(path, sizeof path, "%s/working/dropped", dir);
    FILE *held = fopen(path, "rb");
    snprintf(path, sizeof path, "%s/c2", dir);
    CHECK(held && plat_dir_create(path));
    char mine[1200];
    snprintf(mine, sizeof mine, "%s/working copy", dir);
    CHECK(plat_dir_create(mine));
    snprintf(path, sizeof path, "%s/c2/stale", dir);
    CHECK(plat_file_write(path, "x", 1));
    FILE *stale = fopen(path, "rb");
    CHECK_EQ(save_open(dir, &s), 0);
    if (s) {
        uint32_t type = 0;
        CHECK_EQ(save_entry_type(s, "/keep", &type), 0);
        CHECK(save_entry_type(s, "/dropped", &type) != 0);
        CHECK_EQ(save_create_file(s, "/new", 4), 0);
        CHECK_EQ(save_commit(s), 0);
        save_close(s);
    }
    snprintf(path, sizeof path, "%s/c3/new", dir);   // past the c2 that would not go
    CHECK_EQ(plat_path_kind(path), 1);
    snprintf(path, sizeof path, "%s/c3/stale", dir);
    CHECK_EQ(plat_path_kind(path), 0);
    if (held) fclose(held);
    if (stale) fclose(stale);
    CHECK_EQ(save_open(dir, &s), 0);
    save_close(s);
    CHECK_EQ(plat_path_kind(mine), 2);   // a player's own folder is left alone
    CHECK_EQ(entries(dir), 4);           // current, c3, working and it
}
#endif

const SelfTest st_saves[] = {
#ifdef _WIN32
    {"saves-leftover", NULL, t_save_leftover},
#endif
    {"saves-backups", NULL, t_backups},
    {"saves-unwritten", NULL, t_unwritten},
    {"saves-platform-files", NULL, t_plat_files},
    {"saves-paths", NULL, t_save_paths},
    {"saves-store", NULL, t_save_store},
    {"saves-reopen", NULL, t_save_reopen},
    {"saves-commit-wait", NULL, t_commit_wait},
    {"saves-fsp-srv", NULL, t_fsp_save},
    {NULL, NULL, NULL},
};
