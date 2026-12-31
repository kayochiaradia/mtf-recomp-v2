// See pad_speaker.h. doc: docs/dev/reference/input.md#hits-on-the-controllers-speaker
#include "pad_speaker.h"

#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/cfg_hooks.h"
#include "base/log.h"
#include "match_events.h"
#include "npad.h"
#include "platform/platform.h"

#define PLAYERS 4
#define MAX_PADS 8
#define WAITING 16                  // starts and hits kept until they find each other
#define PLAYING 8
#define BEFORE_NS 20000000ull       // a hit's sound starts at most this long before the hit is read
#define AFTER_NS 60000000ull        // and this long after
#define AHEAD_MS 40                 // of the sound given to the controller before it is due
#define CHUNK_MS 5
#define LATE_MS 80                  // further behind than this the sound goes on from now, not in a burst
#define OTHERS_GAIN 0.5f
#define MAX_LINES 400               // of the log, in a run

static const char *const ON_KEYS[PLAYERS] = {"pad-speaker1", "pad-speaker2", "pad-speaker3", "pad-speaker4"};
static int g_game = 1, g_all, g_on[PLAYERS] = {1, 1, 1, 1}, g_quiet;   // atomic: the options' copies

typedef struct { PadDevice *d; void *pad; int npad; } Pad;
typedef struct { uint32_t number; uint64_t ns; } Start;
typedef struct { int npad, fever; uint64_t ns; } Hit;
typedef struct {
    void *pad;                      // NULL: free
    SpeakerSound s;
    uint32_t voice, at;             // the frames given so far
    uint64_t start_ns;
    float gain;
} Voice;
static SpeakerSource g_source;      // set before the thread starts
static struct {                     // the gamepads thread only
    SpeakerSink s;
    int up, asked, n, nstarts, nhits, look, lines;
    Pad p[MAX_PADS];
    Start start[WAITING];
    Hit hit[WAITING];
    Voice v[PLAYING];
    uint32_t seen, voices;
    const char *state;
    unsigned long long played, others, alone, refused;
} g;

// ---- the options
static void on_mode(void *ctx, const char *key, const char *value) {
    (void)ctx, (void)key;
    __atomic_store_n(&g_game, !strcmp(value, "game"), __ATOMIC_RELAXED);
}
static void on_hits(void *ctx, const char *key, const char *value) {
    (void)ctx, (void)key;
    __atomic_store_n(&g_all, !strcmp(value, "all"), __ATOMIC_RELAXED);
}
static void on_bool(void *ctx, const char *key, const char *value) {
    (void)key;
    __atomic_store_n((int *)ctx, strtoll(value, NULL, 0) != 0, __ATOMIC_RELAXED);
}
static void watch_bool(const char *key, int *v) {
    cfg_watch(key, on_bool, v);
    __atomic_store_n(v, cfg_bool(key), __ATOMIC_RELAXED);
}
void pad_speaker_settings(void) {
    cfg_watch("pad-speaker", on_mode, NULL), cfg_watch("pad-speaker-hits", on_hits, NULL);
    on_mode(NULL, NULL, cfg_choice("pad-speaker")), on_hits(NULL, NULL, cfg_choice("pad-speaker-hits"));
    for (int p = 0; p < PLAYERS; p++) watch_bool(ON_KEYS[p], &g_on[p]);
    watch_bool("background-mute", &g_quiet);
}
static int get(const int *v) { return __atomic_load_n(v, __ATOMIC_RELAXED); }

void pad_speaker_source(const SpeakerSource *s) { g_source = *s; }

// ---- a sound on a controller
static void begin(const Pad *p, const SpeakerSound *s, float gain, uint64_t now) {
    Voice *v = &g.v[0];
    for (int k = 0; k < PLAYING; k++) {
        if (!g.v[k].pad) { v = &g.v[k]; break; }
        if (g.v[k].start_ns < v->start_ns) v = &g.v[k];   // none free: the oldest gives its place
    }
    *v = (Voice){.pad = p->pad, .s = *s, .voice = ++g.voices, .start_ns = now, .gain = gain};
}

// What is due up to AHEAD_MS from now, in chunks.
static void go_on(Voice *v, uint64_t now) {
    enum { CHUNK_MOST = 48000 / 1000 * CHUNK_MS };
    float pcm[CHUNK_MOST];
    uint32_t rate = (uint32_t)v->s.rate, chunk = rate * CHUNK_MS / 1000;
    uint64_t due = (now - v->start_ns) * rate / 1000000000u + rate * AHEAD_MS / 1000;
    if (due > v->at + rate * LATE_MS / 1000) {
        v->start_ns = now - (uint64_t)v->at * 1000000000u / rate;
        due = v->at + rate * AHEAD_MS / 1000;
    }
    while (v->at < v->s.frames && v->at < due) {
        uint32_t n = v->s.frames - v->at < chunk ? v->s.frames - v->at : chunk;
        for (uint32_t i = 0; i < n; i++) pcm[i] = (float)v->s.pcm[v->at + i] / 32768 * v->gain;
        if (!g.s.play(g.s.ctx, v->pad, v->voice, pcm, (int)n, v->s.rate)) {
            g.refused++, v->pad = NULL;   // the controller went off RenHDrum: the rest of this sound is let go
            return;
        }
        v->at += n;
    }
    if (v->at >= v->s.frames) v->pad = NULL;
}

