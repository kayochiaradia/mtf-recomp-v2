// An amiibo dump: the NTAG215 tag's memory as the player's own tool saved it. Only what is stored in the clear is
// read here (the UID and the model block); the encrypted parts are never decrypted and no key is asked for.
// doc: docs/dev/reference/amiibo.md#the-dump
#pragma once
#include <stddef.h>
#include <stdint.h>

#define AMIIBO_UID_LEN 7
#define AMIIBO_DUMP_SIZES 3   // 532 (without the password and its acknowledge), 540 (the 135 pages), 572 (and the 32-byte signature)

// The model block (tag bytes 0x54..0x5B), field by field; the game's SDK hands these out as the model info.
typedef struct {
    uint16_t character;   // the game series and character, as the tag stores them (big-endian on the tag)
    uint8_t variant;
    uint8_t figure_type;
    uint16_t number;      // the model number (big-endian on the tag)
    uint8_t series;
} AmiiboModel;

typedef struct {
    uint8_t uid[AMIIBO_UID_LEN];
    AmiiboModel model;
    uint8_t model_raw[8];   // tag bytes 0x54..0x5B untouched
} AmiiboTag;

// Reads a dump. 1 and *out filled; 0 with a sentence in why saying what to fix (size, the UID's check bytes).
// Warnings (a capability container or model terminator that differs from the usual) do not refuse a dump: they go
// to the log.
int amiibo_parse(const uint8_t *data, size_t size, AmiiboTag *out, char *why, size_t why_cap);
void amiibo_uid_hex(const uint8_t uid[AMIIBO_UID_LEN], char out[AMIIBO_UID_LEN * 2 + 1]);
