// The archive `42`'s table and scrambling (see archive42.h). doc: docs/dev/reference/mods.md#the-archives-table
// Written for mtf-recomp-v2 from this project's own reader, tools/survey/cra.py; the way back (scrambling) is new.
#include "archive42.h"

#include <string.h>

#include "platform/platform.h"

enum { RECORD = 18, SIZE_MASK = (int)0xff00ff00 };
#define OFFSET_MASK 0xff00ff00ffull

// ---- the table
static uint32_t u32(const A42Table *t, uint64_t at) {   // 0 past the end: a damaged table gives names nobody asks for
    uint32_t v = 0;
    if (at + 4 <= t->size) memcpy(&v, t->nro + at, 4);
    return v;
}
static uint8_t u8(const A42Table *t, uint64_t at) { return at < t->size ? t->nro[at] : 0; }

// The offset `adrp reg; add reg, reg` builds at instructions i and i + 1; 0: not that pair.
static uint64_t adrp_add(const A42Table *t, uint64_t i, uint32_t reg) {
    uint32_t a = u32(t, 4 * i), b = u32(t, 4 * i + 4);
    if ((a & 0x9f00001f) != (0x90000000 | reg) || (b & 0xffc003ff) != (0x91000000 | reg << 5 | reg)) return 0;
    int64_t hi = (int64_t)((a >> 5 & 0x7ffff) << 2 | (a >> 29 & 3));
    if (hi & 1 << 20) hi -= 1 << 21;
    return (uint64_t)((int64_t)(i * 4 & ~0xfffull) + hi * 4096 + (int64_t)(b >> 10 & 0xfff));
}

// The three places of the reader's code that name the table, the checksums and the suffixes (cra.py, Table._find).
int a42_find(A42Table *t, uint8_t *nro, uint64_t size) {
    *t = (A42Table){.nro = nro, .size = size};
    if (size < 0x80 || memcmp(nro + 0x10, "NRO0", 4)) return 0;
    uint64_t n = u32(t, 0x24) / 4;
    if (n > size / 4) return 0;
    for (uint64_t i = 3; i + 6 < n; i++) {
        uint32_t w = u32(t, 4 * i), next = u32(t, 4 * i + 4);
        if (!t->table && (w & 0xffe0fc00) == 0x78e0d800 && (u32(t, 4 * i - 4) & 0xffffffe0) == 0x52800240 &&
            (next & 0xffe08000) == 0x1b000000 && (u32(t, 4 * i + 8) & 0xffe00000) == 0x52800000) {
            t->table = adrp_add(t, i - 3, w >> 5 & 31);
            t->count = (int)(u32(t, 4 * i + 8) >> 5 & 0xffff) / 2;
        } else if (!t->sums && (w & 0xffffffe0) == 0xd28e6aa0 && (next & 0xffffffe0) == 0xf2aaaca0) {
            for (uint64_t k = i - 3; k < i; k++) {
                uint64_t a = adrp_add(t, k, u32(t, 4 * k) & 31);
                if (a) t->sums = a;
            }
        }
        if ((w & 0xfffffc00) == 0x39c00c00 && (next & 0xff000000) == 0x37000000 &&
            (u32(t, 4 * i + 8) & 0xfffffc00) == 0x92401c00 && (u32(t, 4 * i + 20) & 0xffe0fc00) == 0xf8607800) {
            uint64_t a = adrp_add(t, i + 3, u32(t, 4 * i + 12) & 31);
            if (a) t->suffixes = a;
        }
    }
    uint64_t c = (uint64_t)t->count;
    return t->table && t->sums && c && t->table + 2 * c <= size && t->sums + 4 * c <= size;
}

static uint64_t record(const A42Table *t, int i) {
    int16_t d = (int16_t)(u8(t, t->table + 2 * (uint64_t)i) | u8(t, t->table + 2 * (uint64_t)i + 1) << 8);
    return (uint64_t)((int64_t)t->table + d + RECORD * (int64_t)i + 2 * (int64_t)t->count);
}

