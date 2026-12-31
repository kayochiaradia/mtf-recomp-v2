// The game's own hit sounds, for the speaker of the hitter's controller: read from the player's sound archive while
// the game runs and kept in memory only. doc: docs/dev/reference/audio.md#the-hit-sounds-in-memory
#pragma once
#include <stdint.h>

typedef struct {               // the sound archive, plain (archive_file.h; made up in the self-tests)
    uint64_t size;
    int (*read)(uint64_t off, void *dst, uint64_t n);
} PadSoundFile;

typedef struct {
    uint32_t number;           // the sound's index in the archive
    int fever;                 // one of the Fever Rackets' sounds; else an ordinary hit
    int rate;
    uint32_t frames;
    int16_t *pcm;              // mono
} PadSound;
typedef struct {
    PadSound *s;               // by number
    int n;
} PadSounds;

// Every hit sound of the archive, decoded. 0, with why: it is not an archive this reader knows, or it has none. One
// sound that is stored another way is left out.
int pad_sounds_read(const PadSoundFile *f, PadSounds *out, char *why, int cap);
void pad_sounds_free(PadSounds *s);

// ---- the run's
void pad_sounds_load(const PadSoundFile *f);           // on a thread of its own, once; f->read from any thread
int pad_sounds_state(void);                            // 0: not loaded yet; 1: ready; -1: could not be read
const PadSound *pad_sounds_find(uint32_t number);      // NULL: none, or not ready
