// Object position-bank snapshots, two frames deep. Not thread-safe: every call for one view comes from the one
// thread that records that view's draws (the replay thread, docs/dev/reference/vk-backend.md#object-history).
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Reserve two generations on demand. Doubles introductions have many more solids than a practice rally.
enum { OBJECT_HISTORY_BYTES = 2 * 1024 * 1024, OBJECT_HISTORY_LIMIT = 3072 };
typedef struct ObjectHistory ObjectHistory;

// Zero unused streams. Family identifies the attachment formats, extent/layers and pass kind.
typedef struct {
    uint64_t vertex[16], index, program, family;
    uint32_t streams, ordinal, count, instances, mode, indirect;
} ObjectKey;

typedef enum {
    OH_MATCH, OH_ABSENT, OH_CUT, OH_FRAME_GAP, OH_RANGE, OH_DUPLICATE, OH_BUDGET, OH_INVALID, OH_RESULTS
} ObjectHistoryResult;

typedef struct {
    size_t objects, bytes, refused_budget, lookups[OH_RESULTS];
    size_t searches;  // hash table searches, shared by consecutive banks of one draw
    size_t high_water;  // lifetime peak payload of each arena added together
} ObjectHistoryStats;

// Allocate both generations up front. A smaller payload limit is allowed. NULL on allocation or limit failure.
ObjectHistory *object_history_create(size_t payload_limit);
void object_history_destroy(ObjectHistory *h);
// A frame left open is dropped and the next one pairs with nothing. cut: this view's camera jumped, so no pairing.
bool object_history_begin_frame(ObjectHistory *h, uint64_t frame, bool cut);
bool object_history_end_frame(ObjectHistory *h);
// Copy [first, first+size) from the already selected slice. Put all required banks before querying an object.
ObjectHistoryResult object_history_put(ObjectHistory *h, const ObjectKey *key, unsigned bank, uint32_t first,
                                       const void *bytes, size_t size);
// The current put fixes the expected interval and size. NULL on a miss, else the previous frame's bytes: valid
// until the next begin_frame of this view (never copy the pointer across frames). When requested,
// changed compares the two recorded slices, even if the guest has since overwritten the source.
// A missing or incompatible pair returns NULL and clears changed.
const uint8_t *object_history_previous(ObjectHistory *h, const ObjectKey *key, unsigned bank, bool *changed);
ObjectHistoryStats object_history_stats(const ObjectHistory *h);
