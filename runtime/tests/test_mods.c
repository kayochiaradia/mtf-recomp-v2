// Self-tests of the player's mods (runtime/sdk/fs/mods.c, archive42.c) on a made-up archive: the scrambling against
// vectors of the project's Python reader, and a small image with its table, read back as the game reads it.
// doc: docs/dev/reference/mods.md#how-to-test-it
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "fs/archive42.h"
#include "fs/mods.h"
#include "fs/romfs.h"
#include "platform/platform.h"
#include "selftest.h"

// tools/survey/cra.py's key_of and unscramble over the bytes 0..31: a key for each of the 8 variants
static const struct { const char *path; uint32_t key, sum; const char *plain; } VECTORS[] = {
    {"snd/a2.bin", 0xa89355b8, 0xd6b3b27a, "b1f32cbd8129ce36816850c3e3774816973d35de4718a0e75541231fc9a3771e"},
    {"snd/a3.bin", 0x06fbc429, 0x0ee8bd1b, "25c47473bc7687129696093c7c23b610f1ed07af50980c1ab058105f8ac479c4"},
    {"snd/a1.bin", 0x815be14a, 0x337d4849, "8abdbed4ba9511a74e296aa66d897a0dac73a7b7dc8f4b689a00197a33d88306"},
    {"snd/a0.bin", 0x2f3370db, 0x70db7e47, "ea854ed679e72f10add89b5519e5ba4d3eac3d8af56427008b168236eb696e5d"},
    {"snd/a4.bin", 0xfb023c5c, 0x0572f9e9, "3684c7d5ee35edaa71064d2e6e14cc0590dc9934082b356b75dd76e2a005e50f"},
    {"snd/a5.bin", 0x556aadcd, 0x1c7c195b, "dd2a3da87005e80750e146e61abdcdbbd9f106647c005008f6b91807ec059d56"},
    {"snd/a7.bin", 0xd2ca88ae, 0x02d9dae1, "26f43df506c78bf07b405a223ac3890780ac631440a1940a7f9b61eee03dd80a"},
    {"snd/a6.bin", 0x7ca2193f, 0x00a8596f, "d76c2a24358e0e0c4091bcc67eafb1acd3b711e88fef8500e6c9e22738327a58"},
};

static void t_scramble(Cpu *c) {
    (void)c;
    for (size_t i = 0; i < sizeof VECTORS / sizeof *VECTORS; i++) {
        uint8_t b[32], want[32];
        for (int k = 0; k < 32; k++) {
            unsigned v = 0;
            sscanf(VECTORS[i].plain + 2 * k, "%2x", &v);
            want[k] = (uint8_t)v, b[k] = (uint8_t)k;
        }
        uint32_t key = a42_key(VECTORS[i].path);
        CHECK_EQ(key, VECTORS[i].key);
        a42_unscramble(key, b, 2);
        CHECK(!memcmp(b, want, 32));
        CHECK_EQ(a42_sum_end(a42_sum(0, key, b, 2)), VECTORS[i].sum);
        a42_scramble(key, b, 2);
        int same = 1;
        for (int k = 0; k < 32; k++) same &= b[k] == k;
        CHECK(same);
    }
}

