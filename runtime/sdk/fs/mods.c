// The player's mods (see mods.h). doc: docs/dev/reference/mods.md
// Written for mtf-recomp-v2. What a mod is (a folder of loose files over the game's) is the custom of the Switch's
// emulators and of mkw-recomp and totk-pc-recomp; here the game's files lie inside the archive `42`.
#include "mods.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "archive42.h"
#include "base/cfg.h"
#include "base/log.h"
#include "platform/platform.h"

typedef struct {
    char *rel;        // its path in the archive, small letters
    char *path;       // on the disk
    int mod;          // its folder's place in g_mod
    uint32_t size;
    uint64_t at;      // in the image
    int used;         // mods_apply gave it the key: the game's file it stands for is known
    uint32_t key;
} ModFile;

enum { MAX_MODS = 256, DEPTH = 12, CHUNK = 65536, OPEN = 32 };
static char *g_mod[MAX_MODS];
static int g_mods, g_n, g_cap;
static ModFile *g_f;             // by rel, and of one rel the last mod first, once mods_open is done
static uint64_t g_lo, g_hi, g_file_at;
// The files open now, the ones read last: a mod may have more than a process may open (1,024 on most Linux systems).
static struct { const ModFile *f; PlatFile *h; int users; uint64_t last; } g_open[OPEN];
static uint64_t g_turn;
static PlatMutex g_lock = PLAT_MUTEX_INIT;   // g_open, g_turn

static char *text(const char *a, const char *b, const char *c) {
    size_t n = strlen(a) + strlen(b) + strlen(c) + 1;
    char *s = malloc(n);
    if (s) snprintf(s, n, "%s%s%s", a, b, c);
    return s;
}

// ---- the folders
typedef struct { const char *dir, *rel; int mod, depth; } Walk;
static int on_file(void *ctx, const char *name, int is_dir, uint64_t size);
static void walk(const char *dir, const char *rel, int mod, int depth) {
    Walk w = {dir, rel, mod, depth};
    plat_dir_list(dir, on_file, &w);
}
static int on_file(void *ctx, const char *name, int is_dir, uint64_t size) {
    const Walk *w = ctx;
    char *path = text(w->dir, "/", name), *rel = text(w->rel, *w->rel ? "/" : "", name);
    if (path && rel && is_dir && w->depth < DEPTH) walk(path, rel, w->mod, w->depth + 1);
    if (path && rel && !is_dir && size && size < 0xfffffff0u) {
        if (g_n == g_cap) {
            int cap = g_cap ? 2 * g_cap : 64;
            ModFile *f = realloc(g_f, (size_t)cap * sizeof *f);
            if (!f) return free(path), free(rel), 0;
            g_f = f, g_cap = cap;
        }
        for (char *c = rel; *c; c++) *c = (char)tolower((unsigned char)*c);
        g_f[g_n++] = (ModFile){.rel = rel, .path = path, .mod = w->mod, .size = (uint32_t)size};
        return 1;
    }
    free(path);
    free(rel);
    return 1;
}

// name is a line of off.txt, which the launcher writes in the mods folder
static int is_off(const char *off, const char *name) {
    size_t n = strlen(name);
    if (off && !strncmp(off, "\xef\xbb\xbf", 3)) off += 3;
    for (const char *s = off; s && *s;) {
        size_t len = strcspn(s, "\r\n");
        if (len == n && !memcmp(s, name, n)) return 1;
        s += len + strspn(s + len, "\r\n");
    }
    return 0;
}
static int on_mod(void *off, const char *name, int is_dir, uint64_t size) {
    (void)size;
    if (is_dir && *name != '.' && !is_off(off, name) && g_mods < MAX_MODS && (g_mod[g_mods] = text(name, "", ""))) g_mods++;
    return 1;
}
static int by_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static int by_rel(const void *a, const void *b) {
    const ModFile *x = a, *y = b;
    int c = strcmp(x->rel, y->rel);
    return c ? c : y->mod - x->mod;
}

static void forget(void) {
    for (int i = 0; i < OPEN; i++) {
        if (g_open[i].h) plat_file_close(g_open[i].h);
        g_open[i].h = NULL, g_open[i].f = NULL;
    }
    for (int i = 0; i < g_n; i++) {
        free(g_f[i].rel);
        free(g_f[i].path);
    }
    for (int i = 0; i < g_mods; i++) free(g_mod[i]);
    free(g_f);
    g_f = NULL;
    g_n = g_cap = g_mods = 0;
    g_lo = g_hi = 0;
}

