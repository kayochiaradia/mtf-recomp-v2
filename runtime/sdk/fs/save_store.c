// The save data store: a save is a host folder holding its last commit (c<N>/, named by the file `current`) and the
// working copy the game changes (working/). Commit copies the working copy to c<N+1>/ with every file flushed, then
// replaces `current` atomically, then removes c<N>/: a run interrupted at any point leaves one whole commit.
// doc: docs/dev/reference/saves.md#the-store-on-the-host
//
// Written for mtf-recomp-v2. The behaviour follows the console's save file systems as switchbrew's "Filesystem
// services" and the nn::fs results (Atmosphère's fs_results.hpp, GPL-2, values only) describe them: journaled until
// Commit, a write-mode file open blocks Commit, an open file cannot be deleted or renamed.
#include "save_store.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/log.h"
#include "dispatch.h"
#include "host_tree.h"
#include "platform/platform.h"
#include "save_backup.h"

#define HOST_PATH (1100 + sizeof "/working-9" + SAVE_PATH_MAX)

struct SaveFile {
    SaveFs *s;
    PlatFile *f;
    int mode, failed;   // failed: the host refused a write to it
    char path[SAVE_PATH_MAX + 1];
    SaveFile *next;
};

struct SaveFs {
    PlatMutex lock;
    char dir[1100];
    char work[12];     // the working copy's folder: "working", or "working-<n>" beside one that cannot be deleted
    unsigned commit;   // N of c<N>, the last commit
    char backup[1100], session[32];   // where its copies go ("" for none), and the name of this run's
    int backup_failed, unwritten;   // unwritten: the player was told that the host refuses writes
    PlatFile *held;    // <dir>.lock, this process's alone while the save is open (NULL: the host would not give one)
    SaveFile *open;    // the files open now
    SaveFs *next;      // the saves open now
};

static SaveFs *g_open;
static void (*g_tell)(const char *dir);
static PlatMutex g_open_lock = PLAT_MUTEX_INIT;

// ---- host folders
static void host(const SaveFs *s, const char *path, char *out) {
    snprintf(out, HOST_PATH, "%s/%s%s", s->dir, s->work, path);
}

void save_watch_failure(void (*tell)(const char *dir)) { g_tell = tell; }

// What the host would not do for the game. doc: docs/dev/reference/saves.md#a-save-that-cannot-be-written
static uint32_t refused(SaveFs *s, const char *what, const char *path) {
    rt_say("save: cannot %s %s in %s on the host (disk full, or no permission?): the game goes on, not saved", what, path,
           s->dir);
    if (!__atomic_exchange_n(&s->unwritten, 1, __ATOMIC_ACQ_REL) && g_tell) g_tell(s->dir);
    return R_FS_USABLE_SPACE_NOT_ENOUGH;
}

// ---- the save
// Only names written by commit() are journal entries. Check all bytes, including any embedded NUL.
// doc: docs/dev/reference/saves.md#the-store-on-the-host
static int commit_number(const char *t, size_t n, unsigned *out) {
    if (n < 2 || n > 11 || t[0] != 'c' || (n > 2 && t[1] == '0')) return 0;
    uint64_t v = 0;
    for (size_t i = 1; i < n; i++) {
        if (t[i] < '0' || t[i] > '9') return 0;
        v = v * 10 + (t[i] - '0');
    }
    if (v > UINT32_MAX) return 0;
    *out = (unsigned)v;
    return 1;
}

// Only the names make_working() writes: a player's own "working copy" beside them is not ours to delete.
static int working_name(const char *n) {
    return !strcmp(n, "working") || (!strncmp(n, "working-", 8) && n[8] >= '1' && n[8] <= '9' && !n[9]);
}

// What another run left behind goes; what the host will not delete stays, since nothing reads it.
static int sweep_entry(void *ctx, const char *name, int is_dir, uint64_t size) {
    (void)size;
    const SaveFs *s = ctx;
    char p[HOST_PATH];
    unsigned id;
    int old = is_dir ? commit_number(name, strlen(name), &id) && id != s->commit : !strcmp(name, "current.tmp");
    if (is_dir && working_name(name) && strcmp(name, s->work)) old = 1;
    if (!old) return 1;
    snprintf(p, sizeof p, "%s/%s", s->dir, name);
    if (!(is_dir ? host_tree_remove(p) : plat_file_delete(p)))
        rt_log("save: %s is left over and cannot be deleted: it stays there, unused", p);
    return 1;
}

