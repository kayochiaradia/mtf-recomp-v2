// The pipeline key list: one record per graphics pipeline a run made for a draw, kept beside the pipeline cache, so
// that the next start can make those pipelines before their draws. doc: docs/dev/reference/vk-pipelines.md#the-key-list
//
// File <vk-cache-dir>/vk-pipeline-keys-<vendor>-<device>.bin: a header (magic, version, record size, count), then the
// records. A record names its shaders by key (SHA-256 of control and code: the same in every run), not by the run's
// ids, and holds the rest of the pipeline's key (VkGfxKey) with those ids zeroed, then a hash of its bytes. Records are
// deduplicated by that hash and bounded (MAX_RECS). A file with another magic, version or record size is refused and
// written again from this run's records; a cut file, one with bytes past its count or with a record whose hash or
// fields are wrong keeps its whole, valid records and is written again. The file is written whole and atomically
// (plat_file_replace) by the cache saver and at the end of the run, when there is something new. Adapted from
// mkw-recomp's pipe/vk_pipe_keys.c (MIT, 67e85335): the record of the state with the shaders named by key, the set of
// record hashes, the rule for a cut file (THIRD_PARTY_NOTICES.md).
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vk_int.h"

static const char MAGIC[8] = {'M', 'T', 'F', 'P', 'K', 'E', 'Y', 'S'};
enum { KEYS_VERSION = 1, SEEN = 65536 };   // the set of hashes: twice MAX_RECS, a power of two
typedef struct { char magic[8]; uint32_t version, rec_size, count, reserved; } KeysHeader;
_Static_assert(sizeof(KeysHeader) == 24, "the key file's header is 24 bytes (tools/gfx/pipe_keys.py)");
_Static_assert(sizeof(VkGfxKey) == 224 && offsetof(VkGfxKey, point_size) == 220, "VkGfxKey has no hidden padding");
_Static_assert(sizeof(VkKeyRec) == 392 && offsetof(VkKeyRec, hash) == 384, "tools/gfx/pipe_keys.py reads this layout");
_Static_assert(SEEN >= 2 * VK_KEYS_MAX, "the hash set stays at most half full");

static PlatMutex g_lock;            // everything below
static VkKeyRec *g_rec;             // the file's records, then this run's new ones, in the order first made
static size_t g_n, g_cap;
static size_t g_written;            // records the file holds (as read, or as last written)
static size_t g_from_file;          // records read from the file at the start (the first of g_rec)
static int g_rewrite;              // the file must be written even with nothing new (refused, cut, bad records)
static uint64_t *g_seen;            // open addressing; 0 empty. NULL: the list is not kept (--vk-prewarm 0)
static uint64_t g_dropped, g_writes;
static char g_path[1200];

static uint64_t rec_hash(const VkKeyRec *r) {
    const uint8_t *p = (const uint8_t *)r;
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < offsetof(VkKeyRec, hash); i++) h = (h ^ p[i]) * 0x100000001b3ull;
    return h ? h : 1;
}

static int seen_add(uint64_t *set, uint64_t h) {   // 1 when h was new
    size_t j = (size_t)h & (SEEN - 1);
    while (set[j]) {
        if (set[j] == h) return 0;
        j = (j + 1) & (SEEN - 1);
    }
    set[j] = h;
    return 1;
}

// The formats a key may hold: none (0), the core ones and A1B5G5R5_UNORM_PACK16_KHR (vk_format.c's only other one).
static int known_format(uint32_t f) { return f <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK || f == 1000470000u; }

