// The window-size setting: its values, the drawable area it asks for, its check and the list item that names a size
// the player dragged the window to. Pure but for the run's settings; the present thread applies it (vk_present.c).
// doc: docs/dev/reference/window.md#the-size
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/cfg_hooks.h"
#include "base/cfg_table.h"
#include "vk_int.h"

int vk_window_size_parse(const char *v, int *w, int *h) {
    *w = *h = 0;
    if (!v || !strcmp(v, "auto")) return 1;
    char *x, *end;
    long a = strtol(v, &x, 10);
    if (x == v || *x != 'x') return 0;
    long b = strtol(x + 1, &end, 10);
    if (end == x + 1 || *end || a < VK_WINDOW_MIN_W || a > VK_WINDOW_MAX_W || b < VK_WINDOW_MIN_H ||
        b > VK_WINDOW_MAX_H)
        return 0;
    *w = (int)a, *h = (int)b;
    return 1;
}

int vk_window_size_want(const char *setting, int pic_w, int pic_h, int area_w, int area_h, int *w, int *h) {
    int fixed = vk_window_size_parse(setting, w, h) && *w;
    if (!fixed) *w = pic_w, *h = pic_h;   // Automatic, or a value the check would refuse: the picture's size
    if (area_w > 0 && area_h > 0 && (*w > area_w || *h > area_h)) {   // smaller, its shape kept, until it fits
        double s = (double)area_w / *w, t = (double)area_h / *h, k = s < t ? s : t;
        *w = (int)(*w * k), *h = (int)(*h * k);
    }
    return fixed;
}

// The menu's, the launcher's and the file's values checked: auto, or a size in range.
static int check(void *ctx, const CfgStore *s, const char *key, const char *value, char *why, size_t cap) {
    (void)ctx, (void)s, (void)key;
    int w, h;
    if (vk_window_size_parse(value, &w, &h)) return 1;
    snprintf(why, cap, "not auto or a size from %dx%d to %dx%d (WxH)", VK_WINDOW_MIN_W, VK_WINDOW_MIN_H,
             VK_WINDOW_MAX_W, VK_WINDOW_MAX_H);
    return 0;
}

// The one item of window-size-now: the run's value when it is a size none of the row's choices names ("1700 × 956").
static int list_now(void *ctx, int i, char *value, size_t vcap, char *name, size_t ncap) {
    (void)ctx;
    const char *v = cfg_str("window-size");
    int w, h;
    if (i || !vk_window_size_parse(v, &w, &h) || !w) return 0;
    for (int r = 0; r < CFG_TABLE.nrows; r++)
        for (int c = 0; !strcmp(CFG_TABLE.rows[r].id, "window-size") && c < CFG_TABLE.rows[r].nchoices; c++)
            if (!strcmp(CFG_TABLE.rows[r].choices[c].value, v)) return 0;
    snprintf(value, vcap, "%s", v);
    snprintf(name, ncap, "%d \xc3\x97 %d", w, h);   // U+00D7, as the row's own sizes are written
    return 1;
}

void vk_window_size_hooks(void) {
    cfg_check_provide("window-size", check, NULL);
    cfg_list_provide(CFG_LIST_WINDOW_SIZE_NOW, list_now, NULL);
}