// The working copy, made again from the last commit. The one an earlier run left can refuse to go (made while the game
// ran as administrator, or held by an antivirus): this run then works beside it. The idea is mkw-recomp's (MIT, a6859ab).
// doc: docs/dev/reference/saves.md#the-store-on-the-host
static int make_working(SaveFs *s, const char *from) {
    char work[HOST_PATH];
    for (int i = 0; i < 10; i++) {
        if (i) snprintf(s->work, sizeof s->work, "working-%d", i);
        else snprintf(s->work, sizeof s->work, "working");
        host(s, "", work);
        if (!plat_path_kind(work) || host_tree_remove(work)) return host_tree_copy(from, work);
    }
    return 0;
}

// An interrupted first open can only leave c0 and the temporary marker.
static int first_entry(void *ctx, const char *name, int is_dir, uint64_t size) {
    (void)size;
    int *ok = ctx;
    *ok = !strcmp(name, is_dir ? "c0" : "current.tmp");
    return *ok;
}

static int read_current(SaveFs *s) {
    char p[HOST_PATH];
    snprintf(p, sizeof p, "%s/current", s->dir);
    PlatFile *f = plat_file_open(p);
    if (!f) {
        int fresh = 1;
        if (plat_dir_list(s->dir, first_entry, &fresh) < 0 || !fresh) return 0;
        snprintf(p, sizeof p, "%s/c0", s->dir);
        s->commit = 0;
        if (plat_path_kind(p) != 2 && !plat_dir_create(p)) return 0;
        snprintf(p, sizeof p, "%s/current", s->dir);
        return plat_file_replace(p, "c0", 2);
    }
    char t[11];
    int64_t n = plat_file_size(f);
    int ok = n >= 2 && n <= (int64_t)sizeof t && plat_file_pread(f, t, (uint64_t)n, 0) == n &&
             commit_number(t, (size_t)n, &s->commit);
    plat_file_close(f);
    return ok;
}

// The lock that keeps a second copy of the game off the save. One that is closing (the game started again at once)
// lets go within the wait. A folder where no lock can be made is no reason to refuse the save. 0: another has it.
// doc: docs/dev/reference/saves.md#one-game-at-a-time
static int hold(SaveFs *s) {
    char lock[HOST_PATH];
    snprintf(lock, sizeof lock, "%s.lock", s->dir);
    int taken = 0;
    for (int i = 0; i < 30; i++) {
        s->held = plat_file_lock(lock, &taken);
        if (s->held || !taken) return 1;
        plat_sleep_ns(100000000);
    }
    return 0;
}

uint32_t save_open(const char *dir, SaveFs **out) {
    *out = NULL;
    if (strlen(dir) >= sizeof ((SaveFs *)0)->dir) return R_FS_TOO_LONG_PATH;
    plat_mutex_lock(&g_open_lock);
    for (SaveFs *o = g_open; o; o = o->next) {
        if (!strcmp(o->dir, dir)) {
            plat_mutex_unlock(&g_open_lock);
            return R_FS_TARGET_LOCKED;
        }
    }
    SaveFs *s = calloc(1, sizeof *s);
    if (!s) rt_fatal("save: out of host memory");
    snprintf(s->dir, sizeof s->dir, "%s", dir);
    char cur[HOST_PATH];
    int ok = plat_mkdir_p(dir);
    if (ok && !hold(s)) {
        free(s);
        plat_mutex_unlock(&g_open_lock);
        return SAVE_IN_USE;
    }
    ok = ok && read_current(s);
    snprintf(cur, sizeof cur, "%s/c%u", dir, s->commit);
    if (ok) ok = plat_path_kind(cur) == 2;
    if (ok) ok = make_working(s, cur) && plat_dir_list(dir, sweep_entry, s) >= 0;
    if (!ok) {
        plat_file_close(s->held);
        free(s);
        plat_mutex_unlock(&g_open_lock);
        return R_FS_TARGET_NOT_FOUND;
    }
    s->next = g_open;
    g_open = s;
    plat_mutex_unlock(&g_open_lock);
    rt_log("save: %s open at commit %u", dir, s->commit);
    *out = s;
    return 0;
}

