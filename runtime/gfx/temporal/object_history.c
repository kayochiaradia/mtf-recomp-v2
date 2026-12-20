// Two fixed generations. The hash picks a probe sequence; the complete draw key decides equality.
#include "object_history.h"
#include <stdlib.h>
#include <string.h>

enum { SLOTS = 4096, BANKS_PER_OBJECT = 3, BANK_LIMIT = OBJECT_HISTORY_LIMIT * BANKS_PER_OBJECT };
_Static_assert(OBJECT_HISTORY_LIMIT < SLOTS && BANK_LIMIT <= UINT16_MAX, "bounded probes and bank lists");
typedef struct {
    uint16_t banks;  // one-based list head, zero also marks an unused object slot
    bool duplicate;
} Object;
typedef struct {
    uint32_t offset, first, size;
    uint16_t number, next;
} Bank;
typedef struct {
    Object slots[SLOTS];       // clear the small list heads, stale keys are never examined
    ObjectKey keys[SLOTS];
    Bank banks[BANK_LIMIT];
    uint8_t *bytes;
    size_t used, objects, count, peak;
    bool exhausted;
} Generation;
struct ObjectHistory {
    Generation gen[2];
    ObjectHistoryStats stats;
    size_t limit;
    uint64_t frame;
    unsigned current;
    // One draw supplies several banks in a row. Neither generation relocates until the frame ends.
    const ObjectKey *active_key;
    Object *active;
    const Object *previous;
    unsigned start;
    ObjectHistoryResult discontinuity;
    bool open, ended;
};
_Static_assert(sizeof(ObjectKey) == 19 * sizeof(uint64_t) + 6 * sizeof(uint32_t), "no padding in draw key");
_Static_assert(sizeof(ObjectHistory) <= 2 * 1024 * 1024, "per-view metadata budget");

ObjectHistory *object_history_create(size_t payload_limit) {
    if (!payload_limit || payload_limit > OBJECT_HISTORY_BYTES) return NULL;
    ObjectHistory *h = calloc(1, sizeof *h);
    if (!h) return NULL;
    h->limit = payload_limit;
    for (unsigned i = 0; i < 2; i++) {
        h->gen[i].bytes = malloc(payload_limit);
        if (!h->gen[i].bytes) {
            object_history_destroy(h);
            return NULL;
        }
    }
    return h;
}

void object_history_destroy(ObjectHistory *h) {
    if (!h) return;
    free(h->gen[0].bytes);
    free(h->gen[1].bytes);
    free(h);
}

// doc: docs/dev/reference/vk-backend.md#object-history
bool object_history_begin_frame(ObjectHistory *h, uint64_t frame, bool cut) {
    if (!h) return false;
    // A frame never ended is dropped. The older generation is then two frames old: nothing may pair with it.
    if (h->open) h->ended = false;
    h->discontinuity = OH_MATCH;
    if (cut) h->discontinuity = OH_CUT;
    else if (!h->ended) h->discontinuity = OH_ABSENT;
    else if (frame == 0 || h->frame != frame - 1) h->discontinuity = OH_FRAME_GAP;
    h->frame = frame;
    h->open = true;
    h->active_key = NULL;
    Generation *g = &h->gen[h->current];
    memset(g->slots, 0, sizeof g->slots);
    g->objects = g->used = g->count = 0;
    g->exhausted = false;
    h->stats = (ObjectHistoryStats){0};
    return true;
}

bool object_history_end_frame(ObjectHistory *h) {
    if (!h || !h->open) return false;
    h->current ^= 1;
    h->open = false;
    h->ended = true;
    return true;
}

// Streams outside the mask carry nothing: zero them so equality never depends on the caller's leftovers.
static void normalize(const ObjectKey *in, ObjectKey *out) {
    *out = *in;
    for (unsigned i = 0; i < 16; i++)
        if (!(in->streams & (1u << i))) out->vertex[i] = 0;
}

static unsigned start_of(const ObjectKey *key) {
    uint64_t hash = key->program ^ key->index ^ ((uint64_t)key->count << 32) ^ key->ordinal;
    for (unsigned mask = key->streams; mask; mask &= mask - 1)
        hash = hash * 31 + key->vertex[__builtin_ctz(mask)];
    hash ^= hash >> 33;
    hash *= UINT64_C(0xff51afd7ed558ccd);
    return (unsigned)((hash ^ (hash >> 33)) % SLOTS);
}

static unsigned search(ObjectHistory *h, const Generation *g, const ObjectKey *key) {
    unsigned i = h->start;
    h->stats.searches++;
    while (g->slots[i].banks && memcmp(&g->keys[i], key, sizeof *key))
        i = (i + 1) % SLOTS;
    return i;   // OBJECT_HISTORY_LIMIT leaves empty slots even at the hard cap
}

