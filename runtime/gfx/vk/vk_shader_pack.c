// The pack of a shader folder: <folder>/shaders.pack, every translation's SPIR-V and its interface description as a
// binary record, in one file read in one go. doc: docs/dev/reference/vk-shaders.md#the-pack
//
// Why: the translations were read at their first use as two loose files each, on the replay thread: 88 loads of 7 to
// 9 ms in the play session of 2026-12-10, and a cold read of the 734 files took 1.6 s on one thread (warm 74 to 82 ms;
// vk-shaders.md#timing-the-translated-shader-load). One file reads in one go and the record needs no JSON parse. The
// idea of the pack is mkw-recomp's gfx_shader_pack.c (MIT, 8bd338a, THIRD_PARTY_NOTICES.md): a file of the loose files'
// bytes with an index sorted by key; the format, the record, the whole-file read and the checks are this project's.
//
// Layout (tools/shaders/pack.py writes it): a 16-byte header ("MTFSHPK\0", version 1, count), count entries of 56
// bytes sorted by key (key[32], u64 offset, u32 SPIR-V bytes, u32 record bytes, u32 loose .json bytes, u8 stage, 3
// zeros), then each entry's SPIR-V and record, each padded to 8. The whole file is read into memory when it is opened
// and given back by vk_pack_close_all, once every translation was loaded (vk_shader_preload.c).
//
// Large packs start with just their checked index and a handle for positioned reads. The preload worker
// can stage a whole pack in RAM if there is room, while pipeline workers continue reading by key.
// On a tight memory budget or a stale folder, keep the indexed reader and its per-entry size checks.
// doc: docs/dev/reference/vk-shaders.md#the-static-pack
//
// A pack is used only if it is whole (every offset inside the file, keys in order) and no loose file of a key it
// holds has another size than the one recorded: the translator writes a pack again after every run, so a loose file
// of another size means the pack is older than the folder, and then the folder's loose files are read, with the
// reason logged. A key the pack lacks (translated since, a run-time translation) is read loose too.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vk_int.h"

enum { MAX_PACKS = 8, HEAD_BYTES = 16, ENTRY_BYTES = 56, VERSION = 1, REC_HEAD = 40, REC_BINDING = 40 };
static const char MAGIC[8] = {'M', 'T', 'F', 'S', 'H', 'P', 'K', 0};

typedef struct {
    uint8_t *buf;          // the whole file (a pack small enough to hold); NULL: not held
    PlatFile *file;        // a lazy pack: open for positioned reads, only its index in memory (index_copy)
    uint8_t *index_copy;
    char dir[1024];
    uint64_t size;
    uint32_t n;
    const uint8_t *index;  // n entries of ENTRY_BYTES, sorted by key
    uint64_t lazy_gets, lazy_ns, lazy_max_ns, refused;   // the lazy pack's lookups (under g_lock)
    char first_refused[96];
} Pack;

static PlatMutex g_lock;   // the buffers: a lookup copies under it, the close frees under it
static Pack g_pack[MAX_PACKS];
static int g_np;           // folders of the list (a place in it is a folder's number, empty ones skipped)
static uint64_t g_lazy_over = 64ull << 20;   // a pack of more bytes than this is opened lazily (the run's own is 10 MiB)

void vk_pack_lazy_over(uint64_t bytes) { g_lazy_over = bytes; }
static int in_use(const Pack *p) { return p->buf || p->file; }

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t rd64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static uint64_t pad8(uint64_t n) { return (n + 7) & ~7ull; }

// The pack's header: the magic, the version, the count that fits the file. 1 whole; *n is the count.
static int check_head(const uint8_t *head, uint64_t size, uint32_t *n, char *why, size_t cap) {
    if (size < HEAD_BYTES || memcmp(head, MAGIC, 8)) return snprintf(why, cap, "not a pack of shaders"), 0;
    uint32_t version = rd32(head + 8);
    *n = rd32(head + 12);
    if (version != VERSION) return snprintf(why, cap, "pack version %u (this build reads %d)", version, VERSION), 0;
    if (*n > (1u << 20) || HEAD_BYTES + (uint64_t)*n * ENTRY_BYTES > size)
        return snprintf(why, cap, "%u entries do not fit in %llu bytes", *n, (unsigned long long)size), 0;
    return 1;
}

