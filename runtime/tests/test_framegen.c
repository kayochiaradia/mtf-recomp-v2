// Self-tests of frame generation (vk_fg_pace.c, vk_framegen.c):
//   framegen-rate      the setting's words, the game's interval, and how many pictures a frame gets on made-up displays
//   framegen-pace      when they are shown on a made-up clock: even, back on time after a late frame, no lasting backlog
//   gfx-vk-framegen    on this PC's GPU with drawn pictures: a square that moved is halfway in the picture between, what
//                      stood still is untouched, and a cut is told from motion
// doc: docs/dev/reference/vk-framegen.md#how-to-test-it
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/log.h"
#include "selftest.h"
#include "vk/vk_exec.h"
#include "vk/vk_framegen.h"

#define MS_NS 1000000ull

static void t_rate(Cpu *c) {
    (void)c;
    static const char *const words[] = {"off", "auto", "2", "3", "4"};
    for (int i = 0; i < 5; i++) CHECK_EQ(vk_fg_parse(words[i]), i);
    CHECK_EQ(vk_fg_parse("5"), VK_FG_OFF);
    CHECK_EQ(vk_fg_parse(NULL), VK_FG_OFF);

    VkFgInterval v = {0};
    uint64_t t = 1000 * MS_NS;
    CHECK_EQ(vk_fg_interval(&v, t), 0);
    CHECK_EQ(vk_fg_interval(&v, t += 16 * MS_NS), 0);
    CHECK_EQ(vk_fg_interval(&v, t += 16 * MS_NS), 0);
    CHECK_EQ(vk_fg_interval(&v, t += 40 * MS_NS), 16 * MS_NS);   // one slow frame is not the game's rate
    CHECK_EQ(vk_fg_interval(&v, t += 17 * MS_NS), 17 * MS_NS);
    CHECK_EQ(vk_fg_interval(&v, t += 150 * MS_NS), 0);           // a pause starts over
    CHECK_EQ(vk_fg_interval(&v, t - 1), 0);                      // and so does a clock that went back

    static const struct { int want; double fps; uint32_t mhz; unsigned room, n; } rows[] = {
        {VK_FG_OFF, 60, 240000, 4, 1},   {VK_FG_AUTO, 60, 60000, 4, 1},   {VK_FG_AUTO, 60, 119880, 4, 2},
        {VK_FG_AUTO, 60, 144000, 4, 2},  {VK_FG_AUTO, 60, 164550, 4, 2},  {VK_FG_AUTO, 60, 240000, 4, 4},
        {VK_FG_AUTO, 30, 59940, 4, 2},   {VK_FG_AUTO, 30, 164550, 4, 4},  {VK_FG_AUTO, 85, 164550, 4, 1},
        {VK_FG_AUTO, 60, 0, 4, 2},       {2, 60, 240000, 4, 2},           {3, 60, 240000, 4, 3},
        {4, 60, 164550, 4, 2},           {4, 60, 0, 4, 4},                {4, 30, 240000, 3, 3},
        {3, 60, 60000, 4, 1},            {2, 0, 240000, 4, 1},            {4, 30, 240000, 0, 1},
    };
    for (unsigned i = 0; i < sizeof rows / sizeof *rows; i++) {
        VkFgRate r = {0};
        uint64_t interval = rows[i].fps > 0 ? (uint64_t)(1e9 / rows[i].fps) : 0;
        unsigned n = 0;
        for (int k = 0; k < 40; k++) n = vk_fg_factor(&r, rows[i].want, interval, rows[i].mhz, rows[i].room);
        CHECK_EQ(n, rows[i].n);
    }
    // 82 a second on 164.55 Hz has two refreshes with 2 % to spare: pictures presented 3 % early keep them
    VkFgRate steady = {0};
    unsigned least = VK_FG_MAX;
    for (int k = 0; k < 400; k++) {
        unsigned n = vk_fg_factor(&steady, 2, vk_fg_steady(k / 7 % 2 ? 11830000 : 12300000, 12195122), 164550, 4);
        if (k > 40 && n < least) least = n;
    }
    CHECK_EQ(least, 2);
    CHECK_EQ(vk_fg_steady(0, 12195122), 0);
    // 80 and 85 a second on 164.55 Hz by turns: 2x fits only the first, and it is not switched on and off
    VkFgRate r = {0};
    unsigned changes = 0, was = 1;
    for (int k = 0; k < 400; k++) {
        unsigned n = vk_fg_factor(&r, VK_FG_AUTO, k / 10 % 2 ? 11764705 : 12500000, 164550, 4);
        changes += n != was, was = n;
    }
    CHECK_EQ(changes, 0);
    for (int k = 0; k < 30; k++) was = vk_fg_factor(&r, VK_FG_AUTO, 12500000, 164550, 4);
    CHECK_EQ(was, 2);
    CHECK_EQ(vk_fg_factor(&r, VK_FG_AUTO, 11764705, 164550, 4), 1);   // too fast for the display: at once
}

