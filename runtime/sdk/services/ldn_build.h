// Which build of this project the other PC of a Local Play room runs. The match is a lockstep: two builds that differ
// can play it apart from each other, so a room takes one build only.
// doc: docs/dev/reference/network.md#the-build-check
#pragma once
#include <stdint.h>

enum { LDN_BUILD_TAG = 16, LDN_BUILD_TEXT = 13 };

// Writes this PC's tag into bytes of a packet that the console's format leaves unused.
void ldn_build_stamp(uint8_t tag[LDN_BUILD_TAG]);
// Reads the tag a PC sent and clears it, so the game never sees it. The version comes out as text; "" when there is
// none (a build from before the check) or it is not one.
void ldn_build_take(uint8_t tag[LDN_BUILD_TAG], char version[LDN_BUILD_TEXT]);
int ldn_build_same(const char *theirs);
// 1 when theirs is the later version.
int ldn_build_later(const char *theirs);
// Tells the player that a room was not joined because of it: hosting, another PC was turned away.
void ldn_build_tell(const char *theirs, int hosting);
