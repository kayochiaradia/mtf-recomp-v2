// What a guest shows of a Local Play room's passphrase: the console's radio refuses a station whose passphrase is not
// the room's, and here the host compares. The passphrase itself never leaves the PC.
// doc: docs/dev/reference/network.md#the-rooms-passphrase
#pragma once
#include <stdint.h>

enum { LDN_KEY = 32, LDN_SECURITY = 68 };

// The digest of a SecurityConfig's passphrase (mode, length, 64 bytes) for one join: the room's session and the join's
// token are in it, so one seen on the network opens no other join.
void ldn_key(uint8_t out[LDN_KEY], const uint8_t security[LDN_SECURITY], const uint8_t session[16], uint64_t token);