// Up to n characters at `at`, stored for the record `holder`; how many.
static size_t chars(const A42Table *t, int holder, uint64_t at, char *out, size_t n) {
    size_t k = 0;
    for (uint8_t c; k < n && (c = u8(t, at)) != 0; at++) out[k++] = (char)((holder - c) & 0x7f);
    return k;
}

int a42_name(const A42Table *t, int i, char *out, size_t cap) {
    char p[600] = {0};
    uint64_t r = record(t, i), rk = r;
    size_t need = u8(t, r + 2), n = need;
    if (i < 0 || i >= t->count || r + RECORD > t->size || !(u32(t, r + 4) ^ (uint32_t)SIZE_MASK)) return 0;
    for (int k = i; need;) {   // the prefix lies in earlier records, each giving the part past its own prefix
        int back = u8(t, rk) | u8(t, rk + 1) << 8;
        k -= back;
        if (!back || k < 0) return 0;
        rk = record(t, k);
        size_t have = u8(t, rk + 2) < need ? u8(t, rk + 2) : need;
        chars(t, k, rk + 0xd, p + have, need - have);
        need = have;
    }
    n += chars(t, i, r + 0xd, p + n, 255);
    int8_t suffix = (int8_t)u8(t, r + 3);
    if (suffix >= 0 && t->suffixes) {
        uint64_t at = t->suffixes + 8 * (uint64_t)suffix;
        n += chars(t, suffix, u32(t, at), p + n, sizeof p - 1 - n);
    }
    // `$` in an element stands for the element before it
    size_t o = 0, start = 0, before = 0, before_n = 0;
    for (size_t k = 0; k < n; k++) {
        const char *s = p + k;
        size_t len = 1;
        if (p[k] == '$' && start) s = out + before, len = before_n;
        if (o + len >= cap) return 0;
        memmove(out + o, s, len);
        o += len;
        if (p[k] == '/') before = start, before_n = o - 1 - start, start = o;
    }
    out[o] = 0;
    return o > 0;
}

void a42_get(const A42Table *t, int i, uint32_t *size, uint64_t *off, uint32_t *sum) {
    uint64_t r = record(t, i);
    *size = u32(t, r + 4) ^ (uint32_t)SIZE_MASK;
    *off = (u32(t, r + 8) | (uint64_t)u8(t, r + 12) << 32) ^ OFFSET_MASK;
    *sum = u32(t, t->sums + 4 * (uint64_t)i);
}

void a42_set(A42Table *t, int i, uint32_t size, uint64_t off, uint32_t sum) {
    uint64_t r = record(t, i);
    size ^= (uint32_t)SIZE_MASK;
    off ^= OFFSET_MASK;
    memcpy(t->nro + r + 4, &size, 4);
    memcpy(t->nro + r + 8, &off, 5);   // the name follows
    memcpy(t->nro + t->sums + 4 * (uint64_t)i, &sum, 4);
}

// ---- the scrambling. AArch64's CRC32X and CRC32CX on 64 bits, no inversion: a table for each byte.
static uint32_t g_crc[2][8][256];
static void make_tables(void) {
    static PlatMutex lock = PLAT_MUTEX_INIT;
    plat_mutex_lock(&lock);
    for (int p = 0; p < 2 && !g_crc[p][7][255]; p++) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int b = 0; b < 8; b++) c = c >> 1 ^ (c & 1 ? (p ? 0x82f63b78u : 0xedb88320u) : 0);
            g_crc[p][0][i] = c;
        }
        for (int k = 1; k < 8; k++)
            for (int i = 0; i < 256; i++) {
                uint32_t c = g_crc[p][k - 1][i];
                g_crc[p][k][i] = c >> 8 ^ g_crc[p][0][c & 255];
            }
    }
    plat_mutex_unlock(&lock);
}
static uint32_t crc_low(const uint32_t (*t)[256], uint32_t x) {    // the part of the low word's 4 bytes
    return t[7][x & 255] ^ t[6][x >> 8 & 255] ^ t[5][x >> 16 & 255] ^ t[4][x >> 24];
}
static uint32_t crc_high(const uint32_t (*t)[256], uint32_t x) {   // and of the high word's
    return t[3][x & 255] ^ t[2][x >> 8 & 255] ^ t[1][x >> 16 & 255] ^ t[0][x >> 24];
}
static uint32_t crc64(const uint32_t (*t)[256], uint64_t x) {
    return crc_low(t, (uint32_t)x) ^ crc_high(t, (uint32_t)(x >> 32));
}
static uint32_t crc_text(uint32_t acc, const char text[8]) {
    uint64_t v;
    memcpy(&v, text, 8);
    return crc64(g_crc[0], v ^ acc);
}

