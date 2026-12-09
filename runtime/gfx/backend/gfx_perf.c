// The back end's measurements for the performance monitor and the null ones (see gfx_perf.h).
// doc: docs/dev/reference/perf-monitor.md#the-sources
#include "gfx_perf.h"

static float null_gpu_ms(uint64_t frame) { return (void)frame, -1.0f; }
static uint64_t null_pipelines(void) { return 0; }
static int null_counters(GfxPerfCounters *c) { return (void)c, 0; }
const GfxPerf gfx_null_perf = {"none", null_gpu_ms, null_pipelines, null_counters};

static const GfxPerf *g_perf = &gfx_null_perf;
const GfxPerf *gfx_perf(void) { return __atomic_load_n(&g_perf, __ATOMIC_ACQUIRE); }
void gfx_perf_set(const GfxPerf *p) { __atomic_store_n(&g_perf, p ? p : &gfx_null_perf, __ATOMIC_RELEASE); }