uint64_t mods_open(uint64_t at, uint64_t file_at) {
    forget();
    if (!cfg_int("mods")) return 0;
    const char *root = cfg_str("mods-dir");
    char *list = text(root, "/off.txt", "");
    uint64_t len;
    char *off = list && plat_file_exists(list) ? (char *)plat_file_read(list, &len) : NULL;
    plat_dir_list(root, on_mod, off);
    free(off);
    free(list);
    qsort(g_mod, (size_t)g_mods, sizeof *g_mod, by_name);
    for (int i = 0; i < g_mods; i++) {
        // the archive's files lie in 42/, or in romfs/42/ as a mod for the console has them
        char *base = text(root, "/", g_mod[i]), *a = text(base ? base : "", "/42", ""),
             *b = text(base ? base : "", "/romfs/42", "");
        int before = g_n;
        if (a) walk(a, "", i, 0);
        if (b) walk(b, "", i, 0);
        rt_say("mods: %s: %d files", g_mod[i], g_n - before);
        free(base);
        free(a);
        free(b);
    }
    qsort(g_f, (size_t)g_n, sizeof *g_f, by_rel);
    g_file_at = file_at;
    g_lo = at;
    for (int i = 0; i < g_n; i++) {   // each at a 16-byte block of `42`, whole blocks
        g_f[i].at = at;
        at += ((uint64_t)g_f[i].size + 15) & ~15ull;
    }
    g_hi = at;
    return g_hi - g_lo;
}

// ---- reading
// The place in g_open with the file open, for one more reader; -1: every place is being read from, or it cannot be opened.
static int borrow(const ModFile *f) {
    int at = -1;
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < OPEN; i++) {
        if (g_open[i].f == f) {
            at = i;
            break;
        }
        if (!g_open[i].users && (at < 0 || g_open[i].last < g_open[at].last)) at = i;
    }
    if (at >= 0 && g_open[at].f != f) {
        if (g_open[at].h) plat_file_close(g_open[at].h);
        g_open[at].h = plat_file_open(f->path);
        g_open[at].f = g_open[at].h ? f : NULL;
        g_open[at].last = 0;
        if (!g_open[at].h) at = -1;
    }
    if (at >= 0) g_open[at].users++, g_open[at].last = ++g_turn;
    plat_mutex_unlock(&g_lock);
    return at;
}

// n bytes from off on of the file's plain bytes, zeros past its end; 0: it cannot be read
static int plain(const ModFile *f, uint64_t off, uint8_t *dst, uint64_t n) {
    int at = borrow(f);
    PlatFile *own = at < 0 ? plat_file_open(f->path) : NULL, *h = at < 0 ? own : g_open[at].h;
    int64_t got = h ? plat_file_pread(h, dst, n, off) : -1;
    if (own) plat_file_close(own);
    if (at >= 0) {
        plat_mutex_lock(&g_lock);
        g_open[at].users--;
        plat_mutex_unlock(&g_lock);
    }
    if (got < 0) return 0;
    memset(dst + got, 0, n - (uint64_t)got);
    return 1;
}

int mods_read(uint64_t off, uint8_t *dst, uint64_t n) {
    uint64_t end = off + n < g_hi ? off + n : g_hi;
    if (off < g_lo) dst += g_lo - off, off = g_lo;
    if (off >= end) return 1;
    int lo = 0, hi = g_n;
    while (hi - lo > 1) {   // the last file that starts at or before off
        int mid = (lo + hi) / 2;
        if (g_f[mid].at <= off) lo = mid;
        else hi = mid;
    }
    uint8_t *b = malloc(CHUNK);
    int ok = b != NULL;
    for (ModFile *f = &g_f[lo]; ok && off < end;) {
        uint64_t in = off - f->at, block = in & ~15ull, whole = ((uint64_t)f->size + 15) & ~15ull;
        uint64_t len = whole - block < CHUNK ? whole - block : CHUNK, skip = in - block;
        ok = plain(f, block, b, len);
        if (!ok) rt_say("mods: cannot read %s", f->path);
        if (ok && f->used) a42_scramble(f->key, b, len / 16);
        uint64_t take = len - skip < end - off ? len - skip : end - off;
        if (ok) memcpy(dst, b + skip, take);
        dst += take, off += take;
        if (off == f->at + whole) f++;
    }
    free(b);
    return ok;
}

