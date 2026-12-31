// The game's own hit sounds on the speaker of the hitter's DualSense: a sound the game starts right around a player's
// hit is that hit's, and is played again, whole, on that player's controller. The television's sound does not change.
// doc: docs/dev/reference/input.md#hits-on-the-controllers-speaker
//
// The sounds come from audio/ and the controller's speaker is RenHDrum's: both behind an interface, given by the
// composition root (runtime/app/speaker.c) and by the gamepads' source (pad_sdl.c).
#pragma once
#include <stdint.h>

#include "pad.h"

typedef struct {
    const int16_t *pcm;                                // mono, kept for the whole run
    uint32_t frames;
    int rate, fever;                                   // fever: a Fever Racket's sound, else an ordinary hit
} SpeakerSound;
typedef struct {
    void (*want)(int on);                              // the sounds are wanted from now on, or no longer
    int (*next)(uint32_t *number, uint64_t *ns);       // the next sound the game started, oldest first; 0: none
    int (*find)(uint32_t number, SpeakerSound *out);   // 0: not a hit's sound, or the sounds are not read yet
} SpeakerSource;
typedef struct {
    void *ctx;
    int (*play)(void *ctx, void *pad, uint32_t voice, const float *pcm, int frames, int rate);   // 0: it cannot now
    const char *(*quiet)(void *ctx);                   // why none can play now (HD Haptics+ is off); NULL: one can
} SpeakerSink;

void pad_speaker_settings(void);                       // the options' copies and appliers (input_settings)
void pad_speaker_source(const SpeakerSource *s);       // before input_start; copied
// The rest on the gamepads thread.
void pad_speaker_start(const SpeakerSink *s);          // copied; without it, or without a source, nothing plays
void pad_speaker_add(PadDevice *d, void *pad);         // a DualSense RenHDrum may play
void pad_speaker_remove(PadDevice *d);
void pad_speaker_round(uint64_t now_ns);               // each round
void pad_speaker_stop(void);
