// The pad states the game reads, recorded and given back by step: a match fed the same inputs by step (or by game time,
// re-timed by the runner) whatever pictures the PC shows, so runs with and without steps without a picture compare.
// doc: docs/dev/reference/frame-pipeline.md#diagnostics-of-steps-without-a-picture
//
//   MTF_DIAG_PAD_RECORD=path   every pad state the game reads, with the step and its order inside the step
//   MTF_DIAG_PAD_REPLAY=path   give the game the recorded states back by step and order (needs --frame-link 1)
//
// Reads come from the game's threads; a spin flag orders them (a read is a few hundred ns). The files are opened by
// the main thread before pad_trace_enable publishes the state.
#include "pad_trace.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/log.h"

enum { PAD_BYTES = 40 };
typedef struct {
    uint64_t step;
    uint32_t seq, style, pad;
    uint8_t state[PAD_BYTES];
} PadRow;

static int g_on;   // atomic: reads counted (and recorded or given back) from pad_trace_enable
static FILE *g_out;
static PadRow *g_replay;
static size_t g_replay_n, g_replay_at;
static uint64_t g_used, g_missed;
static uint64_t g_read_step;   // the step the reads below belong to
static uint32_t g_read_seq, g_reads;
static int g_lock;             // a spin flag

static void load_replay(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) {
        rt_say("draw-skip: cannot open the pad replay %s; the run goes on without it", path);
        return;
    }
    char line[256];
    size_t cap = 0;
    while (fgets(line, sizeof line, f)) {
        PadRow r = {0};
        char hex[PAD_BYTES * 2 + 2] = {0};
        unsigned long long step;
        if (sscanf(line, "%llu %u %u %u %80s", &step, &r.seq, &r.style, &r.pad, hex) != 5) continue;
        if (strlen(hex) != PAD_BYTES * 2) continue;
        r.step = step;
        int ok = 1;
        for (int i = 0; i < PAD_BYTES && ok; i++) {
            unsigned v = 0;
            ok = sscanf(hex + 2 * i, "%2x", &v) == 1;
            r.state[i] = (uint8_t)v;
        }
        if (!ok) continue;   // not a row of the record: skipped as a short one is
        if (g_replay_n == cap) {
            PadRow *more = realloc(g_replay, (cap = cap ? cap * 2 : 4096) * sizeof *g_replay);
            if (!more) {
                rt_say("draw-skip: no memory for the pad replay; the run goes on without it");
                free(g_replay), g_replay = NULL, g_replay_n = 0;
                break;
            }
            g_replay = more;
        }
        g_replay[g_replay_n++] = r;
    }
    fclose(f);
    rt_log("draw-skip (diagnostic): pad replay of %llu rows", (unsigned long long)g_replay_n);
}

int pad_trace_init(void) {
    const char *v;
    int any = 0;
    if ((v = getenv("MTF_DIAG_PAD_RECORD")) && *v) {
        if ((g_out = fopen(v, "w"))) setvbuf(g_out, NULL, _IOFBF, 1 << 16), any = 1;
        else rt_say("draw-skip: cannot write the pad record %s; the run goes on without it", v);
    }
    if ((v = getenv("MTF_DIAG_PAD_REPLAY")) && *v) load_replay(v), any = 1;
    return any;
}

void pad_trace_enable(void) { __atomic_store_n(&g_on, 1, __ATOMIC_RELEASE); }

void pad_trace_read(void *state, int style, uint32_t pad, uint64_t s) {
    if (!__atomic_load_n(&g_on, __ATOMIC_ACQUIRE)) return;
    __atomic_add_fetch(&g_reads, 1, __ATOMIC_RELAXED);
    if (!g_out && !g_replay) return;
    while (__atomic_exchange_n(&g_lock, 1, __ATOMIC_ACQUIRE)) {}
    if (s != g_read_step) g_read_step = s, g_read_seq = 0;
    uint32_t seq = g_read_seq++;
    if (g_replay) {
        while (g_replay_at < g_replay_n &&
               (g_replay[g_replay_at].step < s || (g_replay[g_replay_at].step == s && g_replay[g_replay_at].seq < seq)))
            g_replay_at++;
        const PadRow *r = g_replay_at < g_replay_n ? &g_replay[g_replay_at] : NULL;
        if (r && r->step == s && r->seq == seq && r->style == (uint32_t)style && r->pad == pad)
            memcpy(state, r->state, PAD_BYTES), g_used++;
        else
            g_missed++;
    }
    if (g_out) {
        fprintf(g_out, "%llu %u %d %u ", (unsigned long long)s, seq, style, pad);
        for (int i = 0; i < PAD_BYTES; i++) fprintf(g_out, "%02x", ((const uint8_t *)state)[i]);
        fputc('\n', g_out);
    }
    __atomic_store_n(&g_lock, 0, __ATOMIC_RELEASE);
}

uint32_t pad_trace_reads_take(void) { return __atomic_exchange_n(&g_reads, 0, __ATOMIC_RELAXED); }

void pad_trace_flush(uint64_t s) {
    if (!g_out || (s & 255)) return;
    while (__atomic_exchange_n(&g_lock, 1, __ATOMIC_ACQUIRE)) {}
    fflush(g_out);
    __atomic_store_n(&g_lock, 0, __ATOMIC_RELEASE);
}

void pad_trace_finish(void) {
    if (g_out) {
        while (__atomic_exchange_n(&g_lock, 1, __ATOMIC_ACQUIRE)) {}
        fclose(g_out), g_out = NULL;
        __atomic_store_n(&g_lock, 0, __ATOMIC_RELEASE);
    }
    if (__atomic_load_n(&g_on, __ATOMIC_ACQUIRE))
        rt_log("draw-skip (diagnostic): pad replay %llu given, %llu without a row", (unsigned long long)g_used,
               (unsigned long long)g_missed);
}
