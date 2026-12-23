// Bluetooth LE as a central: hears advertisements, connects to a device by its address, writes to its GATT
// characteristics and hears their notifications. Windows: WinRT; Linux: BlueZ over D-Bus. One user at a time.
// doc: docs/dev/reference/switch2-bluetooth.md#the-transport
//
// Threads: plat_ble_next on one thread; connect, listen and describe on another, for one device at a time; write from
// either; disconnect not while one of those three runs for the same device. plat_ble_cancel from any.
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef enum { PLAT_BLE_ADVERT, PLAT_BLE_VALUE, PLAT_BLE_GONE } PlatBleKind;
typedef struct {
    PlatBleKind kind;
    uint64_t address;          // the device's, as a number: AA:BB:CC:DD:EE:FF is 0xAABBCCDDEEFF
    int characteristic;        // a value: whose, as an index into the connection's list
    uint64_t at;               // when it came (plat_now_ns)
    int n;
    uint8_t data[128];         // the manufacturer's data after the company id, or the value
} PlatBleEvent;

// Starts listening for advertisements with this company's manufacturer data. `own`: this PC's address, last byte first.
// 0 and why not: no adapter, Bluetooth off, no LE.
int plat_ble_open(uint16_t company, uint8_t own[6], char *why, size_t cap);
int plat_ble_next(PlatBleEvent *e, uint64_t ns);   // the next event, waiting up to ns; 0: none
// Connects and finds the characteristics (UUIDs as text): bit k of *found is uuid[k]. 0 when there is no connection.
int plat_ble_connect(uint64_t address, const char *const *uuid, int n, unsigned *found);
int plat_ble_listen(uint64_t address, int characteristic);   // its notifications become events
int plat_ble_write(uint64_t address, int characteristic, const uint8_t *d, size_t n);   // without response
// Writes the characteristic's descriptor with this UUID; 0 when it has none or refuses.
int plat_ble_describe(uint64_t address, int characteristic, const char *uuid, const uint8_t *d, size_t n);
void plat_ble_disconnect(uint64_t address);
void plat_ble_cancel(void);   // open, connect, listen and describe return soon, until the close
void plat_ble_close(void);    // every connection ended, also after a failed open; no other call may be running