// The index in order, every entry's bytes inside the file. 1 whole.
static int check_index(const uint8_t *e, uint32_t n, uint64_t size, char *why, size_t cap) {
    uint64_t data = HEAD_BYTES + (uint64_t)n * ENTRY_BYTES;
    for (uint32_t i = 0; i < n; i++, e += ENTRY_BYTES) {
        uint64_t off = rd64(e + 32), spv = rd32(e + 40), rec = rd32(e + 44);
        if (i && memcmp(e - ENTRY_BYTES, e, 32) >= 0) return snprintf(why, cap, "entry %u is not after the one before", i), 0;
        if (off < data || off & 7 || off + pad8(spv) + pad8(rec) > size || spv < 20 || spv % 4 || e[52] > 5)
            return snprintf(why, cap, "entry %u is cut or malformed (cut file?)", i), 0;
    }
    return 1;
}

static const uint8_t *find(const Pack *p, const uint8_t key[32]) {
    size_t lo = 0, hi = p->n;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        int c = memcmp(key, p->index + mid * ENTRY_BYTES, 32);
        if (!c) return p->index + mid * ENTRY_BYTES;
        if (c < 0) hi = mid;
        else lo = mid + 1;
    }
    return NULL;
}

static int hex_key(const char *s, uint8_t out[32]) {   // 64 lower-case hex digits, nothing else
    for (int i = 0; i < 64; i++) {
        char c = s[i];
        int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (v < 0) return 0;
        out[i / 2] = (uint8_t)(i & 1 ? out[i / 2] | v : v << 4);
    }
    return 1;
}

typedef struct { const Pack *p; uint64_t differ; char first[80]; const int *stop; } Listing;
// A loose file of a key the pack holds must be the size the pack recorded (the pack is made from those files).
static int list_one(void *ctx, const char *name, int is_dir, uint64_t size) {
    Listing *l = ctx;
    if (l->stop && __atomic_load_n(l->stop, __ATOMIC_ACQUIRE)) return 0;
    size_t len = strlen(name);
    uint8_t key[32];
    int json = len == 69 && !strcmp(name + 64, ".json");
    if (is_dir || (!json && !(len == 68 && !strcmp(name + 64, ".spv"))) || !hex_key(name, key)) return 1;
    const uint8_t *e = find(l->p, key);
    if (e && size != rd32(e + (json ? 48 : 40))) {
        if (!l->differ++) snprintf(l->first, sizeof l->first, "%s is %llu bytes, the pack's %u", name, (unsigned long long)size,
                                   rd32(e + (json ? 48 : 40)));
    }
    return 1;
}

static void hex_of(const uint8_t key[32], char out[65]) {
    for (int i = 0; i < 32; i++) snprintf(out + 2 * i, 3, "%02x", key[i]);
}

static void open_one(Pack *p, const char *dir) {
    char path[1200], why[200] = "";
    snprintf(path, sizeof path, "%s/shaders.pack", dir);
    snprintf(p->dir, sizeof p->dir, "%s", dir);
    uint64_t t0 = plat_now_ns();
    PlatFile *f = plat_file_open(path);
    if (!f) return;   // no pack there: the usual state of a folder nothing packed
    int64_t size = plat_file_size(f);
    uint8_t head[HEAD_BYTES];
    uint32_t n = 0;
    p->size = size > 0 ? (uint64_t)size : 0;
    if (size < HEAD_BYTES || plat_file_pread(f, head, HEAD_BYTES, 0) != HEAD_BYTES) {
        rt_log("vk shader pack: %s cannot be read: the loose files are read", path);
        plat_file_close(f);
        return;
    }
    int lazy = p->size > g_lazy_over;
    uint8_t *buf = malloc(lazy ? (size_t)(HEAD_BYTES) : (size_t)p->size + 1);
    int ok = buf && check_head(head, p->size, &n, why, sizeof why);
    if (ok && lazy) {   // the index alone: n entries after the header
        free(buf);
        buf = malloc((size_t)n * ENTRY_BYTES + 1);
        ok = buf && plat_file_pread(f, buf, (uint64_t)n * ENTRY_BYTES, HEAD_BYTES) == (int64_t)n * ENTRY_BYTES;
        if (!ok) snprintf(why, sizeof why, "its index cannot be read");
        ok = ok && check_index(buf, n, p->size, why, sizeof why);
    } else if (ok) {
        ok = plat_file_pread(f, buf, p->size, 0) == (int64_t)p->size;
        if (!ok) snprintf(why, sizeof why, "it cannot be read");
        ok = ok && check_index(buf + HEAD_BYTES, n, p->size, why, sizeof why);
    } else if (!buf) {
        snprintf(why, sizeof why, "out of host memory");
    }
    if (!ok) {
        rt_log("vk shader pack: %s cannot be used (%s): the loose files are read; tools/shaders/pack.py makes it again", path, why);
        free(buf), plat_file_close(f);
        return;
    }
    p->n = n;
    if (lazy) {
        p->file = f, p->index_copy = buf, p->index = buf;
        rt_log("vk shader pack: %u translations in %s (%.1f MiB; its %.1f MiB index read in %.1f ms, "
               "ready for reads by key)", n, path, p->size / 1048576.0,
               (double)n * ENTRY_BYTES / 1048576.0, (plat_now_ns() - t0) / 1e6);
        return;
    }
    plat_file_close(f);
    p->buf = buf, p->index = buf + HEAD_BYTES;
    Listing l = {.p = p};
    int files = plat_dir_list(dir, list_one, &l);
    if (files < 0 || l.differ) {
        rt_log("vk shader pack: %s is older than its folder (%s%s): the loose files are read; tools/shaders/pack.py makes "
               "it again", path, files < 0 ? "the folder cannot be listed" : l.first,
               l.differ > 1 ? ", and others" : "");
        free(p->buf), p->buf = NULL;
        return;
    }
    rt_log("vk shader pack: %u translations in %s (%.1f MiB read and checked in %.1f ms; %d files in the folder)", p->n, path,
           p->size / 1048576.0, (plat_now_ns() - t0) / 1e6, files);
}

