// Two generations, each filled front to back in draw order: the meshes' keys, the objects, their banks. A mesh is looked
// for first where the last one was found plus one, and its n-th draw follows its draw before along a list, so the usual
// draw reads memory in order and compares one key for all the instances of a mesh.
// doc: docs/dev/reference/vk-backend.md#the-store-in-draw-order
#include <stdlib.h>
#include <string.h>

#include "vk_objects_store.h"

// The limits of object_history.c and of vk_objects.c's ordinal table: beyond them both answer alike.
enum { MESHES = 4096, OBJECTS = OBJECT_HISTORY_LIMIT, BANKS = OBJECTS * 3, SLOTS = 2 * MESHES, INDEX_BITS = 13 };
_Static_assert(MESHES < 1 << INDEX_BITS && BANKS <= UINT16_MAX, "indices from one fit their fields");
_Static_assert(sizeof(ObjectKey) == 19 * sizeof(uint64_t) + 6 * sizeof(uint32_t), "no padding in the compared key");

// Indices from one, 0 for none.
typedef struct {
    uint32_t draws;        // in this frame, with or without a bank stored
    uint16_t head, tail;   // its objects, by ordinal
    uint16_t old;          // the same mesh one frame before, once looked for
    uint16_t next;         // the first of old's objects not passed yet
    bool looked;
} Mesh;
typedef struct { uint32_t ordinal; uint16_t next, bank, banks; } Object;
typedef struct { uint32_t offset, first, size, number; } Bank;
typedef struct {
    uint32_t slots[SLOTS];   // hash bits above a mesh index
    uint64_t hash[MESHES];
    ObjectKey key[MESHES];
    Mesh mesh[MESHES];
    Object object[OBJECTS];
    Bank bank[BANKS];
    uint8_t *bytes;
    size_t used, stored;     // used counts every slice, as the budget does; stored leaves out the shared ones
    unsigned meshes, objects, banks;
    bool exhausted;
} Generation;
struct ObjectStore {
    Generation gen[2];
    ObjectStoreStats stats;
    size_t limit;
    uint64_t frame;
    unsigned current;
    bool open, ended, pairs;
    unsigned mesh, object, old_object;   // the draw's; old_object after its first query
    uint32_t ordinal;
    bool looked;
    unsigned expected;                   // the old mesh after the last one found
    Bank last;                           // the last slice put with repeats
    bool have_last;
};

ObjectStore *object_store_create(size_t payload_limit) {
    if (!payload_limit || payload_limit > OBJECT_HISTORY_BYTES) return NULL;
    ObjectStore *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->limit = payload_limit;
    for (int i = 0; i < 2; i++)
        if (!(s->gen[i].bytes = malloc(payload_limit))) {
            object_store_destroy(s);
            return NULL;
        }
    return s;
}

void object_store_destroy(ObjectStore *s) {
    if (!s) return;
    free(s->gen[0].bytes);
    free(s->gen[1].bytes);
    free(s);
}

bool object_store_begin_frame(ObjectStore *s, uint64_t frame, bool cut) {
    if (!s) return false;
    if (s->open) s->ended = false;   // a frame never ended: the older generation is two frames old
    s->pairs = !cut && s->ended && frame && s->frame == frame - 1;
    s->frame = frame;
    s->open = true;
    Generation *g = &s->gen[s->current];
    memset(g->slots, 0, sizeof g->slots);
    g->used = g->stored = g->meshes = g->objects = g->banks = 0;
    g->exhausted = false;
    s->mesh = s->object = 0;
    s->expected = 1;
    s->have_last = false;
    s->stats.objects = s->stats.bytes = s->stats.refused_budget = 0;
    return true;
}

bool object_store_end_frame(ObjectStore *s) {
    if (!s || !s->open) return false;
    s->current ^= 1;
    s->open = false;
    s->ended = true;
    s->mesh = 0;
    return true;
}

static uint64_t mix(uint64_t h, uint64_t v) {
    h = (h ^ v) * UINT64_C(0xff51afd7ed558ccd);
    return h ^ h >> 32;
}

static uint64_t hash_of(const ObjectKey *k) {
    uint64_t h = mix(k->program, k->index);
    h = mix(h, k->family);
    h = mix(h, (uint64_t)k->count << 32 | k->instances);
    h = mix(h, (uint64_t)k->streams << 32 | k->mode);
    for (unsigned m = k->streams; m; m &= m - 1) h = mix(h, k->vertex[__builtin_ctz(m)]);
    return h;
}

static uint32_t slot_entry(uint64_t hash, unsigned index) {
    return (uint32_t)(hash >> 32) << INDEX_BITS | index;
}

static bool same(const Generation *g, unsigned index, uint64_t hash, const ObjectKey *key) {
    return g->hash[index - 1] == hash && !memcmp(&g->key[index - 1], key, sizeof *key);
}

// The mesh's index, or 0 with *slot the empty slot it belongs in. Half the slots stay empty at the limit.
static unsigned find(const Generation *g, uint64_t hash, const ObjectKey *key, unsigned *slot) {
    const uint32_t mask = (1u << INDEX_BITS) - 1;
    unsigned i = (unsigned)hash % SLOTS;
    for (uint32_t e; (e = g->slots[i]); i = (i + 1) % SLOTS)
        if ((e & ~mask) == slot_entry(hash, 0) && same(g, e & mask, hash, key)) return e & mask;
    if (slot) *slot = i;
    return 0;
}

