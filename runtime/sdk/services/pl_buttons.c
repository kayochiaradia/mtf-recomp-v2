// The button icons as the controller player 1 holds (see pl_buttons.h). doc: docs/dev/reference/fonts.md#button-glyphs
//
// What the console does: its extension font (type 5) draws the Nintendo buttons, whatever controller is used (only
// Nintendo controllers connect to it). What we do: the project's buttons.ttf draws them by default, and the
// button-glyphs option (auto by default) shows instead the buttons of the controller in player 1's hands, by function:
// the game's A is drawn as the button that does A's job (the face-buttons option says which). The font is rewritten
// in the shared memory's image before the game maps it, never the game's memory; the game sees a font whose character
// map points elsewhere. The game draws its first icons 0.59 s into the boot and keeps each one it has drawn
// (measured, docs/research/own-fonts.md), so the family is chosen once, at the start.
#include "pl_buttons.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/log.h"
#include "dispatch.h"
#include "input/input.h"
#include "input/pad_map.h"
#include "platform/platform.h"

static uint32_t be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 8), p[1] = (uint8_t)v; }

// ---- buttons.map

static int word(const char **p, char *out, size_t cap) {
    while (**p == ' ') (*p)++;
    size_t n = 0;
    while (**p && **p != ' ' && **p != '\n' && **p != '\r') {
        if (n + 1 >= cap) return 0;
        out[n++] = *(*p)++;
    }
    out[n] = 0;
    return n > 0;
}

static int hex16(const char *s, uint16_t *out) {
    char *end;
    unsigned long v = strtoul(s, &end, 16);
    if (end == s || (*end && *end != '=') || v > 0xFFFF) return 0;
    *out = (uint16_t)v;
    return 1;
}

static int num16(const char *s, uint16_t *out) {
    char *end;
    unsigned long v = strtoul(s, &end, 10);
    if (end == s || *end || v > 0xFFFF) return 0;
    *out = (uint16_t)v;
    return 1;
}

static int parse_line(const char *p, PlButtonMap *m) {
    char w[64], a[PLB_NAME], b[PLB_NAME];
    if (!word(&p, w, sizeof w)) return 1;   // an empty line
    if (!strcmp(w, "mtfr-buttons")) return word(&p, w, sizeof w) && !strcmp(w, "1");
    if (!strcmp(w, "font")) return word(&p, w, sizeof w) && (m->font_size = (uint32_t)strtoul(w, NULL, 10)) > 0;
    if (!strcmp(w, "family")) {
        if (m->nfam == PLB_FAMILIES || !word(&p, a, sizeof a) || !word(&p, b, sizeof b)) return 0;
        PlbFamily *f = &m->fam[m->nfam++];
        snprintf(f->name, sizeof f->name, "%s", a);
        f->position = !strcmp(b, "position");
        if (!f->position && strcmp(b, "label")) return 0;
        while (word(&p, w, sizeof w)) {
            const char *eq = strchr(w, '=');
            if (!eq || f->n == PLB_PAIRS || !hex16(w, &f->cp[f->n]) || !num16(eq + 1, &f->gid[f->n])) return 0;
            f->n++;
        }
        return 1;
    }
    if (!strcmp(w, "keycap")) {
        if (m->nkey == PLB_KEYS || !word(&p, a, sizeof a)) return 0;
        snprintf(m->key[m->nkey].name, PLB_NAME, "%s", a);
        if (!word(&p, w, sizeof w) || !num16(w, &m->key[m->nkey].cap)) return 0;
        if (!word(&p, w, sizeof w) || !num16(w, &m->key[m->nkey].mini)) return 0;
        m->nkey++;
        return 1;
    }
    if (!strcmp(w, "keyfn")) {
        if (m->nfn == PLB_KEYFN || !word(&p, w, sizeof w) || !hex16(w, &m->fn[m->nfn].cp)) return 0;
        return word(&p, m->fn[m->nfn++].target, PLB_NAME);
    }
    if (!strcmp(w, "keycluster")) {
        if (m->ncl == PLB_CLUSTERS || !word(&p, w, sizeof w) || !hex16(w, &m->cl[m->ncl].cp)) return 0;
        if (!word(&p, w, sizeof w) || !num16(w, &m->cl[m->ncl].gid)) return 0;
        for (int i = 0; i < 4; i++)
            if (!word(&p, m->cl[m->ncl].target[i], PLB_NAME)) return 0;
        m->ncl++;
        return 1;
    }
    return 0;
}

