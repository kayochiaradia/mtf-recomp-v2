// The active back end and the present hook. doc: docs/dev/reference/gfx-backend.md
#include "nvn_front.h"
#include "nvn_work.h"

static const GfxBackend *g_backend;
static void (*g_present_hook)(uint64_t, uint64_t);

void gfx_backend_set(const GfxBackend *b) { g_backend = b; }
const GfxBackend *gfx_backend_if_set(void) { return g_backend; }

const GfxBackend *gfx_backend(void) {
    if (!g_backend) rt_fatal("nvn: no graphics back end was chosen before the first NVN call (app/main.c)");
    return g_backend;
}

void nvn_set_present_hook(void (*fn)(uint64_t, uint64_t)) { g_present_hook = fn; }

void nvn_present_done(uint64_t frames, uint64_t display_ns) {
    if (g_present_hook) g_present_hook(frames, display_ns);
}

static const GfxHost *g_host;   // NULL: the front end answers
void gfx_host_set(const GfxHost *h) { g_host = h; }

uint8_t *gfx_gpu_to_host(uint64_t gpu, uint64_t *avail) {
    return g_host ? g_host->gpu_to_host(gpu, avail) : nvn_gpu_to_host(gpu, avail);
}
uint64_t gfx_gpu_virtual_bytes(uint64_t gpu) {
    if (!g_host) return nvn_gpu_virtual_bytes(gpu);
    return g_host->virtual_bytes ? g_host->virtual_bytes(gpu) : 0;
}
const NvnTexView *gfx_texview(uint32_t id) { return g_host ? g_host->texview(id) : nvn_texdesc(id); }
const uint8_t *gfx_sampler(uint32_t id) { return g_host ? g_host->sampler(id) : nvn_samplerdesc(id); }
const GfxShader *gfx_shader(uint64_t id) { return g_host ? g_host->shader(id) : nvn_shader(id); }
uint64_t gfx_now_ns(void) { return g_host ? g_host->now_ns() : nvn_now_ns(); }