bool object_store_draw(ObjectStore *s, const ObjectKey *mesh) {
    if (!s || !s->open) return false;
    Generation *g = &s->gen[s->current];
    unsigned was = s->mesh, slot = 0;
    s->mesh = 0;
    if (mesh->streams > 0xffff) return false;
    uint64_t hash = hash_of(mesh);
    unsigned m = was && same(g, was, hash, mesh) ? was : find(g, hash, mesh, &slot);
    if (!m) {
        if (g->meshes == MESHES) return false;
        m = ++g->meshes;
        g->slots[slot] = slot_entry(hash, m);
        g->hash[m - 1] = hash, g->key[m - 1] = *mesh;
        g->mesh[m - 1] = (Mesh){0};
        s->stats.meshes++;
    }
    s->mesh = m;
    s->ordinal = g->mesh[m - 1].draws++;
    s->object = s->old_object = 0;
    s->looked = false;
    s->stats.draws++;
    return true;
}

static bool refuse(ObjectStore *s, Generation *g) {
    g->exhausted = true;
    s->stats.refused_budget++;
    return false;
}

bool object_store_put(ObjectStore *s, unsigned bank, uint32_t first, const void *bytes, size_t size, bool repeats) {
    if (!s || !s->mesh || !bytes || !size) return false;
    Generation *g = &s->gen[s->current];
    if (g->exhausted || size > s->limit - g->used || g->banks == BANKS || (!s->object && g->objects == OBJECTS))
        return refuse(s, g);
    Object *o;
    if (!s->object) {
        s->object = ++g->objects;
        o = &g->object[s->object - 1];
        *o = (Object){.ordinal = s->ordinal, .bank = (uint16_t)g->banks};
        Mesh *m = &g->mesh[s->mesh - 1];
        if (m->tail) g->object[m->tail - 1].next = (uint16_t)s->object;
        else m->head = (uint16_t)s->object;
        m->tail = (uint16_t)s->object;
    } else o = &g->object[s->object - 1];
    Bank b = {(uint32_t)g->stored, first, (uint32_t)size, bank};
    if (repeats && s->have_last && s->last.number == bank && s->last.first == first && s->last.size == size &&
        !memcmp(g->bytes + s->last.offset, bytes, size)) {
        b.offset = s->last.offset;
        s->stats.shared++;
    } else {
        memcpy(g->bytes + g->stored, bytes, size);
        g->stored += size;
    }
    if (repeats) s->last = b, s->have_last = true;
    g->bank[g->banks++] = b;
    o->banks++;
    g->used += size;
    s->stats.objects = g->objects, s->stats.bytes = g->used;
    return true;
}

// The old object with this draw's mesh and ordinal. Ordinals only grow within a mesh, so next never goes back.
static unsigned old_object(ObjectStore *s, Generation *g, const Generation *old) {
    Mesh *m = &g->mesh[s->mesh - 1];
    if (!m->looked) {
        uint64_t hash = g->hash[s->mesh - 1];
        const ObjectKey *key = &g->key[s->mesh - 1];
        m->looked = true;
        if (s->expected <= old->meshes && same(old, s->expected, hash, key)) {
            m->old = (uint16_t)s->expected;
            s->stats.predicted++;
        } else m->old = (uint16_t)find(old, hash, key, NULL);
        if (m->old) s->expected = m->old + 1u, m->next = old->mesh[m->old - 1].head;
    }
    while (m->next && old->object[m->next - 1].ordinal < s->ordinal) m->next = old->object[m->next - 1].next;
    return m->next && old->object[m->next - 1].ordinal == s->ordinal ? m->next : 0;
}

static const Bank *bank_of(const Generation *g, unsigned object, unsigned number) {
    if (!object) return NULL;
    const Object *o = &g->object[object - 1];
    for (unsigned i = o->bank; i < (unsigned)o->bank + o->banks; i++)
        if (g->bank[i].number == number) return &g->bank[i];
    return NULL;
}

const uint8_t *object_store_previous(ObjectStore *s, unsigned bank, bool *changed) {
    if (changed) *changed = false;
    if (!s || !s->mesh || !s->pairs) return NULL;
    Generation *g = &s->gen[s->current];
    const Generation *old = &s->gen[s->current ^ 1];
    if (g->exhausted) return NULL;
    const Bank *now = bank_of(g, s->object, bank);
    if (!now) return NULL;
    if (!s->looked) s->old_object = old_object(s, g, old), s->looked = true;
    const Bank *prev = bank_of(old, s->old_object, bank);
    if (!prev || prev->size != now->size || prev->first != now->first) return NULL;
    const uint8_t *bytes = old->bytes + prev->offset;
    if (changed) *changed = memcmp(bytes, g->bytes + now->offset, now->size) != 0;
    return bytes;
}

ObjectStoreStats object_store_stats(const ObjectStore *s) { return s->stats; }
