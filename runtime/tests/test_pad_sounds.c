// The game's hit sounds for the controller's speaker: when a sound starts, and the hits read from a made-up sound
// archive. doc: docs/dev/reference/audio.md#self-tests
#include <stdlib.h>
#include <string.h>

#include "audio/pad_sounds.h"
#include "audio/sound_start.h"
#include "selftest.h"

#define MS 1000000ull
#define STEP 16666667ull   // a step of the game: each sound playing is seen once in it
enum { HIT = 0x01000000 | 5590, OTHER_HIT = 0x01000000 | 5591, MUSIC = 0x01000000 };

static void t_starts(Cpu *c) {
    (void)c;
    SoundStart s;
    uint64_t t = 1000 * MS;
    sound_start_want(1);
    while (sound_start_next(&s)) {}
    for (int k = 0; k < 40; k++) sound_start_seen_at(t += STEP, 0x1000, HIT, 7);   // at every step: one start
    CHECK(sound_start_next(&s) && s.number == 5590 && s.ns == 1000 * MS + STEP && !sound_start_next(&s));
    sound_start_seen_at(t += 400 * MS, 0x1000, HIT, 7);    // a step that took long, or a pause: the same sound goes on
    CHECK(!sound_start_next(&s));
    sound_start_seen_at(t += STEP, 0x2000, HIT, 8);        // the same sound again, over the first
    sound_start_seen_at(t, 0x1000, OTHER_HIT, 9);          // the first one's object used again at once
    sound_start_seen_at(t, 0x3000, MUSIC, 10);             // not the ball's
    CHECK(sound_start_next(&s) && s.number == 5590 && sound_start_next(&s) && s.number == 5591);
    CHECK(!sound_start_next(&s));
    sound_start_seen_at(t += STEP, 0x2000, HIT, 11);       // the same object and number on the next step: a new start
    CHECK(sound_start_next(&s) && s.ns == t && !sound_start_next(&s));
    for (int k = 0; k < 100; k++) sound_start_seen_at(t += STEP, 0x9000 + (uint64_t)k * 16, HIT, 20);   // nobody reads
    int n = 0;
    while (sound_start_next(&s)) n++;
    CHECK_EQ(n, 32);
    sound_start_want(0);
    sound_start_seen_at(t += STEP, 0x2000, HIT, 30);
    CHECK(!sound_start_next(&s));
}

// ---- an archive with two hits: 5590 the ordinary hits', 5591 a Fever Racket's; 5592 a bounce and 5593 a hit whose
// file lies elsewhere
#define SOUNDS_N 5634
static uint8_t g_b[0x80000];
static uint32_t g_at, g_size, g_sound[4], g_sounds, g_frames = 20;   // g_frames: of the first wave
static void w16(uint32_t at, uint32_t v) { memcpy(g_b + at, &v, 2); }
static void w32(uint32_t at, uint32_t v) { memcpy(g_b + at, &v, 4); }
static uint32_t room(uint32_t n) { uint32_t at = g_at; g_at += (n + 3) & ~3u; return at; }
static void tag(uint32_t at, const char *s) { memcpy(g_b + at, s, 4); }
static void ref(uint32_t at, uint32_t type, uint32_t off) { w16(at, type), w32(at + 4, off); }
static uint32_t head(const char *magic, int sections) {
    uint32_t at = room(0x40);
    tag(at, magic), w16(at + 4, 0xfeff), w16(at + 0x10, (uint32_t)sections);
    return at;
}
static void in_head(uint32_t head_at, int i, uint32_t type, uint32_t at, uint32_t size) {
    w16(head_at + 0x14 + 12 * (uint32_t)i, type), w32(head_at + 0x18 + 12 * (uint32_t)i, at),
        w32(head_at + 0x1c + 12 * (uint32_t)i, size);
}

