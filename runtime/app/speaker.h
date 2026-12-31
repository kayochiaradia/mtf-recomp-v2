// The controller's speaker joined to the game's sounds: input/ asks (pad_speaker.h), audio/ tells which sound started
// and holds the hits' samples, sdk/fs reads them from the player's copy.
// doc: docs/dev/reference/input.md#hits-on-the-controllers-speaker
#pragma once

void speaker_wire(void);   // before input_start