static uint64_t distance(uint64_t a, uint64_t b) { return a > b ? a - b : b - a; }

static void t_pace(Cpu *c) {
    (void)c;
    const uint64_t interval = 16666667, step = interval / 2;
    uint64_t last = 0, shown = 0, worst = 0, latency = 0;
    unsigned x = 1;
    for (int k = 0; k < 600; k++) {   // ready up to 0.8 ms late, at random
        x = x * 1103515245u + 12345u;
        uint64_t ready = 1000 * MS_NS + k * interval + (x >> 16) % 800000;
        uint64_t due = vk_fg_first(last, step, ready, ready);
        CHECK(due >= ready);
        if (k > 60) {
            if (distance(due - shown, step) > worst) worst = distance(due - shown, step);
            if (due - ready > latency) latency = due - ready;
        }
        last = shown = due + step;
    }
    CHECK(worst <= step / 16 + 1);   // no interval differs by more than one trim
    CHECK(latency < 3 * MS_NS);
    // One frame 6 ms late: shown when ready, and the next are again even and back near their readiness
    last = 1000 * MS_NS;
    uint64_t ready = last + step + 6 * MS_NS;
    CHECK_EQ(vk_fg_first(last, step, ready, ready), ready);
    last = ready + step;
    for (int k = 1; k < 40; k++) {
        uint64_t next = 1000 * MS_NS + step + k * interval, due = vk_fg_first(last, step, next, next);
        CHECK(due >= next && distance(due, last + step) <= step / 16);
        if (k == 39) CHECK(due - next <= 2 * MS_NS);
        last = due + step;
    }
    CHECK_EQ(vk_fg_first(5 * MS_NS, step, 900 * MS_NS, 900 * MS_NS), 900 * MS_NS);     // an old clock
    CHECK_EQ(vk_fg_first(900 * MS_NS, step, 5 * MS_NS, 5 * MS_NS), 5 * MS_NS);
    VkFgShown s = {0};
    vk_fg_shown(&s, 10 * MS_NS, 8 * MS_NS), vk_fg_shown(&s, 18 * MS_NS, 8 * MS_NS), vk_fg_shown(&s, 30 * MS_NS, 8 * MS_NS);
    vk_fg_shown_break(&s), vk_fg_shown(&s, 900 * MS_NS, 8 * MS_NS);
    CHECK(s.n == 2 && s.over == 1 && s.off_ns == 4 * MS_NS && s.sum_ns == 20 * MS_NS);
}

// ---- auto gives way: a made-up PC. Its frame takes the longest of what the game asks, the CPU's time and the GPU's, the
// generation's included while pictures are made.
typedef struct { double asked, cpu, gpu, gen; } FitPc;
typedef struct { double lost, made; } FitRun;   // shares of the last 60 of 120 seconds: late, and with pictures made
static FitRun fit_run(FitPc pc) {
    VkFgFit f;
    vk_fg_fit_reset(&f);
    double t = 0, late = 0, made = 0;
    while (t < 120000) {
        int on = f.level != VK_FG_FIT_OFF;
        double g = pc.gpu + (on ? pc.gen : 0), real = pc.cpu > g ? pc.cpu : g;
        if (real < pc.asked) real = pc.asked;
        t += real;
        if (t > 60000) late += real - pc.asked, made += on ? real : 0;
        vk_fg_fit_step(&f, real, pc.asked, on ? pc.gen : 0, 1);
    }
    return (FitRun){late / 60000, made / 60000};
}

