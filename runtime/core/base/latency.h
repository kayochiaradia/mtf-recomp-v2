// Driver pacing uses the guest frame-link picture ID. A session is invalidated on mode or swapchain changes.
// doc: docs/dev/reference/latency.md#frame-ownership
#pragma once
#include <stdint.h>

typedef enum {
    LAT_SIM_START, LAT_SIM_END, LAT_INPUT, LAT_SUBMIT_START, LAT_SUBMIT_END, LAT_PRESENT_START, LAT_PRESENT_END
} LatencyMarker;

typedef struct {
    const char *name;
    int boost;
    int (*mode)(int on, int boost);
    int (*sleep)(uint64_t frame);
    void (*mark)(LatencyMarker marker, uint64_t frame);
} LatencyProvider;

extern const LatencyProvider latency_own;
void latency_bind(const LatencyProvider *provider);   // drains calls to the previous provider before returning
void latency_settings(void);
void latency_mode(int on, int boost);
const LatencyProvider *latency_provider(void);
uint64_t latency_session(void);
int latency_requested(void);   // the player's setting, whether or not a provider can honour it
// The picture's wait for its console display slot yields only when this session's provider paced the step.
int latency_paced(uint64_t session, int paced);
int latency_sleep(uint64_t session, uint64_t frame);
int latency_mark(uint64_t session, LatencyMarker marker, uint64_t frame);
