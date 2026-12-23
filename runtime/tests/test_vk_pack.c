// Self-tests of the shader pack (vk_shader_pack.c), which need no GPU: the file's reader on a pack made by
// tools/shaders/pack.py, the record's fields, and every way a pack can be wrong or older than its folder.
//   gfx-vk-shader-pack-lazy  a pack read lazily: only its index held, an entry read at its first use, its loose files checked then
//   gfx-vk-shader-pack-order  the start's reads in the file's order: sorted, joined, a repeated entry read once
//   gfx-vk-shader-pack-folder  the first shader folder's pack against its loose files, on a game's translations
//   gfx-vk-shader-pack  a pack of two translations read back (the same bytes tests/test_shader_pack.py checks the writer
//                       against), a loose file of another size, a cut pack, a changed header, an index out of order and
//                       a bad record each refused with the loose files read instead, and the memory given back
// doc: docs/dev/reference/vk-shaders.md#how-to-test-it
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/sha256.h"
#include "selftest.h"
#include "vk/vk_int.h"

// The pack tools/shaders/pack.py writes for two translations (tests/test_shader_pack.py has the same text and checks
// the writer against it): key 11..11, a compute shader whose one binding is bindless (refused: "a bindless handle (bank
// 3) is not implemented"), and key ab..ab, a fragment shader with three bindings, two needs, workgroup 8 8 1, 512 bytes
// shared, a "lines" input topology, generics 0 and 3 read and 1 written. Their SPIR-V is six made-up words.
static const char GOLDEN[] =
    "4d54465348504b0001000000020000001111111111111111111111111111111111111111111111111111111111111111"
    "80000000000000001800000055000000a800000005000000abababababababababababababababababababababababab"
    "ababababababababf00000000000000018000000c6000000820200000100000003022307000601000000000005000000"
    "0000000034120000050100ff010000000000000000000000000000000000000000000000000000000000000000002d00"
    "612062696e646c6573732068616e646c65202862616e6b203329206973206e6f7420696d706c656d656e746564000000"
    "03022307000601000000000005000000000000003412000001030201010000000f000000090000000200000000020000"
    "080000000800000001000000260000000000010400000000000000006002000000000000000000000000000000000000"
    "00000000000000000100040200000100300000000000000073616d706c65723244536861646f77000000000000000000"
    "020003000100000010000000000000000000000000000000000000000000000000000000000000007368616465724465"
    "6d6f7465546f48656c706572496e766f636174696f6e00776172703332000000";

enum { BAD_ENTRY = 16 + 56, PACK_BYTES = 464, JSON_AB = 642, JSON_11 = 168, SPV_BYTES = 24 };

static uint8_t *unhex(size_t *n) {
    size_t len = strlen(GOLDEN) / 2;
    uint8_t *b = malloc(len);
    for (size_t i = 0; b && i < len; i++) {
        unsigned v = 0;
        sscanf(GOLDEN + 2 * i, "%2x", &v);
        b[i] = (uint8_t)v;
    }
    *n = len;
    return b;
}

static void key_of(uint8_t byte, uint8_t out[32]) { memset(out, byte, 32); }

static void loose(const char *dir, uint8_t byte, size_t json_bytes) {   // the folder's files, of the sizes the pack recorded
    char path[1200], name[65];
    for (int i = 0; i < 32; i++) snprintf(name + 2 * i, 3, "%02x", byte);
    uint8_t *junk = calloc(1, json_bytes > SPV_BYTES ? json_bytes : SPV_BYTES);
    snprintf(path, sizeof path, "%s/%s.spv", dir, name);
    CHECK(plat_file_write(path, junk, SPV_BYTES));
    snprintf(path, sizeof path, "%s/%s.json", dir, name);
    CHECK(plat_file_write(path, junk, json_bytes));
    free(junk);
}

// A folder with the pack bytes (changed by the caller's edit) and the loose files of the golden sizes; its packs opened.
static int opened(const char *dir, const uint8_t *pack, size_t n, size_t json_ab) {
    char path[1200];
    CHECK(plat_mkdir_p(dir));
    loose(dir, 0xab, json_ab), loose(dir, 0x11, JSON_11);
    snprintf(path, sizeof path, "%s/shaders.pack", dir);
    CHECK(plat_file_write(path, pack, n));
    return vk_pack_open_all(dir);
}

