// The game's RomFS image, read piece by piece from where tools/prepare/romfs.py found each file.
// doc: docs/dev/reference/fs.md#the-romfs-image
// Written for mtf-recomp-v2.
#include "romfs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/log.h"
#include "blob.h"
#include "kernel/kernel.h"
#include "mods.h"
#include "platform/platform.h"

#define MAX_PIECES 64

typedef struct {
    uint64_t off, size, src_off;
    char kind[8];
    char src[600];
    char path[256];
    BlobReader *blob;   // opened at the piece's first read
} Piece;

static Piece g_p[MAX_PIECES];
static int g_n;
static uint64_t g_size;
static uint64_t g_more;           // the bytes the mods' files take after the image, as the end of `42` (mods.h)
static uint64_t g_size42_at, g_size42;   // where the tables hold the size of `42`, and what is read there with mods
static char g_dir[600];
static PlatMutex g_lock = PLAT_MUTEX_INIT;

// One tab-separated field of the current line (a tab on a later line does not end this one).
static int field(char **s, char *out, size_t cap) {
    size_t n = strcspn(*s, "\t\r\n");
    if (n >= cap) return 0;
    memcpy(out, *s, n);
    out[n] = 0;
    *s += n + ((*s)[n] == '\t');
    return 1;
}

// Makes `42` end after the mods' files. Its entry in the RomFS's file table: {u32 parent, sibling; u64 offset, size; u32
// next, name's length; name}, the entries one after another, each a multiple of 4 bytes long.
static void add_mods(void) {
    uint64_t head[10], file_at, size42;
    g_more = g_size42_at = 0;
    if (!romfs_locate("42", &file_at, &size42) || !romfs_read(0, head, sizeof head)) return;
    uint64_t table = head[7], end = table + head[8], at = (g_size + 0xffff) & ~0xffffull;   // the header's file table
    if (head[0] != sizeof head || end < table || end > g_size) return;
    uint64_t more = mods_open(at, file_at);
    for (uint64_t e = table; more && e + 32 <= end;) {
        uint32_t name_len;
        char name[4] = "";
        if (!romfs_read(e + 28, &name_len, 4) || !romfs_read(e + 32, name, 3)) return;
        if (name_len == 2 && !strcmp(name, "42")) {
            g_size42_at = e + 16, g_size42 = at + more - file_at, g_more = at + more - g_size;
            return;
        }
        e += 32 + (((uint64_t)name_len + 3) & ~3ull);
    }
}

int romfs_open(const char *dir) {
    char path[700];
    snprintf(g_dir, sizeof g_dir, "%s", dir);
    snprintf(path, sizeof path, "%s/map.tsv", dir);
    uint64_t n;
    char *text = (char *)plat_file_read(path, &n);
    if (!text) {
        rt_say("romfs: cannot read %s (run tools/prepare/romfs.py)", path);
        return 0;
    }
    for (int i = 0; i < MAX_PIECES; i++) {   // the readers of an image opened before
        if (g_p[i].blob) blob_close(g_p[i].blob);
        g_p[i].blob = NULL;
    }
    g_n = 0;
    for (char *line = text; line && *line; line = strchr(line, '\n') ? strchr(line, '\n') + 1 : NULL) {
        if (*line == '#' || *line == '\n' || *line == '\r') continue;
        if (!strncmp(line, "image\t", 6)) {
            g_size = strtoull(line + 6, NULL, 0);
            continue;
        }
        if (g_n == MAX_PIECES) break;
        Piece *p = &g_p[g_n];
        char a[32], b[32], c[32];
        char *s = line;
        if (!field(&s, a, sizeof a) || !field(&s, b, sizeof b) || !field(&s, p->kind, sizeof p->kind) ||
            !field(&s, c, sizeof c) || !field(&s, p->src, sizeof p->src) || !field(&s, p->path, sizeof p->path)) {
            rt_say("romfs: %s has a malformed line", path);
            free(text);
            return 0;
        }
        p->off = strtoull(a, NULL, 0);
        p->size = strtoull(b, NULL, 0);
        p->src_off = strtoull(c, NULL, 0);
        g_n++;
    }
    free(text);
    rt_log("romfs: image of %#llx bytes in %d pieces from %s", (unsigned long long)g_size, g_n, dir);
    if (g_size && g_n) add_mods();
    return g_size && g_n;
}