// Read in large contiguous blocks, checking for cancellation between them. The immutable index and
// file outlive every lookup. Publish only the checked buffer, never a partially read pack.
// doc: docs/dev/reference/vk-shaders.md#the-static-pack
static int hold(Pack *p, const int *stop) {
    uint64_t start = plat_now_ns();
    uint8_t *buf = malloc((size_t)p->size);
    if (!buf) return 0;
    for (uint64_t off = 0, block; off < p->size; off += block) {
        block = p->size - off;
        if (block > (16u << 20)) block = 16u << 20;
        if (__atomic_load_n(stop, __ATOMIC_ACQUIRE) ||
            plat_file_pread(p->file, buf + off, block, off) != (int64_t)block) {
            free(buf);
            return 0;
        }
    }
    Listing l = {.p = p, .stop = stop};
    if (memcmp(buf, MAGIC, 8) || rd32(buf + 8) != VERSION || rd32(buf + 12) != p->n ||
        memcmp(buf + HEAD_BYTES, p->index, (size_t)p->n * ENTRY_BYTES) ||
        plat_dir_list(p->dir, list_one, &l) < 0 || l.differ || __atomic_load_n(stop, __ATOMIC_ACQUIRE)) {
        if (l.differ) rt_log("vk shader pack: %s/shaders.pack: %s", p->dir, l.first);
        free(buf);
        return 0;
    }
    plat_mutex_lock(&g_lock);
    p->buf = buf;
    plat_mutex_unlock(&g_lock);
    rt_log("vk shader pack: %s/shaders.pack: %.1f MiB read and checked together in %.1f ms", p->dir,
           p->size / 1048576.0, (plat_now_ns() - start) / 1e6);
    return 1;
}

// One preload worker only. No lock over disk I/O, and shutdown joins it before release_all.
// doc: docs/dev/reference/vk-shaders.md#the-static-pack
void vk_pack_hold_indexed(uint64_t budget, const int *stop) {
    for (int i = 0; i < g_np && !__atomic_load_n(stop, __ATOMIC_ACQUIRE); i++) {
        Pack *p = &g_pack[i];
        if (!p->file || p->buf) continue;
        if (p->size <= budget && hold(p, stop)) budget -= p->size;
        else if (!__atomic_load_n(stop, __ATOMIC_ACQUIRE))
            rt_log("vk shader pack: %s/shaders.pack: keeping indexed reads (%s)", p->dir,
                   p->size > budget ? "memory budget" : "whole pack could not be read or verified");
    }
}