static void t_vk_shader_pack(Cpu *c) {
    (void)c;
    char dir[1000], why[200];
    size_t n = 0;
    uint8_t *golden = unhex(&n), key[32], *spv = NULL;
    CHECK(golden && n == PACK_BYTES);
    if (!golden || n != PACK_BYTES) return free(golden);
    CHECK(st_folder("vk-shader-pack", dir, sizeof dir));
    VkIface *f = malloc(sizeof *f);
    uint64_t bytes = 0;

    // the pack as written: both translations, their keys and stages in the index's order, the fields of each record
    CHECK_EQ(opened(dir, golden, n, JSON_AB), 1);
    VkPackKey *keys = NULL;
    CHECK_EQ(vk_pack_keys(&keys), 2);
    CHECK(keys && keys[0].key[0] == 0x11 && keys[0].stage == 5 && keys[1].key[31] == 0xab && keys[1].stage == 1);
    free(keys);
    key_of(0xab, key);
    CHECK_EQ(vk_pack_get(0, key, &spv, &bytes, f, why, sizeof why), 1);
    CHECK(spv && bytes == SPV_BYTES);
    uint32_t w0 = 0;
    if (spv) memcpy(&w0, spv, 4);
    CHECK_EQ(w0, 0x07230203);
    free(spv);
    CHECK_EQ(f->format, 1);
    CHECK_EQ(f->stage, 1);
    CHECK_EQ(f->nbind, 3);
    CHECK_EQ(f->kills, 1);
    CHECK_EQ(f->writes_depth, 0);
    CHECK_EQ(f->gs_input, 1);
    CHECK_EQ(f->outputs_mask, 0xf);   // "0xf" in the JSON, a string
    CHECK_EQ(f->inputs_mask, 9);
    CHECK_EQ(f->outputs_generic, 2);
    CHECK_EQ(f->shared_bytes, 512);
    CHECK(f->workgroup[0] == 8 && f->workgroup[1] == 8 && f->workgroup[2] == 1);
    CHECK(f->bind[0].kind == VKB_UNIFORM_BANK && f->bind[0].bank == 4 && f->bind[0].binding == 0);
    CHECK_EQ(f->bind[0].bank_need, 608);   // the highest fixed byte, 592, rounded to 16 and one more vec4
    CHECK(f->bind[1].kind == VKB_TEXTURE && f->bind[1].shadow == 1 && f->bind[1].ms == 0 && f->bind[1].byte == 48);
    CHECK(!strcmp(f->bind[1].type, "sampler2DShadow"));
    CHECK(f->bind[2].kind == VKB_STORAGE && f->bind[2].written == 1 && f->bind[2].atomic == 0);
    CHECK(!strcmp(f->needs, "shaderDemoteToHelperInvocation") && !strcmp(f->needs + 31, "warp32") && !f->needs[38]);
    CHECK(!f->refuse[0]);
    key_of(0x11, key);   // a record that refuses its translation: the writer's text
    CHECK_EQ(vk_pack_get(0, key, &spv, &bytes, f, why, sizeof why), 1);
    CHECK(!strcmp(f->refuse, "a bindless handle (bank 3) is not implemented") && f->stage == 5);
    free(spv);
    key_of(0x22, key);   // a key the pack lacks, a folder the list lacks
    CHECK_EQ(vk_pack_get(0, key, &spv, &bytes, f, why, sizeof why), 0);
    key_of(0xab, key);
    CHECK_EQ(vk_pack_get(1, key, &spv, &bytes, f, why, sizeof why), 0);
    CHECK_EQ(vk_pack_get(-1, key, &spv, &bytes, f, why, sizeof why), 0);
    vk_pack_close_all();   // the memory given back: the loose files are read from now on
    CHECK_EQ(vk_pack_get(0, key, &spv, &bytes, f, why, sizeof why), 0);
    CHECK_EQ(vk_pack_keys(&keys), 0);

    // not in use: a loose file of another size than the pack's (the pack is older than its folder), a cut pack, another
    // magic or version, an index out of order, an entry reaching past the file
    CHECK_EQ(opened(dir, golden, n, JSON_AB + 1), 0);
    vk_pack_close_all();
    CHECK_EQ(opened(dir, golden, n - 10, JSON_AB), 0);
    vk_pack_close_all();
    static const struct { size_t at; uint8_t value; } WRONG[] = {{0, 'X'}, {8, 2}, {12, 3}, {BAD_ENTRY + 52, 6}, {BAD_ENTRY + 33, 0xf0}};
    for (size_t k = 0; k < sizeof WRONG / sizeof *WRONG; k++) {   // 12: a count the file cannot hold; 52: a stage 6; 33: an offset past the end
        uint8_t *b = malloc(n);
        memcpy(b, golden, n);
        b[WRONG[k].at] = WRONG[k].value;
        CHECK_EQ(opened(dir, b, n, JSON_AB), 0);
        vk_pack_close_all();
        free(b);
    }
    uint8_t *swapped = malloc(n);   // the two index entries exchanged: not sorted
    memcpy(swapped, golden, n);
    memcpy(swapped + 16, golden + 16 + 56, 56), memcpy(swapped + 16 + 56, golden + 16, 56);
    CHECK_EQ(opened(dir, swapped, n, JSON_AB), 0);
    vk_pack_close_all();
    free(swapped);
    CHECK_EQ(vk_pack_open_all("a folder that is not there"), 0);

    // a pack that is whole but whose record is not: the translation is refused, the loose files are read instead
    uint8_t *cut = malloc(n);
    memcpy(cut, golden, n);
    uint8_t *ab_entry = cut + 16 + 56;   // the second entry (key ab)
    uint64_t off;
    memcpy(&off, ab_entry + 32, 8);
    cut[off + 24 + 1] = 200;   // its record's binding count: the record no longer adds up
    CHECK_EQ(opened(dir, cut, n, JSON_AB), 1);
    key_of(0xab, key);
    CHECK_EQ(vk_pack_get(0, key, &spv, &bytes, f, why, sizeof why), -1);
    CHECK(spv == NULL && strstr(why, "does not add up"));
    key_of(0x11, key);   // the other translation is still read from the pack
    CHECK_EQ(vk_pack_get(0, key, &spv, &bytes, f, why, sizeof why), 1);
    free(spv);
    vk_pack_close_all();
    free(cut);
    free(f), free(golden);
}

