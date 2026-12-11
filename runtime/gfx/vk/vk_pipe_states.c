// The shipped pipeline state list: the pipelines PCs made for the game's draws and dispatches, merged into one sorted
// text file in the repository (assets/pipeline-states/pipeline-states.txt, tools/gfx/pipe_states.py), read at the start
// so that a first start, and a court or mode this PC never drew, makes those pipelines ahead of their draws as well.
// doc: docs/dev/reference/vk-pipelines.md#the-shipped-list
//
// The text: lines starting with '#' and empty lines are comments; the first other line is the header
// "mtf-pipeline-states 1"; then one record a line, its fields as name=value separated by spaces. A compute record is
// "cs=<key>" alone. A graphics record has its shader keys (vs fs gs tcs tes) and the fields of its state (VkGfxKey, the
// shader ids left out) that differ from the defaults in FIELDS. Keys are 64 lower-case hex digits; formats are the
// format table's VkFormat numbers (vk_format.c), which this device may map (vk_format_device: D24 depth without D24).
// A line with an unknown, repeated or malformed field, or a state vk_keys_rec_check refuses, is refused alone.
// The idea of a list of states shipped in the repository is Longshot's (GPL-3, ideas only:
// docs/research/pipeline-states-longshot.md); the format and the code are this project's.
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/cfg_store.h"
#include "vk_int.h"

static const char HEADER[] = "mtf-pipeline-states 1";

enum { K_KEY, K_HEX, K_DEC, K_BLEND, K_FLOAT };
typedef struct {
    const char *name;   // an indexed field's name is followed by its index: va0..va15, ct0..ct7, bl0..bl7
    uint8_t kind, count, size;   // count: values (indexed: 16 or 8), size: bytes of one value
    uint16_t at;                 // its offset in VkKeyRec
    uint32_t def;                // a graphics record's value when its line leaves the field out
} StateField;

#define S(f) (uint16_t)(offsetof(VkKeyRec, state) + offsetof(VkGfxKey, f))
// The order of a line's fields (tools/gfx/pipe_states.py FIELDS is the same table: tests/test_pipe_states.py compares).
static const StateField FIELDS[] = {
    {"vs", K_KEY, 1, 32, (uint16_t)offsetof(VkKeyRec, key[0]), 0},
    {"fs", K_KEY, 1, 32, (uint16_t)offsetof(VkKeyRec, key[1]), 0},
    {"gs", K_KEY, 1, 32, (uint16_t)offsetof(VkKeyRec, key[2]), 0},
    {"tcs", K_KEY, 1, 32, (uint16_t)offsetof(VkKeyRec, key[3]), 0},
    {"tes", K_KEY, 1, 32, (uint16_t)offsetof(VkKeyRec, key[4]), 0},
    {"cs", K_KEY, 1, 32, (uint16_t)offsetof(VkKeyRec, key[5]), 0},
    {"va", K_HEX, 16, 4, S(vattr), 0},              // NVN vertex attribute words of the locations the vertex shader reads
    {"inst", K_HEX, 1, 4, S(vinstance), 0},         // streams read per instance
    {"smask", K_HEX, 1, 4, S(sample_mask), 1},
    {"ct", K_DEC, 8, 4, S(color_fmt), 0},           // VkFormat per target (0: none)
    {"depth", K_DEC, 1, 4, S(depth_fmt), 0},
    {"stencil", K_DEC, 1, 4, S(stencil_fmt), 0},
    {"blend", K_HEX, 1, 4, S(blend_enable), 0},     // blending on, per target
    {"cmask", K_HEX, 1, 4, S(channel_mask), 0xffffffffu},
    {"bl", K_BLEND, 8, 6, S(blend), 0},             // per target: src, dst, src_a, dst_a, eq, eq_a (NVN), a byte each
    {"cint", K_HEX, 1, 1, S(color_int), 0},         // targets with an integer format
    {"topo", K_DEC, 1, 1, S(topology_class), 3},    // VkPrimitiveTopology of the class (3: triangle list)
    {"samples", K_DEC, 1, 1, S(samples), 1},
    {"poly", K_DEC, 1, 1, S(polygon_mode), 2},      // 0 points, 1 lines, 2 fill
    {"patch", K_DEC, 1, 1, S(patch_points), 3},
    {"clamp", K_DEC, 1, 1, S(depth_clamp), 0},
    {"a2c", K_DEC, 1, 1, S(a2c), 0},
    {"depthm1", K_DEC, 1, 1, S(depth_minus_one), 1},   // the game's depth range mode, -1..1 (the game sets it)
    {"logic", K_DEC, 1, 1, S(logic_op), 3},         // NVN logic op (3: copy, none)
    {"vpfix", K_DEC, 1, 1, S(vp_fix), 0},           // a viewport past the limits of the PC that listed it
    {"psize", K_FLOAT, 1, 4, S(point_size), 0x3f800000u},   // the bits of a float (1.0)
};
#undef S
enum { NFIELDS = sizeof FIELDS / sizeof *FIELDS, MAX_VALUES = 64 };

