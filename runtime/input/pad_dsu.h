// Motion from another program or device, for a controller without a gyro of its own: a client of the DSU protocol
// (Cemuhook's), which DS4Windows, BetterJoy, SteamGyroDSU and phone apps serve over UDP. Only motion is read; buttons
// and sticks stay the controller's. doc: docs/dev/reference/input.md#motion-from-a-dsu-server
#pragma once
#include <stdint.h>

#include "pad.h"

enum { DSU_SLOTS = 4, DSU_REQUEST_SIZE = 28, DSU_PAD_SIZE = 100 };

void dsu_settings(void);   // dsu-motion and dsu-server: read, checked and followed while the game runs
void dsu_stop(void);       // ends the client's thread
int dsu_on(void);          // the setting is on, whether or not a server answers
// The newest reading of the server's slot (player N's is N - 1); 0 when it is off, or older than 200 ms.
int dsu_motion(int slot, PadMotion *out);

// The protocol, for the client and the self-tests' server.
void dsu_request(uint8_t out[DSU_REQUEST_SIZE], uint32_t id);   // every slot's data, for a few seconds
void dsu_seal(uint8_t *packet, int n);                          // writes its CRC
int dsu_read(const uint8_t *packet, int n, int *slot, PadMotion *out);   // 0: not a whole, sound reading
// "address" or "address:port" (26760), a numeric IPv4 address or localhost. 0 when it is neither.
int dsu_server(const char *text, uint8_t ip[4], uint8_t port[2]);
