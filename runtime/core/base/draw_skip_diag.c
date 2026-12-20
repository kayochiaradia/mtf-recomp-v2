// The diagnostic of steps without a picture, off unless one of its variables is set (the log says so then).
// doc: docs/dev/reference/frame-pipeline.md#diagnostics-of-steps-without-a-picture
//
//   MTF_DIAG_DRAW_SKIP=N          force the pattern: a picture every N-th step only (N 2 to 4, the intervals the policy
//                                 of realtime uses), whatever the setting decides
//   MTF_DIAG_DRAW_SKIP_PHASE=N    the pattern counted from step N (which steps of the game's own even/odd work lose
//                                 their picture)
//   MTF_DIAG_DRAW_SKIP_FROM=N     the pattern, the cost, the forced interval and the flips from step N on (default 1)
//   MTF_DIAG_DRAW_COST_MS=X       every present sleeps X ms more: a PC that needs that much longer for each picture
//   MTF_DIAG_STEP_LOG=path        one row a step: step, host ns, picture, interval, the step clock's debt (us), the pad
//                                 states the step read (with --frame-link 1), the step's worth in 64ths of a 1/60 s
//                                 step (step_rate.c), the watched bytes, the game's presents before the step, the
//                                 step's rate, whether it is in the match and the game steps it begins (rt_step_tick)
//   MTF_DIAG_WATCH=item,...       guest bytes written to the step log, the items separated there by '|' (at most 4096
//                                 bytes in all). An item is hexaddr[>hexoff...]:len: each '>' reads the 64-bit pointer at the
//                                 address so far and adds the offset (a pointer chain); an address not mapped writes
//                                 '-' for the item
//   MTF_DIAG_DUMP=path;lo-hi;items  the same kind of items in binary, one record a step from step lo to hi (u64 step,
//                                 then per item a byte 1 or 0 for mapped and its len bytes): a census of the guest's
//                                 counters (which change once a step whatever a step is worth)
//   MTF_DIAG_PRESENT_INTERVAL=N   every present asks for N display periods, whatever the game asked
//   MTF_DIAG_PAD_RECORD=path      every pad state the game reads, with the step and its order inside the step
//   MTF_DIAG_PAD_REPLAY=path      give the game the recorded states back by step and order (needs --frame-link 1,
//                                 which installs the readers' wrappers)
//   MTF_DIAG_SPEED_FLIP=N         from step _FROM, every N steps, game-speed turned to its other value through the
//                                 menu's own path (cfg_menu_set: saved, the watchers called), as a player would
//   MTF_DIAG_CAP_FLIP=N[:V]       the same for frame-rate-cap, between 60 and V (default 30; 120: the match's rate)
//
// Environment variables, not rows of the settings table: the made-up cost sleeps inside the game's present and the
// forced pattern overrides the policy; neither is for a player.
#include "draw_skip_diag.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/cfg_menu.h"
#include "base/log.h"
#include "base/step_rate.h"
#include "memory/mem.h"
#include "platform/platform.h"

enum { PAD_BYTES = 40, WATCH_ITEMS = 32, WATCH_HOPS = 4, WATCH_MAX = 4096 };
typedef struct {
    uint64_t step;
    uint32_t seq, style, pad;
    uint8_t state[PAD_BYTES];
} PadRow;
typedef struct {
    uint64_t addr, off[WATCH_HOPS];
    int hops, len;
} WatchItem;

static int g_ready;   // atomic: 0 not read yet, 1 on, -1 off
static int g_pattern, g_interval = -1;
static char g_cap_to[16] = "30";   // MTF_DIAG_CAP_FLIP's other value
static uint64_t g_from = 1, g_cost_ns, g_flip, g_cap_flip, g_phase, g_presents;
static FILE *g_log, *g_pad_out;
static WatchItem g_watch[WATCH_ITEMS];
static int g_nwatch;
static PadRow *g_replay;
static size_t g_replay_n, g_replay_at;
static uint64_t g_replay_used, g_replay_missed;
static uint64_t g_read_step;   // the step the reads below belong to
static uint32_t g_read_seq, g_reads;
static int g_pad_lock;         // a spin flag: a read is a few hundred ns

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
        for (int i = 0; i < PAD_BYTES; i++) {
            unsigned v;
            sscanf(hex + 2 * i, "%2x", &v);
            r.state[i] = (uint8_t)v;
        }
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
}