// A wave of 20 samples at this rate: 1, 2, .. in units of 256, then each the one before plus its nibble.
static uint32_t wave(uint32_t rate) {
    uint32_t frames = rate == 48000 ? g_frames : 20, bytes = (frames + 13) / 14 * 8;
    uint32_t w = head("FWAV", 2), info = room(0xa0), data = room(8 + bytes);
    in_head(w, 0, 0x7000, info - w, 0xa0), in_head(w, 1, 0x7001, data - w, 8 + bytes);
    info += 8;
    w16(info, 2), w32(info + 4, rate), w32(info + 12, frames), w32(info + 0x14, 1), ref(info + 0x18, 0x7100, 0x10);
    uint32_t ch = info + 0x24;                     // where the reference (from the channels' count) leads
    ref(ch, 0x1f00, 0), ref(ch + 8, 0x300, 0x18), w16(ch + 0x18 + 4, 2048);   // predictor 1: the sample before
    static const uint8_t FRAMES[16] = {0x08, 0x12, 0x34, 0x56, 0x7f, 0xed, 0xcb, 0xa9, 0x18, 0x11, 0x1f, 0xff};
    memcpy(g_b + data + 8, FRAMES, sizeof FRAMES);
    return w;
}

static uint32_t wave_archive(uint32_t *size) {
    uint32_t a = head("FWAR", 2), list = room(8 + 4 + 24), body, w[2], end[2];
    body = room(8);
    w[0] = wave(48000), end[0] = g_at, w[1] = wave(28000), end[1] = g_at;
    in_head(a, 0, 0x6800, list - a, 36), in_head(a, 1, 0x6801, body - a, g_at - body);
    w32(list + 8, 2);
    for (uint32_t i = 0; i < 2; i++)
        ref(list + 12 + 12 * i, 0x1f00, w[i] - body - 8), w32(list + 12 + 12 * i + 8, end[i] - w[i]);
    *size = g_at - a;
    return a;
}

static uint32_t wave_sounds(uint32_t *size) {
    uint32_t f = head("FWSD", 1), info = room(0x100);
    in_head(f, 0, 0x6800, info - f, 0x100);
    info += 8;
    ref(info, 0x100, 0x10), ref(info + 8, 0x101, 0x30);
    w32(info + 0x10, 2), w32(info + 0x14, 0x05000000), w32(info + 0x18, 0), w32(info + 0x1c, 0x05000000),
        w32(info + 0x20, 1);
    uint32_t datas = info + 0x30;
    w32(datas, 2);
    for (uint32_t i = 0; i < 2; i++) {
        uint32_t data = 0x20 + 0x40 * i, notes = datas + data + 0x20;
        ref(datas + 4 + 8 * i, 0x4900, data), w32(datas + data + 0x14, 0x20);
        w32(notes, 1), ref(notes + 4, 0x4901, 0x10), w32(notes + 0x10, i);
    }
    *size = g_at - f;
    return f;
}

static void archive_new(void) {
    memset(g_b, 0, sizeof g_b), g_at = 0;
    uint32_t h = head("FSAR", 2), info = room(8), top = room(0x40), sounds = room(4 + 8 * SOUNDS_N);
    ref(top, 0x2100, sounds - top), w32(sounds, SOUNDS_N), g_sounds = sounds;
    static const uint32_t PLAYERS[4] = {6, 9, 7, 6}, FILES[4] = {0, 0, 0, 2};
    for (uint32_t i = 0; i < 4; i++) {
        uint32_t s = g_sound[i] = room(0x18);
        ref(sounds + 4 + 8 * (5590 + i), 0x2200, s - sounds);
        w32(s, 0x06000000 | FILES[i]), w32(s + 4, 0x04000000 | PLAYERS[i]), w32(s + 0x10, 0x14), w32(s + 0x14, i & 1);
    }
    uint32_t files = room(4 + 24), archives = room(4 + 8), record = room(4);
    ref(top + 8, 0x2106, files - top), ref(top + 16, 0x2103, archives - top);
    w32(archives, 1), ref(archives + 4, 0x2207, record - archives), w32(record, 0x06000001);
    uint32_t inside[3];
    w32(files, 3);
    for (uint32_t i = 0; i < 3; i++)
        inside[i] = room(0x18), ref(files + 4 + 8 * i, 0x220a, inside[i] - files),
        ref(inside[i], i == 2 ? 0x220d : 0x220c, 8);
    uint32_t info_end = g_at, file = room(8), size;
    tag(info, "INFO"), w32(info + 4, info_end - info), in_head(h, 0, 0x2001, info, info_end - info);
    uint32_t at = wave_sounds(&size);
    ref(inside[0] + 8, 0x1f00, at - file - 8), w32(inside[0] + 16, size);
    at = wave_archive(&size);
    ref(inside[1] + 8, 0x1f00, at - file - 8), w32(inside[1] + 16, size);
    tag(file, "FILE"), w32(file + 4, g_at - file), in_head(h, 1, 0x2002, file, g_at - file);
    g_size = g_at;
}
static int rd(uint64_t off, void *dst, uint64_t n) {
    if (off > g_size || n > g_size - off) return 0;
    memcpy(dst, g_b + off, n);
    return 1;
}

