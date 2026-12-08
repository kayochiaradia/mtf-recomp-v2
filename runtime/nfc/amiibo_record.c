// The per-amiibo record file. doc: docs/dev/reference/amiibo.md#the-record
//
// File (FILE_SIZE bytes): "MTFAMB01", then the record's fields in the order of encode(), little-endian, then a 32-bit
// FNV-1a of everything before it. A file of another size, magic or checksum is damaged: it is never replaced silently.
#include "amiibo_record.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/log.h"
#include "platform/platform.h"

#define MAGIC "MTFAMB01"
#define FILE_SIZE 381   // 8 magic, 7 uid, 3 flags, 2 counter, 4 access id, 8 dates, 0x29 name, 0x58 mii, 0xd8 area, 4 checksum

static uint32_t fnv1a(const uint8_t *p, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
    return h;
}

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, (uint16_t)v), put16(p + 2, (uint16_t)(v >> 16)); }
static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t get32(const uint8_t *p) { return get16(p) | (uint32_t)get16(p + 2) << 16; }

static void path_of(const uint8_t uid[AMIIBO_UID_LEN], char *out, size_t cap) {
    char hex[AMIIBO_UID_LEN * 2 + 1];
    amiibo_uid_hex(uid, hex);
    snprintf(out, cap, "%s/amiibo/%s.rec", cfg_str("save-dir"), hex);
}

// The serialised form: size FILE_SIZE
static size_t encode(const AmiiboRecord *r, uint8_t *b) {   // b holds FILE_SIZE bytes
    size_t o = 0;
    memcpy(b, MAGIC, 8), o = 8;
    memcpy(b + o, r->uid, 7), o += 7;
    b[o++] = r->registered;
    b[o++] = r->font_region;
    b[o++] = r->has_area;
    put16(b + o, r->write_counter), o += 2;
    put32(b + o, r->access_id), o += 4;
    put16(b + o, r->first_write.year), b[o + 2] = r->first_write.month, b[o + 3] = r->first_write.day, o += 4;
    put16(b + o, r->last_write.year), b[o + 2] = r->last_write.month, b[o + 3] = r->last_write.day, o += 4;
    memcpy(b + o, r->nickname, AMIIBO_NAME_SIZE), o += AMIIBO_NAME_SIZE;
    memcpy(b + o, r->mii, AMIIBO_MII_SIZE), o += AMIIBO_MII_SIZE;
    memcpy(b + o, r->area, AMIIBO_AREA_SIZE), o += AMIIBO_AREA_SIZE;
    put32(b + o, fnv1a(b, o)), o += 4;
    return o;
}

static int decode(const uint8_t *b, size_t n, AmiiboRecord *r) {
    if (n < 8 || memcmp(b, MAGIC, 8)) return 0;
    AmiiboRecord t = {0};
    size_t o = 8;
    memcpy(t.uid, b + o, 7), o += 7;
    t.registered = b[o++], t.font_region = b[o++], t.has_area = b[o++];
    t.write_counter = get16(b + o), o += 2;
    t.access_id = get32(b + o), o += 4;
    t.first_write = (AmiiboDate){get16(b + o), b[o + 2], b[o + 3]}, o += 4;
    t.last_write = (AmiiboDate){get16(b + o), b[o + 2], b[o + 3]}, o += 4;
    memcpy(t.nickname, b + o, AMIIBO_NAME_SIZE), o += AMIIBO_NAME_SIZE;
    memcpy(t.mii, b + o, AMIIBO_MII_SIZE), o += AMIIBO_MII_SIZE;
    memcpy(t.area, b + o, AMIIBO_AREA_SIZE), o += AMIIBO_AREA_SIZE;
    if (n != o + 4 || get32(b + o) != fnv1a(b, o)) return 0;
    t.nickname[AMIIBO_NAME_SIZE - 1] = 0;
    *r = t;
    return 1;
}

int amiibo_record_load(const uint8_t uid[AMIIBO_UID_LEN], AmiiboRecord *rec) {
    char path[1200];
    path_of(uid, path, sizeof path);
    memset(rec, 0, sizeof *rec);
    memcpy(rec->uid, uid, AMIIBO_UID_LEN);
    if (!plat_file_exists(path)) return 0;
    uint64_t n = 0;
    uint8_t *raw = plat_file_read(path, &n);
    if (!raw) {
        rt_log("amiibo: %s cannot be read", path);
        return -1;
    }
    AmiiboRecord r;
    int ok = decode(raw, (size_t)n, &r) && !memcmp(r.uid, uid, AMIIBO_UID_LEN);
    free(raw);
    if (!ok) {
        rt_log("amiibo: %s is damaged (size, magic, checksum or UID); it is left as it is: move it away to start the "
               "figure afresh", path);
        return -1;
    }
    *rec = r;
    return 1;
}

int amiibo_record_save(const AmiiboRecord *rec) {
    char path[1200], dir[1200];
    snprintf(dir, sizeof dir, "%s/amiibo", cfg_str("save-dir"));
    if (!plat_mkdir_p(dir)) return 0;
    path_of(rec->uid, path, sizeof path);
    uint8_t buf[FILE_SIZE];
    size_t n = encode(rec, buf);
    return plat_file_replace(path, buf, n);
}

AmiiboDate amiibo_today(void) {
    PlatLocalTime t;
    AmiiboDate d = {2000, 1, 1};
    if (plat_local_time((int64_t)(plat_unix_time_ns() / 1000000000ull), &t)) d = (AmiiboDate){(uint16_t)t.year, (uint8_t)t.month, (uint8_t)t.day};
    return d;
}

void amiibo_record_register(AmiiboRecord *r, const char *nickname) {
    memset(r->nickname, 0, sizeof r->nickname);
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)nickname; *p;) {   // whole UTF-8 characters only
        size_t len = *p < 0x80 ? 1 : *p < 0xe0 ? 2 : *p < 0xf0 ? 3 : 4;
        if (n + len > AMIIBO_NAME_SIZE - 1) break;
        memcpy(r->nickname + n, p, len), n += len, p += len;
    }
    // The owner Mii (nn::mii::CharInfo, 0x58 bytes): a create id from the UID, the nickname's first ten UTF-16
    // units at +0x10, every look field zero (the first face, hair and colours of each table). Not the console's
    // default Mii: amiibo.md#the-owner-mii
    memset(r->mii, 0, sizeof r->mii);
    memcpy(r->mii, r->uid, AMIIBO_UID_LEN);
    r->mii[15] = 0x40;
    int units = 0;
    for (const unsigned char *p = (const unsigned char *)r->nickname; *p && units < 10;) {
        uint32_t cp;
        size_t len = *p < 0x80 ? 1 : *p < 0xe0 ? 2 : *p < 0xf0 ? 3 : 4;
        cp = len == 1 ? *p : len == 2 ? (uint32_t)((*p & 0x1f) << 6 | (p[1] & 0x3f))
                       : len == 3 ? (uint32_t)((*p & 0x0f) << 12 | (p[1] & 0x3f) << 6 | (p[2] & 0x3f)) : '?';
        put16(r->mii + 0x10 + 2 * units, (uint16_t)(cp > 0xffff ? '?' : cp));
        units++;
        p += len;
    }
    r->registered = 1;
    r->first_write = amiibo_today();
}
