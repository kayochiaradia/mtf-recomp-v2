// nn::syncpt::sdk's sync point events and nn::gs::TryWaitNativeSync, overridden by name (decision 0009): the waits of
// the game's movie library on the decoder's NativeSyncHandles. doc: docs/dev/reference/movies.md#sync-handles
//
// What the console does: the syncpt library dispatches through a table nn::syncpt::GetLibraryVersion() sets up during
// the graphics initialization (nv::InitializeGraphics, overridden here: decision 0007), so its lifted functions jump
// through a null table. A SyncPointEventType (0x80 bytes) holds a system event the driver signals when the requested
// sync point threshold is reached; InitializeMultiWaitHolder makes a holder of it for nn::os::WaitAny.
// What the game does with them (main+0x8a350..0x8a600): Create, InitializeMultiWaitHolder; for each frame Cancel then
// Request with the frame's handle and Link the holder; WaitAny; Destroy at the end. TryWaitNativeSync asks whether a
// frame's handle is reached (main+0x89ac4).
// What we do: the SyncPointEventType holds a SystemEventType at +0 (bound to a kernel event, manual clear) and our slot
// at +0x30; native_sync.c signals the kernel event when the armed handle is reached; Cancel clears it.
#include "video.h"

#include <string.h>

#include "abi.h"
#include "dispatch.h"
#include "guest_os.h"
#include "native_sync.h"

#define SPE_MAGIC 0x56455053u   // "SPEV"
#define SPE_TAG 0x30            // u32 magic, u32 slot

static int slot_of(uint64_t spe, const char *proc) {
    if (LD32(spe + SPE_TAG) != SPE_MAGIC) rt_fatal("nn::syncpt::sdk::%s: %#llx is not a sync point event", proc, (unsigned long long)spe);
    return (int)LD32(spe + SPE_TAG + 4);
}

// nn::Result CreateSyncPointEvent(SyncPointEventType*)
static void create(Cpu *c) {
    uint64_t spe = arg_x(c, 0);
    memset((void *)(uintptr_t)spe, 0, 0x80);
    KObject *ev = kern_event_new(0);
    int slot = nsync_event_new(ev);
    if (slot < 0) rt_fatal("nn::syncpt::sdk::CreateSyncPointEvent: every sync point event slot is in use");
    vos_attach(c, spe, ev, VOS_MANUAL_CLEAR);
    ST32(spe + SPE_TAG, SPE_MAGIC), ST32(spe + SPE_TAG + 4, (uint32_t)slot);
    ret_x(c, 0);
}

static void destroy(Cpu *c) {
    uint64_t spe = arg_x(c, 0);
    int slot = slot_of(spe, "DestroySyncPointEvent");
    vos_destroy(c, spe);
    nsync_event_free(slot);   // drops the slot's reference to the kernel event
    memset((void *)(uintptr_t)(spe + SPE_TAG), 0, 8);
}

static void cancel(Cpu *c) { nsync_event_cancel(slot_of(arg_x(c, 0), "CancelSyncPointEvent")); }

// RequestSyncPointEvent(SyncPointEventType*, const SyncPointHandle&): signalled once the handle is reached.
static void request(Cpu *c) {
    uint64_t spe = arg_x(c, 0);
    uint8_t h[NSYNC_BYTES];
    memcpy(h, arg_p(c, 1), NSYNC_BYTES);
    if (!nsync_event_arm(slot_of(spe, "RequestSyncPointEvent"), h))
        rt_fatal("nn::syncpt::sdk::RequestSyncPointEvent: a sync point handle this runtime did not make");
    ret_x(c, 0);
}

// void InitializeMultiWaitHolder(nn::os::MultiWaitHolderType*, SyncPointEventType*): the SDK's own holder of the event.
static void holder(Cpu *c) {
    uint64_t spe = arg_x(c, 1);
    slot_of(spe, "InitializeMultiWaitHolder");
    vos_holder(c, arg_x(c, 0), spe);
}

// bool nn::gs::TryWaitNativeSync(const NativeSyncHandle&)
static void try_wait(Cpu *c) {
    int reached;
    if (!nsync_query(arg_p(c, 0), &reached))
        rt_fatal("nn::gs::TryWaitNativeSync: a native sync handle this runtime did not make");
    ret_x(c, (uint64_t)reached);
}

#define WHY "nn::syncpt's library table is set up by the graphics initialization, which this runtime overrides (decision 0007); the decoder's sync handles are the host's (decision 0009)"
#define TEST "test_video"
const OvrEntry ov_syncpt_entries[] = {
    {"_ZN2nn6syncpt3sdk20CreateSyncPointEventEPNS1_18SyncPointEventTypeE", create, WHY, TEST},
    {"_ZN2nn6syncpt3sdk21DestroySyncPointEventEPNS1_18SyncPointEventTypeE", destroy, WHY, TEST},
    {"_ZN2nn6syncpt3sdk20CancelSyncPointEventEPNS1_18SyncPointEventTypeE", cancel, WHY, TEST},
    {"_ZN2nn6syncpt3sdk21RequestSyncPointEventEPNS1_18SyncPointEventTypeERKNS1_15SyncPointHandleE", request, WHY, TEST},
    {"_ZN2nn6syncpt3sdk25InitializeMultiWaitHolderEPNS_2os19MultiWaitHolderTypeEPNS1_18SyncPointEventTypeE", holder, WHY, TEST},
    {"_ZN2nn2gs17TryWaitNativeSyncERKNS0_16NativeSyncHandleE", try_wait, WHY, TEST},
};
const int ov_syncpt_count = (int)(sizeof ov_syncpt_entries / sizeof *ov_syncpt_entries);
