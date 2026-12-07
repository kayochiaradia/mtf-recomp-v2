// A PNG writer for screenshots. doc: docs/dev/reference/vk-present.md#screenshots
//
// The picture is kept exactly: 8-bit RGB, filter 0 on every row, the zlib stream made of stored deflate blocks (no
// compression: a 1920x1080 picture is 6 MiB, written in a few milliseconds). PNG (ISO/IEC 15948), zlib (RFC 1950)
// and deflate (RFC 1951) define the format; the code is written from them.
#include "png.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t g_crc[256];

static void crc_init(void) {
    for (uint32_t n = 0; n < 256; n++) {
        uint32_t c = n;
        for (int k = 0; k < 8; k++) c = c & 1 ? 0xedb88320u ^ (c >> 1) : c >> 1;
        g_crc[n] = c;
    }
}

static uint32_t crc(uint32_t c, const uint8_t *p, uint64_t n) {
    for (uint64_t i = 0; i < n; i++) c = g_crc[(c ^ p[i]) & 0xff] ^ (c >> 8);
    return c;
}

static void be32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24), p[1] = (uint8_t)(v >> 16), p[2] = (uint8_t)(v >> 8), p[3] = (uint8_t)v; }

static int chunk(FILE *f, const char *type, const uint8_t *data, uint32_t n) {
    uint8_t h[8];
    be32(h, n), memcpy(h + 4, type, 4);
    uint32_t c = crc(0xffffffffu, (const uint8_t *)type, 4);
    c = crc(c, data, n) ^ 0xffffffffu;
    uint8_t t[4];
    be32(t, c);
    return fwrite(h, 1, 8, f) == 8 && (!n || fwrite(data, 1, n, f) == n) && fwrite(t, 1, 4, f) == 4;
}

int png_write_rgb(const char *path, const uint8_t *rgb, uint32_t w, uint32_t h, uint64_t row_bytes) {
    if (!g_crc[1]) crc_init();
    uint64_t line = 1 + (uint64_t)w * 3, raw = line * h;
    uint64_t blocks = (raw + 65534) / 65535;
    uint64_t z = 2 + raw + blocks * 5 + 4;
    if (z > 0x7fffffffu) return 0;
    uint8_t *data = malloc(z), *p = data;
    if (!data) return 0;
    *p++ = 0x78, *p++ = 0x01;   // zlib: deflate, 32 KiB window, no dictionary
    uint32_t a = 1, b = 0;      // Adler-32 of the raw rows
    uint64_t left = raw, y = 0, x = 0;   // position in the raw stream: row y, byte x of the line
    while (left) {
        uint32_t n = left > 65535 ? 65535 : (uint32_t)left;
        left -= n;
        *p++ = left ? 0 : 1;   // BFINAL, BTYPE 00
        *p++ = (uint8_t)n, *p++ = (uint8_t)(n >> 8), *p++ = (uint8_t)~n, *p++ = (uint8_t)(~n >> 8);
        for (uint32_t i = 0; i < n; i++) {
            uint8_t v = x ? rgb[y * row_bytes + x - 1] : 0;   // filter type 0 before each row
            *p++ = v;
            a = (a + v) % 65521, b = (b + a) % 65521;
            if (++x == line) x = 0, y++;
        }
    }
    be32(p, b << 16 | a), p += 4;
    FILE *f = fopen(path, "wb");
    if (!f) return free(data), 0;
    static const uint8_t SIG[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    uint8_t ihdr[13];
    be32(ihdr, w), be32(ihdr + 4, h);
    ihdr[8] = 8, ihdr[9] = 2, ihdr[10] = 0, ihdr[11] = 0, ihdr[12] = 0;   // 8-bit RGB, deflate, filter 0, no interlace
    int ok = fwrite(SIG, 1, 8, f) == 8 && chunk(f, "IHDR", ihdr, 13) && chunk(f, "IDAT", data, (uint32_t)(p - data)) &&
             chunk(f, "IEND", NULL, 0);
    ok &= fclose(f) == 0;
    free(data);
    return ok;
}
