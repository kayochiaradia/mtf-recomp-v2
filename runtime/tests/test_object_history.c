// Synthetic record-time bank slices. Run mtf-recomp-selftest --selftest=gfx-object-history.
#include "selftest.h"
#include "temporal/object_history.h"
#include <string.h>

static void put_byte(ObjectHistory *h, const ObjectKey *key, uint8_t value) {
    CHECK_EQ(object_history_put(h, key, 6, 0, &value, 1), OH_MATCH);
}

static void check_byte(ObjectHistory *h, const ObjectKey *key, uint8_t value) {
    const uint8_t *old = object_history_previous(h, key, 6, NULL);
    CHECK(old && old[0] == value);
}

static void views(void) {
    ObjectHistory *a = object_history_create(32), *b = object_history_create(32);
    ObjectKey key = {.program = 3}, second = {.program = 3, .ordinal = 1};
    CHECK(a && b);
    if (a && b) {
        CHECK(object_history_begin_frame(a, 10, false));
        CHECK(object_history_begin_frame(b, 10, false));
        put_byte(a, &key, 11);
        put_byte(b, &key, 22);
        CHECK(!object_history_previous(a, &key, 6, NULL));
        CHECK_EQ(object_history_stats(a).lookups[OH_ABSENT], 1);
        CHECK(object_history_end_frame(a));
        CHECK(object_history_end_frame(b));
        CHECK(object_history_begin_frame(a, 11, false));
        CHECK(object_history_begin_frame(b, 11, false));
        put_byte(a, &key, 33);
        put_byte(b, &key, 44);
        put_byte(a, &second, 55);
        check_byte(a, &key, 11);
        check_byte(b, &key, 22);
        CHECK(!object_history_previous(a, &second, 6, NULL));
        CHECK(object_history_end_frame(a));
        CHECK(object_history_end_frame(b));
        CHECK(object_history_begin_frame(a, 12, true));
        CHECK(object_history_begin_frame(b, 12, false));
        put_byte(a, &key, 66);
        put_byte(b, &key, 77);
        CHECK(!object_history_previous(a, &key, 6, NULL));
        CHECK_EQ(object_history_stats(a).lookups[OH_CUT], 1);
        check_byte(b, &key, 44);
        CHECK(object_history_end_frame(a));
        CHECK(object_history_begin_frame(a, 13, false));
        put_byte(a, &key, 88);
        check_byte(a, &key, 66);
        put_byte(a, &second, 99); // skipped frame 12
        CHECK(!object_history_previous(a, &second, 6, NULL));
        CHECK_EQ(object_history_stats(a).lookups[OH_ABSENT], 1);
        CHECK(object_history_end_frame(a));
        CHECK(object_history_begin_frame(a, 15, false));
        put_byte(a, &key, 0);
        CHECK(!object_history_previous(a, &key, 6, NULL));
        CHECK_EQ(object_history_stats(a).lookups[OH_FRAME_GAP], 1);
    }
    object_history_destroy(a);
    object_history_destroy(b);
}

