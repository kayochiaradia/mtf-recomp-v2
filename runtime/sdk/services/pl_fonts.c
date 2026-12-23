// The built-in fonts' shared memory (see pl_fonts.h): the project's own font for each of the console's six types
// (standard, Chinese simplified and its extension, Chinese traditional, Korean, the Nintendo extension with the button
// icons), each behind the header the console's readers look for. doc: docs/dev/reference/fonts.md
#include "pl_fonts.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/log.h"
#include "dispatch.h"
#include "memory/mem.h"
#include "pl_buttons.h"
#include "platform/platform.h"

// The font engine's decoder (nn::fontll::ScalableFontEngineHelper::Decode) skips a font whose first word is the
// "already decoded" marker; the second is the size XOR the obfuscation key, big-endian (nxnative,
// docs/reference/services.md "Shared font address"). The game reads the font at the offset pl:u gives, past this.
enum { HEADER = 8, DECODED_MARKER = 0x7f9a0218u, SIZE_KEY = 0x49621806u, PAGE = 0x1000, MAX_FONT = 64u << 20 };

// doc: docs/dev/reference/fonts.md#what-we-ship
static const char *const FILES[PL_FONT_TYPES] = {
    "standard.ttf", "chinese-simplified.otf", "chinese-simplified-ext.ttf", "chinese-traditional.otf", "korean.otf",
    "buttons.ttf",
};
static const char *const TYPE_NAMES[PL_FONT_TYPES] = {
    "standard", "Chinese simplified", "Chinese simplified extension", "Chinese traditional", "Korean",
    "Nintendo extension",
};

static struct {
    PlatMutex lock;
    KObject *shm;
    uint32_t size;
    PlFont font[PL_FONT_TYPES];
} g = {PLAT_MUTEX_INIT, NULL, 0, {{0, 0}}};

void pl_font_header(uint8_t out[8], uint32_t size) {
    const uint32_t w[2] = {DECODED_MARKER, size ^ SIZE_KEY};
    for (int i = 0; i < 2; i++)
        for (int b = 0; b < 4; b++) out[i * 4 + b] = (uint8_t)(w[i] >> (24 - 8 * b));
}

const char *pl_font_file(int type) { return type >= 0 && type < PL_FONT_TYPES ? FILES[type] : NULL; }

int pl_font_is_sfnt(const uint8_t *p, uint64_t n) {
    if (n < 12) return 0;
    uint32_t tag = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
    return tag == 0x00010000u || tag == 0x74727565u || tag == 0x4f54544fu;
}

int pl_fonts_parse_override(const char *spec, char path[PL_FONT_TYPES][PL_FONT_PATH], char *why, size_t cap) {
    for (int t = 0; t < PL_FONT_TYPES; t++) path[t][0] = 0;
    if (!spec || !*spec) return 1;
    if (!strcmp(spec, "system")) {
        if (!plat_system_font(path[0], PL_FONT_PATH)) {
            snprintf(why, cap, "the system has no font where this host looks");
            return 0;
        }
        for (int t = 1; t < PL_FONT_TYPES; t++) snprintf(path[t], PL_FONT_PATH, "%s", path[0]);
        return 1;
    }
    // "<digit>=" starts the per-type form; anything else is one file for every type (a Windows path has "C:")
    if (!(spec[0] >= '0' && spec[0] <= '9' && spec[1] == '=')) {
        if (strlen(spec) >= PL_FONT_PATH) return snprintf(why, cap, "the file name is too long"), 0;
        for (int t = 0; t < PL_FONT_TYPES; t++) snprintf(path[t], PL_FONT_PATH, "%s", spec);
        return 1;
    }
    for (const char *p = spec; *p;) {
        const char *end = strchr(p, ';');
        size_t n = end ? (size_t)(end - p) : strlen(p);
        int t = n > 2 && p[0] >= '0' && p[0] <= '5' && p[1] == '=' ? p[0] - '0' : -1;
        if (t < 0 || n - 2 >= PL_FONT_PATH || path[t][0]) {
            snprintf(why, cap, "`%.*s` is not <type 0..5>=<file> (each type once)", (int)n, p);
            for (int k = 0; k < PL_FONT_TYPES; k++) path[k][0] = 0;
            return 0;
        }
        snprintf(path[t], PL_FONT_PATH, "%.*s", (int)(n - 2), p + 2);
        p += n + (end ? 1 : 0);
    }
    return 1;
}

uint8_t *pl_fonts_layout(const uint8_t *const font[PL_FONT_TYPES], const uint32_t size[PL_FONT_TYPES], uint32_t *total,
                         PlFont out[PL_FONT_TYPES]) {
    uint64_t at = 0;
    for (int t = 0; t < PL_FONT_TYPES; t++) {
        int same = -1;
        for (int k = 0; k < t && same < 0; k++)
            if (font[k] == font[t] && size[k] == size[t]) same = k;
        if (same >= 0) {
            out[t] = out[same];
            continue;
        }
        out[t] = (PlFont){(uint32_t)(at + HEADER), size[t]};
        at += HEADER + ((uint64_t)size[t] + 3) / 4 * 4;
    }
    uint64_t whole = (at + PAGE - 1) / PAGE * PAGE;
    uint8_t *img = whole <= UINT32_MAX ? calloc(1, whole) : NULL;
    if (!img) return NULL;
    for (int t = 0; t < PL_FONT_TYPES; t++) {
        uint8_t *dst = img + out[t].offset;
        pl_font_header(dst - HEADER, out[t].size);
        memcpy(dst, font[t], out[t].size);
    }
    *total = (uint32_t)whole;
    return img;
}

