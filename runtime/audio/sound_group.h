// The volume of the game's sounds by group (music, ball and racket, ...), applied where the game works out each
// sound's volume. doc: docs/dev/reference/audio.md#sound-groups
#pragma once
#include <stdint.h>

typedef enum { SOUND_MUSIC, SOUND_BALL, SOUND_EFFECTS, SOUND_VOICES, SOUND_UMPIRE, SOUND_CROWD, SOUND_GROUPS } SoundGroup;

void sound_group_settings(void);   // the settings read, and followed while the game runs
// The group of a sound by its number (nn::atk's sound id: the kind of item in the top 8 bits, 1 a sound, then its
// index). A number that is no sound of the archive's is an effect.
SoundGroup sound_group_of(uint32_t id);
// What the sounds of one of the archive's sound players are.
typedef enum { SOUND_NO_HIT, SOUND_HIT, SOUND_FEVER_HIT } SoundHits;   // a Fever Racket's own effects at a hit
SoundHits sound_group_hits(uint32_t player);
// The volume the game read for a sound (a float's bits) times the group's gain: called by the game's generated code
// (recomp/versions.py SOUND_GAIN_SITES), any thread. `object` and `serial` are the game's playing sound (sound_start.h).
uint32_t sound_group_gain_bits(uint32_t volume, uint32_t id, uint64_t object, uint32_t serial);
uint32_t sound_group_count(void);   // the sounds of the archive the numbers above are of