// A copy that cannot be made never stops the game: the save itself is safe. Said once.
static void back_up(SaveFs *s, const char *commit) {
    if (!*s->backup || save_backup(s->backup, commit, s->session) || s->backup_failed) return;
    s->backup_failed = 1;
    rt_say("save: no backup could be written to %s (disk full, or no permission?); the save itself is fine", s->backup);
}

// doc: docs/dev/reference/saves.md#backups
void save_keep_backups(SaveFs *s, const char *dir) {
    char cur[HOST_PATH];
    plat_mutex_lock(&s->lock);
    snprintf(s->backup, sizeof s->backup, "%s", strlen(dir) < sizeof s->backup ? dir : "");
    snprintf(cur, sizeof cur, "%s/c%u", s->dir, s->commit);
    back_up(s, cur);
    s->session[0] = 0;   // the state the run began with keeps its own copy
    plat_mutex_unlock(&s->lock);
}

// doc: docs/dev/reference/saves.md#a-save-the-game-cannot-read
int save_keep_unreadable(char *where, size_t cap) {
    char cur[HOST_PATH], dir[HOST_PATH];
    int kept = 0;
    where[0] = 0;
    plat_mutex_lock(&g_open_lock);
    SaveFs *s = g_open;   // the game mounts one save, its user's
    if (s) {
        plat_mutex_lock(&s->lock);
        snprintf(cur, sizeof cur, "%s/c%u", s->dir, s->commit);
        if (*s->backup) snprintf(dir, sizeof dir, "%s", s->backup);
        else snprintf(dir, sizeof dir, "%s.unreadable", s->dir);
        kept = save_keep_aside(dir, cur, where, cap);
        plat_mutex_unlock(&s->lock);
    }
    plat_mutex_unlock(&g_open_lock);
    return kept;
}

void save_close(SaveFs *s) {
    if (!s) return;
    while (s->open) save_file_close(s->open);
    plat_mutex_lock(&g_open_lock);
    for (SaveFs **p = &g_open; *p; p = &(*p)->next) {
        if (*p == s) {
            *p = s->next;
            break;
        }
    }
    plat_mutex_unlock(&g_open_lock);
    plat_file_close(s->held);
    free(s);
}

static uint32_t commit(SaveFs *s) {
    plat_mutex_lock(&s->lock);
    for (SaveFile *f = s->open; f; f = f->next) {
        if ((f->mode & SAVE_OPEN_WRITE) && !f->failed) {
            plat_mutex_unlock(&s->lock);
            return R_FS_WRITE_MODE_FILE_NOT_CLOSED;
        }
    }
    char work[HOST_PATH], next[HOST_PATH], old[HOST_PATH], cur[HOST_PATH], name[16];
    host(s, "", work);
    unsigned id = s->commit + 1;   // past a folder of that name that will not go: its files must not join the save's
    int ok = 0;
    for (; !ok && id - s->commit < 10; id += !ok) {
        snprintf(next, sizeof next, "%s/c%u", s->dir, id);
        ok = !plat_path_kind(next) || host_tree_remove(next);
    }
    snprintf(old, sizeof old, "%s/c%u", s->dir, s->commit);
    snprintf(cur, sizeof cur, "%s/current", s->dir);
    snprintf(name, sizeof name, "c%u", id);
    ok = ok && host_tree_copy(work, next) && plat_file_replace(cur, name, strlen(name));
    if (ok) {
        s->commit = id;
        host_tree_remove(old);   // the new commit is durable: a leftover here is swept at the next open
        back_up(s, next);
    }
    plat_mutex_unlock(&s->lock);
    if (!ok) return refused(s, "write the commit", name);   // the last one is whole; the working copy keeps the changes
    __atomic_store_n(&s->unwritten, 0, __ATOMIC_RELEASE);
    rt_log("save: %s committed (%s)", s->dir, name);
    return 0;
}

static int g_committing;   // commits under way, every save's (closing the window waits for them)