// hexaddr[>hexoff...]:len items separated by ','; a malformed item ends the list (the log says so). Returns the count.
static int load_items(const char *v, WatchItem *out, int max_bytes, const char *what) {
    int total = 0, n = 0;
    while (*v && n < WATCH_ITEMS) {
        WatchItem w = {0};
        char *end;
        w.addr = strtoull(v, &end, 16);
        while (*end == '>' && w.hops < WATCH_HOPS) w.off[w.hops++] = strtoull(end + 1, &end, 16);
        if (!w.addr || *end != ':' || (w.len = (int)strtol(end + 1, &end, 0)) <= 0 || total + w.len > max_bytes ||
            (*end && *end != ',')) {
            rt_say("draw-skip: %s item %d is not hexaddr[>hexoff...]:len (or past %d bytes); the items before it are "
                   "used", what, n + 1, max_bytes);
            break;
        }
        total += w.len, out[n++] = w;
        v = *end ? end + 1 : end;
    }
    return n;
}

// The item's bytes now, or NULL when a pointer of its chain or the bytes are not mapped.
static const uint8_t *item_bytes(const WatchItem *w) {
    uint64_t a = w->addr;
    for (int h = 0; h < w->hops; h++) {
        if (!mem_guest_ok(a, 8, 0)) return NULL;
        a = *(const uint64_t *)(uintptr_t)a + w->off[h];
    }
    return a && mem_guest_ok(a, (uint64_t)w->len, 0) ? (const uint8_t *)(uintptr_t)a : NULL;
}

static void write_watch(FILE *f) {
    for (int i = 0; i < g_nwatch; i++) {
        const uint8_t *b = item_bytes(&g_watch[i]);
        if (i) fputc('|', f);
        if (!b) fputc('-', f);
        else
            for (int j = 0; j < g_watch[i].len; j++) fprintf(f, "%02x", b[j]);
    }
}

// MTF_DIAG_DUMP=path;lo-hi;items: one binary record a step from lo to hi (u64 step, then per item a byte 1 or 0 for
// mapped and its len bytes, zeros when not mapped), for a census of the guest's per-step counters.
static WatchItem g_dump[WATCH_ITEMS];
static int g_ndump;
static FILE *g_dump_out;
static uint64_t g_dump_lo, g_dump_hi;

static void load_dump(const char *v) {
    char path[512];
    unsigned long long lo, hi;
    int at = 0;
    if (sscanf(v, "%511[^;];%llu-%llu;%n", path, &lo, &hi, &at) != 3 || !at) {
        rt_say("draw-skip: MTF_DIAG_DUMP is not path;lo-hi;items");
        return;
    }
    if (!(g_ndump = load_items(v + at, g_dump, 1 << 20, "MTF_DIAG_DUMP"))) return;
    if (!(g_dump_out = fopen(path, "wb"))) {
        rt_say("draw-skip: cannot write the dump %s; the run goes on without it", path);
        return;
    }
    setvbuf(g_dump_out, NULL, _IOFBF, 1 << 20);
    g_dump_lo = lo, g_dump_hi = hi;
}

static void write_dump(uint64_t s) {
    static const uint8_t zeros[4096];
    fwrite(&s, 8, 1, g_dump_out);
    for (int i = 0; i < g_ndump; i++) {
        const uint8_t *b = item_bytes(&g_dump[i]);
        fputc(b != NULL, g_dump_out);
        if (b) fwrite(b, 1, (size_t)g_dump[i].len, g_dump_out);
        else
            for (int left = g_dump[i].len; left > 0; left -= (int)sizeof zeros)
                fwrite(zeros, 1, left < (int)sizeof zeros ? (size_t)left : sizeof zeros, g_dump_out);
    }
}

