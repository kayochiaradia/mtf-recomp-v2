// What the game itself sends to the controllers' actuators: the counts of the exit report and, asked for, a log of each
// value. Before anything of ours joins it (hit_vibration.h). Called under npad.c's lock.
// doc: docs/dev/reference/input.md#vibration
#pragma once
#include "pad.h"

void vibration_note(int npad, int side, const PadVibration *v);   // a value of the game's that reached a controller
void vibration_note_report(void);                                 // the end of the run