// ---- a made-up NRO: the reader's three places of code, then the table, the checksums and the suffixes
enum { TABLE = 0x1000, SUMS = 0x2000, SUFFIXES = 0x3000, SUFFIX0 = 0x3100, NRO_SIZE = 0x4000, FILES = 4 };
static uint8_t g_nro[NRO_SIZE];
static void w32(uint64_t at, uint32_t v) { memcpy(g_nro + at, &v, 4); }
static void adrp_add(uint64_t at, uint32_t reg, uint32_t to) {
    w32(at, 0x90000000 | (to >> 12 & 3) << 29 | (to >> 14) << 5 | reg);
    w32(at + 4, 0x91000000 | (to & 0xfff) << 10 | reg << 5 | reg);
}
static void put_chars(uint64_t at, int holder, const char *s) {
    for (; *s; s++) g_nro[at++] = (uint8_t)((holder - *s) & 0x7f);
}
// each record's own 18 bytes hold up to 4 characters of name and its zero; longer ones are moved to 0x1400 + 0x40 i
static void put_record(int i, int back, const char *prefix, const char *rest, int suffix, uint32_t size, uint64_t off) {
    uint64_t r = 0x1400 + 0x40 * (uint64_t)i;
    int16_t d = (int16_t)(r - TABLE - 18 * (uint64_t)i - 2 * FILES);
    memcpy(g_nro + TABLE + 2 * i, &d, 2);
    g_nro[r] = (uint8_t)back;
    g_nro[r + 2] = (uint8_t)strlen(prefix);
    g_nro[r + 3] = (uint8_t)suffix;
    w32(r + 4, size ^ 0xff00ff00);
    uint64_t o = off ^ 0xff00ff00ff;
    memcpy(g_nro + r + 8, &o, 5);
    put_chars(r + 0xd, i, rest);
}
static void make_nro(void) {
    memset(g_nro, 0, sizeof g_nro);
    memcpy(g_nro + 0x10, "NRO0", 4);
    w32(0x24, 0x1000);
    adrp_add(0x100, 9, TABLE);
    w32(0x108, 0x52800240);                         // mov w0, #18
    w32(0x10c, 0x78e0d800 | 9 << 5);                // ldrsh w0, [x9, w0, sxtw #1]
    w32(0x110, 0x1b000000);                         // madd
    w32(0x114, 0x52800000 | (2 * FILES) << 5);      // mov w0, #(2 * count)
    adrp_add(0x200, 8, SUMS);
    w32(0x208, 0xd28e6aa0);
    w32(0x20c, 0xf2aaaca0);
    w32(0x300, 0x39c00c00);
    w32(0x304, 0x37000000);
    w32(0x308, 0x92401c00);
    adrp_add(0x30c, 10, SUFFIXES);
    w32(0x314, 0xf8607800);
    uint64_t s = SUFFIX0;
    memcpy(g_nro + SUFFIXES, &s, 8);
    put_chars(SUFFIX0, 0, ".narc");
    put_record(0, 0, "", "x", 0xff, 0, 0);          // the first record is empty
    put_record(1, 0, "", "snd/a2.bin", 0xff, 32, 0);
    put_record(2, 1, "snd/", "a3.bin", 0xff, 32, 0x20);
    put_record(3, 2, "snd/", "Ball/$_top", 0, 32, 0x40);
}

static void t_table(Cpu *c) {
    (void)c;
    make_nro();
    A42Table t;
    CHECK(a42_find(&t, g_nro, sizeof g_nro));
    CHECK_EQ(t.count, FILES);
    char n[600];
    CHECK(!a42_name(&t, 0, n, sizeof n));
    CHECK(a42_name(&t, 1, n, sizeof n) && !strcmp(n, "snd/a2.bin"));
    CHECK(a42_name(&t, 2, n, sizeof n) && !strcmp(n, "snd/a3.bin"));
    CHECK(a42_name(&t, 3, n, sizeof n) && !strcmp(n, "snd/Ball/Ball_top.narc"));
    a42_set(&t, 2, 0x12345678, 0x1f23456789, 0xcafe0001);
    uint32_t size, sum;
    uint64_t off;
    a42_get(&t, 2, &size, &off, &sum);
    CHECK_EQ(size, 0x12345678);
    CHECK_EQ(off, 0x1f23456789);
    CHECK_EQ(sum, 0xcafe0001);
    CHECK(a42_name(&t, 2, n, sizeof n) && !strcmp(n, "snd/a3.bin"));   // the name after the offset is whole
    memset(g_nro + 0x100, 0, 0x20);
    CHECK(!a42_find(&t, g_nro, sizeof g_nro));
}

// ---- the whole way: a RomFS with `42`, mods, the table pointed at them, the files read as the game does
static int put(const char *dir, const char *name, const void *data, size_t n) {
    char path[1400], *slash;
    snprintf(path, sizeof path, "%s/%s", dir, name);
    if ((slash = strrchr(path, '/'))) {
        *slash = 0;
        if (!plat_mkdir_p(path)) return 0;
        *slash = '/';
    }
    return plat_file_write(path, data, n);
}