static void ranges(void) {
    ObjectHistory *h = object_history_create(8);
    ObjectKey key = {.streams = 1, .vertex = {123}};
    uint8_t data[] = {11, 22, 33, 44};
    CHECK(h);
    if (!h) return;
    CHECK(object_history_begin_frame(h, 1, false));
    CHECK_EQ(object_history_put(h, &key, 7, 0, data, 4), OH_MATCH);
    CHECK_EQ(object_history_put(h, &key, 8, 4, data, 2), OH_MATCH);
    memset(data, 55, sizeof data); // the guest rewrites the binding
    CHECK(object_history_end_frame(h));
    CHECK(object_history_begin_frame(h, 2, false));
    CHECK_EQ(object_history_put(h, &key, 7, 0, data, 4), OH_MATCH);
    CHECK_EQ(object_history_put(h, &key, 8, 6, data, 2), OH_MATCH);
    const uint8_t *old = object_history_previous(h, &key, 7, NULL);
    CHECK(old && !memcmp(old, (uint8_t[]){11, 22, 33, 44}, 4));
    CHECK(!object_history_previous(h, &key, 8, NULL));
    CHECK_EQ(object_history_stats(h).lookups[OH_RANGE], 1);
    CHECK(object_history_end_frame(h));
    CHECK(object_history_begin_frame(h, 3, false));
    CHECK_EQ(object_history_put(h, &key, 7, 0, data, 3), OH_MATCH);
    CHECK(!object_history_previous(h, &key, 7, NULL));
    CHECK_EQ(object_history_stats(h).lookups[OH_RANGE], 1);
    CHECK_EQ(object_history_put(h, &key, 7, 0, data, 3), OH_DUPLICATE);
    CHECK(!object_history_previous(h, &key, 7, NULL));
    CHECK_EQ(object_history_stats(h).lookups[OH_DUPLICATE], 1);
    CHECK(object_history_end_frame(h));
    CHECK(object_history_begin_frame(h, 4, false));
    CHECK_EQ(object_history_put(h, &key, 7, 0, data, 3), OH_MATCH);
    CHECK(!object_history_previous(h, &key, 7, NULL));
    CHECK_EQ(object_history_stats(h).lookups[OH_DUPLICATE], 1);
    object_history_destroy(h);
}

// A solid's camera, model and bones share a draw identity. Look it up once in each generation,
// including after a draw with the same hash but a different pass family.
static void paired_lookup(void) {
    ObjectHistory *h = object_history_create(64);
    ObjectKey key = {.program = 7, .vertex = {22}, .streams = 1, .count = 64};
    CHECK(h);
    if (!h) return;
    for (unsigned frame = 1; frame <= 3; frame++) {
        CHECK(object_history_begin_frame(h, frame, false));
        for (unsigned i = 0; i < 3; i++) {
            key.family = frame == 2 ? 3 - i : i + 1;
            for (unsigned b = 5; b <= 7; b++) {
                uint8_t value = (uint8_t)(frame * 32 + key.family * 8 + b);
                CHECK_EQ(object_history_put(h, &key, b, 8, &value, 1), OH_MATCH);
            }
            for (unsigned b = 5; b <= 7; b++) {
                const uint8_t *prev = object_history_previous(h, &key, b, NULL);
                if (frame == 1) CHECK(!prev);
                else CHECK(prev && *prev == (frame - 1) * 32 + key.family * 8 + b);
            }
        }
        CHECK_EQ(object_history_stats(h).searches, frame == 1 ? 3 : 6);
        CHECK(object_history_end_frame(h));
    }
    object_history_destroy(h);
}

// Compare the two saved versions. The caller's memory can already hold a later subdraw.
static void compared_banks(void) {
    ObjectHistory *h = object_history_create(32);
    ObjectKey key = {.program = 42, .streams = 1, .vertex = {81}};
    uint8_t bone[] = {1, 2, 3, 4};
    bool changed = true;
    CHECK(h);
    if (!h) return;
    CHECK(object_history_begin_frame(h, 1, false));
    CHECK_EQ(object_history_put(h, &key, 7, 48, bone, 4), OH_MATCH);
    CHECK(!object_history_previous(h, &key, 7, &changed) && !changed);
    CHECK(object_history_end_frame(h));
    CHECK(object_history_begin_frame(h, 2, false));
    bone[3] = 5;
    CHECK_EQ(object_history_put(h, &key, 7, 48, bone, 4), OH_MATCH);
    bone[3] = 4;
    const uint8_t *old = object_history_previous(h, &key, 7, &changed);
    CHECK(old && old[3] == 4 && changed);
    CHECK(object_history_end_frame(h));
    CHECK(object_history_begin_frame(h, 3, false));
    bone[3] = 5;
    CHECK_EQ(object_history_put(h, &key, 7, 48, bone, 4), OH_MATCH);
    bone[3] = 6;
    old = object_history_previous(h, &key, 7, &changed);
    CHECK(old && old[3] == 5 && !changed);
    object_history_destroy(h);
}