void save_commit_hold(int delta) { __atomic_add_fetch(&g_committing, delta, __ATOMIC_ACQ_REL); }

uint32_t save_commit(SaveFs *s) {
    save_commit_hold(1);
    uint32_t r = commit(s);
    save_commit_hold(-1);
    return r;
}

// doc: docs/dev/reference/window.md#closing
int save_commit_wait(uint64_t ns) {
    if (!__atomic_load_n(&g_committing, __ATOMIC_ACQUIRE)) return 1;
    uint64_t until = plat_now_ns() + ns;
    while (__atomic_load_n(&g_committing, __ATOMIC_ACQUIRE)) {
        if (plat_now_ns() >= until) return 0;
        plat_sleep_ns(2000000ull);
    }
    return 2;
}

uint32_t save_path_ok(const char *in, char *out) {
    size_t n = strnlen(in, SAVE_PATH_MAX + 1);
    if (n > SAVE_PATH_MAX) return R_FS_TOO_LONG_PATH;
    if (in[0] != '/') return R_FS_INVALID_PATH_FORMAT;
    for (size_t i = 0; i < n; i++)
        if (strchr(":*?<>|\\", in[i])) return R_FS_INVALID_CHARACTER;
    while (n > 1 && in[n - 1] == '/') n--;
    for (size_t i = 0; i < n;) {   // each part between '/'s: not empty, not "." or ".."
        size_t j = i + 1;
        while (j < n && in[j] != '/') j++;
        size_t len = j - i - 1;
        if (n > 1 && (len == 0 || (len == 1 && in[i + 1] == '.') || (len == 2 && in[i + 1] == '.' && in[i + 2] == '.')))
            return R_FS_NOT_NORMALIZED;
        i = j;
    }
    memcpy(out, in, n);
    out[n] = 0;
    return 0;
}

// An open file at path or under it (a folder's): the console refuses to delete or rename it
static int locked(const SaveFs *s, const char *path) {
    size_t n = strlen(path);
    for (const SaveFile *f = s->open; f; f = f->next)
        if (!strncmp(f->path, path, n) && (f->path[n] == 0 || f->path[n] == '/' || n == 1)) return 1;
    return 0;
}

// The parent of path exists as a folder
static int parent_ok(const SaveFs *s, const char *path) {
    char h[HOST_PATH];
    host(s, path, h);
    char *slash = strrchr(h, '/');
    *slash = 0;
    return plat_path_kind(h) == 2;
}

// The operations that change the tree run under the save's lock: the checks and the change are one step for the
// guest's threads (two creating one file: one succeeds, the other gets PathAlreadyExists, as on the console).
static uint32_t create_file(SaveFs *s, const char *path, uint64_t size) {
    char h[HOST_PATH];
    host(s, path, h);
    if (plat_path_kind(h)) return R_FS_PATH_ALREADY_EXISTS;
    if (!parent_ok(s, path)) return R_FS_PATH_NOT_FOUND;
    if (!plat_file_create(h, size)) return refused(s, "create", path);
    return 0;
}

static uint32_t delete_file(SaveFs *s, const char *path) {
    char h[HOST_PATH];
    host(s, path, h);
    if (plat_path_kind(h) != 1) return R_FS_PATH_NOT_FOUND;
    if (locked(s, path)) return R_FS_TARGET_LOCKED;
    if (!plat_file_delete(h)) return refused(s, "delete", path);
    return 0;
}

static uint32_t create_dir(SaveFs *s, const char *path) {
    char h[HOST_PATH];
    host(s, path, h);
    if (plat_path_kind(h)) return R_FS_PATH_ALREADY_EXISTS;
    if (!parent_ok(s, path)) return R_FS_PATH_NOT_FOUND;
    if (!plat_dir_create(h)) return refused(s, "create the folder", path);
    return 0;
}

static int count_entry(void *ctx, const char *name, int is_dir, uint64_t size) {
    (void)name;
    (void)is_dir;
    (void)size;
    ++*(int *)ctx;
    return 0;   // one is enough
}