static void t_fit(Cpu *c) {
    (void)c;
    FitRun r = fit_run((FitPc){16.67, 8, 9, 3});       // room for it: always made
    CHECK(r.lost == 0 && r.made > 0.999);
    r = fit_run((FitPc){16.67, 8, 15, 5});             // it alone makes the game late (20 ms): off, but for short tries
    CHECK(r.lost < 0.01 && r.made < 0.1);
    r = fit_run((FitPc){16.67, 20, 9, 3});             // the CPU is late, with it or without: kept, but for short tests
    CHECK(r.made > 0.95);
    r = fit_run((FitPc){33.33, 10, 25, 5});            // 30 fps with room
    CHECK(r.lost == 0 && r.made > 0.999);
    r = fit_run((FitPc){16.67, 20, 9, 0.7});           // a load's slow frames with a fast GPU: never blamed
    CHECK(r.made > 0.999);
    VkFgFit f;                                         // one hitch is not the generation's
    CHECK(!vk_fg_retry(5000 * MS_NS, 14999 * MS_NS) && vk_fg_retry(5000 * MS_NS, 15000 * MS_NS));   // images refused memory
    vk_fg_fit_reset(&f);
    for (int i = 0; i < 600; i++) CHECK_EQ(vk_fg_fit_step(&f, i == 300 ? 80 : 16.67, 16.67, 3, 1), VK_FG_FIT_FULL);
    // A load that ends during the test is blamed on them at 60. Once they held at 82, a match that goes to 60 for a
    // moment and back keeps them.
    vk_fg_fit_reset(&f);
    for (int i = 0; i < 400 && f.level != VK_FG_FIT_OFF; i++) vk_fg_fit_step(&f, 30, 16.67, 3, 0);
    CHECK_EQ(f.level, VK_FG_FIT_OFF);
    for (int i = 0; i < 40; i++) vk_fg_fit_step(&f, 16.67, 16.67, 0, 0);
    for (int i = 0; i < 1000; i++) vk_fg_fit_step(&f, 12.2, 12.2, 1, 0);
    CHECK_EQ(f.level, VK_FG_FIT_FULL);
    for (int i = 0; i < 40; i++) CHECK_EQ(vk_fg_fit_step(&f, 16.67, 16.67, 1, 0), VK_FG_FIT_FULL);
    for (int i = 0; i < 40; i++) CHECK_EQ(vk_fg_fit_step(&f, 12.2, 12.2, 1, 0), VK_FG_FIT_FULL);
}

// ---- on the GPU
enum { W = 640, H = 360, SIDE = 64 };
static struct { VkCommandPool pool; VkCommandBuffer cb; VkFence fence; VkBuf up, down; VkImage img; VkAlloc mem; } dev;

static uint32_t hash(uint32_t x, uint32_t y, uint32_t seed) {
    uint32_t h = (x * 374761393u + y * 668265263u) ^ seed * 2246822519u;
    h = (h ^ h >> 13) * 1274126177u;
    return h ^ h >> 16;
}

// A field of soft 8-pixel tiles; a brighter tiled square at (sx, 150); a white plate that never moves at (16, 16).
static void draw(uint32_t *px, int sx, uint32_t seed) {
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            int in = x >= sx && x < sx + SIDE && y >= 150 && y < 150 + SIDE;
            uint32_t v = in ? 150 + hash((uint32_t)(x - sx) / 8, (uint32_t)(y - 150) / 8, 7) % 100
                            : 20 + hash((uint32_t)x / 8, (uint32_t)y / 8, seed) % 80;
            if (x >= 16 && x < 96 && y >= 16 && y < 40) v = 255;
            px[y * W + x] = 0xff000000u | v << 16 | v << 8 | v;
        }
}

static void run(void) {
    CHECK_EQ(vkEndCommandBuffer(dev.cb), VK_SUCCESS);
    VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &dev.cb};
    CHECK_EQ(vkQueueSubmit(g_vk.queue, 1, &si, dev.fence), VK_SUCCESS);
    CHECK_EQ(vkWaitForFences(g_vk.dev, 1, &dev.fence, VK_TRUE, 10000 * MS_NS), VK_SUCCESS);
    vkResetFences(g_vk.dev, 1, &dev.fence);
}

// The picture given to the generator with this factor; the first made one, if any, is left in dev.down.
static unsigned give(int sx, uint32_t seed, unsigned factor) {
    draw(dev.up.a.map, sx, seed);
    VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                   .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    vkResetCommandBuffer(dev.cb, 0);
    vkBeginCommandBuffer(dev.cb, &bi);
    VkImageMemoryBarrier2 b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, .dstAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
        .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = dev.img, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkDependencyInfo dep = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b};
    vkCmdPipelineBarrier2(dev.cb, &dep);
    VkBufferImageCopy copy = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {W, H, 1}};
    vkCmdCopyBufferToImage(dev.cb, dev.up.buf, dev.img, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
    vk_exec_barrier(dev.cb);
    unsigned made = vk_framegen_record(dev.cb, &(VkFgPicture){dev.img, VK_FORMAT_R8G8B8A8_UNORM, W, H}, factor);
    if (made) vkCmdCopyImageToBuffer(dev.cb, vk_framegen_made(0).img, VK_IMAGE_LAYOUT_GENERAL, dev.down.buf, 1, &copy);
    vk_exec_barrier(dev.cb);
    run();
    return made;
}