int vk_keys_rec_check(const VkKeyRec *r, char *why, size_t cap) {
    static const uint8_t none[32];
    const VkGfxKey *k = &r->state;
    if (r->hash != rec_hash(r)) return snprintf(why, cap, "its hash does not match its bytes"), 0;
    if (!memcmp(r->key[0], none, 32)) return snprintf(why, cap, "no vertex shader"), 0;
    for (int i = 0; i < 5; i++)
        if (k->shader[i]) return snprintf(why, cap, "a shader named by a run's id"), 0;
    for (int t = 0; t < 8; t++)
        if (!known_format(k->color_fmt[t])) return snprintf(why, cap, "target %d's format %u", t, k->color_fmt[t]), 0;
    if (!known_format(k->depth_fmt) || !known_format(k->stencil_fmt))
        return snprintf(why, cap, "depth or stencil format %u/%u", k->depth_fmt, k->stencil_fmt), 0;
    int topo = k->topology_class;
    if (topo != VK_PRIMITIVE_TOPOLOGY_POINT_LIST && topo != VK_PRIMITIVE_TOPOLOGY_LINE_LIST &&
        topo != VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST && topo != VK_PRIMITIVE_TOPOLOGY_PATCH_LIST)
        return snprintf(why, cap, "topology class %d", topo), 0;
    if (!k->samples || k->samples > 64 || (k->samples & (k->samples - 1)))
        return snprintf(why, cap, "%u samples", k->samples), 0;
    if (!k->patch_points || k->patch_points > 32) return snprintf(why, cap, "%u patch points", k->patch_points), 0;
    if (k->polygon_mode > 3 || k->depth_clamp > 1 || k->a2c > 1 || k->depth_minus_one > 1 || k->logic_op > 15 ||
        k->blend_enable > 0xff || k->vinstance > 0xffff || k->vp_fix > 1 || k->pad[0] || k->pad[1])
        return snprintf(why, cap, "a field out of its range"), 0;
    if (!isfinite(k->point_size) || k->point_size < 0 || k->point_size > 8192)
        return snprintf(why, cap, "point size %g", k->point_size), 0;
    return 1;
}

void vk_keys_rec_make(VkKeyRec *r, const VkGfxKey *k, VkShader *const st[5]) {
    memset(r, 0, sizeof *r);
    for (int i = 0; i < 5; i++)
        for (int b = 0; st[i] && b < 32; b++) {
            unsigned v = 0;
            sscanf(st[i]->key + 2 * b, "%2x", &v);
            r->key[i][b] = (uint8_t)v;
        }
    r->state = *k;
    memset(r->state.shader, 0, sizeof r->state.shader);
    r->hash = rec_hash(r);
}

int vk_keys_parse(const uint8_t *data, size_t size, VkKeyRec **out, size_t *n, uint64_t *bad, char *why,
                  size_t cap) {
    *out = NULL, *n = 0, *bad = 0;
    KeysHeader h;
    if (size < sizeof h) return snprintf(why, cap, "%zu bytes: no header", size), 0;
    memcpy(&h, data, sizeof h);
    if (memcmp(h.magic, MAGIC, 8) || h.version != KEYS_VERSION || h.rec_size != sizeof(VkKeyRec))
        return snprintf(why, cap, "another format (version %u, records of %u bytes; this build: %d, %zu)", h.version,
                        h.rec_size, KEYS_VERSION, sizeof(VkKeyRec)), 0;
    size_t whole = (size - sizeof h) / sizeof(VkKeyRec), count = h.count < whole ? h.count : whole;
    int ok = 1;
    if (h.count != whole || (size - sizeof h) % sizeof(VkKeyRec))
        ok = 0, snprintf(why, cap, "%u records said, %zu bytes after the header: %zu whole records kept", h.count,
                         size - sizeof h, count);
    if (count > VK_KEYS_MAX) ok = 0, count = VK_KEYS_MAX, snprintf(why, cap, "more than %d records", VK_KEYS_MAX);
    VkKeyRec *r = malloc((count ? count : 1) * sizeof *r);
    uint64_t *set = calloc(SEEN, sizeof *set);
    if (!r || !set) return free(r), free(set), snprintf(why, cap, "out of host memory"), 0;
    char one[160];
    for (size_t i = 0; i < count; i++) {
        memcpy(&r[*n], data + sizeof h + i * sizeof *r, sizeof *r);
        if (!vk_keys_rec_check(&r[*n], one, sizeof one)) {
            if (!*bad) snprintf(why, cap, "record %zu refused: %s", i, one);
            ++*bad, ok = 0;
        } else if (!seen_add(set, r[*n].hash)) {
            ok = 0, snprintf(why, cap, "record %zu repeats an earlier one", i);
        } else {
            ++*n;
        }
    }
    free(set);
    *out = r;
    return ok;
}

uint8_t *vk_keys_bytes(const VkKeyRec *r, size_t n, size_t *size) {
    *size = sizeof(KeysHeader) + n * sizeof *r;
    uint8_t *b = malloc(*size);
    if (!b) return NULL;
    KeysHeader h = {{0}, KEYS_VERSION, sizeof *r, (uint32_t)n, 0};
    memcpy(h.magic, MAGIC, 8);
    memcpy(b, &h, sizeof h);
    if (n) memcpy(b + sizeof h, r, n * sizeof *r);
    return b;
}

