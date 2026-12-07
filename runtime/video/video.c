// The video area's registration and report. doc: docs/dev/reference/movies.md
#include "video.h"

#include "base/log.h"
#include "decoder.h"
#include "image_pool.h"
#include "native_sync.h"

void video_register(void) {
    ovr_add(ov_codec_entries, ov_codec_count);
    ovr_add(ov_pool_entries, ov_pool_count);
    ovr_add(ov_syncpt_entries, ov_syncpt_count);
}

void video_report(void) {
    vdec_report();
    uint64_t nv12, rgba;
    ov_pool_reads(&nv12, &rgba);
    rt_log("report: video: %d image pools, %d sync point events in use; pictures read back: %llu NV12, %llu RGBA",
           vpool_count(), nsync_event_count(), (unsigned long long)nv12, (unsigned long long)rgba);
}
