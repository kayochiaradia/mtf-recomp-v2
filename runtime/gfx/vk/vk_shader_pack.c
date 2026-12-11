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
    uint8_t *buf;          // the whole file; NULL: this folder has no pack in use
    uint64_t size;
    uint32_t n;
    const uint8_t *index;  // n entries of ENTRY_BYTES, sorted by key
} Pack;

static PlatMutex g_lock;   // the buffers: a lookup copies under it, the close frees under it
static Pack g_pack[MAX_PACKS];
static int g_np;           // folders of the list (a place in it is a folder's number, empty ones skipped)

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t rd64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static uint64_t pad8(uint64_t n) { return (n + 7) & ~7ull; }

// The pack's structure: the header, the index in order, every entry's bytes inside the file. 1 whole.
static int check(const Pack *p, char *why, size_t cap) {
    if (p->size < HEAD_BYTES || memcmp(p->buf, MAGIC, 8)) return snprintf(why, cap, "not a pack of shaders"), 0;
    uint32_t version = rd32(p->buf + 8), n = rd32(p->buf + 12);
    if (version != VERSION) return snprintf(why, cap, "pack version %u (this build reads %d)", version, VERSION), 0;
    if (n > (1u << 20) || HEAD_BYTES + (uint64_t)n * ENTRY_BYTES > p->size)
        return snprintf(why, cap, "%u entries do not fit in %llu bytes", n, (unsigned long long)p->size), 0;
    const uint8_t *e = p->buf + HEAD_BYTES;
    uint64_t data = HEAD_BYTES + (uint64_t)n * ENTRY_BYTES;
    for (uint32_t i = 0; i < n; i++, e += ENTRY_BYTES) {
        uint64_t off = rd64(e + 32), spv = rd32(e + 40), rec = rd32(e + 44);
        if (i && memcmp(e - ENTRY_BYTES, e, 32) >= 0) return snprintf(why, cap, "entry %u is not after the one before", i), 0;
        if (off < data || off & 7 || off + pad8(spv) + pad8(rec) > p->size || spv < 20 || spv % 4 || e[52] > 5)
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

typedef struct { const Pack *p; uint64_t differ; char first[80]; } Listing;
// A loose file of a key the pack holds must be the size the pack recorded (the pack is made from those files).
static int list_one(void *ctx, const char *name, int is_dir, uint64_t size) {
    Listing *l = ctx;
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

static void open_one(Pack *p, const char *dir) {
    char path[1200], why[200] = "";
    snprintf(path, sizeof path, "%s/shaders.pack", dir);
    uint64_t t0 = plat_now_ns();
    p->buf = plat_file_read(path, &p->size);
    if (!p->buf) {
        if (plat_file_exists(path)) rt_log("vk shader pack: %s cannot be read: the loose files are read", path);
        return;   // no pack there: the usual state of a folder nothing packed
    }
    if (!check(p, why, sizeof why)) {
        rt_log("vk shader pack: %s cannot be used (%s): the loose files are read; tools/shaders/pack.py makes it again", path, why);
        free(p->buf), p->buf = NULL;
        return;
    }
    p->n = rd32(p->buf + 12), p->index = p->buf + HEAD_BYTES;
    Listing l = {p, 0, ""};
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

int vk_pack_open_all(const char *dirs) {
    plat_mutex_lock(&g_lock);
    g_np = 0;
    memset(g_pack, 0, sizeof g_pack);
    int used = 0;
    char list[1024];
    snprintf(list, sizeof list, "%s", dirs ? dirs : "");
    for (char *d = list; *d && g_np < MAX_PACKS;) {
        char *end = strchr(d, ';');
        if (end) *end = 0;
        if (*d) open_one(&g_pack[g_np], d), used += g_pack[g_np++].buf != NULL;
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

int vk_pack_get(int dir, const uint8_t key[32], uint8_t **spv, uint64_t *spv_bytes, VkIface *iface, char *why, size_t cap) {
    int r = 0;
    plat_mutex_lock(&g_lock);
    const Pack *p = dir >= 0 && dir < g_np ? &g_pack[dir] : NULL;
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

size_t vk_pack_keys(VkPackKey **out) {
    plat_mutex_lock(&g_lock);
    size_t total = 0, k = 0;
    for (int i = 0; i < g_np; i++) total += g_pack[i].buf ? g_pack[i].n : 0;
    *out = total ? malloc(total * sizeof **out) : NULL;
    for (int i = 0; *out && i < g_np; i++)
        for (uint32_t j = 0; g_pack[i].buf && j < g_pack[i].n; j++) {
            const uint8_t *e = g_pack[i].index + (size_t)j * ENTRY_BYTES;
            memcpy((*out)[k].key, e, 32), (*out)[k++].stage = e[52];
        }
    plat_mutex_unlock(&g_lock);
    return *out ? k : 0;
}

void vk_pack_close_all(void) {
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < MAX_PACKS; i++) free(g_pack[i].buf), g_pack[i].buf = NULL;
    g_np = 0;
    plat_mutex_unlock(&g_lock);
}