static void init(void) {
    const char *v;
    int any = 0;
    if ((v = getenv("MTF_DIAG_DRAW_SKIP")) && atoi(v) >= 2 && atoi(v) <= 4) g_pattern = atoi(v), any = 1;
    if ((v = getenv("MTF_DIAG_DRAW_SKIP_PHASE")) && atoi(v) > 0) g_phase = (uint64_t)atoi(v);
    if ((v = getenv("MTF_DIAG_DRAW_SKIP_FROM")) && atoll(v) > 0) g_from = (uint64_t)atoll(v);
    if ((v = getenv("MTF_DIAG_DRAW_COST_MS")) && atof(v) > 0) g_cost_ns = (uint64_t)(atof(v) * 1e6), any = 1;
    if ((v = getenv("MTF_DIAG_WATCH")) && *v) g_nwatch = load_items(v, g_watch, WATCH_MAX, "MTF_DIAG_WATCH");
    if ((v = getenv("MTF_DIAG_DUMP")) && *v) load_dump(v), any |= g_dump_out != NULL;
    if ((v = getenv("MTF_DIAG_PRESENT_INTERVAL")) && atoi(v) >= 0 && atoi(v) <= 5) g_interval = atoi(v), any = 1;
    if ((v = getenv("MTF_DIAG_STEP_LOG")) && *v) {
        if ((g_log = fopen(v, "w"))) {
            setvbuf(g_log, NULL, _IOFBF, 1 << 16), any = 1;
            fputs("step\tns\tpictured\tinterval\tdebt_us\tbusy_us\tpad_reads\tworth\twatch\tpresents\trate\tmatch\ttick\n",
                  g_log);
        } else {
            rt_say("draw-skip: cannot write the step log %s; the run goes on without it", v);
        }
    }
    if ((v = getenv("MTF_DIAG_PAD_RECORD")) && *v) {
        if ((g_pad_out = fopen(v, "w"))) setvbuf(g_pad_out, NULL, _IOFBF, 1 << 16), any = 1;
        else rt_say("draw-skip: cannot write the pad record %s; the run goes on without it", v);
    }
    if ((v = getenv("MTF_DIAG_PAD_REPLAY")) && *v) load_replay(v), any = 1;
    if ((v = getenv("MTF_DIAG_SPEED_FLIP")) && strtoull(v, NULL, 10) > 0) g_flip = strtoull(v, NULL, 10), any = 1;
    if ((v = getenv("MTF_DIAG_CAP_FLIP")) && strtoull(v, NULL, 10) > 0) {
        g_cap_flip = strtoull(v, NULL, 10), any = 1;
        const char *to = strchr(v, ':');
        if (to && to[1]) snprintf(g_cap_to, sizeof g_cap_to, "%s", to + 1);
    }
    if (any)
        rt_log("draw-skip (diagnostic): pattern %d from step %llu, a picture costs %.2f ms more, interval %d, replay "
               "rows %llu, %d watched items", g_pattern, (unsigned long long)g_from,
               (double)g_cost_ns / 1e6, g_interval, (unsigned long long)g_replay_n, g_nwatch);
    __atomic_store_n(&g_ready, any ? 1 : -1, __ATOMIC_RELEASE);
}

static int on(void) { return __atomic_load_n(&g_ready, __ATOMIC_ACQUIRE) > 0; }

// A setting turned to its other value through the menu's own path, as a player would.
static void flip(uint64_t s, const char *key, const char *a, const char *b) {
    CfgStore *st = cfg_main();
    int row = cfg_menu_row(st, key);
    char now[24], why[192] = "";
    if (!strcmp(key, "frame-rate-cap")) snprintf(now, sizeof now, "%lld", cfg_int(key));
    else snprintf(now, sizeof now, "%s", cfg_str(key));
    const char *to = strcmp(now, a) ? a : b;
    CfgSetResult r = cfg_menu_set(st, row, to, why, sizeof why);
    rt_log("draw-skip (diagnostic): step %llu, %s %s through the menu's path: %s", (unsigned long long)s, key, to,
           r == CFG_SET_DONE ? "set" : r == CFG_SET_SAME ? "already" : why);
}