static int hexval(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }

static int any_byte(const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (p[i]) return 1;
    return 0;
}

// The field a name means and its index (an indexed field's digits). NULL when it names none.
static const StateField *field_of(const char *name, size_t n, int *index) {
    for (int f = 0; f < NFIELDS; f++)   // whole names first: "blend" is not "bl" with an index
        if (strlen(FIELDS[f].name) == n && !memcmp(FIELDS[f].name, name, n)) return *index = 0, &FIELDS[f];
    for (int f = 0; f < NFIELDS; f++) {
        size_t len = strlen(FIELDS[f].name);
        if (FIELDS[f].count == 1 || n <= len || n > len + 2 || memcmp(FIELDS[f].name, name, len)) continue;
        int v = 0;
        for (size_t i = len; i < n; i++) {
            if (name[i] < '0' || name[i] > '9' || (i == len && name[i] == '0' && n > len + 1)) return NULL;
            v = v * 10 + name[i] - '0';
        }
        if (v >= FIELDS[f].count) return NULL;
        return *index = v, &FIELDS[f];
    }
    return NULL;
}

// The value's bytes into dst (little endian, size bytes). 0: not a value of this kind and size.
static int value_of(const StateField *f, const char *v, size_t n, uint8_t *dst) {
    if (f->kind == K_KEY || f->kind == K_BLEND || f->kind == K_FLOAT) {   // fixed hex digits: bytes in order (a float: its bits)
        size_t digits = f->kind == K_FLOAT ? 8 : 2u * f->size;
        if (n != digits) return 0;
        if (f->kind == K_FLOAT) {
            uint32_t bits = 0;
            for (size_t i = 0; i < n; i++) {
                if (hexval(v[i]) < 0) return 0;
                bits = bits << 4 | (uint32_t)hexval(v[i]);
            }
            return memcpy(dst, &bits, 4), 1;
        }
        for (size_t i = 0; i < f->size; i++) {
            int hi = hexval(v[2 * i]), lo = hexval(v[2 * i + 1]);
            if (hi < 0 || lo < 0) return 0;
            dst[i] = (uint8_t)(hi << 4 | lo);
        }
        return 1;
    }
    if (!n || n > (f->kind == K_HEX ? 8u : 10u) || (n > 1 && v[0] == '0')) return 0;   // canonical: no leading zero
    uint64_t x = 0;
    for (size_t i = 0; i < n; i++) {
        int d = f->kind == K_HEX ? hexval(v[i]) : v[i] >= '0' && v[i] <= '9' ? v[i] - '0' : -1;
        if (d < 0) return 0;
        x = x * (f->kind == K_HEX ? 16u : 10u) + (uint64_t)d;
    }
    if (f->size == 1 ? x > 0xff : x > 0xffffffffu) return 0;
    if (f->size == 1) dst[0] = (uint8_t)x;
    else {
        uint32_t w = (uint32_t)x;
        memcpy(dst, &w, 4);
    }
    return 1;
}