// A pack read lazily (the static extraction's way: only the index in memory, an entry read at its first use, no listing
// of the folder), made by a threshold below the golden pack's size: its entries equal the eager reading's, it is not
// listed for the preload, and an entry whose loose file has another size is refused alone (read loose), the others not.
static void t_vk_shader_pack_lazy(Cpu *c) {
    (void)c;
    char dir[1000], why[200];
    size_t n = 0;
    uint8_t *golden = unhex(&n), key[32], *spv = NULL;
    CHECK(golden && n == PACK_BYTES);
    if (!golden || n != PACK_BYTES) return free(golden);
    CHECK(st_folder("vk-shader-pack-lazy", dir, sizeof dir));
    VkIface *f = malloc(sizeof *f);
    uint64_t bytes = 0;
    vk_pack_lazy_over(100);
    CHECK_EQ(opened(dir, golden, n, JSON_AB), 1);
    VkPackKey *keys = NULL;
    CHECK_EQ(vk_pack_keys(&keys), 0);   // not preloaded
    CHECK_EQ(vk_pack_compute_keys(&keys), 1);
    CHECK(keys && keys[0].key[0] == 0x11 && keys[0].stage == 5);
    free(keys);
    int stop = 1;
    vk_pack_hold_indexed(n, &stop);
    CHECK_EQ(vk_pack_keys(&keys), 0);   // closing the window before staging
    VkPackKey asked[4] = {0};   // one asked for twice, one the pack lacks
    key_of(0xab, asked[0].key), key_of(0x11, asked[1].key), key_of(0xab, asked[2].key), key_of(0x22, asked[3].key);
    CHECK_EQ(vk_pack_read_ahead(asked, 4, &stop), 0);
    stop = 0;
    CHECK_EQ(vk_pack_read_ahead(asked, 4, &stop), PACK_BYTES - 128);   // both entries, one read, after the 128-byte index
    CHECK_EQ(vk_pack_read_ahead(asked, 1, &stop), PACK_BYTES - 240);
    vk_pack_hold_indexed(n - 1, &stop);
    CHECK_EQ(vk_pack_keys(&keys), 0);
    vk_pack_hold_indexed(n, &stop);
    CHECK_EQ(vk_pack_keys(&keys), 2);
    free(keys);
    key_of(0xab, key);
    CHECK_EQ(vk_pack_get(0, key, &spv, &bytes, f, why, sizeof why), 1);
    uint32_t w0 = 0;
    if (spv) memcpy(&w0, spv, 4);
    CHECK(bytes == SPV_BYTES && w0 == 0x07230203 && f->nbind == 3 && f->stage == 1 && f->shared_bytes == 512);
    CHECK(!strcmp(f->bind[1].type, "sampler2DShadow") && !strcmp(f->needs, "shaderDemoteToHelperInvocation"));
    free(spv);
    key_of(0x11, key);
    CHECK_EQ(vk_pack_get(0, key, &spv, &bytes, f, why, sizeof why), 1);
    CHECK(!strcmp(f->refuse, "a bindless handle (bank 3) is not implemented"));
    free(spv);
    key_of(0x22, key);
    CHECK_EQ(vk_pack_get(0, key, &spv, &bytes, f, why, sizeof why), 0);   // not in the pack
    CHECK_EQ(vk_pack_get(1, key, &spv, &bytes, f, why, sizeof why), 0);
    vk_pack_close_all();   // a lazy pack stays for the run
    key_of(0xab, key);
    CHECK_EQ(vk_pack_get(0, key, &spv, &bytes, f, why, sizeof why), 1);
    free(spv);
    loose(dir, 0xab, JSON_AB + 1);   // its .json is another size now: the pack is older than that file
    vk_pack_hold_indexed(n, &stop);
    CHECK_EQ(vk_pack_keys(&keys), 0);   // stale data cannot enter the list, the other key still works
    CHECK_EQ(vk_pack_get(0, key, &spv, &bytes, f, why, sizeof why), 0);
    key_of(0x11, key);   // the other entry's files are as recorded
    CHECK_EQ(vk_pack_get(0, key, &spv, &bytes, f, why, sizeof why), 1);
    free(spv);
    vk_pack_shutdown();
    CHECK_EQ(vk_pack_get(0, key, &spv, &bytes, f, why, sizeof why), 0);
    uint8_t *cutf = malloc(n);   // a cut file and an entry past the end are refused as with the held kind
    memcpy(cutf, golden, n);
    CHECK_EQ(opened(dir, cutf, n - 10, JSON_AB), 0);
    vk_pack_shutdown();
    cutf[16 + 56 + 33] = 0xf0;
    CHECK_EQ(opened(dir, cutf, n, JSON_AB), 0);
    vk_pack_shutdown();
    vk_pack_lazy_over(64ull << 20);
    free(cutf), free(f), free(golden);

    uint64_t gib = 1ull << 30;
    PlatProcMem available = {0};
    CHECK_EQ(vk_shader_preload_budget(&available), 0);
    available.ram_free = 16 * gib;
    CHECK_EQ(vk_shader_preload_budget(&available), gib);
    available.commit_limit = 18 * gib, available.commit_used = 8 * gib;
    CHECK_EQ(vk_shader_preload_budget(&available), gib / 2);
    available.commit_used = 19 * gib;
    CHECK_EQ(vk_shader_preload_budget(&available), 0);
}