static uint32_t delete_dir(SaveFs *s, const char *path, int recursive) {
    char h[HOST_PATH];
    host(s, path, h);
    if (plat_path_kind(h) != 2 || !strcmp(path, "/")) return R_FS_PATH_NOT_FOUND;   // the root stays (the SDK
                                                                                  // refuses it before asking)
    int any = 0;
    if (!recursive && plat_dir_list(h, count_entry, &any) > 0) return R_FS_DIRECTORY_NOT_EMPTY;
    if (locked(s, path)) return R_FS_TARGET_LOCKED;
    if (!host_tree_remove(h)) return refused(s, "delete the folder", path);
    return 0;
}

static uint32_t clean_dir(SaveFs *s, const char *path) {
    char h[HOST_PATH];
    host(s, path, h);
    if (plat_path_kind(h) != 2) return R_FS_PATH_NOT_FOUND;
    if (locked(s, path)) return R_FS_TARGET_LOCKED;
    if (!host_tree_clear(h)) return refused(s, "empty the folder", path);
    return 0;
}

static uint32_t rename_entry(SaveFs *s, const char *from, const char *to, int dir) {
    char a[HOST_PATH], b[HOST_PATH];
    host(s, from, a);
    host(s, to, b);
    if (plat_path_kind(a) != (dir ? 2 : 1)) return R_FS_PATH_NOT_FOUND;
    if (plat_path_kind(b)) return R_FS_PATH_ALREADY_EXISTS;
    if (!parent_ok(s, to)) return R_FS_PATH_NOT_FOUND;
    if (locked(s, from)) return R_FS_TARGET_LOCKED;
    if (!plat_rename(a, b)) return refused(s, "rename", from);
    return 0;
}

#define UNDER_LOCK(s, call)                                                                                            \
    do {                                                                                                               \
        plat_mutex_lock(&(s)->lock);                                                                                   \
        uint32_t r_ = (call);                                                                                          \
        plat_mutex_unlock(&(s)->lock);                                                                                 \
        return r_;                                                                                                     \
    } while (0)

uint32_t save_create_file(SaveFs *s, const char *path, uint64_t size) { UNDER_LOCK(s, create_file(s, path, size)); }
uint32_t save_delete_file(SaveFs *s, const char *path) { UNDER_LOCK(s, delete_file(s, path)); }
uint32_t save_create_dir(SaveFs *s, const char *path) { UNDER_LOCK(s, create_dir(s, path)); }
uint32_t save_delete_dir(SaveFs *s, const char *path, int recursive) { UNDER_LOCK(s, delete_dir(s, path, recursive)); }
uint32_t save_clean_dir(SaveFs *s, const char *path) { UNDER_LOCK(s, clean_dir(s, path)); }
uint32_t save_rename(SaveFs *s, const char *from, const char *to, int dir) {
    UNDER_LOCK(s, rename_entry(s, from, to, dir));
}

uint32_t save_entry_type(SaveFs *s, const char *path, uint32_t *type) {
    char h[HOST_PATH];
    host(s, path, h);
    int k = plat_path_kind(h);
    if (!k) return R_FS_PATH_NOT_FOUND;
    *type = k == 2 ? 0 : 1;
    return 0;
}

// ---- files
uint32_t save_file_open(SaveFs *s, const char *path, int mode, SaveFile **out) {
    if (!(mode & (SAVE_OPEN_READ | SAVE_OPEN_WRITE)) || (mode & ~7)) return R_FS_INVALID_OPEN_MODE;
    char h[HOST_PATH];
    host(s, path, h);
    plat_mutex_lock(&s->lock);
    if (plat_path_kind(h) != 1) {
        plat_mutex_unlock(&s->lock);
        return R_FS_PATH_NOT_FOUND;
    }
    SaveFile *f = calloc(1, sizeof *f);
    if (!f) rt_fatal("save: out of host memory");
    if (!(f->f = plat_file_open_rw(h))) {
        plat_mutex_unlock(&s->lock);
        free(f);
        return refused(s, "open", path);
    }
    f->s = s;
    f->mode = mode;
    snprintf(f->path, sizeof f->path, "%s", path);
    f->next = s->open;
    s->open = f;
    plat_mutex_unlock(&s->lock);
    *out = f;
    return 0;
}