// One line into r: 1 a record (its hash made, its fields checked), 0 refused (why says why).
static int parse_line(const char *s, size_t n, VkKeyRec *r, char *why, size_t cap) {
    memset(r, 0, sizeof *r);
    size_t at = 0;
    while (at < n && s[at] == ' ') at++;   // spaces between fields, and before the first, are not fields
    int compute = n - at >= 3 && !memcmp(s + at, "cs=", 3);
    if (!compute)
        for (int f = 0; f < NFIELDS; f++)
            for (int i = 0; FIELDS[f].kind != K_KEY && FIELDS[f].def && i < FIELDS[f].count; i++)
                memcpy((uint8_t *)r + FIELDS[f].at + (size_t)i * FIELDS[f].size, &FIELDS[f].def, FIELDS[f].size);
    uint8_t seen[NFIELDS][16] = {{0}};
    while (at < n) {
        size_t end = at;
        while (end < n && s[end] != ' ') end++;
        const char *eq = memchr(s + at, '=', end - at);
        int index = 0;
        const StateField *f = eq ? field_of(s + at, (size_t)(eq - (s + at)), &index) : NULL;
        if (!f) return snprintf(why, cap, "\"%.*s\" is not a field", (int)(end - at > 40 ? 40 : end - at), s + at), 0;
        if (seen[f - FIELDS][index]++) return snprintf(why, cap, "%s given twice", f->name), 0;
        if (compute && f != &FIELDS[5]) return snprintf(why, cap, "a compute record with %s", f->name), 0;
        if (!compute && f == &FIELDS[5]) return snprintf(why, cap, "cs is not the first field"), 0;
        uint8_t *dst = (uint8_t *)r + f->at + (size_t)index * f->size;
        size_t vn = (size_t)(s + end - (eq + 1));
        if (!value_of(f, eq + 1, vn, dst))
            return snprintf(why, cap, "%s=%.*s is not a value of that field", f->name, (int)(vn > 70 ? 70 : vn), eq + 1), 0;
        at = end;
        while (at < n && s[at] == ' ') at++;
    }
    vk_keys_rec_seal(r);
    char one[160];
    if (!vk_keys_rec_check(r, one, sizeof one)) return snprintf(why, cap, "%s", one), 0;
    return 1;
}

int vk_states_parse(const char *text, VkKeyRec **out, size_t *n, uint64_t *bad, char *why, size_t cap) {
    *out = NULL, *n = 0, *bad = 0;
    size_t lines = 1;
    for (const char *p = text; *p; p++) lines += *p == '\n';
    VkKeyRec *r = malloc(lines * sizeof *r);
    uint64_t *set = calloc(2 * VK_KEYS_MAX, sizeof *set);   // the records' hashes: repeats are dropped
    if (!r || !set) return free(r), free(set), snprintf(why, cap, "out of host memory"), 0;
    int header = 0, ok = 1;
    size_t line = 0;
    char one[200];
    for (const char *p = text; *p;) {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        line++;
        const char *s = p;
        p += len + (e != NULL);
        if (len && s[len - 1] == '\r') len--;   // a checkout with CRLF line ends
        if (!len || s[0] == '#') continue;
        if (!header) {
            if (len != sizeof HEADER - 1 || memcmp(s, HEADER, len)) {
                snprintf(why, cap, "line %zu: \"%.*s\" is not the header \"%s\"", line, (int)(len > 40 ? 40 : len), s, HEADER);
                ok = 0;
                break;
            }
            header = 1;
            continue;
        }
        if (*n == VK_KEYS_MAX) {
            if (ok) snprintf(why, cap, "more than %d records: the rest are not read", VK_KEYS_MAX);
            ok = 0;
            break;
        }
        if (!parse_line(s, len, &r[*n], one, sizeof one)) {
            if (!*bad) snprintf(why, cap, "line %zu refused: %s", line, one);
            ++*bad, ok = 0;
            continue;
        }
        size_t j = (size_t)r[*n].hash & (2 * VK_KEYS_MAX - 1);
        while (set[j] && set[j] != r[*n].hash) j = (j + 1) & (2 * VK_KEYS_MAX - 1);
        if (set[j]) continue;   // a repeat (the tool writes none): kept once
        set[j] = r[*n].hash;
        ++*n;
    }
    if (!header && ok) snprintf(why, cap, "no header \"%s\"", HEADER), ok = 0;
    free(set);
    *out = r;
    return ok;
}

