// The wait for the graphics made ahead of the game: the driver's pipelines and the shader pack, with a progress bar on
// the window. The game's input, elapsed time and first present all start after it.
// doc: docs/dev/reference/vk-pipelines.md#made-ahead
#include "prepare.h"

#include <math.h>
#include <stdio.h>

#include "backend/gfx_overlay.h"
#include "base/cfg.h"
#include "base/log.h"
#include "platform/platform.h"
#include "ui/ui_main.h"

#define MS 1000000ull
#define WINDOW_AFTER (350 * MS)   // a shorter wait opens no window of its own
#define STEP (16 * MS)
#define GLIDE_NS 90e6f            // the bar covers 63 % of what is missing in this time
#define FULL_WAIT (500 * MS)      // at most this long for the full bar to reach the screen

static float part(uint64_t done, uint64_t total) {
    return done < total ? (float)done / (float)total : 1.0f;
}

// A start has the listed and motion pipelines, and a small pack's translations beside them (a developer's). Counted
// together, 35,045 quick jobs hid the slow ones and the game opened from 70-90 %: each kind has a share by its time.
// Setup makes the program combinations too, for minutes: there the count is the time.
// doc: docs/dev/reference/vk-pipelines.md#the-progress-bar
unsigned prepare_percent(const VkPreparation *p, int setup) {
    uint64_t listed = p->listed + p->motion_total, made = p->processed + p->motion_done;
    float whole, done;
    if (setup) {
        whole = (float)(listed + p->programs), done = (float)(made + p->programs_done);
        if (!whole) whole = 1, done = !p->loading;
        if (p->shaders_total) done = fminf(done, whole * part(p->shaders_done, p->shaders_total));
        else if (p->loading) done = 0;
    } else {
        // a part whose size is not known yet keeps its share, so the bar does not start too far
        float pack = p->shaders_total || p->loading ? 15 : 0, list = listed ? 85 : 0;
        whole = pack + list;
        done = pack * (p->shaders_total ? part(p->shaders_done, p->shaders_total) : 0) + list * part(made, listed);
        if (!whole) whole = 1, done = 0;
    }
    unsigned percent = (unsigned)(100 * done / whole);
    return percent < 100 ? percent : 99;   // 100 is said once, when all of it is over
}

float prepare_glide(float shown, unsigned target, uint64_t dt_ns) {
    if (shown >= (float)target) return shown;
    return shown + ((float)target - shown) * (1 - expf(-(float)dt_ns / GLIDE_NS));
}

static void log_counts(const char *head, const VkPreparation *p) {
    rt_log("vk prewarm: %s, %llu/%llu listed, %llu/%llu motion, %llu/%llu pack jobs, %llu/%llu programs", head,
           (unsigned long long)p->processed, (unsigned long long)p->listed, (unsigned long long)p->motion_done,
           (unsigned long long)p->motion_total, (unsigned long long)p->shaders_done,
           (unsigned long long)p->shaders_total, (unsigned long long)p->programs_done,
           (unsigned long long)p->programs);
}

// The full bar on the screen before the game takes the window: its picture stays there until the game's first one.
static void show_full(void) {
    if (!ui_preparing(vk_overlay(), 100)) return;
    uint64_t end = plat_now_ns() + FULL_WAIT, from = vk_backend_prepare_shown();
    // the picture under way may still have the bar before this one
    while (vk_backend_prepare_shown() < from + 2 && vk_backend_prepare_window(1) && plat_now_ns() < end)
        plat_sleep_ns(MS);
}

// Leave the window with the presenter: closing it cancels boot without opening a save.
int prepare_graphics(VkPreparation *result) {
    if (!cfg_bool("vk-prewarm") && !cfg_bool("vk-shader-preload")) return 1;
    VkPreparation p;
    uint64_t begin = plat_now_ns(), last = begin, next = begin + WINDOW_AFTER, report = begin + 1000 * MS;
    int window = cfg_bool("window"), visible = 0;
    unsigned percent = 0;
    float shown = 0;
    while (!vk_backend_prepared(&p)) {
        uint64_t now = plat_now_ns();
        if (now >= next) {
            unsigned progress = prepare_percent(&p, result != NULL);
            if (progress > percent) percent = progress;
            shown = prepare_glide(shown, percent, now - last), last = now;
            if (window) {
                window = ui_preparing(vk_overlay(), shown);
                if (window) {
                    visible = 1;
                    if (!vk_backend_prepare_window(1)) break;
                }
            }
            if (now >= report) {
                if (result) rt_say("mtf-graphics-progress %u", percent);
                char head[16];
                snprintf(head, sizeof head, "%u%%", percent);
                log_counts(head, &p);
                report = now + 1000 * MS;
            }
            next = now + STEP;
        }
        plat_sleep_ns(5 * MS);
    }
    double waited = (double)(plat_now_ns() - begin) / 1e6;
    if (visible) {
        show_full();
        int open = vk_backend_prepare_window(0);
        vk_overlay()->show(NULL);
        if (!open) {
            rt_log("vk prewarm: window closed, cancelling startup");
            return 0;
        }
    }
    if (result) *result = p;
    char head[96];
    snprintf(head, sizeof head, "startup wait %.1f ms (%.1f with the full bar shown)", waited,
             (double)(plat_now_ns() - begin) / 1e6);
    log_counts(head, &p);
    rt_log("vk prewarm: %llu programs skipped, %llu failed", (unsigned long long)p.programs_skipped,
           (unsigned long long)p.programs_failed);
    return 1;
}
