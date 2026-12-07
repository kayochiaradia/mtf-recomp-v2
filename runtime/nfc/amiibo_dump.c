// An amiibo dump's clear parts. doc: docs/dev/reference/amiibo.md#the-dump
//
// Layout (NXP's NTAG215 data sheet for the pages, and the open amiibo tools' notes for the model block):
//   page 0  UID0 UID1 UID2 BCC0      BCC0 = 0x88 ^ UID0 ^ UID1 ^ UID2 (ISO 14443-3 cascade level 1)
//   page 1  UID3 UID4 UID5 UID6
//   page 2  BCC1 internal lock0 lock1     BCC1 = UID3 ^ UID4 ^ UID5 ^ UID6
//   page 3  capability container (an amiibo's is F1 10 FF EE)
//   page 21..22 (bytes 0x54..0x5B) the model block: character (2), variant, figure type, model number (2), series, 02
// A 532-byte dump stops before the password and acknowledge pages, a 572-byte one adds the tag's 32-byte signature.
#include "amiibo_dump.h"

#include <stdio.h>
#include <string.h>

#include "base/log.h"

static void fail(char *why, size_t cap, const char *msg, unsigned a, unsigned b) {
    if (why && cap) snprintf(why, cap, msg, a, b);
}

int amiibo_parse(const uint8_t *d, size_t size, AmiiboTag *out, char *why, size_t why_cap) {
    if (size != 532 && size != 540 && size != 572) {
        fail(why, why_cap, "a dump is 532, 540 or 572 bytes (an NTAG215 tag's pages), this one is %u bytes",
             (unsigned)size, 0);
        return 0;
    }
    uint8_t bcc0 = 0x88 ^ d[0] ^ d[1] ^ d[2], bcc1 = d[4] ^ d[5] ^ d[6] ^ d[7];
    if (d[3] != bcc0 || d[8] != bcc1) {
        fail(why, why_cap, "the UID's check bytes do not match (page 0 has %02x, page 2 has %02x): not an NTAG215 dump",
             d[3], d[8]);
        return 0;
    }
    memset(out, 0, sizeof *out);
    memcpy(out->uid, d, 3);
    memcpy(out->uid + 3, d + 4, 4);
    memcpy(out->model_raw, d + 0x54, 8);
    out->model.character = (uint16_t)(d[0x54] << 8 | d[0x55]);
    out->model.variant = d[0x56];
    out->model.figure_type = d[0x57];
    out->model.number = (uint16_t)(d[0x58] << 8 | d[0x59]);
    out->model.series = d[0x5a];
    if (d[0x0c] != 0xf1 || d[0x0d] != 0x10 || d[0x0e] != 0xff || d[0x0f] != 0xee)
        rt_log("amiibo: the capability container is %02x %02x %02x %02x, not the usual F1 10 FF EE; the dump is used as is",
               d[0x0c], d[0x0d], d[0x0e], d[0x0f]);
    if (d[0x5b] != 0x02) rt_log("amiibo: the model block ends with %02x, not the usual 02; the dump is used as is", d[0x5b]);
    return 1;
}

void amiibo_uid_hex(const uint8_t uid[AMIIBO_UID_LEN], char out[AMIIBO_UID_LEN * 2 + 1]) {
    for (int i = 0; i < AMIIBO_UID_LEN; i++) snprintf(out + 2 * i, 3, "%02x", uid[i]);
}