size_t vk_states_line(const VkKeyRec *r, char *out, size_t cap) {
    int compute = any_byte(r->key[5], 32);
    size_t n = 0;
    for (int f = 0; f < NFIELDS; f++) {
        const StateField *d = &FIELDS[f];
        if (compute && f != 5) continue;
        for (int i = 0; i < d->count; i++) {
            const uint8_t *v = (const uint8_t *)r + d->at + (size_t)i * d->size;
            uint32_t w = 0;
            if (d->kind != K_KEY && d->kind != K_BLEND) memcpy(&w, v, d->size);
            if (d->kind == K_KEY || d->kind == K_BLEND ? !any_byte(v, d->size) : w == d->def) continue;
            char name[16], val[80];
            if (d->count > 1) snprintf(name, sizeof name, "%s%d", d->name, i);
            else snprintf(name, sizeof name, "%s", d->name);
            if (d->kind == K_KEY || d->kind == K_BLEND)
                for (int b = 0; b < d->size; b++) snprintf(val + 2 * b, 3, "%02x", v[b]);
            else snprintf(val, sizeof val, d->kind == K_DEC ? "%u" : d->kind == K_FLOAT ? "%08x" : "%x", w);
            int k = snprintf(out + n, n < cap ? cap - n : 0, "%s%s=%s", n ? " " : "", name, val);
            if (k < 0 || n + (size_t)k >= cap) return 0;
            n += (size_t)k;
        }
    }
    return n;
}

int vk_states_for_device(VkKeyRec *r) {
    int sub = 0, any = 0;
    uint32_t *zs[2] = {&r->state.depth_fmt, &r->state.stencil_fmt};
    for (int i = 0; i < 2; i++)
        if (*zs[i]) {
            *zs[i] = (uint32_t)vk_format_device((VkFormat)*zs[i], &sub);
            any |= sub;
        }
    if (any) vk_keys_rec_seal(r);
    return any;
}

int vk_states_path(char *out, size_t cap) {
    snprintf(out, cap, "%s", cfg_str("vk-pipeline-states"));
    if (!*out) return 0;
    if (plat_file_exists(out)) return 1;
    CfgStore *s = cfg_main();
    const char *def = cfg_store_default(s, cfg_store_find(s, "vk-pipeline-states"));
    char exe[1000];
    if (strcmp(out, def) || !plat_exe_dir(exe, sizeof exe)) return 0;   // a list named on purpose: that file only
    snprintf(out, cap, "%s/pipeline-states.txt", exe);   // an installation: beside the program (build.md)
    return plat_file_exists(out);
}

VkKeyRec *vk_states_load(size_t *n) {
    *n = 0;
    if (!cfg_bool("vk-prewarm-shipped")) {
        rt_log("vk states: the shipped pipeline list is not read (--vk-prewarm-shipped 0): this PC's list only");
        return NULL;
    }
    char path[1100], why[300] = "";
    if (!vk_states_path(path, sizeof path)) {
        rt_log("vk states: no shipped pipeline list at \"%s\"%s: this PC's list only", cfg_str("vk-pipeline-states"),
               strcmp(path, cfg_str("vk-pipeline-states")) ? " nor pipeline-states.txt beside the program" : "");
        return NULL;
    }
    uint64_t t0 = plat_now_ns(), size = 0, bad = 0;
    char *text = (char *)plat_file_read(path, &size);   // NUL-ended
    if (!text) {
        rt_log("vk states: %s could not be read: this PC's list only", path);
        return NULL;
    }
    VkKeyRec *r = NULL;
    int whole = vk_states_parse(text, &r, n, &bad, why, sizeof why);
    free(text);
    size_t mapped = 0, compute = 0;
    for (size_t i = 0; i < *n; i++) mapped += (size_t)vk_states_for_device(&r[i]), compute += (size_t)any_byte(r[i].key[5], 32);
    rt_log("vk states: %s: %zu pipelines (%zu compute), %llu lines refused%s%s%s; %zu with depth formats this device "
           "replaces (vk-caps.md d24s8); read in %.1f ms", path, *n, compute, (unsigned long long)bad, whole ? "" : " (",
           whole ? "" : why, whole ? "" : ")", mapped, (plat_now_ns() - t0) / 1e6);
    if (!*n) free(r), r = NULL;
    return r;
}