// The pack of the first folder of --vk-shaders against its loose files, on a game's translations (skipped without a pack
// there): every translation's SPIR-V is the .spv's bytes and its interface read from the pack is the one read from its
// JSON, field by field.
static int same_iface(const VkIface *a, const VkIface *b) {
    int same = a->format == b->format && a->stage == b->stage && a->nbind == b->nbind && a->writes_depth == b->writes_depth &&
               a->kills == b->kills && a->layer_is_viewport == b->layer_is_viewport && a->passthrough == b->passthrough &&
               a->gs_input == b->gs_input && a->outputs_mask == b->outputs_mask && a->inputs_mask == b->inputs_mask &&
               a->outputs_generic == b->outputs_generic && a->shared_bytes == b->shared_bytes &&
               !memcmp(a->workgroup, b->workgroup, sizeof a->workgroup) && !memcmp(a->needs, b->needs, sizeof a->needs) &&
               !memcmp(a->refuse, b->refuse, sizeof a->refuse);
    for (int i = 0; same && !a->refuse[0] && i < a->nbind && i < VK_STAGE_BINDINGS; i++) {
        const VkBinding *x = &a->bind[i], *y = &b->bind[i];
        same = x->kind == y->kind && x->bank == y->bank && x->binding == y->binding && x->byte == y->byte &&
               x->bank_need == y->bank_need && x->written == y->written && x->atomic == y->atomic &&
               x->shadow == y->shadow && x->integer == y->integer && x->uinteger == y->uinteger && x->ms == y->ms &&
               !strcmp(x->type, y->type);
    }
    return same;
}

