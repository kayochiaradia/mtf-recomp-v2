// The object history for draws that come in nearly the same order every frame. Same answers as
// temporal/object_history.h with ordinals counted here. One owner: the replay thread.
// doc: docs/dev/reference/vk-backend.md#the-store-in-draw-order
#pragma once
#include "temporal/object_history.h"

typedef struct ObjectStore ObjectStore;
typedef struct {
    size_t objects, bytes, refused_budget;      // of the open frame, as ObjectHistoryStats counts them
    uint64_t draws, meshes, predicted, shared;  // of the run: draws, first draws of a mesh, those found in draw order,
                                                // slices equal to the last one of their bank
} ObjectStoreStats;

ObjectStore *object_store_create(size_t payload_limit);   // the limits of object_history_create
void object_store_destroy(ObjectStore *s);
bool object_store_begin_frame(ObjectStore *s, uint64_t frame, bool cut);
bool object_store_end_frame(ObjectStore *s);
// The draw the next puts and queries are for. mesh: the draw's key with ordinal 0 and unused streams zero; the draw is
// its n-th in this frame. false: too many different meshes, no history for this draw.
bool object_store_draw(ObjectStore *s, const ObjectKey *mesh);
// Each bank once a draw, all of them before the first query. repeats: many draws have the same bytes (the camera), so
// they are kept once and object_store_previous gives those draws the same pointer.
bool object_store_put(ObjectStore *s, unsigned bank, uint32_t first, const void *bytes, size_t size, bool repeats);
const uint8_t *object_store_previous(ObjectStore *s, unsigned bank, bool *changed);   // as object_history_previous
ObjectStoreStats object_store_stats(const ObjectStore *s);
