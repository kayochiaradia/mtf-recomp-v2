// When one of the game's sounds starts: told apart from the calls that work out the volume of every sound playing,
// once a step of the game. doc: docs/dev/reference/audio.md#when-a-sound-starts
#pragma once
#include <stdint.h>

typedef struct {
    uint32_t number;    // the sound's index in the game's sound archive
    uint64_t ns;        // plat_now_ns
} SoundStart;

// A sound's volume is being worked out (sound_group_gain_bits): the game's object of the playing sound, its id, and
// its serial, the count of sounds the game gives each one as it starts.
void sound_start_seen(uint64_t object, uint32_t id, uint32_t serial);
// Starts of the ball group's sounds are kept for sound_start_next only while someone wants them; turning it on drops
// what was kept before.
void sound_start_want(int on);
int sound_start_next(SoundStart *out);   // oldest first, 0: none; one thread
void sound_start_report(void);           // the end of the run: the diagnostic's file written out
void sound_start_seen_at(uint64_t now_ns, uint64_t object, uint32_t id, uint32_t serial);   // the self-tests' own clock