// Everything given back (the lock is held); a lazy pack says what it served.
static void release_all(void) {
    for (int i = 0; i < MAX_PACKS; i++) {
        Pack *p = &g_pack[i];
        if (p->file)
            rt_log("vk shader pack: %s/shaders.pack: %llu first uses read from it (%.1f ms in all, longest %.2f ms), %llu refused "
                   "as older than their loose files", p->dir, (unsigned long long)p->lazy_gets, p->lazy_ns / 1e6,
                   p->lazy_max_ns / 1e6, (unsigned long long)p->refused);
        free(p->buf), free(p->index_copy);
        if (p->file) plat_file_close(p->file);
        memset(p, 0, sizeof *p);
    }
    g_np = 0;
}

int vk_pack_open_all(const char *dirs) {
    plat_mutex_lock(&g_lock);
    release_all();
    int used = 0;
    char list[1024];
    snprintf(list, sizeof list, "%s", dirs ? dirs : "");
    for (char *d = list; *d && g_np < MAX_PACKS;) {
        char *end = strchr(d, ';');
        if (end) *end = 0;
        if (*d) open_one(&g_pack[g_np], d), used += in_use(&g_pack[g_np++]);
        if (!end) break;
        d = end + 1;
    }
    plat_mutex_unlock(&g_lock);
    return used;
}

// ---- the record (tools/shaders/pack.py iface_record writes it)
int vk_iface_decode(const uint8_t *r, size_t n, VkIface *f, char *why, size_t cap) {
    memset(f, 0, sizeof *f);
    if (n < REC_HEAD) return snprintf(why, cap, "a record of %zu bytes", n), 0;
    f->stage = r[0] == 255 ? -1 : r[0];
    f->nbind = r[1], f->writes_depth = r[2] & 1, f->kills = r[2] >> 1 & 1, f->layer_is_viewport = r[2] >> 2 & 1;
    f->passthrough = r[2] >> 3 & 1, f->gs_input = (int8_t)r[3];
    f->format = rd32(r + 4), f->outputs_mask = rd32(r + 8), f->inputs_mask = rd32(r + 12);
    f->outputs_generic = rd32(r + 16), f->shared_bytes = rd32(r + 20);
    for (int i = 0; i < 3; i++) f->workgroup[i] = rd32(r + 24 + 4 * i);
    uint16_t needs, refuse;
    memcpy(&needs, r + 36, 2), memcpy(&refuse, r + 38, 2);
    size_t stored = f->nbind <= VK_STAGE_BINDINGS && !refuse ? (size_t)f->nbind : 0;
    if (r[0] > 5 && r[0] != 255) return snprintf(why, cap, "stage %u", r[0]), 0;
    if (needs >= VK_IFACE_NEEDS || refuse >= VK_IFACE_REFUSE || n != REC_HEAD + stored * REC_BINDING + needs + refuse)
        return snprintf(why, cap, "a record of %zu bytes that does not add up", n), 0;
    const uint8_t *b = r + REC_HEAD;
    for (size_t i = 0; i < stored; i++, b += REC_BINDING) {
        VkBinding *o = &f->bind[i];
        o->binding = (uint16_t)(b[0] | b[1] << 8), o->kind = b[2], o->bank = b[3], o->written = b[4], o->atomic = b[5];
        o->shadow = b[6] & 1, o->ms = b[6] >> 1 & 1, o->integer = b[6] >> 2 & 1, o->uinteger = b[6] >> 3 & 1;
        o->byte = rd32(b + 8), o->bank_need = rd32(b + 12);
        memcpy(o->type, b + 16, 24);
        o->type[sizeof o->type - 1] = 0;
        if (o->kind < VKB_UNIFORM_BANK || o->kind > VKB_VIEWPORT_FIX) return snprintf(why, cap, "binding %zu's kind %u", i, o->kind), 0;
    }
    memcpy(f->needs, b, needs), memcpy(f->refuse, b + needs, refuse);
    if (needs && f->needs[needs - 1]) return snprintf(why, cap, "a needs list without its end"), 0;
    return 1;
}

// A lazy pack's entry against its loose files: each must be absent (the pack alone holds it) or the recorded size.
static int loose_differs(const Pack *p, const char *hex, const char *ext, uint64_t want, char *why, size_t cap) {
    char path[1200];
    snprintf(path, sizeof path, "%s/%s.%s", p->dir, hex, ext);
    PlatFile *f = plat_file_open(path);
    if (!f) return 0;
    int64_t got = plat_file_size(f);
    plat_file_close(f);
    if (got == (int64_t)want) return 0;
    snprintf(why, cap, "%s.%s is %lld bytes, the pack's %llu", hex, ext, (long long)got, (unsigned long long)want);
    return 1;
}