static void budget(void) {
    ObjectHistory *h = object_history_create(2);
    ObjectKey key = {0}, second = {.ordinal = 1};
    uint8_t data[2] = {0};
    CHECK(!object_history_create(OBJECT_HISTORY_BYTES + 1));
    CHECK(h);
    if (!h) return;
    CHECK(object_history_begin_frame(h, 1, false));
    put_byte(h, &key, 1);
    CHECK(object_history_end_frame(h));
    CHECK(object_history_begin_frame(h, 2, false));
    put_byte(h, &key, 2);
    CHECK_EQ(object_history_put(h, &second, 7, 0, data, 2), OH_BUDGET);
    CHECK_EQ(object_history_put(h, &second, 6, 0, data, 1), OH_BUDGET);
    CHECK(!object_history_previous(h, &key, 6, NULL));
    ObjectHistoryStats stats = object_history_stats(h);
    CHECK_EQ(stats.bytes, 1);
    CHECK_EQ(stats.objects, 1);
    CHECK_EQ(stats.refused_budget, 2);
    CHECK_EQ(stats.lookups[OH_BUDGET], 1);
    CHECK(object_history_end_frame(h));
    CHECK(object_history_begin_frame(h, 3, false));
    put_byte(h, &key, 3);
    put_byte(h, &second, 4);
    check_byte(h, &key, 2);
    CHECK(!object_history_previous(h, &second, 6, NULL));
    CHECK_EQ(object_history_stats(h).lookups[OH_BUDGET], 1);
    CHECK_EQ(object_history_stats(h).refused_budget, 0);
    object_history_destroy(h);
}

static void bone_palettes(void) {
    ObjectHistory *h = object_history_create(OBJECT_HISTORY_BYTES);
    uint8_t bytes[5568];
    size_t warm_peak = 0;
    CHECK(h);
    if (!h) return;
    for (unsigned frame = 1; frame <= 600; frame++) {
        CHECK(object_history_begin_frame(h, frame, false));
        for (unsigned i = 0; i < 250; i++) {
            ObjectKey key = {.ordinal = i};
            size_t size = i % 3 ? 960 : sizeof bytes;
            memset(bytes, (uint8_t)(frame + i), size);
            CHECK_EQ(object_history_put(h, &key, 7, 0, bytes, size), OH_MATCH);
            const uint8_t *old = object_history_previous(h, &key, 7, NULL);
            uint8_t expected = (uint8_t)(frame - 1 + i);
            if (frame == 1) CHECK(!old);
            else CHECK(old && old[0] == expected && old[size - 1] == expected);
        }
        ObjectHistoryStats stats = object_history_stats(h);
        CHECK_EQ(stats.objects, 250);
        CHECK_EQ(stats.refused_budget, 0);
        CHECK_EQ(stats.lookups[frame == 1 ? OH_ABSENT : OH_MATCH], 250);
        if (frame == 2) {
            warm_peak = stats.high_water;
            CHECK_EQ(warm_peak, 2 * (84 * sizeof bytes + 166 * 960));
        }
        if (frame > 2) CHECK_EQ(stats.high_water, warm_peak);
        CHECK(object_history_end_frame(h));
    }
    object_history_destroy(h);
}

