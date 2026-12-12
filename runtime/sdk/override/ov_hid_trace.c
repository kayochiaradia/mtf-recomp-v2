// Observe the sampling number returned to the caller by the original lifted GetNpadState overload.
// doc: docs/dev/reference/frame-pipeline.md#frame-link
#include "overrides.h"
#include "base/frame_link.h"
#include "boot/boot.h"
#include "dispatch.h"
#include "platform/platform.h"

static uint64_t original[5];

// GetNpadState(out, const NpadIdType&): preserve the guest registers the original returns, including LR.
static void read_state(Cpu *c, int style) {
    uint64_t out = c->x[0];
    uint32_t pad = LD32(c->x[1]);
    c->pc = original[style];
    GuestFn lifted = rt_dispatch_lookup(c->pc);
    if (!lifted) rt_fatal("frame-link: controller reader missing from dispatch table");
    lifted(c);
    frame_link_read(pad, 1u << style, LD64(out), LD64(out + 8), plat_now_ns());
}

#define READER(name, index) static void name(Cpu *c) { read_state(c, index); }
READER(full, 0)
READER(handheld, 1)
READER(dual, 2)
READER(left, 3)
READER(right, 4)

#define ENTRY(type, fn) {"_ZN2nn3hid12GetNpadStateEPNS0_" type "ERKj", fn, \
                         "frame-link: observe the lifted reader's result", "test_present.c"}
static const OvrEntry readers[] = {
    ENTRY("16NpadFullKeyState", full), ENTRY("17NpadHandheldState", handheld), ENTRY("16NpadJoyDualState", dual),
    ENTRY("16NpadJoyLeftState", left), ENTRY("17NpadJoyRightState", right),
};

static void bind_readers(void) {
    for (int i = 0; i < 5; i++) {
        original[i] = boot_symbol(readers[i].symbol);
        if (!original[i]) rt_fatal("frame-link: lifted reader %s missing; check the SDK version", readers[i].symbol);
    }
}

void ov_hid_trace_register(void) {
    ovr_add(readers, 5);
    ovr_add_registrar(bind_readers);
}