enum { FILE42 = 0x200, SIZE42 = 0x60, TABLES = 0x260 };
static int make_image(const char *dir) {
    uint8_t meta[0x50 + 0x50] = {0}, data[SIZE42];
    const uint64_t head[10] = {0x50, 0, 0, 0, 0, 0, 0, TABLES, 0x50, FILE42};   // [7], [8]: the file table
    memcpy(meta, head, sizeof head);
    const uint32_t other[8] = {0, 0x24, 0, 0, 5, 0, 0xffffffff, 3}, own[8] = {0, 0xffffffff, 0, 0, SIZE42, 0, 0xffffffff, 2};
    memcpy(meta + 0x50, other, 32), memcpy(meta + 0x70, "nrr", 3);
    memcpy(meta + 0x74, own, 32), memcpy(meta + 0x94, "42", 2);
    memset(data, 0x77, sizeof data);
    return put(dir, "meta.bin", meta, sizeof meta) && put(dir, "files/1", data, sizeof data) &&
           put(dir, "map.tsv", "image\t0x2b0\n0x0\t0x50\tmeta\t0x0\tmeta.bin\t(header)\n"
                               "0x200\t0x60\tside\t0x0\tfiles/1\t42\n"
                               "0x260\t0x50\tmeta\t0x50\tmeta.bin\t(tables)\n", 134);
}

// File i as the game reads it: its record, its blocks, unscrambled, its checksum compared. "": something is off.
static const char *game_reads(int i, uint64_t piece) {
    static char out[200000];
    A42Table t;
    char name[600];
    uint32_t size, sum;
    uint64_t off;
    out[0] = 0;
    if (!a42_find(&t, g_nro, sizeof g_nro) || !a42_name(&t, i, name, sizeof name)) return out;
    a42_get(&t, i, &size, &off, &sum);
    uint64_t whole = (size + 15ull) & ~15ull;
    if (whole >= sizeof out || FILE42 + off + whole > romfs_size()) return out;
    for (uint64_t at = 0; at < whole; at += piece)
        if (!romfs_read(FILE42 + off + at, out + at, whole - at < piece ? whole - at : piece)) return "";
    uint32_t key = a42_key(name);
    a42_unscramble(key, (uint8_t *)out, whole / 16);
    int right = a42_sum_end(a42_sum(0, key, (uint8_t *)out, whole / 16)) == sum;
    out[size] = 0;
    return right ? out : "";
}

// A mod of more files than a process may have open on Linux (1,024) must not keep them all open.
static void t_many(Cpu *c) {
    (void)c;
    char dir[1100], mods[1200], name[64];
    CHECK(plat_exe_dir(dir, 1000));
    strcat(dir, "/selftest-mods-many");
    snprintf(mods, sizeof mods, "%s/mods", dir);
    cfg_set("mods-dir", mods, "test");
    CHECK(make_image(dir));
    for (int i = 0; i < 100; i++) {
        snprintf(name, sizeof name, "m/42/snd/%03d.bin", i);
        CHECK(put(mods, name, &i, sizeof i));
    }
    CHECK_EQ(romfs_open(dir), 1);
    int bad = 0;
    for (int round = 0; round < 2; round++) {   // each file's four bytes, 16 apart from the first place past the image
        for (int i = 0; i < 100; i++) {
            int v = -1;
            bad += !romfs_read(0x10000 + 16ull * (unsigned)i, &v, sizeof v) || v != i;
        }
    }
    CHECK_EQ(bad, 0);
    CHECK(mods_files_open() > 0 && mods_files_open() <= 32);
    cfg_set("mods-dir", "", "test");
    CHECK_EQ(romfs_open(dir), 1);
    CHECK_EQ(mods_files_open(), 0);
}