int pl_buttons_parse(const char *text, PlButtonMap *m, char *why, size_t cap) {
    memset(m, 0, sizeof *m);
    int line = 0, header = 0;
    for (const char *p = text; *p;) {
        const char *end = strchr(p, '\n');
        size_t n = end ? (size_t)(end - p) : strlen(p);
        line++;
        char buf[4096];
        if (n >= sizeof buf) return snprintf(why, cap, "line %d is too long", line), 0;
        memcpy(buf, p, n);
        buf[n] = 0;
        if (buf[0] != '#') {
            if (!header) {
                if (strncmp(buf, "mtfr-buttons 1", 14)) return snprintf(why, cap, "not a buttons.map of version 1"), 0;
                header = 1;
            } else if (!parse_line(buf, m)) {
                return snprintf(why, cap, "line %d does not parse", line), 0;
            }
        }
        p += n + (end ? 1 : 0);
    }
    if (!header || !m->font_size) return snprintf(why, cap, "no header or no font line"), 0;
    return 1;
}

// ---- the font: its format 4 character map and composite glyphs

static uint32_t table(const uint8_t *font, uint32_t size, const char tag[4], uint32_t *len) {
    if (size < 12) return 0;
    uint32_t n = be16(font + 4);
    for (uint32_t i = 0; i < n && 12 + 16 * i + 16 <= size; i++) {
        const uint8_t *r = font + 12 + 16 * i;
        uint32_t off = be32(r + 8), l = be32(r + 12);
        if (!memcmp(r, tag, 4) && off <= size && l <= size - off) {
            if (len) *len = l;
            return off;
        }
    }
    return 0;
}

uint32_t pl_buttons_slot(const uint8_t *font, uint32_t size, uint32_t cp) {
    uint32_t len = 0, off = table(font, size, "cmap", &len);
    if (!off || len < 4) return 0;
    uint32_t n = be16(font + off + 2), sub = 0;
    for (uint32_t i = 0; i < n && 4 + 8 * i + 8 <= len; i++) {
        const uint8_t *r = font + off + 4 + 8 * i;
        uint32_t plat = be16(r), enc = be16(r + 2), so = be32(r + 4);
        if (((plat == 3 && enc == 1) || (plat == 0 && enc == 3)) && so + 14 <= len && be16(font + off + so) == 4) {
            sub = off + so;
            break;
        }
    }
    if (!sub) return 0;
    uint32_t segx2 = be16(font + sub + 6), sublen = be16(font + sub + 2);
    if (sub + sublen > size || 16 + 4 * segx2 > sublen) return 0;
    uint32_t ends = sub + 14, starts = sub + 16 + segx2, ro = sub + 16 + 3 * segx2;
    for (uint32_t i = 0; i < segx2 / 2; i++) {
        if (cp > be16(font + ends + 2 * i)) continue;
        uint32_t start = be16(font + starts + 2 * i), range = be16(font + ro + 2 * i);
        if (cp < start || !range) return 0;
        uint32_t at = ro + 2 * i + range + 2 * (cp - start);
        return at + 2 <= sub + sublen ? at : 0;
    }
    return 0;
}

int pl_buttons_components(const uint8_t *font, uint32_t size, uint16_t gid, uint32_t *at, int max) {
    uint32_t head = table(font, size, "head", NULL), loca_len = 0, loca = table(font, size, "loca", &loca_len);
    uint32_t glyf_len = 0, glyf = table(font, size, "glyf", &glyf_len);
    if (!head || !loca || !glyf || head + 54 > size) return 0;
    int long_loca = be16(font + head + 50) == 1;
    uint32_t start;
    if (long_loca) {
        if (4u * gid + 4 > loca_len) return 0;
        start = be32(font + loca + 4u * gid);
    } else {
        if (2u * gid + 2 > loca_len) return 0;
        start = 2 * be16(font + loca + 2u * gid);
    }
    if (start + 10 > glyf_len || be16(font + glyf + start) != 0xFFFF) return 0;   // numberOfContours -1: a composite
    uint32_t p = glyf + start + 10, end = glyf + glyf_len;
    int n = 0;
    for (;;) {
        if (p + 4 > end || n == max) return 0;
        uint32_t flags = be16(font + p);
        at[n++] = p + 2;
        p += 4 + ((flags & 0x0001) ? 4 : 2);
        p += (flags & 0x0080) ? 8 : (flags & 0x0040) ? 4 : (flags & 0x0008) ? 2 : 0;
        if (!(flags & 0x0020)) return n;
    }
}

// ---- families