static int get_lazy(int dir, const uint8_t key[32], uint8_t **spv, uint64_t *spv_bytes, VkIface *iface, char *why, size_t cap) {
    uint64_t t0 = plat_now_ns();
    plat_mutex_lock(&g_lock);
    Pack *p = &g_pack[dir];
    const uint8_t *e = p->file ? find(p, key) : NULL;
    uint64_t off = 0, n = 0, rec = 0, json = 0;
    PlatFile *file = p->file;
    if (e) off = rd64(e + 32), n = rd32(e + 40), rec = rd32(e + 44), json = rd32(e + 48);
    plat_mutex_unlock(&g_lock);
    if (!e) return 0;
    char hex[65], differ[200] = "";
    hex_of(key, hex);
    if (loose_differs(p, hex, "spv", n, differ, sizeof differ) || loose_differs(p, hex, "json", json, differ, sizeof differ)) {
        plat_mutex_lock(&g_lock);
        if (!p->refused++) {
            snprintf(p->first_refused, sizeof p->first_refused, "%s", differ);
            rt_log("vk shader pack: %s/shaders.pack is older than its folder (%s): that translation is read from its loose "
                   "files; tools/shaders/pack.py makes the pack again", p->dir, differ);
        }
        plat_mutex_unlock(&g_lock);
        return 0;
    }
    uint64_t span = pad8(n) + pad8(rec);
    uint8_t *buf = malloc((size_t)span + 4);
    if (!buf) return snprintf(why, cap, "out of host memory"), -1;
    if (plat_file_pread(file, buf, span, off) != (int64_t)span) {
        free(buf);
        return snprintf(why, cap, "its bytes cannot be read from the pack"), -1;
    }
    if (!vk_iface_decode(buf + pad8(n), (size_t)rec, iface, why, cap)) {
        free(buf);
        return -1;
    }
    *spv = buf, *spv_bytes = n;
    uint64_t ns = plat_now_ns() - t0;
    plat_mutex_lock(&g_lock);
    p->lazy_gets++, p->lazy_ns += ns;
    if (ns > p->lazy_max_ns) p->lazy_max_ns = ns;
    plat_mutex_unlock(&g_lock);
    return 1;
}

int vk_pack_get(int dir, const uint8_t key[32], uint8_t **spv, uint64_t *spv_bytes, VkIface *iface, char *why, size_t cap) {
    int r = 0;
    plat_mutex_lock(&g_lock);
    const Pack *p = dir >= 0 && dir < g_np ? &g_pack[dir] : NULL;
    if (p && p->file && !p->buf) {
        plat_mutex_unlock(&g_lock);
        return get_lazy(dir, key, spv, spv_bytes, iface, why, cap);
    }
    const uint8_t *e = p && p->buf ? find(p, key) : NULL;
    if (e) {
        uint64_t off = rd64(e + 32), n = rd32(e + 40);
        *spv = malloc((size_t)n + 4);
        if (!*spv) {
            snprintf(why, cap, "out of host memory");
            r = -1;
        } else if (!vk_iface_decode(p->buf + off + pad8(n), rd32(e + 44), iface, why, cap)) {
            free(*spv), *spv = NULL, r = -1;
        } else {
            memcpy(*spv, p->buf + off, n), *spv_bytes = n, r = 1;
        }
    }
    plat_mutex_unlock(&g_lock);
    return r;
}

// A compute shader alone specifies a complete pipeline. Collect those keys even if there
// is too little free memory to preload the entire pack. Never read a stale or freed index.
// doc: docs/dev/reference/vk-pipelines.md#made-ahead
static size_t collect_keys(VkPackKey **out, int compute) {
    plat_mutex_lock(&g_lock);
    size_t total = 0, k = 0;
    for (int i = 0; i < g_np; i++) {
        const Pack *p = &g_pack[i];
        if (!compute) total += p->buf ? p->n : 0;
        else if (in_use(p))
            for (uint32_t j = 0; j < p->n; j++) total += p->index[(size_t)j * ENTRY_BYTES + 52] == 5;
    }
    *out = total ? malloc(total * sizeof **out) : NULL;
    for (int i = 0; *out && i < g_np; i++) {
        const Pack *p = &g_pack[i];
        if (compute ? !in_use(p) : !p->buf) continue;
        for (uint32_t j = 0; j < p->n; j++) {
            const uint8_t *e = p->index + (size_t)j * ENTRY_BYTES;
            if (compute && e[52] != 5) continue;
            memcpy((*out)[k].key, e, 32), (*out)[k++].stage = e[52];
        }
    }
    plat_mutex_unlock(&g_lock);
    if (total && !*out) rt_log("vk shader pack: not enough memory to list %zu keys", total);
    return *out ? k : 0;
}

