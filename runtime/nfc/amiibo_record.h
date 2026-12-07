// What the runtime remembers of one amiibo: the parts of a figure that the console keeps encrypted on the tag (owner
// settings, write counter, application area). They are the runtime's own, in <save-dir>/amiibo/<uid>.rec, so no key
// is needed. doc: docs/dev/reference/amiibo.md#the-record
#pragma once
#include <stdint.h>

#include "amiibo_dump.h"

#define AMIIBO_AREA_SIZE 0xd8      // the application area's fixed size
#define AMIIBO_NAME_SIZE 0x29      // nn::nfp::RegisterInfo's amiibo name: UTF-8, NUL-terminated
#define AMIIBO_MII_SIZE 0x58       // nn::mii::CharInfo

typedef struct { uint16_t year; uint8_t month, day; } AmiiboDate;   // nn::nfp::Date

typedef struct {
    uint8_t uid[AMIIBO_UID_LEN];
    uint8_t registered;             // owner settings exist (the console's amiibo settings applet made them)
    uint8_t font_region;
    char nickname[AMIIBO_NAME_SIZE];
    uint8_t mii[AMIIBO_MII_SIZE];
    AmiiboDate first_write, last_write;
    uint16_t write_counter;
    uint8_t has_area;
    uint32_t access_id;
    uint8_t area[AMIIBO_AREA_SIZE];
} AmiiboRecord;

// Where the records live: <save-dir>/amiibo. Returns 1 and *rec for a figure seen before; 0 and a blank record
// (unregistered, no application area; nothing written yet) for a new one; -1 when its file is damaged (nothing
// is changed on disk) or cannot be read.
int amiibo_record_load(const uint8_t uid[AMIIBO_UID_LEN], AmiiboRecord *rec);
// Writes the record whole, as one step (a crash leaves the old file or the new one). 1 on success.
int amiibo_record_save(const AmiiboRecord *rec);
// Makes the record registered: the nickname (cut at a character boundary to fit), the owner Mii built from the
// nickname and the UID (the console's Mii database is not here: input.md and amiibo.md#the-owner-mii) and today's
// date as the first write.
void amiibo_record_register(AmiiboRecord *rec, const char *nickname);
AmiiboDate amiibo_today(void);