// doc: docs/dev/reference/vk-backend.md#object-history
// The fast path compares the complete key, including the draw ordinal, against a saved copy.
// A caller with garbage in unused streams still gets the normalised lookup.
static Object *current_object(ObjectHistory *h, Generation *g, const ObjectKey *raw, bool create) {
    if (h->active_key && !memcmp(raw, h->active_key, sizeof *raw)) return h->active;
    ObjectKey key;
    normalize(raw, &key);
    h->start = start_of(&key);
    unsigned i = search(h, g, &key);
    if (!g->slots[i].banks) {
        if (!create) {
            h->active_key = NULL;
            return NULL;
        }
        g->keys[i] = key;
    }
    h->active_key = &g->keys[i];
    h->active = &g->slots[i];
    h->previous = NULL;
    return h->active;
}

static const Bank *bank_of(const Generation *g, const Object *obj, unsigned number) {
    for (unsigned i = obj->banks; i; i = g->banks[i - 1].next)
        if (g->banks[i - 1].number == number) return &g->banks[i - 1];
    return NULL;
}

static ObjectHistoryResult budget_miss(ObjectHistory *h, Generation *g) {
    g->exhausted = true;
    h->stats.refused_budget++;
    return OH_BUDGET;
}

ObjectHistoryResult object_history_put(ObjectHistory *h, const ObjectKey *raw, unsigned bank, uint32_t first,
                                       const void *bytes, size_t size) {
    if (!h || !h->open || !raw || raw->streams > 0xffff || !bytes || !size || bank >= 32) return OH_INVALID;
    Generation *g = &h->gen[h->current];
    if (g->exhausted) return budget_miss(h, g);
    Object *obj = current_object(h, g, raw, true);
    if (obj->duplicate || bank_of(g, obj, bank)) {
        obj->duplicate = true;
        return OH_DUPLICATE;
    }
    if (size > h->limit - g->used || g->count == BANK_LIMIT || (!obj->banks && g->objects == OBJECT_HISTORY_LIMIT))
        return budget_miss(h, g);
    if (!obj->banks) g->objects++;
    g->banks[g->count] = (Bank){(uint32_t)g->used, first, (uint32_t)size, (uint16_t)bank, obj->banks};
    obj->banks = (uint16_t)++g->count;
    memcpy(g->bytes + g->used, bytes, size);
    g->used += size;
    if (g->used > g->peak) g->peak = g->used;
    h->stats.objects = g->objects;
    h->stats.bytes = g->used;
    return OH_MATCH;
}

static ObjectHistoryResult lookup(ObjectHistory *h, const ObjectKey *raw, unsigned bank, const uint8_t **bytes,
                                  bool *changed) {
    if (!h->open || !raw || raw->streams > 0xffff || bank >= 32) return OH_INVALID;
    Generation *g = &h->gen[h->current], *old = &h->gen[h->current ^ 1];
    if (g->exhausted) return OH_BUDGET;
    const Object *obj = current_object(h, g, raw, false);
    if (!obj) return OH_ABSENT;
    if (obj->duplicate) return OH_DUPLICATE;
    const Bank *now = bank_of(g, obj, bank);
    if (!now) return OH_ABSENT;
    if (h->discontinuity != OH_MATCH) return h->discontinuity;
    if (!h->previous) h->previous = &old->slots[search(h, old, h->active_key)];
    obj = h->previous;
    if (obj->duplicate) return OH_DUPLICATE;
    const Bank *prev = bank_of(old, obj, bank);
    if (!prev) return old->exhausted ? OH_BUDGET : OH_ABSENT;
    if (prev->size != now->size || prev->first != now->first) return OH_RANGE;
    *bytes = old->bytes + prev->offset;
    if (changed) *changed = memcmp(*bytes, g->bytes + now->offset, now->size) != 0;
    return OH_MATCH;
}

const uint8_t *object_history_previous(ObjectHistory *h, const ObjectKey *key, unsigned bank, bool *changed) {
    if (changed) *changed = false;
    const uint8_t *bytes = NULL;
    if (h) {
        ObjectHistoryResult result = lookup(h, key, bank, &bytes, changed);
        h->stats.lookups[result]++;
    }
    return bytes;
}

ObjectHistoryStats object_history_stats(const ObjectHistory *h) {
    ObjectHistoryStats stats = h->stats;
    stats.high_water = h->gen[0].peak + h->gen[1].peak;
    return stats;
}