void save_file_close(SaveFile *f) {
    SaveFs *s = f->s;
    plat_mutex_lock(&s->lock);
    for (SaveFile **p = &s->open; *p; p = &(*p)->next) {
        if (*p == f) {
            *p = f->next;
            break;
        }
    }
    plat_mutex_unlock(&s->lock);
    plat_file_close(f->f);
    free(f);
}

uint32_t save_file_size(SaveFile *f, uint64_t *n) {
    int64_t v = plat_file_size(f->f);
    if (v < 0) rt_fatal("save: cannot read the size of %s on the host", f->path);
    *n = (uint64_t)v;
    return 0;
}

uint32_t save_file_read(SaveFile *f, uint64_t off, void *dst, uint64_t n, uint64_t *got) {
    if (!(f->mode & SAVE_OPEN_READ)) return R_FS_READ_NOT_PERMITTED;
    uint64_t size;
    save_file_size(f, &size);
    if (off > size) return R_FS_OUT_OF_RANGE;
    if (n > size - off) n = size - off;
    if (n && plat_file_pread(f->f, dst, n, off) != (int64_t)n) rt_fatal("save: cannot read %s on the host", f->path);
    *got = n;
    return 0;
}

// The game does not close a file whose write failed (NRO+0x119A490): this one no longer holds the commits back.
static uint32_t file_refused(SaveFile *f, const char *what) {
    f->failed = 1;
    return refused(f->s, what, f->path);
}

uint32_t save_file_write(SaveFile *f, uint64_t off, const void *src, uint64_t n, int flush) {
    if (!(f->mode & SAVE_OPEN_WRITE)) return R_FS_WRITE_NOT_PERMITTED;
    uint64_t size;
    save_file_size(f, &size);
    if (off + n > size && !(f->mode & SAVE_OPEN_APPEND)) return R_FS_FILE_EXTENSION_WITHOUT_APPEND;
    if (n && plat_file_pwrite(f->f, src, n, off) != (int64_t)n) return file_refused(f, "write");
    return flush ? save_file_flush(f) : 0;
}

uint32_t save_file_set_size(SaveFile *f, uint64_t n) {
    if (!(f->mode & SAVE_OPEN_WRITE)) return R_FS_WRITE_NOT_PERMITTED;
    if (!plat_file_set_size(f->f, n)) return file_refused(f, "resize");
    return 0;
}

uint32_t save_file_flush(SaveFile *f) {
    if ((f->mode & SAVE_OPEN_WRITE) && !plat_file_flush(f->f)) return file_refused(f, "flush");
    return 0;
}

// ---- folders
typedef struct {
    SaveEntry *e;
    int64_t n, cap;
    int mode, ok;
} ListOp;

static int list_entry(void *ctx, const char *name, int is_dir, uint64_t size) {
    ListOp *op = ctx;
    if (!(op->mode & (is_dir ? 1 : 2))) return 1;
    if (op->n == op->cap) {
        int64_t cap = op->cap ? op->cap * 2 : 16;
        SaveEntry *e = realloc(op->e, (size_t)cap * sizeof *e);
        if (!e) return op->ok = 0;
        op->e = e;
        op->cap = cap;
    }
    SaveEntry *e = &op->e[op->n++];
    memset(e, 0, sizeof *e);
    snprintf(e->name, sizeof e->name, "%s", name);
    e->type = is_dir ? 0 : 1;
    e->size = is_dir ? 0 : size;
    return 1;
}

static int by_name(const void *a, const void *b) { return strcmp(((const SaveEntry *)a)->name, ((const SaveEntry *)b)->name); }

uint32_t save_list(SaveFs *s, const char *path, int mode, SaveEntry **out, int64_t *n) {
    char h[HOST_PATH];
    host(s, path, h);
    if (plat_path_kind(h) != 2) return R_FS_PATH_NOT_FOUND;
    ListOp op = {NULL, 0, 0, mode, 1};
    if (plat_dir_list(h, list_entry, &op) < 0 || !op.ok) rt_fatal("save: cannot list the folder %s on the host", h);
    if (op.n) qsort(op.e, (size_t)op.n, sizeof *op.e, by_name);
    *out = op.e;
    *n = op.n;
    return 0;
}
