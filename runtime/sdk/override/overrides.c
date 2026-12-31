// The tables of runtime/sdk/override, added to the SDK-override registry. doc: docs/dev/reference/loader.md#sdk-overrides
#include "overrides.h"
#include "base/frame_link.h"

void sdk_overrides_register(void) {
    if (FRAME_LINK_ON()) ov_hid_trace_register();   // only the diagnostic needs the returned sample
    ovr_add(ov_nv_entries, ov_nv_count);
    ovr_add(ov_vi_entries, ov_vi_count);
    ovr_add(ov_font_entries, ov_font_count);
    ovr_add(ov_streamplay_entries, ov_streamplay_count);
}
