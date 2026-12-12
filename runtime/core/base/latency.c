// The guest, recorder and presenter borrow the active provider. Only replacement waits for admitted calls.
#include "latency.h"
#include <string.h>
#include "cfg.h"
#include "cfg_hooks.h"
#include "frame_link.h"
#include "log.h"
#include "platform/platform.h"

static PlatMutex change, admission;
static PlatCond drained;
static const LatencyProvider *provider = &latency_own;
static unsigned inside;
static uint64_t generation, session;
static int requested, boosted;
static int timed_display = 1;   // NVN's display interval, sampled once at the start of each step

void latency_display_interval(int interval) { __atomic_store_n(&timed_display, interval > 0, __ATOMIC_RELEASE); }
int latency_timed_display(void) { return __atomic_load_n(&timed_display, __ATOMIC_ACQUIRE); }

const LatencyProvider *latency_provider(void) { return __atomic_load_n(&provider, __ATOMIC_ACQUIRE); }
uint64_t latency_session(void) { return __atomic_load_n(&session, __ATOMIC_ACQUIRE); }
int latency_requested(void) { return __atomic_load_n(&requested, __ATOMIC_ACQUIRE); }

// Called with change held. No call borrows the old swapchain after the session closes.
static void configure(const LatencyProvider *next) {
    plat_mutex_lock(&admission);
    uint64_t old = __atomic_exchange_n(&session, 0, __ATOMIC_ACQ_REL);
    while (inside) plat_cond_wait(&drained, &admission);
    plat_mutex_unlock(&admission);
    const LatencyProvider *prev = latency_provider();
    // Off touches no driver: a provider is called only to leave a running mode or to enter a requested one.
    if (old && prev->mode && (prev != next || !requested)) prev->mode(0, 0);
    if (requested && next->mode && !next->mode(1, boosted && next->boost)) {
        rt_say("latency: driver declined the mode; using own pacing");
        next = &latency_own;
    }
    __atomic_store_n(&provider, next, __ATOMIC_RELEASE);
    if (requested && next->mode) {
        __atomic_store_n(&session, ++generation, __ATOMIC_RELEASE);
        __atomic_store_n(&frame_link_latency, 1, __ATOMIC_RELEASE);
    } else __atomic_store_n(&frame_link_latency, 0, __ATOMIC_RELEASE);
}

void latency_bind(const LatencyProvider *next) {
    plat_mutex_lock(&change);
    configure(next);
    plat_mutex_unlock(&change);
}

void latency_mode(int on, int boost) {
    plat_mutex_lock(&change);
    if (on != requested || boost != boosted) {
        __atomic_store_n(&requested, on, __ATOMIC_RELEASE);
        boosted = boost;
        configure(latency_provider());
    }
    plat_mutex_unlock(&change);
}

static const LatencyProvider *borrow(uint64_t token) {
    if (!token || token != latency_session()) return NULL;
    plat_mutex_lock(&admission);
    const LatencyProvider *p = token == latency_session() ? latency_provider() : NULL;
    if (p) inside++;
    plat_mutex_unlock(&admission);
    return p;
}

static void release(void) {
    plat_mutex_lock(&admission);
    if (!--inside) plat_cond_broadcast(&drained);
    plat_mutex_unlock(&admission);
}

int latency_mark(uint64_t token, LatencyMarker marker, uint64_t frame) {
    const LatencyProvider *p = frame ? borrow(token) : NULL;
    if (!p) return 0;
    p->mark(marker, frame);
    release();
    return 1;
}

int latency_sleep(uint64_t token, uint64_t frame) {
    const LatencyProvider *p = borrow(token);
    if (!p) return 0;
    int result = p->sleep ? p->sleep(frame) : 0;
    release();
    if (result < 0) {
        plat_mutex_lock(&change);
        if (token == latency_session()) configure(&latency_own);
        plat_mutex_unlock(&change);
    }
    return result > 0;
}

int latency_paced(uint64_t token, int paced) { return paced && token && token == latency_session(); }

static void apply(void *ctx, const char *key, const char *value) {
    (void)ctx, (void)key, (void)value;
    latency_mode(!strcmp(cfg_str("low-latency"), "auto"), cfg_bool("low-latency-boost"));
}

static int boost_cap(void *ctx) { (void)ctx; return latency_provider()->boost; }

void latency_settings(void) {
    cfg_watch("low-latency", apply, NULL);
    cfg_watch("low-latency-boost", apply, NULL);
    cfg_capability_provide(CFG_CAP_REFLEX_BOOST, boost_cap, NULL);
    apply(NULL, NULL, NULL);
}