// ---- the translations a start needs, in the file's order. doc: docs/dev/reference/vk-shaders.md#on-a-hard-disk
// After SavageWindRecomp runtime/nvn/vulkan/cache_pack.c (cache_pack_read_ahead) @
// a1dbf05a6cf2c54882dba41ea5572589e33629c6 (MIT, Copyright (c) 2026 Revivedx and the Savage Wind Recomp contributors):
// the pack read in file order through a buffer when it is on a drive with a seek penalty, nothing kept. Changed: only the
// entries the start asks for (its pack is read whole; ours is 655 MiB, of which a start uses a tenth).
static int by_place(const void *a, const void *b) {
    const VkPackSpan *x = a, *y = b;
    if (x->dir != y->dir) return x->dir < y->dir ? -1 : 1;
    return x->off < y->off ? -1 : x->off > y->off;
}

size_t vk_pack_order(VkPackSpan *s, size_t n, uint64_t gap) {
    if (!n) return 0;
    qsort(s, n, sizeof *s, by_place);
    size_t k = 0;
    for (size_t i = 1; i < n; i++) {
        uint64_t end = s[k].off + s[k].n;
        if (s[i].dir != s[k].dir || s[i].off > end + gap) s[++k] = s[i];
        else if (s[i].off + s[i].n > end) s[k].n = s[i].off + s[i].n - s[k].off;
    }
    return k + 1;
}

int vk_pack_on_hard_disk(void) {
    int seeks = 0;
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < g_np; i++) seeks |= g_pack[i].file && plat_path_seeks(g_pack[i].dir);
    plat_mutex_unlock(&g_lock);
    return seeks;
}

uint64_t vk_pack_read_ahead(const VkPackKey *keys, size_t n, const int *stop) {
    enum { PIECE = 4 << 20, GAP = 512 << 10 };   // reading 512 KiB on takes a hard disk less than a seek
    VkPackSpan *s = malloc((n ? n : 1) * sizeof *s);
    uint8_t *buf = malloc(PIECE);
    size_t k = 0;
    uint64_t done = 0;
    plat_mutex_lock(&g_lock);
    for (size_t i = 0; s && i < n; i++)
        for (int d = 0; d < g_np; d++) {   // the first folder that has it serves it (vk_shader.c)
            const uint8_t *e = in_use(&g_pack[d]) ? find(&g_pack[d], keys[i].key) : NULL;
            if (!e) continue;
            if (g_pack[d].file && !g_pack[d].buf)
                s[k++] = (VkPackSpan){(uint32_t)d, rd64(e + 32), pad8(rd32(e + 40)) + pad8(rd32(e + 44))};
            break;
        }
    plat_mutex_unlock(&g_lock);
    k = s && buf ? vk_pack_order(s, k, GAP) : 0;
    for (size_t i = 0; i < k; i++)   // the handles stay open to vk_pack_shutdown, after the threads that read
        for (uint64_t at = 0, part; at < s[i].n; at += part) {
            part = s[i].n - at < PIECE ? s[i].n - at : PIECE;
            if (__atomic_load_n(stop, __ATOMIC_ACQUIRE) ||
                plat_file_pread(g_pack[s[i].dir].file, buf, part, s[i].off + at) != (int64_t)part) goto out;
            done += part;
        }
out:
    free(s), free(buf);
    return done;
}

size_t vk_pack_keys(VkPackKey **out) { return collect_keys(out, 0); }
size_t vk_pack_compute_keys(VkPackKey **out) { return collect_keys(out, 1); }

void vk_pack_close_all(void) {   // the packs held in memory; a lazy pack stays for the run (vk_pack_shutdown)
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < MAX_PACKS; i++) free(g_pack[i].buf), g_pack[i].buf = NULL;
    plat_mutex_unlock(&g_lock);
}

void vk_pack_shutdown(void) {
    plat_mutex_lock(&g_lock);
    release_all();
    plat_mutex_unlock(&g_lock);
}
