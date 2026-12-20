// The pipeline key list: one record per graphics or compute pipeline a run made for a draw or a dispatch, kept beside
// the pipeline cache, so that the next start can make those pipelines before their draws. doc: docs/dev/reference/vk-pipelines.md#the-key-list
//
// File <vk-cache-dir>/vk-pipeline-keys-<vendor>-<device>.bin: a header (magic, version, record size, count), then the
// records. A record names its shaders by key (SHA-256 of control and code: the same in every run), not by the run's
// ids, and holds the rest of the pipeline's key (VkGfxKey) with those ids zeroed, then a hash of its bytes. A compute
// record has only its compute shader's key (the sixth) and a zero state. Records are deduplicated by that hash and
// bounded (MAX_RECS). A file with another magic or record size is refused and written again from this run's records;
// a version 1 file (graphics records of 392 bytes, before 2026-12-11) is read, converted, and written again as version
// 2 at the end of the run; a cut file, one with bytes past its count or with a record whose hash or
// fields are wrong keeps its whole, valid records and is written again. The file is written whole and atomically
// (plat_file_replace) by the cache saver and at the end of the run, when there is something new. The shipped list's
// records (vk_pipe_states.c) are held back: put in the set of hashes, not in the list, so this PC's list keeps what the
// shipped list lacks (vk-pipelines.md#the-shipped-list). Adapted from
// mkw-recomp's pipe/vk_pipe_keys.c (MIT, 67e85335): the record of the state with the shaders named by key, the set of
// record hashes, the rule for a cut file (THIRD_PARTY_NOTICES.md).
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vk_int.h"

static const char MAGIC[8] = {'M', 'T', 'F', 'P', 'K', 'E', 'Y', 'S'};
// The set of hashes: this PC's records and those held back for the shipped list (each at most VK_KEYS_MAX), twice
// that, a power of two
enum { KEYS_VERSION = 2, LEGACY_VERSION = 1, LEGACY_REC = 392, SEEN = 131072 };
typedef struct { char magic[8]; uint32_t version, rec_size, count, reserved; } KeysHeader;
_Static_assert(sizeof(KeysHeader) == 24, "the key file's header is 24 bytes (tools/gfx/pipe_keys.py)");
_Static_assert(sizeof(VkGfxKey) == 224 && offsetof(VkGfxKey, point_size) == 220, "VkGfxKey has no hidden padding");
_Static_assert(sizeof(VkKeyRec) == 424 && offsetof(VkKeyRec, hash) == 416, "tools/gfx/pipe_keys.py reads this layout");
_Static_assert(SEEN >= 2 * (2 * VK_KEYS_MAX), "the hash set stays at most half full");

static PlatMutex g_lock;            // everything below
static VkKeyRec *g_rec;             // the file's records, then this run's new ones, in the order first made
static size_t g_n, g_cap;
static size_t g_written;            // records the file holds (as read, or as last written)
static size_t g_from_file;          // records read from the file at the start (the first of g_rec)
static int g_rewrite;              // the file must be written even with nothing new (refused, cut, bad records)
static uint64_t *g_seen;            // open addressing; 0 empty. NULL: the list is not kept (--vk-prewarm 0)
static uint64_t g_dropped, g_writes, g_held;   // g_held: the shipped list's records held back (in g_seen, not g_rec)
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
    static const VkGfxKey zero;
    const VkGfxKey *k = &r->state;
    if (r->hash != rec_hash(r)) return snprintf(why, cap, "its hash does not match its bytes"), 0;
    if (memcmp(r->key[5], none, 32)) {   // a compute pipeline: its shader and nothing else
        for (int i = 0; i < 5; i++)
            if (memcmp(r->key[i], none, 32)) return snprintf(why, cap, "a compute shader and a graphics stage"), 0;
        return memcmp(&r->state, &zero, sizeof zero) ? snprintf(why, cap, "a compute pipeline with a state"), 0 : 1;
    }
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
        k->blend_enable > 0xff || k->vinstance > 0xffff || k->vp_fix > 1 || k->fxaa_off || k->pad)
        return snprintf(why, cap, "a field out of its range"), 0;
    if (!isfinite(k->point_size) || k->point_size < 0 || k->point_size > 8192)
        return snprintf(why, cap, "point size %g", k->point_size), 0;
    return 1;
}

// All callers use VkShader.key, exactly 64 lowercase hex digits, checked by vk_shader_by_key or made from SHA-256.
static unsigned nibble(char c) { return c <= '9' ? c - '0' : c - 'a' + 10; }

void vk_keys_shader_bytes(uint8_t out[32], const char *hex) {
    for (int b = 0; b < 32; b++) out[b] = (uint8_t)((nibble(hex[2 * b]) << 4) | nibble(hex[2 * b + 1]));
}

void vk_keys_rec_make(VkKeyRec *r, const VkGfxKey *k, VkShader *const st[6]) {
    memset(r, 0, sizeof *r);
    for (int i = 0; i < 5; i++)
        if (st[i]) vk_keys_shader_bytes(r->key[i], st[i]->key);
    r->state = *k;
    memset(r->state.shader, 0, sizeof r->state.shader);
    r->hash = rec_hash(r);
}

void vk_keys_rec_make_compute(VkKeyRec *r, const VkShader *cs) {
    memset(r, 0, sizeof *r);
    vk_keys_shader_bytes(r->key[5], cs->key);
    r->hash = rec_hash(r);
}

void vk_keys_rec_seal(VkKeyRec *r) { r->hash = rec_hash(r); }

