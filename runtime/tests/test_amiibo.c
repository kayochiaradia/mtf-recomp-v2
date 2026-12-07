// Self-tests of runtime/nfc: the dump parser, the per-amiibo record file and the tag source with its listeners and
// its development trigger. The dumps are built here from nothing (no real amiibo data is kept in the repository).
// doc: docs/dev/reference/amiibo.md#how-to-test-it
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "nfc/amiibo_record.h"
#include "nfc/nfc.h"
#include "platform/platform.h"
#include "selftest.h"

// A synthetic NTAG215 image of `size` bytes: UID 04 a1 b2 c3 d4 e5 f6, the usual capability container, a model block
// with the values given. Not a real figure.
void st_amiibo_dump(uint8_t *d, size_t size, uint8_t seed, uint16_t character, uint8_t variant, uint8_t type,
                    uint16_t number, uint8_t series) {
    memset(d, 0, size);
    const uint8_t uid[7] = {0x04, 0xa1, 0xb2, 0xc3, 0xd4, 0xe5, seed};
    memcpy(d, uid, 3);
    d[3] = 0x88 ^ uid[0] ^ uid[1] ^ uid[2];
    memcpy(d + 4, uid + 3, 4);
    d[8] = uid[3] ^ uid[4] ^ uid[5] ^ uid[6];
    d[0x0c] = 0xf1, d[0x0d] = 0x10, d[0x0e] = 0xff, d[0x0f] = 0xee;
    d[0x54] = (uint8_t)(character >> 8), d[0x55] = (uint8_t)character, d[0x56] = variant, d[0x57] = type;
    d[0x58] = (uint8_t)(number >> 8), d[0x59] = (uint8_t)number, d[0x5a] = series, d[0x5b] = 0x02;
    for (size_t i = 0x60; i < 0x60 + 16 && i < size; i++) d[i] = (uint8_t)(0xa0 + i);   // stand-in for encrypted data
}

static void t_parse(Cpu *c) {
    (void)c;
    uint8_t d[572];
    AmiiboTag t;
    char why[200];
    static const size_t SIZES[] = {532, 540, 572};
    for (int i = 0; i < 3; i++) {
        st_amiibo_dump(d, SIZES[i], 0xf6, 0x1234, 7, 1, 0x0abc, 9);
        CHECK(amiibo_parse(d, SIZES[i], &t, why, sizeof why));
        CHECK_EQ(t.model.character, 0x1234);
        CHECK_EQ(t.model.variant, 7);
        CHECK_EQ(t.model.figure_type, 1);
        CHECK_EQ(t.model.number, 0x0abc);
        CHECK_EQ(t.model.series, 9);
        CHECK(!memcmp(t.uid, "\x04\xa1\xb2\xc3\xd4\xe5\xf6", 7));
        CHECK(!memcmp(t.model_raw, d + 0x54, 8));
    }
    char hex[15];
    amiibo_uid_hex(t.uid, hex);
    CHECK(!strcmp(hex, "04a1b2c3d4e5f6"));
    CHECK(!amiibo_parse(d, 520, &t, why, sizeof why));   // a size no tool writes
    CHECK(strstr(why, "532") != NULL);
    st_amiibo_dump(d, 540, 1, 1, 1, 1, 1, 1);
    d[3] ^= 1;   // the first check byte
    CHECK(!amiibo_parse(d, 540, &t, why, sizeof why));
    st_amiibo_dump(d, 540, 1, 1, 1, 1, 1, 1);
    d[8] ^= 0x10;
    CHECK(!amiibo_parse(d, 540, &t, why, sizeof why));
    st_amiibo_dump(d, 540, 1, 1, 1, 1, 1, 1);
    d[0x0c] = 0;   // an unusual capability container is a warning only
    CHECK(amiibo_parse(d, 540, &t, NULL, 0));
}

static void t_record(Cpu *c) {
    (void)c;
    char dir[1000];
    CHECK(st_folder("amiibo-record", dir, sizeof dir));
    CHECK(plat_mkdir_p(dir));
    cfg_set("save-dir", dir, "self-test");
    const uint8_t uid[7] = {0x04, 1, 2, 3, 4, 5, 6};
    AmiiboRecord r, back;
    CHECK_EQ(amiibo_record_load(uid, &r), 0);   // a new figure: blank
    CHECK(!r.registered && !r.has_area && r.write_counter == 0);
    CHECK(!memcmp(r.uid, uid, 7));
    amiibo_record_register(&r, "Ana\xc3\xa9zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz");   // longer than the field
    CHECK(r.registered);
    CHECK_EQ(strlen(r.nickname), 0x28);
    CHECK_EQ(r.mii[0x10], 'A');                  // the nickname in the Mii, UTF-16
    CHECK_EQ(r.mii[0x16], 0xe9);                 // the fourth unit is U+00E9
    CHECK(r.first_write.year >= 2026 && r.first_write.month >= 1 && r.first_write.month <= 12);
    r.has_area = 1, r.access_id = 0x1234abcd, r.write_counter = 3;
    memset(r.area, 0x5a, sizeof r.area);
    CHECK(amiibo_record_save(&r));
    char path[1100];
    snprintf(path, sizeof path, "%s/amiibo/04010203040506.rec", dir);
    PlatFile *f = plat_file_open(path);
    CHECK(f != NULL);
    if (f) {
        CHECK_EQ(plat_file_size(f), 381);
        plat_file_close(f);
    }
    CHECK_EQ(amiibo_record_load(uid, &back), 1);
    CHECK(!memcmp(&back, &r, sizeof r));
    uint8_t other[7] = {0x04, 1, 2, 3, 4, 5, 7};
    AmiiboRecord blank;
    CHECK_EQ(amiibo_record_load(other, &blank), 0);   // another figure has its own
    uint64_t n = 0;
    uint8_t *raw = plat_file_read(path, &n);
    CHECK(raw != NULL);
    if (raw) {
        raw[100] ^= 1;   // one flipped bit: damaged, never loaded, never replaced
        CHECK(plat_file_write(path, raw, n));
        CHECK_EQ(amiibo_record_load(uid, &back), -1);
        uint64_t m = 0;
        uint8_t *again = plat_file_read(path, &m);
        CHECK(again != NULL && m == n && !memcmp(again, raw, n));
        free(again);
        free(raw);
    }
}

