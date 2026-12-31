// See pad_sounds.h. doc: docs/dev/reference/audio.md#the-hit-sounds-in-memory
//
// The archive (NintendoWare's `FSAR`, little-endian): sections, of which INFO has a table of the sounds, one of the
// files inside the archive and one of the wave archives, and FILE has those files. A sound of waves names a wave sound
// file (`FWSD`) and its place in it; that one names a wave archive (`FWAR`) and a wave (`FWAV`) in it. Every offset
// comes from the file, so every read is checked against the piece it is in.
#include "pad_sounds.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/log.h"
#include "platform/platform.h"
#include "sound_group.h"

enum { SOUNDS = 0x2100, WAVE_ARCHIVES = 0x2103, FILES = 0x2106, INSIDE = 0x220c, SAMPLES = 0x1f00, DSP_ADPCM = 2 };
#define PIECE_MAX (32u << 20)
#define FRAMES_MAX (48000u * 10)
#define CACHED 4
#define PAD_SOUNDS_MAX 256
#define BYTES_MAX (32u << 20)         // of all the decoded sounds; the game's own 55 take a fraction of it

typedef struct { uint8_t *b; uint64_t n; int bad; } Piece;   // bad: something was read outside it
static uint32_t u32(Piece *p, uint64_t at) {
    uint32_t v = 0;
    if (at <= p->n && p->n - at >= 4) memcpy(&v, p->b + at, 4);
    else p->bad = 1;
    return v;
}
static uint32_t u16(Piece *p, uint64_t at) {
    uint16_t v = 0;
    if (at <= p->n && p->n - at >= 2) memcpy(&v, p->b + at, 2);
    else p->bad = 1;
    return v;
}
static int is(const Piece *p, uint64_t at, const char *magic) { return at + 4 <= p->n && !memcmp(p->b + at, magic, 4); }

static Piece piece(const PadSoundFile *f, uint64_t off, uint64_t n) {
    Piece p = {0};
    if (!n || n > PIECE_MAX || off > f->size || n > f->size - off || !(p.b = malloc(n))) return p;
    if (f->read(off, p.b, n)) return p.n = n, p;
    free(p.b);
    return (Piece){0};
}

typedef struct {
    const PadSoundFile *f;
    Piece info;                              // the INFO section, from its first table reference on
    uint64_t file_at;                        // where the FILE section's data starts in the archive
    uint64_t sounds, files, archives;        // tables in info
    struct { uint32_t id; Piece p; } kept[CACHED];   // files inside the archive, the last ones read
    int next;
} Sar;

// Entry i of a table of references {u16 type, u16, u32 offset}, the offsets from the table; 0: none.
static uint64_t entry(Piece *p, uint64_t table, uint32_t i) {
    if (i >= u32(p, table)) return p->bad = 1, 0;
    return table + u32(p, table + 8 + 8 * (uint64_t)i);
}
// The section of a wave file's header whose reference has this type; 0: none.
static uint64_t section(Piece *p, uint32_t type) {
    uint32_t n = u16(p, 0x10);
    for (uint32_t i = 0; i < n && i < 8; i++)
        if (u16(p, 0x14 + 12 * i) == type) return u32(p, 0x14 + 12 * i + 4) + 8ull;
    p->bad = 1;
    return 0;
}

static int open_sar(Sar *s, const PadSoundFile *f) {
    *s = (Sar){.f = f};
    Piece h = piece(f, 0, 0x60);
    if (!is(&h, 0, "FSAR") || u16(&h, 4) != 0xfeff) return free(h.b), 0;
    for (uint32_t i = 0, n = u16(&h, 0x10); i < n && i < 6; i++) {
        uint64_t at = u32(&h, 0x14 + 12 * i + 4), size = u32(&h, 0x14 + 12 * i + 8);
        char magic[4];
        if (at + 8 > f->size || !f->read(at, magic, 4)) continue;
        if (!memcmp(magic, "FILE", 4)) s->file_at = at + 8;
        if (!memcmp(magic, "INFO", 4) && size > 8 && !s->info.b) s->info = piece(f, at + 8, size - 8);
    }
    free(h.b);
    if (!s->info.b || !s->file_at) return 0;
    for (uint32_t i = 0; i < 8; i++) {
        uint32_t type = u16(&s->info, 8 * i);
        uint64_t at = u32(&s->info, 8 * i + 4);
        if (type == SOUNDS) s->sounds = at;
        if (type == FILES) s->files = at;
        if (type == WAVE_ARCHIVES) s->archives = at;
    }
    return s->sounds && s->files && s->archives && !s->info.bad;
}
static void close_sar(Sar *s) {
    for (int i = 0; i < CACHED; i++) free(s->kept[i].p.b);
    free(s->info.b);
}

