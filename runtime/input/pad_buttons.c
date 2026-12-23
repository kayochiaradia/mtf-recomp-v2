// The player's own layout of a gamepad's buttons (see pad_buttons.h).
// doc: docs/dev/reference/input.md#a-players-own-layout
#include "pad_buttons.h"

#include <stdio.h>
#include <string.h>

#include "pad_map.h"

static PadLayout g_layout = PAD_LAYOUT_USUAL;   // atomic

int pad_layout_source(PadLayout l, int target) { return (int)(l >> (4 * target) & 15); }

static PadLayout with(PadLayout l, int target, int source) {
    return (l & ~(15ull << (4 * target))) | (PadLayout)source << (4 * target);
}

PadLayout pad_layout_bind(PadLayout l, int target, int source) {
    int had = pad_layout_source(l, target), other = 0;
    while (pad_layout_source(l, other) != source) other++;   // some target has it: a layout is a swap
    return with(with(l, other, had), target, source);
}

static int button_named(const char *s, size_t n) {
    for (int t = 0; t < PAD_BUTTON_COUNT; t++) {
        const char *name = pad_map_target_name(t);
        if (strlen(name) == n && !strncmp(name, s, n)) return t;
    }
    return -1;
}

int pad_layout_parse(const char *spec, PadLayout *out, char *why, size_t cap) {
    *out = PAD_LAYOUT_USUAL;
    if (!strcmp(spec, "default")) return 1;
    PadLayout l = PAD_LAYOUT_USUAL;
    for (const char *p = spec;;) {
        size_t n = strcspn(p, ","), eq = strcspn(p, "=,");
        int target = button_named(p, eq), source = eq < n ? button_named(p + eq + 1, n - eq - 1) : -1;
        if (target < 0 || source < 0) {
            snprintf(why, cap, "\"%.*s\" is not a pair of buttons such as A=B", (int)n, p);
            return 0;
        }
        l = with(l, target, source);
        if (!p[n]) break;
        p += n + 1;
    }
    unsigned used = 0;
    for (int t = 0; t < PAD_BUTTON_COUNT; t++) used |= 1u << pad_layout_source(l, t);
    if (used != 0xffff) return snprintf(why, cap, "\"%s\" gives one button to two of the game's", spec), 0;
    *out = l;
    return 1;
}

void pad_layout_text(PadLayout l, char *out, size_t cap) {
    size_t n = 0;
    snprintf(out, cap, "default");
    for (int t = 0; t < PAD_BUTTON_COUNT && n < cap; t++)
        if (pad_layout_source(l, t) != t)
            n += (size_t)snprintf(out + n, cap - n, "%s%s=%s", n ? "," : "", pad_map_target_name(t),
                                  pad_map_target_name(pad_layout_source(l, t)));
}

uint64_t pad_layout_apply(PadLayout l, uint64_t buttons) {
    uint64_t out = buttons & ~0xffffull;
    for (int t = 0; t < PAD_BUTTON_COUNT; t++) out |= (buttons >> pad_layout_source(l, t) & 1) << t;
    return out;
}

void pad_layout_set(PadLayout l) { __atomic_store_n(&g_layout, l, __ATOMIC_RELAXED); }
PadLayout pad_layout_now(void) { return __atomic_load_n(&g_layout, __ATOMIC_RELAXED); }