static void t_vk_shader_pack_folder(Cpu *c) {
    (void)c;
    char dir[1024], path[1200], name[65], why[200];
    snprintf(dir, sizeof dir, "%s", cfg_str("vk-shaders"));
    char *semi = strchr(dir, ';');
    if (semi) *semi = 0;
    if (dir[0] == '@') {   // relative to the project: the nearest folder above the executable that has it
        char up[1024], rel[1024];
        snprintf(rel, sizeof rel, "%s", dir + 1);
        dir[0] = 0;
        if (plat_exe_dir(up, sizeof up)) {
            for (int k = 0; k < 6 && !dir[0]; k++) {
                snprintf(path, sizeof path, "%s/%s/shaders.pack", up, rel);
                if (plat_file_exists(path)) snprintf(dir, sizeof dir, "%s/%s", up, rel);
                char *sl = strrchr(up, '/'), *bs = strrchr(up, '\\');
                if (bs > sl) sl = bs;
                if (!sl) break;
                *sl = 0;
            }
        }
    }
    snprintf(path, sizeof path, "%s/shaders.pack", dir);
    if (!dir[0] || !plat_file_exists(path) || vk_pack_open_all(dir) != 1) {
        rt_say("selftest: gfx-vk-shader-pack-folder skipped: no usable shaders.pack in %s (tools/shaders/pack.py)", dir);
        vk_pack_close_all();
        return;
    }
    VkPackKey *keys = NULL;
    size_t n = vk_pack_keys(&keys), same = 0, other_spv = 0, other_iface = 0;
    VkIface *a = malloc(sizeof *a), *b = malloc(sizeof *b);
    for (size_t i = 0; i < n && a && b; i++) {
        for (int k = 0; k < 32; k++) snprintf(name + 2 * k, 3, "%02x", keys[i].key[k]);
        uint64_t nspv = 0, njson = 0, npk = 0;
        snprintf(path, sizeof path, "%s/%s.spv", dir, name);
        uint8_t *spv = plat_file_read(path, &nspv);
        snprintf(path, sizeof path, "%s/%s.json", dir, name);
        char *js = (char *)plat_file_read(path, &njson);
        uint8_t *packed = NULL;
        int got = vk_pack_get(0, keys[i].key, &packed, &npk, b, why, sizeof why);
        CHECK_EQ(got, 1);
        CHECK(spv && js && vk_iface_from_json(a, js, njson, why, sizeof why));
        other_spv += !(got == 1 && spv && npk == nspv && !memcmp(spv, packed, nspv));
        other_iface += !(got == 1 && js && same_iface(a, b));
        same += got == 1 && js && spv && same_iface(a, b) && npk == nspv;
        free(spv), free(js), free(packed);
    }
    CHECK_EQ(other_spv, 0);
    CHECK_EQ(other_iface, 0);
    CHECK(n > 0 && same == n);
    rt_say("selftest: gfx-vk-shader-pack-folder: %zu translations of %s read from the pack and from their files agree", same, dir);
    free(a), free(b), free(keys);
    vk_pack_close_all();
}