int draw_skip_diag_step(uint64_t s) {
    int r = __atomic_load_n(&g_ready, __ATOMIC_ACQUIRE);
    if (!r) init(), r = __atomic_load_n(&g_ready, __ATOMIC_ACQUIRE);
    if (r < 0) return -1;
    if (g_flip && s >= g_from && !((s - g_from) % g_flip)) flip(s, "game-speed", "realtime", "per-frame");
    if (g_cap_flip && s >= g_from && !((s - g_from) % g_cap_flip)) flip(s, "frame-rate-cap", g_cap_to, "60");
    if (g_pad_out && !(s & 255)) {
        while (__atomic_exchange_n(&g_pad_lock, 1, __ATOMIC_ACQUIRE)) {}
        fflush(g_pad_out);
        __atomic_store_n(&g_pad_lock, 0, __ATOMIC_RELEASE);
    }
    if (!g_pattern || s < g_from) return -1;
    return (s + g_phase) % (uint64_t)g_pattern != 0;
}

void draw_skip_diag_decided(uint64_t s, int pictured, int interval, uint64_t debt_ns, uint64_t busy_ns) {
    if (!on()) return;
    if (g_dump_out && s >= g_dump_lo && s <= g_dump_hi) write_dump(s);
    if (!g_log) return;
    fprintf(g_log, "%llu\t%llu\t%d\t%d\t%llu\t%llu\t%u\t%d\t", (unsigned long long)s, (unsigned long long)plat_now_ns(),
            pictured, interval, (unsigned long long)(debt_ns / 1000), (unsigned long long)(busy_ns / 1000),
            __atomic_exchange_n(&g_reads, 0, __ATOMIC_RELAXED), step_rate_worth());
    write_watch(g_log);
    // the game's presents before this step's decision: a step with a picture shows the next one (the shots' numbers)
    fprintf(g_log, "\t%llu\t%d\t%d\t%d\n", (unsigned long long)__atomic_load_n(&g_presents, __ATOMIC_RELAXED),
            step_rate_now(), step_rate_in_match(), step_rate_tick());
    if (!(s & 255)) fflush(g_log);
}

void draw_skip_diag_cost(uint64_t step) {
    if (on()) __atomic_add_fetch(&g_presents, 1, __ATOMIC_RELAXED);
    if (on() && g_cost_ns && step >= g_from) plat_sleep_until(plat_now_ns() + g_cost_ns);
}

int draw_skip_diag_interval(int interval, uint64_t step) {
    return on() && g_interval >= 0 && step >= g_from ? g_interval : interval;
}

void draw_skip_diag_pad(void *state, int style, uint32_t pad, uint64_t s) {
    if (!on()) return;
    __atomic_add_fetch(&g_reads, 1, __ATOMIC_RELAXED);
    if (!g_pad_out && !g_replay) return;
    while (__atomic_exchange_n(&g_pad_lock, 1, __ATOMIC_ACQUIRE)) {}
    if (s != g_read_step) g_read_step = s, g_read_seq = 0;
    uint32_t seq = g_read_seq++;
    if (g_replay) {
        while (g_replay_at < g_replay_n && (g_replay[g_replay_at].step < s ||
                                            (g_replay[g_replay_at].step == s && g_replay[g_replay_at].seq < seq)))
            g_replay_at++;
        const PadRow *r = g_replay_at < g_replay_n ? &g_replay[g_replay_at] : NULL;
        if (r && r->step == s && r->seq == seq && r->style == (uint32_t)style && r->pad == pad)
            memcpy(state, r->state, PAD_BYTES), g_replay_used++;
        else
            g_replay_missed++;
    }
    if (g_pad_out) {
        fprintf(g_pad_out, "%llu %u %d %u ", (unsigned long long)s, seq, style, pad);
        for (int i = 0; i < PAD_BYTES; i++) fprintf(g_pad_out, "%02x", ((const uint8_t *)state)[i]);
        fputc('\n', g_pad_out);
    }
    __atomic_store_n(&g_pad_lock, 0, __ATOMIC_RELEASE);
}

void draw_skip_diag_finish(void) {
    if (g_log) fclose(g_log), g_log = NULL;
    if (g_dump_out) fclose(g_dump_out), g_dump_out = NULL;
    if (g_pad_out) fclose(g_pad_out), g_pad_out = NULL;
    if (on())
        rt_log("draw-skip (diagnostic): pad replay %llu given, %llu without a row", (unsigned long long)g_replay_used,
               (unsigned long long)g_replay_missed);
}