// doc: docs/dev/reference/fonts.md#button-glyphs (the table of controller families)
static const struct { const char *look, *family; } LOOKS[] = {
    {"Switch 2 Pro Controller", "nintendo"}, {"Joy-Con 2 (L)", "nintendo"}, {"Joy-Con 2 (R)", "nintendo"},
    {"Joy-Con 2 pair", "nintendo"}, {"Switch Pro Controller", "nintendo"}, {"Joy-Con (L)", "nintendo"},
    {"Joy-Con (R)", "nintendo"}, {"Joy-Con pair", "nintendo"}, {"DualSense", "playstation"},
    {"DualShock 4", "playstation"}, {"DualShock 3", "dualshock3"}, {"Xbox One / Series", "xbox"},
    {"Xbox 360", "xbox360"}, {"Steam Deck / Steam Controller", "steam"}, {"Generic gamepad", "generic"},
    {"Keyboard", "keyboard"},
};
static const char *const FAMILIES[] = {"nintendo", "xbox", "xbox360", "playstation", "dualshock3", "steam", "generic",
                                       "keyboard"};

const char *pl_buttons_family_of(const char *look) {
    if (!look) return "nintendo";
    for (size_t i = 0; i < sizeof LOOKS / sizeof *LOOKS; i++)
        if (!strcmp(LOOKS[i].look, look)) return LOOKS[i].family;
    return "generic";
}

static int key_glyph(const PlButtonMap *m, const char *key, int mini, uint16_t *gid) {
    for (int i = 0; key && i < m->nkey; i++)
        if (!strcmp(m->key[i].name, key)) return *gid = mini ? m->key[i].mini : m->key[i].cap, 1;
    return 0;
}

static const char *key_of(const char *const *keys, const char *target) {
    for (int t = 0; t < MAP_TARGETS; t++)
        if (!strcmp(pad_map_target_name(t), target)) return keys[t];
    return NULL;
}

int pl_buttons_apply(uint8_t *font, const uint8_t *pristine, uint32_t size, const PlButtonMap *m, const char *family,
                     int position, const char *const *keys, char *why, size_t cap) {
    if (font != pristine) memcpy(font, pristine, size);
    if (!strcmp(family, "nintendo")) return 1;
    if (!strcmp(family, "keyboard")) {
        for (int i = 0; i < m->nfn; i++) {
            uint16_t g;
            uint32_t at = pl_buttons_slot(font, size, m->fn[i].cp);
            if (!at) goto no_slot;
            if (key_glyph(m, key_of(keys, m->fn[i].target), 0, &g)) put16(font + at, g);
        }
        for (int i = 0; i < m->ncl; i++) {
            uint32_t at = pl_buttons_slot(font, size, m->cl[i].cp), comp[4];
            if (!at || pl_buttons_components(font, size, m->cl[i].gid, comp, 4) != 4) goto no_slot;
            put16(font + at, m->cl[i].gid);
            for (int k = 0; k < 4; k++) {
                uint16_t g;
                if (key_glyph(m, key_of(keys, m->cl[i].target[k]), 1, &g)) put16(font + comp[k], g);
            }
        }
        return 1;
    }
    for (int f = 0; f < m->nfam; f++) {
        const PlbFamily *fam = &m->fam[f];
        if (strcmp(fam->name, family) || fam->position != position) continue;
        for (int i = 0; i < fam->n; i++) {
            uint32_t at = pl_buttons_slot(font, size, fam->cp[i]);
            if (!at) goto no_slot;
            put16(font + at, fam->gid[i]);
        }
        return 1;
    }
    memcpy(font, pristine, size);
    return snprintf(why, cap, "buttons.map has no family %s (%s)", family, position ? "position" : "label"), 0;
no_slot:
    memcpy(font, pristine, size);
    return snprintf(why, cap, "the font has no glyph id slot for a code point of buttons.map: rebuild the fonts"), 0;
}

// The code point showing `source` in the style of entry i (target's): the same place among the source's when both have
// as many, else the nearest one (the styles lie together: U+E0A0..E0A7, U+E0E0..E0E7). -1: it has none.
static int entry_like(const PlButtonMap *m, int i, const char *source) {
    int place = 0, count = 0, others = 0, same = -1, near = -1;
    for (int k = 0; k < m->nfn; k++)
        if (!strcmp(m->fn[k].target, m->fn[i].target)) place += k < i, count++;
    for (int k = 0; k < m->nfn; k++) {
        if (strcmp(m->fn[k].target, source)) continue;
        if (others++ == place) same = k;
        if (near < 0 || abs(m->fn[k].cp - m->fn[i].cp) < abs(m->fn[near].cp - m->fn[i].cp)) near = k;
    }
    return others == count ? same : near;
}

// doc: docs/dev/reference/fonts.md#a-players-own-layout
void pl_buttons_layout(uint8_t *font, uint32_t size, const PlButtonMap *m, PadLayout layout) {
    uint16_t was[PLB_KEYFN];
    uint32_t at[PLB_KEYFN];
    for (int i = 0; i < m->nfn; i++) {
        at[i] = pl_buttons_slot(font, size, m->fn[i].cp);
        was[i] = at[i] ? (uint16_t)be16(font + at[i]) : 0;
    }
    for (int i = 0; i < m->nfn; i++)
        for (int t = 0; t < PAD_BUTTON_COUNT; t++) {
            int source = pad_layout_source(layout, t);
            if (source == t || strcmp(m->fn[i].target, pad_map_target_name(t))) continue;
            int k = entry_like(m, i, pad_map_target_name(source));
            if (k >= 0 && at[i] && at[k]) put16(font + at[i], was[k]);
        }
}