// doc: docs/dev/reference/vk-pipelines.md#programs-from-the-game
static void t_vk_program_index(Cpu *c) {
    (void)c;
    char dir[1000], dirs[1100], path[1200];
    CHECK(st_folder("vk-programs", dir, sizeof dir));
    CHECK(plat_mkdir_p(dir));
    snprintf(dirs, sizeof dirs, "%s/absent;%s", dir, dir);
    snprintf(path, sizeof path, "%s/programs.bin", dir);
    struct {
        char magic[8];
        uint32_t version, count;
        uint8_t digest[32];
        VkProgramRec rec[2];
    } f = {.magic = "MTFPROG", .version = 1, .count = 2};
    VkShader *pair = calloc(2, sizeof *pair);
    CHECK(pair);
    if (!pair) return;
    for (int i = 0; i < 2; i++) {
        memset(pair[i].key, i ? 'b' : 'a', 64);
        key_of(0xaa, f.rec[i].key[0]);
        key_of(i ? 0xcc : 0xbb, f.rec[i].key[1]);
        f.rec[i].roles = i ? VK_AO_BLUR : VK_AO_VOLUME;
        f.rec[i].uint_inputs = 0x4080;
    }
    VkShader *st[6] = {pair, pair + 1};
    sha256(f.rec, sizeof f.rec, f.digest);
    CHECK(plat_file_write(path, &f, sizeof f));
    CHECK_EQ(vk_program_index_open(dirs), 2);
    CHECK_EQ(vk_program_count(), 2);
    CHECK_EQ(vk_program_roles(st), VK_AO_VOLUME);
    CHECK(vk_program_record(0) && vk_program_record(0)->uint_inputs == 0x4080);
    CHECK(!vk_program_record(2));
    memset(pair[1].key, 'c', 64);
    CHECK_EQ(vk_program_roles(st), VK_AO_BLUR);
    st[2] = pair;
    CHECK_EQ(vk_program_roles(st), 0);
    st[2] = NULL;
    for (int i = 0; i < 7; i++) {
        if (i == 0) f.magic[0] = 'X';
        if (i == 1) f.magic[0] = 'M', f.version = 2;
        if (i == 2) f.version = 1;
        if (i == 3) f.digest[2] ^= 1;
        if (i == 4) f.rec[0].roles = 32;
        if (i == 5) f.rec[0].roles = 1, f.rec[0].key[3][0] = 1;
        if (i == 6) f.rec[0] = f.rec[1];
        if (i >= 4) sha256(f.rec, sizeof f.rec, f.digest);
        CHECK(plat_file_write(path, &f, sizeof f - (i == 2)));
        CHECK_EQ(vk_program_index_open(dir), 0);
        CHECK_EQ(vk_program_count(), 0);
        CHECK_EQ(vk_program_roles(st), 0);
        CHECK(!vk_program_record(0));
    }
    vk_program_index_close();
    free(pair);
}

// doc: docs/dev/reference/vk-shaders.md#on-a-hard-disk
static void t_vk_shader_pack_order(Cpu *c) {
    (void)c;
    VkPackSpan s[] = {{1, 100, 10}, {0, 900, 50}, {0, 100, 20}, {0, 120, 30}, {0, 100, 20}, {0, 160, 40}, {0, 110, 5}};
    CHECK_EQ(vk_pack_order(s, 7, 10), 3);
    CHECK(s[0].dir == 0 && s[0].off == 100 && s[0].n == 100);   // neighbours, a repeat and one inside another: one read
    CHECK(s[1].dir == 0 && s[1].off == 900 && s[1].n == 50);
    CHECK(s[2].dir == 1 && s[2].off == 100 && s[2].n == 10);    // another folder's pack is another file
    VkPackSpan far[] = {{0, 111, 1}, {0, 0, 100}};
    CHECK_EQ(vk_pack_order(far, 2, 10), 2);   // 11 bytes apart
    CHECK_EQ(far[0].off, 0);
    CHECK_EQ(vk_pack_order(far, 0, 10), 0);
}

const SelfTest st_vk_pack[] = {
    {"gfx-vk-shader-pack-order", NULL, t_vk_shader_pack_order},
    {"gfx-vk-program-index", NULL, t_vk_program_index},
    {"gfx-vk-shader-pack", NULL, t_vk_shader_pack},
    {"gfx-vk-shader-pack-folder", NULL, t_vk_shader_pack_folder},
    {"gfx-vk-shader-pack-lazy", NULL, t_vk_shader_pack_lazy},
    {NULL, NULL, NULL},
};
