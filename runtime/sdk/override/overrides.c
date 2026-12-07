// The tables of runtime/sdk/override, added to the SDK-override registry. doc: docs/dev/reference/loader.md#sdk-overrides
#include "overrides.h"

void sdk_overrides_register(void) {
    ovr_add(ov_nv_entries, ov_nv_count);
    ovr_add(ov_vi_entries, ov_vi_count);
}
