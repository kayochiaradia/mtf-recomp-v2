// The volume of the game's sounds by group (music, ball and racket, ...), applied where the game works out each
// sound's volume. doc: docs/dev/reference/audio.md#sound-groups
#pragma once
#include <stdint.h>

typedef enum { SOUND_MUSIC, SOUND_BALL, SOUND_EFFECTS, SOUND_VOICES, SOUND_UMPIRE, SOUND_CROWD, SOUND_GROUPS } SoundGroup;

void sound_group_settings(void);   // the settings read, and followed while the game runs
// The group of a sound by its number (nn::atk's sound id: the kind of item in the top 8 bits, 1 a sound, then its
// index). A number that is no sound of the archive's is an effect.
SoundGroup sound_group_of(uint32_t id);
// The volume the game read for a sound (a float's bits) times the group's gain: called by the game's generated code
// (recomp/versions.py SOUND_GAIN_SITES), any thread.
uint32_t sound_group_gain_bits(uint32_t volume, uint32_t id);