void vk_keys_open(void) {
    plat_mutex_lock(&g_lock);
    snprintf(g_path, sizeof g_path, "%s/vk-pipeline-keys-%04x-%04x.bin", g_vkcfg.cache_dir, g_vk.props.vendorID,
             g_vk.props.deviceID);
    g_seen = calloc(SEEN, sizeof *g_seen);
    g_rec = NULL, g_n = g_cap = g_written = g_from_file = 0, g_rewrite = 0, g_dropped = g_writes = 0;
    uint64_t size = 0, bad = 0;
    uint8_t *data = g_seen ? plat_file_read(g_path, &size) : NULL;
    int found = data != NULL;
    char why[200] = "";
    if (data) {
        g_rewrite = !vk_keys_parse(data, size, &g_rec, &g_n, &bad, why, sizeof why);
        g_cap = g_n, g_from_file = g_n, g_written = g_rewrite ? 0 : g_n;
        for (size_t i = 0; i < g_n; i++) seen_add(g_seen, g_rec[i].hash);
    }
    free(data);
    int kept = g_seen != NULL, rewrite = g_rewrite;
    size_t n = g_n;
    plat_mutex_unlock(&g_lock);
    if (!kept) rt_log("vk keys: out of host memory: no pipeline key list this run");
    else if (!found) rt_log("vk keys: %s: no list yet (written when pipelines are made)", g_path);
    else rt_log("vk keys: %s: %zu pipelines listed%s%s%s", g_path, n, rewrite ? " (it is written again: " : "",
                rewrite ? why : "", rewrite ? ")" : "");
}

void vk_keys_note(const VkGfxKey *k, VkShader *const st[5]) {
    VkKeyRec r;
    vk_keys_rec_make(&r, k, st);
    plat_mutex_lock(&g_lock);
    if (g_seen && seen_add(g_seen, r.hash)) {
        if (g_n == VK_KEYS_MAX) {
            if (!g_dropped++) rt_log("vk keys: the list holds %d pipelines: new ones are not listed", VK_KEYS_MAX);
        } else {
            if (g_n == g_cap) {
                size_t cap = g_cap ? g_cap * 2 : 256;
                VkKeyRec *t = realloc(g_rec, cap * sizeof *t);
                if (t) g_rec = t, g_cap = cap;
            }
            if (g_n < g_cap) g_rec[g_n++] = r;
        }
    }
    plat_mutex_unlock(&g_lock);
}

int vk_keys_flush(void) {
    plat_mutex_lock(&g_lock);
    if (!g_seen || (g_n == g_written && !g_rewrite)) {
        plat_mutex_unlock(&g_lock);
        return 0;
    }
    size_t n = g_n, size = 0;
    uint8_t *b = vk_keys_bytes(g_rec, n, &size);
    plat_mutex_unlock(&g_lock);
    uint64_t t0 = plat_now_ns();
    int ok = b && plat_file_replace(g_path, b, size);
    free(b);
    plat_mutex_lock(&g_lock);
    if (ok) g_written = n, g_rewrite = 0, g_writes++;
    plat_mutex_unlock(&g_lock);
    if (ok) rt_log("vk keys: %zu pipelines listed in %s (%zu bytes, %.1f ms)", n, g_path, size, (plat_now_ns() - t0) / 1e6);
    else rt_log("vk keys: %s could not be written", g_path);
    return ok;
}

VkKeyRec *vk_keys_list(size_t *n) {
    plat_mutex_lock(&g_lock);
    VkKeyRec *r = g_from_file ? malloc(g_from_file * sizeof *r) : NULL;
    *n = r ? g_from_file : 0;
    if (r) memcpy(r, g_rec, g_from_file * sizeof *r);
    plat_mutex_unlock(&g_lock);
    return r;
}

void vk_keys_close(void) {
    plat_mutex_lock(&g_lock);
    if (g_seen)
        rt_log("vk keys: %zu pipelines in the list at the end, %zu of them new this run; written %llu times; %llu not "
               "listed (the list was full)", g_n, g_n - g_from_file, (unsigned long long)g_writes,
               (unsigned long long)g_dropped);
    free(g_rec), free(g_seen);
    g_rec = NULL, g_seen = NULL, g_n = g_cap = g_written = g_from_file = 0;
    plat_mutex_unlock(&g_lock);
}
