// Copies of a save, one for each run that changed it, in <save-backup-dir> (another folder than the saves').
// doc: docs/dev/reference/saves.md#backups
// Written for mtf-recomp-v2; that a port should keep the saves its commits replace is mkw-recomp's idea.
#include "save_backup.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/log.h"
#include "host_tree.h"
#include "platform/platform.h"

#define HOST_PATH 1400

typedef struct {
    char last[32];
    int n;
} Names;

// A copy's name: the local time it was first made at, "2026-12-22_09-10-11", with "-2" and so on when taken.
static int is_name(const char *t) {
    static const char SHAPE[] = "0000-00-00_00-00-00";
    size_t n = strlen(t);
    if (n < sizeof SHAPE - 1 || n >= 32 || strstr(t, ".tmp")) return 0;
    for (size_t i = 0; i < sizeof SHAPE - 1; i++)
        if (SHAPE[i] == '0' ? t[i] < '0' || t[i] > '9' : t[i] != SHAPE[i]) return 0;
    return 1;
}

static int name_entry(void *ctx, const char *name, int is_dir, uint64_t size) {
    (void)size;
    Names *w = ctx;
    if (!is_dir || !is_name(name)) return 1;   // the player's own folders are left alone
    if (!w->n || strcmp(name, w->last) > 0) snprintf(w->last, sizeof w->last, "%s", name);
    w->n++;
    return 1;
}

static int any_entry(void *ctx, const char *name, int is_dir, uint64_t size) {
    (void)name, (void)is_dir, (void)size;
    *(int *)ctx = 1;
    return 0;
}

// `before`: what the caller puts in front of the name, so that a copy of the same second is seen.
static int new_name(const char *dir, const char *before, char out[32]) {
    PlatLocalTime t;
    if (!plat_local_time((int64_t)(plat_unix_time_ns() / 1000000000ull), &t)) return 0;
    char p[HOST_PATH];
    for (int i = 1; i < 100; i++) {
        int n = snprintf(out, 32, "%04d-%02d-%02d_%02d-%02d-%02d", t.year % 10000, t.month, t.day, t.hour, t.minute, t.second);
        if (i > 1) snprintf(out + n, 32 - (size_t)n, "-%d", i);
        snprintf(p, sizeof p, "%s/%s%s", dir, before, out);
        if (!plat_path_kind(p)) return 1;
    }
    return 0;
}

// The copy is made beside the old one and takes its name whole: a run cut in the middle leaves the old copy, or the
// new one under its .tmp name.
static int copy_as(const char *dir, const char *commit, const char *name) {
    char to[HOST_PATH], tmp[HOST_PATH + 8];
    snprintf(to, sizeof to, "%s/%s", dir, name);
    snprintf(tmp, sizeof tmp, "%s.tmp", to);
    if (plat_path_kind(tmp) == 2 && !host_tree_remove(tmp)) return 0;
    if (!host_tree_copy(commit, tmp)) return 0;
    if (plat_path_kind(to) == 2 && !host_tree_remove(to)) return 0;
    return plat_rename(tmp, to);
}

typedef struct {
    const char *dir, *commit;
    char *found;
    size_t cap;
} Aside;

#define ASIDE "unreadable-"

static int aside_entry(void *ctx, const char *name, int is_dir, uint64_t size) {
    (void)size;
    Aside *a = ctx;
    if (!is_dir || strncmp(name, ASIDE, sizeof ASIDE - 1) || strstr(name, ".tmp")) return 1;
    snprintf(a->found, a->cap, "%s/%s", a->dir, name);
    if (host_tree_equal(a->found, a->commit)) return 0;
    a->found[0] = 0;
    return 1;
}