// The folder of the project's set: the font-dir option (a checkout's build/fonts by default), else fonts/ beside the
// executable (an installed game). Empty when neither has the standard font. (The settings menu reads the same set:
// runtime/ui/ui_font.c.)
void pl_fonts_dir(char *out, size_t cap) {
    snprintf(out, cap, "%s", cfg_str("font-dir"));
    char probe[PL_FONT_PATH + 64];
    snprintf(probe, sizeof probe, "%s/%s", out, FILES[0]);
    if (*out && plat_file_exists(probe)) return;
    char exe[PL_FONT_PATH];
    if (plat_exe_dir(exe, sizeof exe)) {
        snprintf(out, cap, "%s/fonts", exe);
        snprintf(probe, sizeof probe, "%s/%s", out, FILES[0]);
        if (plat_file_exists(probe)) return;
    }
    out[0] = 0;
}

// The button font again, into the memory the game has mapped (pl_buttons.h PlButtonsWrite).
static int write_buttons(const uint8_t *font, uint32_t size) {
    plat_mutex_lock(&g.lock);
    int made = g.shm != NULL;
    if (made) kern_shmem_write(g.shm, g.font[5].offset, font, size);
    plat_mutex_unlock(&g.lock);
    return made;
}

static void make_locked(void) {
    if (g.shm) return;
    static char path[PL_FONT_TYPES][PL_FONT_PATH];
    char why[256], dir[PL_FONT_PATH] = "";
    if (!pl_fonts_parse_override(cfg_str("shared-font"), path, why, sizeof why))
        rt_fatal("pl: --shared-font \"%s\": %s (docs/user/fonts.md#options)", cfg_str("shared-font"), why);
    int own[PL_FONT_TYPES], from_set = 0;   // own[t]: the type's font is the set's
    for (int t = 0; t < PL_FONT_TYPES; t++) from_set |= own[t] = !path[t][0];
    if (from_set) {
        pl_fonts_dir(dir, sizeof dir);
        if (!dir[0])
            rt_fatal("pl: the project's fonts are in neither %s nor fonts/ beside the executable: build them with `uv run "
                     "python tools/fonts/build_fonts.py` (docs/user/fonts.md)", cfg_str("font-dir"));
    }
    uint8_t *font[PL_FONT_TYPES] = {0};
    uint32_t size[PL_FONT_TYPES] = {0};
    for (int t = 0; t < PL_FONT_TYPES; t++) {
        if (!path[t][0]) snprintf(path[t], PL_FONT_PATH, "%s/%s", dir, FILES[t]);
        for (int k = 0; k < t && !font[t]; k++)   // a file given for several types is read once
            if (!strcmp(path[k], path[t])) font[t] = font[k], size[t] = size[k];
        if (font[t]) continue;
        uint64_t n = 0;
        font[t] = plat_file_read(path[t], &n);
        if (!font[t]) rt_fatal("pl: the %s font %s cannot be read (docs/user/fonts.md)", TYPE_NAMES[t], path[t]);
        if (!pl_font_is_sfnt(font[t], n) || n > MAX_FONT)
            rt_fatal("pl: %s is not a TrueType or OpenType font of at most 64 MiB (a collection, .ttc, is not one)",
                     path[t]);
        size[t] = (uint32_t)n;
    }
    uint32_t total = 0;
    uint8_t *img = pl_fonts_layout((const uint8_t *const *)font, size, &total, g.font);
    if (!img) rt_fatal("pl: out of memory for the built-in fonts");
    // the button icons follow the controller when type 5 is the set's own font with its glyph map
    if (own[5]) {
        char map[PL_FONT_PATH + 16];
        snprintf(map, sizeof map, "%s/buttons.map", dir);
        pl_buttons_attach(img + g.font[5].offset, g.font[5].size, map, write_buttons);
    } else {
        rt_log("pl: the button icons are those of %s (--shared-font: not the project's buttons.ttf)", path[5]);
    }
    g.shm = kern_shmem_new(total, MEM_PERM_R);
    kern_shmem_write(g.shm, 0, img, total);
    free(img);
    for (int t = 0; t < PL_FONT_TYPES; t++) {
        int dup = 0;
        for (int k = 0; k < t; k++) dup |= font[k] == font[t];
        if (!dup) free(font[t]);
    }
    g.size = total;
    for (int t = 0; t < PL_FONT_TYPES; t++)
        rt_log("pl: built-in font %d (%s): %s, %u bytes at %#x", t, TYPE_NAMES[t], path[t], g.font[t].size,
               g.font[t].offset);
    if (total > PL_FONT_SHARED_MEMORY)
        rt_say("pl: the built-in fonts take %#x bytes, more than the console's %#x: the game may not map them "
               "(docs/user/fonts.md#options)", total, PL_FONT_SHARED_MEMORY);
    else rt_log("pl: the built-in fonts' shared memory: %#x bytes (the console's: %#x)", total, PL_FONT_SHARED_MEMORY);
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
    *out = g.font[type];
    plat_mutex_unlock(&g.lock);
    return 1;
}