// A file kept inside the archive, the last few held; NULL: it lies elsewhere, or does not start with magic.
static Piece *inside(Sar *s, uint32_t id, const char *magic) {
    for (int i = 0; i < CACHED; i++)
        if (s->kept[i].p.b && s->kept[i].id == id) {
            s->kept[i].p.bad = 0;   // what an earlier sound read outside it is not this one's
            return is(&s->kept[i].p, 0, magic) ? &s->kept[i].p : NULL;
        }
    Piece *t = &s->info;
    uint64_t r = entry(t, s->files, id);
    if (t->bad || u16(t, r) != INSIDE) return NULL;
    uint64_t at = r + u32(t, r + 4);
    if (u16(t, at) != SAMPLES || u32(t, at + 4) == 0xffffffffu) return NULL;
    Piece p = piece(s->f, s->file_at + u32(t, at + 4), u32(t, at + 8));
    if (!p.b) return NULL;
    int k = s->next++ % CACHED;
    free(s->kept[k].p.b);
    s->kept[k].id = id, s->kept[k].p = p;
    return is(&p, 0, magic) ? &s->kept[k].p : NULL;
}

// DSP-ADPCM: frames of 8 bytes, a byte of predictor and scale and 14 samples of 4 bits, over the two samples before.
static void decode(const uint8_t *d, const int16_t coef[16], int h1, int h2, int16_t *out, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *f = d + (uint64_t)(i / 14) * 8;
        uint32_t k = i % 14;
        int c = (f[1 + k / 2] >> (k & 1 ? 0 : 4)) & 15, p = f[0] >> 4 & 7;
        int64_t v = (int64_t)(c < 8 ? c : c - 16) * (1 << (f[0] & 15)) * 2048 + 1024 + (int64_t)coef[2 * p] * h1 +
                    (int64_t)coef[2 * p + 1] * h2;
        v >>= 11;
        h2 = h1, h1 = (int)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
        out[i] = (int16_t)h1;
    }
}

// The wave (`FWAV`) at `at` in a wave archive: mono, DSP-ADPCM, at most `room` bytes decoded.
static int read_wave(const Piece *war, uint64_t at, uint64_t size, uint64_t room, PadSound *out) {
    if (at > war->n || size > war->n - at) return 0;
    Piece w = {war->b + at, size, 0};
    if (!is(&w, 0, "FWAV")) return 0;
    uint64_t info = section(&w, 0x7000), data = section(&w, 0x7001);
    uint32_t frames = u32(&w, info + 12), rate = u32(&w, info + 4);
    if (w.bad || (u16(&w, info) & 0xff) != DSP_ADPCM || u32(&w, info + 0x14) != 1) return 0;
    uint64_t channel = info + 0x14 + u32(&w, info + 0x1c);
    uint64_t samples = data + u32(&w, channel + 4), adpcm = channel + u32(&w, channel + 12);
    int16_t head[19];   // 16 coefficients, the first frame's byte, the two samples before the first
    if (w.bad || !frames || frames > FRAMES_MAX || frames * sizeof *out->pcm > room || rate < 8000 || rate > 48000 || adpcm + sizeof head > w.n ||
        samples > w.n || ((uint64_t)frames + 13) / 14 * 8 > w.n - samples + 7)
        return 0;
    memcpy(head, w.b + adpcm, sizeof head);
    uint64_t whole = ((uint64_t)frames + 13) / 14 * 8;
    uint8_t *d = calloc(1, whole);   // the last frame may be stored short
    out->pcm = malloc(frames * sizeof *out->pcm);
    if (d && out->pcm) {
        memcpy(d, w.b + samples, whole < w.n - samples ? whole : w.n - samples);
        decode(d, head, head[17], head[18], out->pcm, frames);
        out->frames = frames, out->rate = (int)rate;
    }
    free(d);
    return out->frames != 0;
}