static void on_change(void *ctx) { (*(int *)ctx)++; }

static void write_dump(const char *dir, const char *name, size_t size, uint8_t seed) {
    uint8_t d[572];
    char path[1100];
    st_amiibo_dump(d, size, seed, 0x0101, 2, 1, 0x0033, 4);
    snprintf(path, sizeof path, "%s/%s", dir, name);
    CHECK(plat_file_write(path, d, size));
}

static void t_source(Cpu *c) {
    (void)c;
    char dir[1000], why[200];
    CHECK(st_folder("amiibo-source", dir, sizeof dir));
    CHECK(plat_mkdir_p(dir));
    cfg_set("amiibo-dir", dir, "self-test");
    cfg_set("amiibo", "", "self-test");
    AmiiboTag t;
    CHECK(!nfc_held(&t));   // the default source holds nothing
    CHECK(!strcmp(nfc_source()->name, "nothing presented"));
    int calls = 0;
    int id = nfc_listen(on_change, &calls);
    CHECK(id >= 0);

    write_dump(dir, "one.bin", 540, 0x11);
    write_dump(dir, "two.bin", 572, 0x22);
    write_dump(dir, "short.bin", 100, 0x33);   // not a dump's size: not listed
    NfcAmiiboInfo list[8];
    CHECK_EQ(nfc_list(list, 8), 2);
    CHECK_EQ(strlen(list[0].uid), 14);   // the UID, as hex
    CHECK_EQ(list[0].model.character, 0x0101);

    CHECK(nfc_present("one.bin", why, sizeof why));   // a name inside the folder
    CHECK_EQ(calls, 1);
    CHECK(nfc_held(&t));
    CHECK_EQ(t.uid[6], 0x11);
    CHECK(!strcmp(nfc_source()->name, "virtual amiibo"));
    CHECK(nfc_present("two.bin", why, sizeof why));   // another figure: the first leaves, then the second arrives
    CHECK_EQ(calls, 3);
    CHECK(nfc_held(&t) && t.uid[6] == 0x22);
    nfc_remove();
    CHECK_EQ(calls, 4);
    CHECK(!nfc_held(&t));
    nfc_remove();   // nothing held: nothing announced
    CHECK_EQ(calls, 4);
    CHECK(!nfc_present("short.bin", why, sizeof why));
    CHECK(strstr(why, "532") != NULL);
    CHECK(!nfc_present("missing.bin", why, sizeof why));
    CHECK(!nfc_held(&t));
    CHECK_EQ(calls, 4);

    // the development trigger: the option is presented at the first search, present.txt while anyone searches
    char ctl[1100];
    snprintf(ctl, sizeof ctl, "%s/present.txt", dir);
    CHECK(plat_file_write(ctl, "two.bin\n", 8));
    nfc_watch(1);   // reads the file at once
    CHECK(nfc_held(&t) && t.uid[6] == 0x22);
    CHECK(plat_file_write(ctl, "remove\n", 7));
    plat_sleep_ns(600 * 1000000ull);   // the watcher's tick is 200 ms
    CHECK(!nfc_held(&t));
    CHECK(plat_file_write(ctl, "one.bin", 7));
    plat_sleep_ns(600 * 1000000ull);
    CHECK(nfc_held(&t) && t.uid[6] == 0x11);
    nfc_watch(0);
    CHECK(plat_file_write(ctl, "remove", 6));
    plat_sleep_ns(600 * 1000000ull);   // nobody searches: not read
    CHECK(nfc_held(&t));
    nfc_remove();

    nfc_unlisten(id);
    int before = calls;
    CHECK(nfc_present("one.bin", why, sizeof why));
    CHECK_EQ(calls, before);   // the listener is gone
    nfc_remove();
}

const SelfTest st_amiibo[] = {
    {"amiibo-dump", NULL, t_parse},
    {"amiibo-record", NULL, t_record},
    {"nfc-source", NULL, t_source},
    {NULL, NULL, NULL},
};