// ---- the table
static int file_sum(ModFile *f, uint8_t *b, uint32_t *sum) {
    uint64_t s = 0, whole = ((uint64_t)f->size + 15) & ~15ull;
    for (uint64_t at = 0, len; at < whole; at += len) {
        len = whole - at < CHUNK ? whole - at : CHUNK;
        if (!plain(f, at, b, len)) return 0;
        s = a42_sum(s, f->key, b, len / 16);
    }
    *sum = a42_sum_end(s);
    return 1;
}

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

// "FSTM", its INFO block at the u32 +0x18, and there the reference to the stream's facts: their block's bytes at +0x14.
uint32_t mods_stream_block(const uint8_t *head, uint64_t n) {
    if (n < 0x1c || memcmp(head, "FSTM\xff\xfe", 6)) return 0;
    uint64_t info = le32(head + 0x18);
    if (info + 16 > n || memcmp(head + info, "INFO", 4)) return 0;
    uint64_t facts = info + 8 + le32(head + info + 12);
    return facts + 0x18 > n ? 0 : le32(head + facts + 0x14);
}

// 0: a music file the game would not play. Its player gives up on blocks above 0x2000 bytes (NRO+0x44460), in silence.
enum { STREAM_BLOCK = 0x2000, STREAM_HEAD = 512 };
static int playable(const ModFile *f, uint8_t *b) {
    size_t n = strlen(f->rel);
    if (n < 6 || strcmp(f->rel + n - 6, ".bfstm") || !plain(f, 0, b, STREAM_HEAD)) return 1;
    uint32_t block = mods_stream_block(b, STREAM_HEAD);
    if (block <= STREAM_BLOCK) return 1;
    rt_say("mods: %s: blocks of %u bytes, and the game plays none above %d: its own file is used. Make it with blocks "
           "of 8192 bytes", f->path, block, STREAM_BLOCK);
    return 0;
}

int mods_apply(uint8_t *nro, uint64_t size) {
    if (!g_n) return 0;
    A42Table t;
    uint8_t *b = malloc(CHUNK);
    if (!b || !a42_find(&t, nro, size)) {
        rt_say("mods: the game's list of files was not found: no mod is used");
        free(b);
        return 0;
    }
    int replaced = 0;
    for (int i = 0; i < t.count; i++) {
        char name[600], low[600];
        if (!a42_name(&t, i, name, sizeof name)) continue;
        for (size_t k = 0; k == 0 || name[k - 1]; k++) low[k] = (char)tolower((unsigned char)name[k]);
        ModFile want = {.rel = low, .mod = MAX_MODS};   // before every mod's file of that name: the first is the last mod's
        int lo = 0, hi = g_n;
        while (lo < hi) {
            int mid = (lo + hi) / 2;
            if (by_rel(&g_f[mid], &want) < 0) lo = mid + 1;
            else hi = mid;
        }
        if (lo == g_n || strcmp(g_f[lo].rel, low)) continue;
        ModFile *f = &g_f[lo];
        uint32_t sum;
        f->key = a42_key(name);
        if (!file_sum(f, b, &sum)) {
            rt_say("mods: cannot read %s: the game's own file is used", f->path);
            continue;
        }
        f->used = 1;
        if (!playable(f, b)) continue;
        a42_set(&t, i, f->size, f->at - g_file_at, sum);
        rt_log("mods: %s: %s", g_mod[f->mod], name);
        replaced++;
    }
    free(b);
    for (int i = 0; i < g_n; i++) {
        if (g_f[i].used) continue;
        if (i && g_f[i - 1].mod > g_f[i].mod && !strcmp(g_f[i - 1].rel, g_f[i].rel))
            rt_say("mods: %s: %s comes from %s instead", g_mod[g_f[i].mod], g_f[i].rel, g_mod[g_f[i - 1].mod]);
        else rt_say("mods: %s: the game has no file %s", g_mod[g_f[i].mod], g_f[i].rel);
    }
    rt_say("mods: %d of the game's files replaced", replaced);
    return replaced;
}

int mods_files_open(void) {
    int n = 0;
    for (int i = 0; i < OPEN; i++) n += g_open[i].h != NULL;
    return n;
}