// Mean difference between the made picture and one drawn with the square at sx, over a rectangle.
static double off(int sx, uint32_t seed, int x0, int y0, int x1, int y1) {
    uint32_t *want = malloc(W * H * 4);
    const uint32_t *got = dev.down.a.map;
    draw(want, sx, seed);
    double sum = 0;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) sum += abs((int)(got[y * W + x] & 255) - (int)(want[y * W + x] & 255));
    free(want);
    return sum / ((x1 - x0) * (y1 - y0));
}

static int make_device(void) {
    const VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VkCommandPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = g_vk.qfam};
    VkFenceCreateInfo fi = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = {W, H, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
        .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT};
    if (vkCreateCommandPool(g_vk.dev, &pi, NULL, &dev.pool) || vkCreateFence(g_vk.dev, &fi, NULL, &dev.fence) ||
        vkCreateImage(g_vk.dev, &ii, NULL, &dev.img)) return 0;
    VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, dev.pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VkMemoryRequirements need;
    vkGetImageMemoryRequirements(g_vk.dev, dev.img, &need);
    return !vkAllocateCommandBuffers(g_vk.dev, &ai, &dev.cb) &&
           vk_mem_alloc(&need, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &dev.mem, "framegen test") &&
           !vkBindImageMemory(g_vk.dev, dev.img, dev.mem.mem, dev.mem.off) &&
           vk_buf_make(&dev.up, W * H * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, host, "framegen test") &&
           vk_buf_make(&dev.down, W * H * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, host, "framegen test");
}

static void t_gpu(Cpu *c) {
    (void)c;
    if (st_vk_skipped("gfx-vk-framegen")) return;
    char why[512];
    if (!vk_ctx_init(&(VkCtxOptions){0, cfg_bool("vk-validation"), -1}, why, sizeof why)) {
        rt_say("selftest: frame generation device: %s", why);
        CHECK(0);
        return;
    }
    uint64_t messages = vk_backend_validation_count();
    memset(&dev, 0, sizeof dev);
    int ready = make_device();
    CHECK(ready);
    if (ready) {
        CHECK_EQ(give(200, 1, 2), 0);   // the first picture has nothing before it
        CHECK(vk_framegen_cut());
        CHECK_EQ(give(240, 1, 2), 1);   // 40 pixels to the right
        CHECK(!vk_framegen_cut());
        double halfway = off(220, 1, 220 + 8, 150 + 8, 220 + SIDE - 8, 150 + SIDE - 8);
        double still = off(220, 1, 0, 0, W, 120), plate = off(220, 1, 16, 16, 96, 40);
        rt_say("selftest: gfx-vk-framegen: off by %.2f of 255 inside the moving square, %.2f where nothing moves, %.2f on "
               "the plate", halfway, still, plate);
        CHECK(halfway < 6 && still < 0.5 && plate < 0.5);
        CHECK_EQ(give(280, 1, 4), 3);
        CHECK(!vk_framegen_cut());
        CHECK(off(250, 1, 258, 158, 250 + SIDE - 8, 206) < 8);   // a quarter of the way
        CHECK_EQ(give(20, 99, 2), 1);   // another scene
        CHECK(vk_framegen_cut());
        vk_framegen_reset();
        CHECK_EQ(give(20, 99, 2), 0);
    }
    vk_framegen_stop();
    vk_framegen_stats_log();
    if (dev.up.buf) vk_buf_free(&dev.up);
    if (dev.down.buf) vk_buf_free(&dev.down);
    vkDestroyImage(g_vk.dev, dev.img, NULL);
    vk_mem_free(&dev.mem);
    vkDestroyFence(g_vk.dev, dev.fence, NULL);
    vkDestroyCommandPool(g_vk.dev, dev.pool, NULL);
    vk_mem_destroy();   // the allocator's blocks belong to this device: the next test's must not find them
    vk_ctx_destroy();
    CHECK_EQ(vk_backend_validation_count(), messages);   // after the device is gone: it reports what was left behind
}

const SelfTest st_framegen[] = {
    {"framegen-rate", NULL, t_rate},
    {"framegen-pace", NULL, t_pace},
    {"framegen-fit", NULL, t_fit},
    {"gfx-vk-framegen", NULL, t_gpu},
    {NULL, NULL, NULL},
};
