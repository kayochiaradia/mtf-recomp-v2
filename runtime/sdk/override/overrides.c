// The tables of runtime/sdk/override, added to the SDK-override registry. doc: docs/dev/reference/loader.md#sdk-overrides
#include <string.h>
#include "overrides.h"
#include "base/cfg.h"
#include "base/frame_link.h"

void sdk_overrides_register(void) {
    // The pad-read wrapper exists only when someone uses it: the frame-link diagnostic, or a driver latency mode
    // requested at start (docs/dev/reference/latency.md#marker-placement). Off, the game's reader runs untouched; a mode
    // switched on later marks input at the step instead.
    if (FRAME_LINK_ON() || strcmp(cfg_str("low-latency"), "off")) {
        ov_hid_trace_register();
        frame_link_input_hooked();
    }
    ovr_add(ov_nv_entries, ov_nv_count);
    ovr_add(ov_vi_entries, ov_vi_count);
}