// ---- the family of the run

// The longest wait for the controllers present at the start: SDL's gamepad layer took up to 5.03 s to start on the
// test PC. A Bluetooth DualSense appeared 6.63 s after boot despite an empty initial scan at 0.28 s.
enum { START_WAIT_MS = 8000 };

// Chosen once in pl_buttons_attach, before the observer below is registered (npad.c's lock orders the two); read
// only afterwards.
static const char *g_family;

// Player 1's controller changed during the run: the icons stay (the game keeps each icon it has drawn: a change would
// mix two families on screen); the log says what the next start shows. On hid's sampling thread; does not block.
static void on_look(void *ctx) {
    (void)ctx;
    static const char *told;   // only the sampling thread runs this
    InputLook l;
    input_player1_look(&l);
    const char *now = pl_buttons_family_of(l.family);
    if (!strcmp(now, told ? told : g_family)) return;
    told = now;
    rt_log("pl: player 1 now holds %s; the button icons stay %s for this run (the next start shows %s)",
           l.family ? l.family : "no controller", g_family, now);
}

static int known_family(const char *opt) {
    if (!strcmp(opt, "auto")) return 1;
    for (size_t i = 0; i < sizeof FAMILIES / sizeof *FAMILIES; i++)
        if (!strcmp(opt, FAMILIES[i])) return 1;
    return 0;
}

// doc: docs/dev/reference/fonts.md#chosen-at-start
void pl_buttons_attach(uint8_t *font, uint32_t size, const char *map_path) {
    char why[256];
    uint64_t n = 0;
    char *text = (char *)plat_file_read(map_path, &n);
    static PlButtonMap map;   // about 42 KB: not on the stack
    if (!text || !pl_buttons_parse(text, &map, why, sizeof why) || map.font_size != size) {
        if (text && map.font_size && map.font_size != size) snprintf(why, sizeof why, "made for another buttons.ttf");
        rt_say("pl: %s: %s; the button icons are the Nintendo ones (rebuild the fonts: docs/user/fonts.md)", map_path,
               text ? why : "cannot be read");
        free(text);
        return;
    }
    free(text);
    const char *opt = cfg_str("button-glyphs");
    if (!known_family(opt)) {
        rt_say("pl: --button-glyphs \"%s\" is none of auto, nintendo, xbox, xbox360, playstation, dualshock3, steam, "
               "generic, keyboard: auto (docs/user/fonts.md#button-icons)", opt);
        cfg_set("button-glyphs", "auto", "pl");
        opt = "auto";
    }
    int follow = !strcmp(opt, "auto");
    if (follow) {
        uint64_t t0 = plat_now_ns();
        int known = input_wait_start_controllers(START_WAIT_MS);
        double s = (double)(plat_now_ns() - t0) / 1e9;
        if (known) rt_log("pl: button icons: the controllers present at the start known after %.2f s", s);
        else rt_say("pl: button icons: controller discovery timed out after %.1f s; the icons follow the controller "
                    "player 1 has now", s);
    }
    InputLook look;
    input_player1_look(&look);
    const char *family = follow ? pl_buttons_family_of(look.family) : opt;
    int position = look.face == INPUT_FACE_POSITION;
    KeyMap km;
    if (!pad_map_keyboard(cfg_str("keyboard-map"), &km, why, sizeof why)) pad_map_keyboard("default", &km, why, sizeof why);
    const char *keys[MAP_TARGETS];
    for (int t = 0; t < MAP_TARGETS; t++) keys[t] = km.keys[t][0] ? pad_map_key_name(km.keys[t][0]) : NULL;
    uint8_t *pristine = malloc(size);
    if (!pristine) rt_fatal("pl: out of memory for the button icons");
    memcpy(pristine, font, size);
    if (!pl_buttons_apply(font, pristine, size, &map, family, position, keys, why, sizeof why)) {
        rt_say("pl: button icons: %s; the Nintendo ones are shown", why);
        family = "nintendo";
    }
    free(pristine);
    if (strcmp(family, "keyboard")) pl_buttons_layout(font, size, &map, pad_layout_now());
    g_family = family;
    rt_log("pl: button icons: %s (%s) for player 1's %s, for the whole run", family,
           position ? "by position" : "by label", look.family ? look.family : "no controller");
    if (follow && !input_look_observe(on_look, NULL))
        rt_log("pl: a later change of player 1's controller is not logged (input has no room for another observer)");
}