uint64_t romfs_size(void) { return g_size + g_more; }

// The piece's bytes: meta and side pieces are files of the romfs folder, package and file pieces ranges of the copy,
// a zidx piece a file stored as one zstd frame, read through its block index (blob_zidx.c).
static BlobReader *source(Piece *p) {
    plat_mutex_lock(&g_lock);
    if (!p->blob) {
        char path[1300];
        int local = strcmp(p->kind, "package") && strcmp(p->kind, "file");
        if (local) snprintf(path, sizeof path, "%s/%s", g_dir, p->src);
        else snprintf(path, sizeof path, "%s", p->src);
        p->blob = !strcmp(p->kind, "zidx") ? blob_zidx(path) : blob_file(path, p->src_off, p->size);
        if (p->blob && p->blob->size != p->size) {
            rt_say("romfs: %s holds %#llx bytes, the map says %#llx", path, (unsigned long long)p->blob->size,
                   (unsigned long long)p->size);
            blob_close(p->blob);
            p->blob = NULL;
        }
        if (!p->blob) rt_say("romfs: cannot read %s from %s", p->path, path);
    }
    plat_mutex_unlock(&g_lock);
    return p->blob;
}

int romfs_read(uint64_t off, void *dst, uint64_t n) {
    int whole = 0;   // a piece holds all of it: no byte is left to be 0
    for (int i = 0; i < g_n && !whole; i++) whole = off >= g_p[i].off && off + n <= g_p[i].off + g_p[i].size;
    if (!whole) memset(dst, 0, n);
    for (int i = 0; i < g_n; i++) {
        Piece *p = &g_p[i];
        uint64_t lo = off > p->off ? off : p->off;
        uint64_t hi = off + n < p->off + p->size ? off + n : p->off + p->size;
        if (lo >= hi) continue;
        if (!strcmp(p->kind, "unread")) {
            rt_say("romfs: the game read %s (bytes %#llx..%#llx of it), which tools/prepare/romfs.py left unread: "
                   "run it again", p->path, (unsigned long long)(lo - p->off), (unsigned long long)(hi - p->off));
            kern_exit_process(80, "a read of a RomFS file the prepared copy cannot serve");
        }
        BlobReader *b = source(p);
        if (!b || !blob_read(b, lo - p->off, (uint8_t *)dst + (lo - off), hi - lo)) {
            rt_say("romfs: read of %s at %#llx failed", p->path, (unsigned long long)(lo - p->off));
            return 0;
        }
    }
    for (uint64_t i = 0; g_size42_at && i < 8; i++)
        if (g_size42_at + i >= off && g_size42_at + i < off + n)
            ((uint8_t *)dst)[g_size42_at + i - off] = (uint8_t)(g_size42 >> 8 * i);
    return !g_more || mods_read(off, dst, n);
}

int romfs_locate(const char *path, uint64_t *off, uint64_t *size) {
    for (int i = 0; i < g_n; i++) {
        if (strcmp(g_p[i].path, path)) continue;
        *off = g_p[i].off;
        *size = g_p[i].size;
        return 1;
    }
    return 0;
}

uint8_t *romfs_file(const char *path, uint64_t *size) {
    for (int i = 0; i < g_n; i++) {
        if (strcmp(g_p[i].path, path) || !strcmp(g_p[i].kind, "unread")) continue;
        uint8_t *d = malloc(g_p[i].size + 1);
        if (!d || !romfs_read(g_p[i].off, d, g_p[i].size)) {
            free(d);
            return NULL;
        }
        *size = g_p[i].size;
        return d;
    }
    return NULL;
}