// Older runs kept the last patch size even on unrelated triangle draws. A valid compute record has no state.
// doc: docs/dev/reference/vk-pipelines.md#made-ahead
int vk_keys_normalize(VkKeyRec *r) {
    VkGfxKey *k = &r->state;
    if (!k->patch_points || k->patch_points == 3 || k->topology_class == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST) return 0;
    k->patch_points = 3;
    vk_keys_rec_seal(r);
    return 1;
}

// A version 1 record (five keys, the state, its own hash over 384 bytes) as a current one. 0 when its hash is wrong.
static int legacy_rec(const uint8_t *src, VkKeyRec *r) {
    uint64_t h = 0xcbf29ce484222325ull, want;
    for (size_t i = 0; i < LEGACY_REC - 8; i++) h = (h ^ src[i]) * 0x100000001b3ull;
    memcpy(&want, src + LEGACY_REC - 8, 8);
    if ((h ? h : 1) != want) return 0;
    memset(r, 0, sizeof *r);
    memcpy(r->key, src, 5 * 32);
    memcpy(&r->state, src + 5 * 32, sizeof r->state);
    r->hash = rec_hash(r);
    return 1;
}

int vk_keys_parse(const uint8_t *data, size_t size, VkKeyRec **out, size_t *n, uint64_t *bad, char *why,
                  size_t cap) {
    *out = NULL, *n = 0, *bad = 0;
    KeysHeader h;
    if (size < sizeof h) return snprintf(why, cap, "%zu bytes: no header", size), 0;
    memcpy(&h, data, sizeof h);
    int legacy = !memcmp(h.magic, MAGIC, 8) && h.version == LEGACY_VERSION && h.rec_size == LEGACY_REC;
    size_t rec_size = legacy ? LEGACY_REC : sizeof(VkKeyRec);
    if (memcmp(h.magic, MAGIC, 8) || (!legacy && (h.version != KEYS_VERSION || h.rec_size != sizeof(VkKeyRec))))
        return snprintf(why, cap, "another format (version %u, records of %u bytes; this build: %d, %zu)", h.version,
                        h.rec_size, KEYS_VERSION, sizeof(VkKeyRec)), 0;
    size_t whole = (size - sizeof h) / rec_size, count = h.count < whole ? h.count : whole;
    int ok = !legacy;
    if (legacy) snprintf(why, cap, "a version 1 list (graphics pipelines only): its %zu records are kept; compute pipelines "
                         "are listed from this run on", count);
    if (h.count != whole || (size - sizeof h) % rec_size)
        ok = 0, snprintf(why, cap, "%u records said, %zu bytes after the header: %zu whole records kept", h.count,
                         size - sizeof h, count);
    if (count > VK_KEYS_MAX) ok = 0, count = VK_KEYS_MAX, snprintf(why, cap, "more than %d records", VK_KEYS_MAX);
    VkKeyRec *r = malloc((count ? count : 1) * sizeof *r);
    uint64_t *set = calloc(SEEN, sizeof *set);
    if (!r || !set) return free(r), free(set), snprintf(why, cap, "out of host memory"), 0;
    char one[160];
    for (size_t i = 0; i < count; i++) {
        const uint8_t *src = data + sizeof h + i * rec_size;
        if (legacy ? !legacy_rec(src, &r[*n]) : (memcpy(&r[*n], src, sizeof *r), 0)) {
            if (!*bad) snprintf(why, cap, "record %zu refused: its hash does not match its bytes", i);
            ++*bad, ok = 0;
        } else if (!vk_keys_rec_check(&r[*n], one, sizeof one)) {
            if (!*bad) snprintf(why, cap, "record %zu refused: %s", i, one);
            ++*bad, ok = 0;
        } else {
            if (vk_keys_normalize(&r[*n]) && ok)
                ok = 0, snprintf(why, cap, "an unused patch size from an earlier build");
            if (seen_add(set, r[*n].hash)) ++*n;
            else if (ok) ok = 0, snprintf(why, cap, "record %zu repeats an earlier one", i);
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
    g_rec = NULL, g_n = g_cap = g_written = g_from_file = 0, g_rewrite = 0, g_dropped = g_writes = g_held = 0;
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

static void note(const VkKeyRec *rec) {
    const VkKeyRec r = *rec;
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

void vk_keys_note(const VkGfxKey *k, VkShader *const st[6]) {
    VkKeyRec r;
    vk_keys_rec_make(&r, k, st);
    note(&r);
}

void vk_keys_note_compute(const VkShader *cs) {
    VkKeyRec r;
    vk_keys_rec_make_compute(&r, cs);
    note(&r);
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

// doc: docs/dev/reference/vk-pipelines.md#the-shipped-list
// The shipped list's records go into the set of hashes without being listed: a draw of one of them is not added to
// this PC's list, which keeps what the shipped list lacks (what a merge into it needs). At most VK_KEYS_MAX.
void vk_keys_hold_back(const VkKeyRec *r, size_t n) {
    plat_mutex_lock(&g_lock);
    for (size_t i = 0; g_seen && i < n && g_held < VK_KEYS_MAX; i++)
        if (seen_add(g_seen, r[i].hash)) g_held++;
    plat_mutex_unlock(&g_lock);
}

void vk_keys_close(void) {
    plat_mutex_lock(&g_lock);
    if (g_seen)
        rt_log("vk keys: %zu pipelines in the list at the end, %zu of them new this run; written %llu times; %llu not "
               "listed (the list was full); %llu of the shipped list's not listed here", g_n, g_n - g_from_file,
               (unsigned long long)g_writes, (unsigned long long)g_dropped, (unsigned long long)g_held);
    free(g_rec), free(g_seen);
    g_rec = NULL, g_seen = NULL, g_n = g_cap = g_written = g_from_file = 0;
    plat_mutex_unlock(&g_lock);
}
