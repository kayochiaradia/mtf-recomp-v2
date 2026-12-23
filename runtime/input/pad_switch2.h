// Switch 2 controllers (Pro Controller 2, Joy-Con 2) over Bluetooth LE, which SDL does not have: each one, or a left
// and a right Joy-Con 2 together, is a PadDevice. doc: docs/dev/reference/switch2-bluetooth.md
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "platform/plat_ble.h"

// The Bluetooth it runs on: plat_ble.h's functions, or a self-test's radio.
typedef struct {
    int (*open)(uint16_t company, uint8_t own[6], char *why, size_t cap);
    int (*next)(PlatBleEvent *e, uint64_t ns);
    int (*connect)(uint64_t address, const char *const *uuid, int n, unsigned *found);
    int (*listen)(uint64_t address, int characteristic);
    int (*write)(uint64_t address, int characteristic, const uint8_t *d, size_t n);
    int (*describe)(uint64_t address, int characteristic, const char *uuid, const uint8_t *d, size_t n);
    void (*disconnect)(uint64_t address);
    void (*cancel)(void);
    void (*close)(void);
} S2Radio;
extern const S2Radio S2_BLUETOOTH;   // this PC's

void switch2_settings(void);   // the option switch2-bluetooth: read, and followed while the game runs
int switch2_start(const S2Radio *r);
void switch2_stop(void);       // its controllers leave the game, silent, and are disconnected
// The i-th controller connected, as a player option names it and as the menu shows it (either may be NULL); 0: no such.
int switch2_listed(int i, char *id, size_t idcap, char *name, size_t namecap);