uint32_t a42_key(const char *path) {
    make_tables();
    const char *last = strrchr(path, '/');
    last = last ? last + 1 : path;
    uint32_t stem = 0;   // the first up to 4 characters, to the first '.' or '_'
    for (int i = 0; i < 4 && last[i] && last[i] != '.' && last[i] != '_'; i++) stem = stem << 8 | (uint8_t)last[i];
    uint32_t salt = crc_text(crc_text(0xffffffff, "Nintendo"), "/CAMELOT");
    return salt ^ crc_text(crc_text(stem, "UseUrSk1"), "lls4G00d") ^ 0x02052636;
}

typedef struct {
    const uint32_t (*crc)[256];
    uint32_t key, mul;   // the multiplier's high half; its low half is 1
    int src, first;      // which of a block's words is the source, and where its plain word lies
} Variant;
static Variant variant(uint32_t key) {
    static const uint32_t V[8] = {0x11111111, 0x22222223, 0x33333333, 0x44444445,
                                  0x55555555, 0x66666667, 0x77777777, 0x88888889};
    make_tables();
    int v = key & 7;
    return (Variant){g_crc[v >> 2], key, (key & 0xfffffffe) ^ V[v], v >> 1 & 1, v & 1};
}

void a42_unscramble(uint32_t key, uint8_t *b, uint64_t n) {
    const Variant v = variant(key);
    for (uint64_t q[2]; n--; b += 16) {
        memcpy(q, b, 16);
        uint32_t c = crc64(v.crc, q[v.src] ^ key);
        uint64_t m = c | (uint64_t)(c * v.mul) << 32, s = q[v.src], e = q[!v.src] ^ m >> 3;
        q[v.first] = ~(m ^ s << 32);
        q[!v.first] = e;
        memcpy(b, q, 16);
    }
}

// The plain word gives c, the CRC of the source, whole, and with it the source's low half; a CRC over 4 known bytes and
// 4 unknown ones has one answer, found by running it backwards.
void a42_scramble(uint32_t key, uint8_t *b, uint64_t n) {
    const Variant v = variant(key);
    uint8_t from[256];   // the byte whose table entry has this top byte
    for (int i = 0; i < 256; i++) from[v.crc[0][i] >> 24] = (uint8_t)i;
    for (uint64_t q[2]; n--; b += 16) {
        memcpy(q, b, 16);
        uint64_t x = ~q[v.first], e = q[!v.first];
        uint32_t c = (uint32_t)x, low = (uint32_t)(x >> 32) ^ c * v.mul;
        uint32_t high = c ^ crc_low(v.crc, low ^ key);
        for (int i = 0; i < 4; i++) {
            uint8_t k = from[high >> 24];
            high = (high ^ v.crc[0][k]) << 8 | k;
        }
        uint64_t m = c | (uint64_t)(c * v.mul) << 32;
        q[v.src] = low | (uint64_t)high << 32;
        q[!v.src] = e ^ m >> 3;
        memcpy(b, q, 16);
    }
}

uint64_t a42_sum(uint64_t sum, uint32_t key, const uint8_t *plain, uint64_t n) {
    for (uint64_t e, at = key & 1 ? 0 : 8; n--; plain += 16, sum += e) memcpy(&e, plain + at, 8);
    return sum;
}
uint32_t a42_sum_end(uint64_t sum) { return (uint32_t)(sum >> 32 ^ sum); }