static void t_read(Cpu *c) {
    (void)c;
    PadSounds s;
    char why[96];
    archive_new();
    PadSoundFile f = {g_size, rd};
    CHECK(pad_sounds_read(&f, &s, why, sizeof why) && s.n == 2);
    CHECK(!strcmp(why, "2 hit sounds, 1 left out"));
    if (s.n == 2) {
        CHECK(s.s[0].number == 5590 && !s.s[0].fever && s.s[0].rate == 48000 && s.s[0].frames == 20);
        CHECK(s.s[1].number == 5591 && s.s[1].fever && s.s[1].rate == 28000);
        static const int WANT[20] = {1, 2, 3, 4, 5, 6, 7, -1, -2, -3, -4, -5, -6, -7, -6, -5, -4, -5, -6, -7};
        for (int i = 0; i < 20; i++) CHECK_EQ(s.s[0].pcm[i], WANT[i] * 256);
    }
    pad_sounds_free(&s);
    // a sound whose place in the wave sound file does not exist does not spoil the next one of the same file
    archive_new(), w32(g_sound[0] + 0x14, 9);
    CHECK(pad_sounds_read(&f, &s, why, sizeof why) && s.n == 1 && !strcmp(why, "1 hit sounds, 2 left out"));
    if (s.n == 1) CHECK_EQ(s.s[0].number, 5591);
    pad_sounds_free(&s);
    // a table that says it has more sounds than the game: only the game's numbers are looked at
    archive_new(), w32(g_sounds, 0xffffffff);
    CHECK(pad_sounds_read(&f, &s, why, sizeof why) && s.n == 2);
    pad_sounds_free(&s);
    // more sound than the memory it may take: 44 of 10 s, 0.96 MB each, and the rest left out
    g_frames = 480000, archive_new(), g_frames = 20;
    for (uint32_t i = 0; i < 44; i++) ref(g_sounds + 4 + 8 * (5590 + i), 0x2200, g_sound[0] - g_sounds);
    f.size = g_size;
    CHECK(pad_sounds_read(&f, &s, why, sizeof why) && s.n == 34 && !strcmp(why, "34 hit sounds, 10 left out"));
    pad_sounds_free(&s);
    archive_new(), f.size = g_size;
    // cut short at any point, or damaged anywhere: refused or read, never outside it
    for (uint32_t cut = 0; cut < g_size; cut += 97) {
        PadSoundFile part = {cut, rd};
        pad_sounds_read(&part, &s, why, sizeof why), pad_sounds_free(&s);
    }
    uint32_t seed = 1;
    for (int k = 0; k < 400; k++) {
        archive_new();
        for (int i = 0; i < 6; i++) {
            seed = seed * 1103515245 + 12345;
            uint32_t at = i & 1 ? seed >> 8 & 0x7f : (g_size - 1 - (seed >> 8) % 0x600);   // the head, or the files
            g_b[at] = (uint8_t)(seed >> 3);
        }
        pad_sounds_read(&f, &s, why, sizeof why), pad_sounds_free(&s);
    }
    archive_new(), tag(0, "BARS");
    CHECK(!pad_sounds_read(&f, &s, why, sizeof why) && !s.n && strstr(why, "not a sound archive"));
}

const SelfTest st_pad_sounds[] = {
    {"audio-sound-starts", NULL, t_starts},
    {"audio-hit-sounds", NULL, t_read},
    {NULL, NULL, NULL},
};
