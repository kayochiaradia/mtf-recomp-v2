// See ldn_key.h. doc: docs/dev/reference/network.md#the-rooms-passphrase
#include "ldn_key.h"

#include <string.h>

#include "base/sha256.h"

void ldn_key(uint8_t out[LDN_KEY], const uint8_t security[LDN_SECURITY], const uint8_t session[16], uint64_t token) {
    uint16_t n;
    memcpy(&n, security + 2, 2);
    if (n > LDN_SECURITY - 4) n = LDN_SECURITY - 4;
    Sha256 s;
    sha256_init(&s);
    sha256_update(&s, "mtf ldn join", 12);
    sha256_update(&s, session, 16);
    sha256_update(&s, &token, sizeof token);
    sha256_update(&s, &n, sizeof n);
    sha256_update(&s, security + 4, n);
    sha256_final(&s, out);
}