// doc: docs/dev/reference/saves.md#a-save-the-game-cannot-read
int save_keep_aside(const char *dir, const char *commit, char *where, size_t cap) {
    char time[32], name[48];
    Aside a = {dir, commit, where, cap};
    where[0] = 0;
    if (strlen(dir) + 60 > HOST_PATH || !plat_mkdir_p(dir) || plat_dir_list(dir, aside_entry, &a) < 0) return 0;
    if (where[0]) return 1;
    if (!new_name(dir, ASIDE, time)) return 0;
    snprintf(name, sizeof name, ASIDE "%s", time);
    if (!copy_as(dir, commit, name)) return 0;
    snprintf(where, cap, "%s/%s", dir, name);
    return 1;
}

// ---- the limit
enum { LISTED = 128 };   // copies looked at in one turn; a folder with more sheds the rest at later saves
typedef struct {
    char name[LISTED][32];
    int n;
} List;

static int by_time(const void *a, const void *b) { return strcmp(a, b); }

static int list_entry(void *ctx, const char *name, int is_dir, uint64_t size) {
    (void)size;
    List *l = ctx;
    if (is_dir && is_name(name) && l->n < LISTED)
        snprintf(l->name[l->n++], sizeof l->name[0], "%s", name);
    return 1;
}

typedef struct {
    const char *dir;
    List *all;
    char keep[LISTED];
} Kept;

// The newest copy from before a save the game refused, and not that save: the last good one the player has.
static int refusal_entry(void *ctx, const char *name, int is_dir, uint64_t size) {
    (void)size;
    Kept *k = ctx;
    if (!is_dir || strncmp(name, ASIDE, sizeof ASIDE - 1) || strstr(name, ".tmp")) return 1;
    char bad[HOST_PATH], p[HOST_PATH];
    snprintf(bad, sizeof bad, "%s/%s", k->dir, name);
    for (int i = k->all->n - 1; i >= 0; i--) {
        if (strcmp(k->all->name[i], name + sizeof ASIDE - 1) >= 0) continue;
        snprintf(p, sizeof p, "%s/%s", k->dir, k->all->name[i]);
        if (host_tree_equal(p, bad)) continue;
        k->keep[i] = 1;
        break;
    }
    return 1;
}

// The oldest past the limit go; never this run's, whatever the clock says, nor the last good one before a refusal,
// which the limit does not count. doc: docs/dev/reference/saves.md#backups
static void shed(const char *dir, const char *session) {
    List all = {.n = 0};
    if (plat_dir_list(dir, list_entry, &all) < 0) return;
    qsort(all.name, (size_t)all.n, sizeof all.name[0], by_time);
    Kept k = {.dir = dir, .all = &all};
    if (plat_dir_list(dir, refusal_entry, &k) < 0) return;
    int counted = 0;
    for (int i = 0; i < all.n; i++) counted += !k.keep[i];
    for (int i = 0; i < all.n && counted > SAVE_BACKUPS; i++) {
        if (k.keep[i]) continue;
        char p[HOST_PATH];
        snprintf(p, sizeof p, "%s/%s", dir, all.name[i]);
        if (!strcmp(all.name[i], session) || !host_tree_remove(p)) return;
        counted--;
    }
}

int save_backup(const char *dir, const char *commit, char session[32]) {
    int any = 0;
    if (plat_dir_list(commit, any_entry, &any) < 0) return 0;
    if (!any) return 1;   // a save the game has not written yet
    Names w = {{0}, 0};
    char p[HOST_PATH], name[32];
    if (strlen(dir) + 40 > sizeof p || !plat_mkdir_p(dir) || plat_dir_list(dir, name_entry, &w) < 0) return 0;
    if (w.n) {
        snprintf(p, sizeof p, "%s/%s", dir, w.last);
        if (host_tree_equal(p, commit)) return 1;
    }
    if (*session) snprintf(name, sizeof name, "%s", session);
    else if (!new_name(dir, "", name)) return 0;
    if (!copy_as(dir, commit, name)) return 0;
    if (!*session) rt_log("save: backup %s/%s", dir, name);
    snprintf(session, 32, "%s", name);
    shed(dir, session);
    return 1;
}