// Sound i of the archive: its first note's wave.
static int read_sound(Sar *s, uint32_t i, uint64_t room, PadSound *out) {
    Piece *t = &s->info;
    uint64_t at = entry(t, s->sounds, i);
    uint32_t index = u32(t, at + u32(t, at + 0x10));
    Piece *wsd = t->bad ? NULL : inside(s, u32(t, at) & 0xffffff, "FWSD");
    if (!wsd) return 0;
    uint64_t info = section(wsd, 0x6800), waves = info + u32(wsd, info + 4), datas = info + u32(wsd, info + 12);
    uint64_t data = entry(wsd, datas, index), notes = data + u32(wsd, data + 0x14), note = entry(wsd, notes, 0);
    uint64_t wave = waves + 4 + 8 * (uint64_t)u32(wsd, note);   // {wave archive's id, the wave's place in it}
    uint32_t archive = u32(wsd, wave) & 0xffffff, place = u32(wsd, wave + 4);
    if (wsd->bad) return 0;
    uint64_t record = entry(t, s->archives, archive);
    Piece *war = t->bad ? NULL : inside(s, u32(t, record) & 0xffffff, "FWAR");
    if (!war) return 0;
    uint64_t list = section(war, 0x6800), body = section(war, 0x6801), w = list + 4 + 12 * (uint64_t)place;
    if (place >= u32(war, list)) return 0;
    uint64_t off = body + u32(war, w + 4), size = u32(war, w + 8);
    return !war->bad && read_wave(war, off, size, room, out);
}

int pad_sounds_read(const PadSoundFile *f, PadSounds *out, char *why, int cap) {
    *out = (PadSounds){0};
    Sar s;
    int left_out = 0;
    if (!open_sar(&s, f)) {
        snprintf(why, (size_t)cap, "not a sound archive this version knows");
        return close_sar(&s), 0;
    }
    uint32_t n = u32(&s.info, s.sounds), most = sound_group_count();   // the numbers past it have no group
    uint64_t room = BYTES_MAX;
    if (n > most) n = most;
    out->s = calloc(PAD_SOUNDS_MAX, sizeof *out->s);
    for (uint32_t i = 0; out->s && i < n && out->n < PAD_SOUNDS_MAX; i++) {
        if (sound_group_of(1u << 24 | i) != SOUND_BALL) continue;
        s.info.bad = 0;
        uint32_t player = u32(&s.info, entry(&s.info, s.sounds, i) + 4) & 0xffffff;
        if (s.info.bad || sound_group_hits(player) == SOUND_NO_HIT) continue;
        PadSound one = {.number = i, .fever = sound_group_hits(player) == SOUND_FEVER_HIT};
        if (read_sound(&s, i, room, &one)) out->s[out->n++] = one, room -= one.frames * sizeof *one.pcm;
        else free(one.pcm), left_out++;
    }
    close_sar(&s);
    snprintf(why, (size_t)cap, "%d hit sounds, %d left out", out->n, left_out);
    if (out->n) return 1;
    pad_sounds_free(out);
    return 0;
}

void pad_sounds_free(PadSounds *s) {
    for (int i = 0; i < s->n; i++) free(s->s[i].pcm);
    free(s->s);
    *s = (PadSounds){0};
}

// ---- the run's
static struct {
    PadSoundFile f;
    PadSounds sounds;   // the loading thread's until state is 1, then never written
    int asked, state;   // atomic
} g;

static void load(void *arg) {
    (void)arg;
    plat_thread_background();
    char why[96];
    uint64_t t0 = plat_now_ns(), bytes = 0;
    int ok = pad_sounds_read(&g.f, &g.sounds, why, sizeof why);
    for (int i = 0; i < g.sounds.n; i++) bytes += g.sounds.s[i].frames * sizeof *g.sounds.s[i].pcm;
    if (ok) rt_log("audio: the controller's speaker: %s, %.1f MB, %.0f ms", why, (double)bytes / 1e6,
                   (double)(plat_now_ns() - t0) / 1e6);
    else rt_say("audio: the controller's speaker stays without the game's sounds: %s", why);
    __atomic_store_n(&g.state, ok ? 1 : -1, __ATOMIC_RELEASE);
}

void pad_sounds_load(const PadSoundFile *f) {
    if (__atomic_exchange_n(&g.asked, 1, __ATOMIC_ACQ_REL)) return;
    g.f = *f;
    PlatThread *t = plat_thread_start(load, NULL, 256 << 10, "pad sounds");
    if (t) plat_thread_detach(t);
    else __atomic_store_n(&g.state, -1, __ATOMIC_RELEASE);
}
int pad_sounds_state(void) { return __atomic_load_n(&g.state, __ATOMIC_ACQUIRE); }

const PadSound *pad_sounds_find(uint32_t number) {
    if (pad_sounds_state() <= 0) return NULL;
    for (int i = 0; i < g.sounds.n; i++)
        if (g.sounds.s[i].number == number) return &g.sounds.s[i];
    return NULL;
}