static void t_overlay(Cpu *c) {
    (void)c;
    char dir[1100], mods[1200];
    static char big[150001];
    for (int i = 0; i < 150000; i++) big[i] = (char)('A' + i % 23);
    CHECK(plat_exe_dir(dir, 1000));
    strcat(dir, "/selftest-mods");
    snprintf(mods, sizeof mods, "%s/mods", dir);
    cfg_set("mods-dir", mods, "test");
    CHECK(make_image(dir));
    CHECK(put(mods, "off.txt", "\xef\xbb\xbfOff one\r\nC off\r\n", 19));
    CHECK(put(mods, "A music/42/snd/A2.bin", "first's sound", 13));      // capitals do not matter
    CHECK(put(mods, "A music/42/snd/a3.bin", "only in the first", 17));
    CHECK(put(mods, "A music/readme.txt", "not a file of the game", 22));
    CHECK(put(mods, "B more/romfs/42/snd/a2.bin", "second's", 8));       // the console's layout; a later name wins
    CHECK(put(mods, "B more/romfs/42/snd/ball/ball_top.narc", big, 150000));
    CHECK(put(mods, "B more/42/snd/nothing.bin", "?", 1));
    CHECK(put(mods, "C off/42/snd/a3.bin", "off", 3));

    CHECK_EQ(romfs_open(dir), 1);
    make_nro();
    CHECK_EQ(mods_apply(g_nro, sizeof g_nro), 3);
    uint64_t size42 = 0;
    CHECK_EQ(romfs_read(TABLES + 0x24 + 16, &size42, 8), 1);
    CHECK_EQ(FILE42 + size42, romfs_size());                              // the game's own bounds let the reads through
    uint32_t half = 0;
    CHECK_EQ(romfs_read(TABLES + 0x24 + 18, &half, 2), 1);                // and read in part
    CHECK_EQ(half, size42 >> 16 & 0xffff);
    CHECK(!strcmp(game_reads(1, 16), "second's"));
    CHECK(!strcmp(game_reads(2, 7), "only in the first"));                // pieces that cut blocks
    CHECK(!strcmp(game_reads(3, 40001), big));
    uint8_t b[16];
    CHECK_EQ(romfs_read(FILE42, b, 16), 1);                               // the archive itself is as it was
    CHECK_EQ(b[0], 0x77);

    cfg_set("mods", "0", "test");
    CHECK_EQ(romfs_open(dir), 1);
    CHECK_EQ(romfs_size(), 0x2b0);
    make_nro();
    CHECK_EQ(mods_apply(g_nro, sizeof g_nro), 0);
    cfg_set("mods", "1", "test");
    cfg_set("mods-dir", "", "test");
}

// The game plays no music file with blocks above 0x2000 bytes: such a one leaves the game's own in place.
static void t_stream(Cpu *c) {
    (void)c;
    uint8_t h[0x60] = "FSTM\xff\xfe";
    h[0x18] = 0x20;
    memcpy(h + 0x20, "INFO", 4);
    h[0x2c] = 0x18;               // the facts at 0x20 + 8 + 0x18
    h[0x40 + 0x15] = 0x20;        // a block of 0x2000
    CHECK_EQ(mods_stream_block(h, sizeof h), 0x2000);
    CHECK_EQ(mods_stream_block(h, 0x50), 0);
    CHECK_EQ(mods_stream_block((const uint8_t *)"RIFF\xff\xfe", 6), 0);

    char dir[1100], mods[1200], name[64];
    CHECK(plat_exe_dir(dir, 1000));
    strcat(dir, "/selftest-mods-stream");
    snprintf(mods, sizeof mods, "%s/mods", dir);
    cfg_set("mods-dir", mods, "test");
    CHECK(make_image(dir));
    snprintf(name, sizeof name, "/1/42/snd/a.bfstm");   // an earlier run's would win from the first round
    plat_file_delete(strcat(mods, name));
    mods[strlen(mods) - strlen(name)] = 0;
    for (int large = 0; large < 2; large++) {
        h[0x40 + 0x15] = large ? 0x40 : 0x20;
        snprintf(name, sizeof name, "%d/42/snd/a.bfstm", large);   // the first stays open: the later name wins
        CHECK(put(mods, name, h, sizeof h));
        CHECK_EQ(romfs_open(dir), 1);
        make_nro();
        put_record(1, 0, "", "snd/a.bfstm", 0xff, 32, 0);
        CHECK_EQ(mods_apply(g_nro, sizeof g_nro), !large);
    }
    cfg_set("mods-dir", "", "test");
    CHECK_EQ(romfs_open(dir), 1);
}

const SelfTest st_mods[] = {
    {"fs-mods-scramble", NULL, t_scramble},
    {"fs-mods-table", NULL, t_table},
    {"fs-mods-overlay", NULL, t_overlay},
    {"fs-mods-many", NULL, t_many},
    {"fs-mods-stream", NULL, t_stream},
    {NULL, NULL, NULL},
};