// ---- which hit a sound is of
static int plays_for(const Pad *p) { return p->npad >= 0 && p->npad < PLAYERS && get(&g_on[p->npad]); }

// h: the hit it is of, NULL a hit of nobody with a controller. The hitter's own controller plays it whole; with every
// hit asked for, the others play it too, quieter.
static void play_for(const Start *t, const SpeakerSound *s, const Hit *h, uint64_t now) {
    for (int k = 0; k < g.n; k++) {
        int own = h && g.p[k].npad == h->npad;
        if (!plays_for(&g.p[k]) || (!own && !get(&g_all))) continue;
        begin(&g.p[k], s, own ? 1 : OTHERS_GAIN, now);
        if (own) g.played++;
        else g.others++;
        if (g.lines++ < MAX_LINES)
            rt_log("input: speaker: player %d hears sound %u (%s), %.1f ms after %s", g.p[k].npad + 1, t->number,
                   s->fever ? "Fever" : "a hit", ((double)now - (double)(h ? h->ns : t->ns)) / 1e6,
                   own ? "the hit" : h ? "another player's hit" : "it started: nobody's hit");
    }
}

static uint64_t apart(uint64_t a, uint64_t b) { return a > b ? a - b : b - a; }

static void join(int in_play, uint64_t now) {
    int kept = 0;
    for (int i = 0; i < g.nstarts; i++) {
        const Start t = g.start[i];
        SpeakerSound s;
        const Hit *h = NULL;
        if (!g_source.find(t.number, &s)) continue;
        for (int k = 0; k < g.nhits; k++)   // the nearest of those it can be of
            if (t.ns + BEFORE_NS >= g.hit[k].ns && t.ns <= g.hit[k].ns + AFTER_NS &&
                (!h || apart(t.ns, g.hit[k].ns) < apart(t.ns, h->ns)))
                h = &g.hit[k];
        if (h && s.fever && !h->fever) continue;   // a Fever Racket's effect on another shot: not the hit's
        if (h) play_for(&t, &s, h, now);
        else if (now < t.ns + BEFORE_NS + 2 * CHUNK_MS * 1000000ull) g.start[kept++] = t;   // its hit may come
        else if (in_play && !s.fever && get(&g_all)) play_for(&t, &s, NULL, now);
        else g.alone++;
    }
    g.nstarts = kept, kept = 0;
    for (int k = 0; k < g.nhits; k++)
        if (now < g.hit[k].ns + 2 * AFTER_NS) g.hit[kept++] = g.hit[k];
    g.nhits = kept;
}

static void take(int wanted) {
    Start t;
    MatchEvent e;
    while (g_source.next(&t.number, &t.ns))
        if (wanted && g.nstarts < WAITING) g.start[g.nstarts++] = t;
    while (match_events_next(MATCH_READER_SPEAKER, &e))
        if (wanted && e.kind == MATCH_HIT && g.nhits < WAITING) g.hit[g.nhits++] = (Hit){e.npad, e.fever, e.ns};
}

static void say_state(const char *why) {
    if (g.state && !strcmp(g.state, why)) return;
    g.state = why;
    if (g.lines++ < MAX_LINES) rt_log("input: speaker: %s", why);
}

void pad_speaker_round(uint64_t now) {
    if (!g.up || !g_source.next) return;
    int game = get(&g_game), asked = game && g.n;
    if (asked != g.asked) g_source.want(asked);
    g.asked = asked;
    uint32_t changes = npad_player_changes();
    if (changes != g.seen || g.look)
        for (int k = 0; k < g.n; k++) g.p[k].npad = npad_player_of(g.p[k].d);
    g.seen = changes, g.look = 0;
    const char *no = !game ? "off (the pad-speaker setting)"
                     : !g.n ? "no DualSense is connected"
                     : get(&g_quiet) && !plat_input_focused() ? "still: another window is in front"
                     : g.s.quiet ? g.s.quiet(g.s.ctx) : NULL;
    int wanted = !no;
    say_state(no ? no : "plays the hits");
    take(wanted);
    if (!wanted) {
        g.nstarts = g.nhits = 0, memset(g.v, 0, sizeof g.v);
        return;
    }
    MatchHold h;
    match_events_hold(&h);
    if (g.nstarts || g.nhits) join(h.in_play, now);
    for (int k = 0; k < PLAYING; k++)
        if (g.v[k].pad) go_on(&g.v[k], now);
}

// ---- the controllers
void pad_speaker_start(const SpeakerSink *s) {
    memset(&g, 0, sizeof g);
    g.s = *s, g.up = 1;
}
void pad_speaker_add(PadDevice *d, void *pad) {
    if (!g.up || g.n == MAX_PADS) return;
    g.p[g.n++] = (Pad){d, pad, -1};
    g.look = 1;
}
void pad_speaker_remove(PadDevice *d) {
    for (int k = 0; k < g.n; k++) {
        if (g.p[k].d != d) continue;
        for (int i = 0; i < PLAYING; i++)
            if (g.v[i].pad == g.p[k].pad) g.v[i].pad = NULL;
        g.p[k] = g.p[--g.n];
        return;
    }
}
void pad_speaker_stop(void) {
    if (!g.up) return;
    if (g.played || g.others || g.alone)
        rt_log("input: speaker: %llu hit sounds on their player's controller, %llu of others, %llu of nobody's hit, "
               "%llu cut by the controller", g.played, g.others, g.alone, g.refused);
    if (g.asked) g_source.want(0);
    g.up = 0, g.n = 0;
}
