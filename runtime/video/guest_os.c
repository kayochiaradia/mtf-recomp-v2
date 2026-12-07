// The SDK's nn::os functions the video overrides call. doc: docs/dev/reference/movies.md#events
#include "guest_os.h"

#include "base/result.h"
#include "boot/boot.h"
#include "dispatch.h"
#include "hostfn.h"

static VosFns g_fns;

void vos_set(const VosFns *f) { g_fns = *f; }

static uint64_t need(uint64_t *slot, const char *name) {
    if (!*slot && !(*slot = boot_symbol(name))) rt_fatal("video: the SDK function %s is not loaded", name);
    return *slot;
}

void vos_attach(Cpu *c, uint64_t ev_addr, KObject *ev, int clear_mode) {
    KObject *rd = kern_event_readable(ev);
    uint32_t h;
    if (kern_handle_add(rd, &h) != R_OK) rt_fatal("video: the handle table is full");
    kern_obj_unref(rd);
    uint64_t fn = need(&g_fns.attach, "_ZN2nn2os33AttachReadableHandleToSystemEventEPNS0_15SystemEventTypeEjbNS0_14EventClearModeE");
    rt_call(c, fn, 4, ev_addr, (uint64_t)h, 1ull, (uint64_t)clear_mode);
}

void vos_destroy(Cpu *c, uint64_t ev_addr) {
    rt_call(c, need(&g_fns.destroy, "_ZN2nn2os18DestroySystemEventEPNS0_15SystemEventTypeE"), 1, ev_addr);
}

void vos_holder(Cpu *c, uint64_t holder, uint64_t ev_addr) {
    uint64_t fn = need(&g_fns.holder, "_ZN2nn2os25InitializeMultiWaitHolderEPNS0_19MultiWaitHolderTypeEPNS0_15SystemEventTypeE");
    rt_call(c, fn, 2, holder, ev_addr);
}