// Keys that differ in one field, whatever the hash does, are different objects; leftovers in unused streams are not.
static void exact_keys(void) {
    ObjectHistory *h = object_history_create(4096);
    ObjectKey base = {.streams = 3, .vertex = {5, 6}, .index = 7, .program = 8, .family = 9, .count = 10, .instances = 1};
    ObjectKey other[7];
    CHECK(h);
    if (!h) return;
    for (unsigned i = 0; i < 7; i++) other[i] = base;
    other[0].family++;
    other[1].mode++;
    other[2].indirect++;
    other[3].instances++;
    other[4].vertex[1]++;
    other[5].index++;
    other[6].streams = 1;
    CHECK(object_history_begin_frame(h, 1, false));
    put_byte(h, &base, 1);
    for (unsigned i = 0; i < 7; i++) put_byte(h, &other[i], (uint8_t)(10 + i));
    CHECK(object_history_end_frame(h));
    CHECK(object_history_begin_frame(h, 2, false));
    ObjectKey dirty = base;
    dirty.vertex[9] = 1234; // a stream outside the mask
    put_byte(h, &dirty, 50);
    check_byte(h, &base, 1);
    for (unsigned i = 0; i < 7; i++) {
        put_byte(h, &other[i], (uint8_t)(60 + i));
        check_byte(h, &other[i], (uint8_t)(10 + i));
    }
    ObjectKey invalid = base;
    invalid.streams = 0x10000;
    CHECK_EQ(object_history_put(h, &invalid, 6, 0, &invalid, 1), OH_INVALID);
    CHECK_EQ(object_history_put(h, &base, 32, 0, &invalid, 1), OH_INVALID);
    CHECK_EQ(object_history_put(h, NULL, 6, 0, &invalid, 1), OH_INVALID);
    CHECK(!object_history_previous(h, NULL, 6, NULL));
    object_history_destroy(h);
}

// A frame whose end_frame never ran must not leave the older generation looking one frame old.
static void abandoned_frame(void) {
    ObjectHistory *h = object_history_create(16);
    ObjectKey key = {.program = 1};
    CHECK(h);
    if (!h) return;
    CHECK(object_history_begin_frame(h, 1, false));
    put_byte(h, &key, 1);
    CHECK(object_history_end_frame(h));
    CHECK(object_history_begin_frame(h, 2, false));
    put_byte(h, &key, 2);
    CHECK(object_history_begin_frame(h, 3, false)); // frame 2 dropped
    put_byte(h, &key, 3);
    CHECK(!object_history_previous(h, &key, 6, NULL)); // frame 1 is two frames old
    CHECK(object_history_end_frame(h));
    CHECK(!object_history_end_frame(h));
    CHECK(object_history_begin_frame(h, 4, false));
    put_byte(h, &key, 4);
    check_byte(h, &key, 3);
    CHECK(!object_history_begin_frame(NULL, 5, false));
    object_history_destroy(h);
}

// The hard caps: objects, banks and bytes. Crossing one is counted, never an overflow, and the next frame recovers.
static void caps(void) {
    ObjectHistory *h = object_history_create(OBJECT_HISTORY_BYTES);
    uint8_t byte = 1;
    size_t accepted = 0;
    CHECK(h);
    if (!h) return;
    for (unsigned frame = 1; frame <= 3; frame++) {
        CHECK(object_history_begin_frame(h, frame, false));
        accepted = 0;
        for (unsigned i = 0; i < OBJECT_HISTORY_LIMIT + 132; i++) {
            ObjectKey key = {.ordinal = i};
            accepted += object_history_put(h, &key, 6, 0, &byte, 1) == OH_MATCH;
        }
        CHECK_EQ(accepted, OBJECT_HISTORY_LIMIT);
        CHECK_EQ(object_history_stats(h).objects, OBJECT_HISTORY_LIMIT);
        CHECK_EQ(object_history_stats(h).refused_budget, 132); // every refused put counts; the first one latches the frame
        CHECK(object_history_end_frame(h));
    }
    CHECK(object_history_begin_frame(h, 4, false));
    for (unsigned i = 0; i < 3; i++) {
        ObjectKey key = {.ordinal = i};
        for (unsigned bank = 0; bank < 3; bank++) CHECK_EQ(object_history_put(h, &key, bank, 0, &byte, 1), OH_MATCH);
    }
    CHECK_EQ(object_history_stats(h).objects, 3);
    CHECK_EQ(object_history_stats(h).refused_budget, 0);
    object_history_destroy(h);
}

static void history(Cpu *cpu) {
    exact_keys();
    abandoned_frame();
    caps();
    views();
    ranges();
    paired_lookup();
    compared_banks();
    budget();
    bone_palettes();
}

const SelfTest st_object_history[] = {{"gfx-object-history", NULL, history}, {NULL, NULL, NULL}};
