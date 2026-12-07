// The built-in fonts' shared memory (see pl_fonts.h). Every type holds the same stand-in font: the console has six
// (standard, Chinese simplified and its extension, Chinese traditional, Korean, the Nintendo extension with the
// button icons), which a host font does not replace glyph for glyph. doc: docs/dev/reference/fonts.md
#include "pl_fonts.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/log.h"
#include "dispatch.h"
#include "memory/mem.h"
#include "platform/platform.h"

// The font engine's decoder (nn::fontll::ScalableFontEngineHelper::Decode) skips a font whose first word is the
// "already decoded" marker; the second is the size XOR the obfuscation key, big-endian (nxnative,
// docs/reference/services.md "Shared font address"). The game reads the font at the offset pl:u gives, past this.
enum { HEADER = 8, DECODED_MARKER = 0x7f9a0218u, SIZE_KEY = 0x49621806u, PAGE = 0x1000 };

static struct {
    PlatMutex lock;
    KObject *shm;
    uint32_t size;
    PlFont font;
} g = {PLAT_MUTEX_INIT, NULL, 0, {0, 0}};

void pl_font_header(uint8_t out[8], uint32_t size) {
    const uint32_t w[2] = {DECODED_MARKER, size ^ SIZE_KEY};
    for (int i = 0; i < 2; i++)
        for (int b = 0; b < 4; b++) out[i * 4 + b] = (uint8_t)(w[i] >> (24 - 8 * b));
}

// An sfnt font: TrueType (0x00010000 or "true") or OpenType ("OTTO"). A collection (.ttc) is not one.
static int is_sfnt(const uint8_t *p, uint64_t n) {
    if (n < 12) return 0;
    uint32_t tag = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
    return tag == 0x00010000u || tag == 0x74727565u || tag == 0x4f54544fu;
}

static void make_locked(void) {
    if (g.shm) return;
    char path[1024];
    const char *want = cfg_str("shared-font");
    if (want && *want) snprintf(path, sizeof path, "%s", want);
    else if (!plat_system_font(path, sizeof path))
        rt_fatal("pl: no font for the built-in fonts: the system has none where this host looks; set --shared-font "
                 "to a TrueType or OpenType file (docs/user/fonts.md)");
    uint64_t n = 0;
    uint8_t *font = plat_file_read(path, &n);
    if (!font) rt_fatal("pl: the built-in fonts' stand-in %s cannot be read (docs/user/fonts.md)", path);
    if (!is_sfnt(font, n) || n > 64u << 20)
        rt_fatal("pl: %s is not a TrueType or OpenType font of at most 64 MiB (a collection, .ttc, is not one)", path);
    uint32_t total = (uint32_t)((HEADER + n + PAGE - 1) & ~(uint64_t)(PAGE - 1));
    uint8_t *img = calloc(1, total);
    if (!img) rt_fatal("pl: out of memory for the built-in fonts (%u bytes)", total);
    pl_font_header(img, (uint32_t)n);
    memcpy(img + HEADER, font, n);
    free(font);
    g.shm = kern_shmem_new(total, MEM_PERM_R);
    kern_shmem_write(g.shm, 0, img, total);
    free(img);
    g.size = total;
    g.font = (PlFont){HEADER, (uint32_t)n};
    rt_log("pl: the built-in fonts: every type stands in as %s (%llu bytes; shared memory %#x bytes)", path,
           (unsigned long long)n, total);
}

KObject *pl_fonts_shmem(uint32_t *size) {
    plat_mutex_lock(&g.lock);
    make_locked();
    KObject *o = g.shm;
    *size = g.size;
    plat_mutex_unlock(&g.lock);
    return o;
}

int pl_font(int type, PlFont *out) {
    if (type < 0 || type >= PL_FONT_TYPES) return 0;
    plat_mutex_lock(&g.lock);
    make_locked();
    *out = g.font;
    plat_mutex_unlock(&g.lock);
    return 1;
}
