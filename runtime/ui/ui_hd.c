// The HD rumble page (see ui_hd.h). doc: docs/dev/reference/ui.md#the-hd-rumble-page
//
// Laid out as RenHDrum 0.7.2's ui-guidelines.md section 2 asks: the status and the test first; the card of the
// controller in use (its family's basic rows, those of its link only); the other controllers' cards, hidden until
// asked for; the advanced rows, hidden until asked for, with the reset; the credit line. A row that has no effect at
// the chosen value of the row it depends on is hidden (its `requires`); the DualSense's two switches are one row,
// Rumble type (section 3's mapping). Texts: ours by RenHDrum's keys (ui.hd.opt.<key>...), the core's English when we
// have none (a row a newer core adds).
#include "ui_hd.h"

#include <stdio.h>
#include <string.h>

#include "input/pad_hd_page.h"
#include "ui_strings.h"

#define ALL_DEVICES (HD_SWITCH | HD_DUALSENSE | HD_XBOX | HD_STEAM)
static const unsigned FAMILIES[] = {HD_SWITCH, HD_DUALSENSE, HD_XBOX};   // the controller table's engines
#define NFAMILIES ((int)(sizeof FAMILIES / sizeof *FAMILIES))

static int value_of(int i) {
    int v = 0;
    pad_hd_page_get(i, &v);
    return v;
}

// The DualSense's two keys behind Rumble type (-1 each when the core has not both).
static void type_keys(int *haptics, int *plus) {
    *haptics = pad_hd_page_index("dualsense_haptics"), *plus = pad_hd_page_index("dualsense_hd_haptics");
    if (*haptics < 0 || *plus < 0) *haptics = *plus = -1;
}
static int type_value(void) {   // Standard 0, HD Haptics 1, HD Haptics+ 2 (ui-guidelines.md section 3)
    int h, p;
    type_keys(&h, &p);
    return h < 0 ? 0 : !value_of(h) ? 0 : value_of(p) ? 2 : 1;
}

static void push(UiMenu *m, UiItemKind k, int index) {
    if (m->nitems < UI_MAX_ITEMS) m->items[m->nitems++] = (UiItem){(uint8_t)k, (int16_t)index};
}

// The rows of one family at one tier: `link` keeps only those for that link (0: any); `all` takes the rows every
// family shares too (Intensity, Lift weak rumble).
static void card(UiMenu *m, unsigned fam, int tier, int link, int all) {
    int h, p, typed = 0;
    type_keys(&h, &p);
    for (int i = 0; i < pad_hd_page_count(); i++) {
        HdOption o;
        if (!pad_hd_page_option(i, &o) || !(o.devices & fam) || o.tier != tier) continue;
        if (!all && (o.devices & ALL_DEVICES) == ALL_DEVICES) continue;
        if (link && o.link && o.link != link) continue;
        if (o.requires >= 0 && !value_of(o.requires)) continue;   // no effect at the chosen value: hidden
        if (i == h || i == p) {
            if (!typed++) push(m, UI_IT_HD, UI_HD_RUMBLE_TYPE);
            continue;
        }
        push(m, UI_IT_HD, i);
    }
}

void ui_hd_items(UiMenu *m) {
    push(m, UI_IT_HD, UI_HD_STATUS);
    push(m, UI_IT_HD, UI_HD_TEST);
    unsigned fam;
    int link, used = pad_hd_page_in_use(&fam, &link);
    push(m, UI_IT_HD_HEAD, UI_HD_HEAD_IN_USE);
    if (used) card(m, fam, 0, link, 0);
    push(m, UI_IT_HD, UI_HD_OTHERS);
    for (int k = 0; m->hd_others && k < NFAMILIES; k++) {
        if (used && FAMILIES[k] == fam) continue;
        push(m, UI_IT_HD_HEAD, UI_HD_HEAD_FAMILY + k);
        card(m, FAMILIES[k], 0, 0, 0);
        if (m->hd_advanced) card(m, FAMILIES[k], 1, 0, 0);
    }
    push(m, UI_IT_HD, UI_HD_ADVANCED);
    if (m->hd_advanced) {
        card(m, used ? fam : ALL_DEVICES, 1, 0, 1);
        push(m, UI_IT_HD, UI_HD_RESET);
    }
    push(m, UI_IT_HD, UI_HD_CREDIT);
}

int ui_hd_focusable(int index) { return index != UI_HD_STATUS && index != UI_HD_CREDIT; }

static void note(UiMenu *m, uint64_t now, const char *text) {
    snprintf(m->note, sizeof m->note, "%s", text);
    m->note_until_ns = now + 4000000000ull;
}

void ui_hd_change(UiMenu *m, int index, int dir, uint64_t now) {
    int step = dir ? dir : 1;
    if (index == UI_HD_TEST) {
        note(m, now, ui_str(pad_hd_page_test() ? "ui.hd.note.test" : "ui.hd.note.no-test"));
    } else if (index == UI_HD_OTHERS) {
        m->hd_others = !m->hd_others;
    } else if (index == UI_HD_ADVANCED) {
        m->hd_advanced = !m->hd_advanced;
    } else if (index == UI_HD_RESET) {
        if (dir) return;   // an action: A only
        pad_hd_page_reset();
        note(m, now, ui_str("ui.hd.note.reset"));
    } else if (index == UI_HD_RUMBLE_TYPE) {
        int h, p, t = (type_value() + step + 3) % 3;
        type_keys(&h, &p);
        if (h >= 0) pad_hd_page_set(h, t > 0), pad_hd_page_set(p, t == 2);
    } else if (index >= 0) {
        HdOption o;
        if (!pad_hd_page_option(index, &o)) return;
        int v = value_of(index);
        if (o.kind == HD_OPT_BOOL) v = !v;
        else if (o.kind == HD_OPT_CHOICE) v = o.max > o.min ? o.min + ((v - o.min + step) % (o.max - o.min + 1) +
                                                              (o.max - o.min + 1)) % (o.max - o.min + 1) : o.min;
        else v = v + step * (o.step > 0 ? o.step : 1), v = v < o.min ? o.min : v > o.max ? o.max : v;
        pad_hd_page_set(index, v);
    }
}

void ui_hd_default(UiMenu *m, int index, uint64_t now) {
    (void)m, (void)now;
    HdOption o;
    if (index == UI_HD_RUMBLE_TYPE) {
        int h, p;
        type_keys(&h, &p);
        HdOption a, b;
        if (h >= 0 && pad_hd_page_option(h, &a) && pad_hd_page_option(p, &b))
            pad_hd_page_set(h, a.def), pad_hd_page_set(p, b.def);
    } else if (index >= 0 && pad_hd_page_option(index, &o)) {
        pad_hd_page_set(index, o.def);
    }
}

int ui_hd_changed(int index) {
    HdOption o;
    if (index == UI_HD_RUMBLE_TYPE) {
        int h, p;
        type_keys(&h, &p);
        HdOption a, b;
        return h >= 0 && pad_hd_page_option(h, &a) && pad_hd_page_option(p, &b) &&
               (value_of(h) != a.def || value_of(p) != b.def);
    }
    return index >= 0 && pad_hd_page_option(index, &o) && value_of(index) != o.def;
}

// Our text for one of RenHDrum's keys, or the core's English when the strings have none (a row a newer core adds).
static const char *opt_text(const char *key, const char *part, const char *core) {
    static char k[160];
    snprintf(k, sizeof k, "ui.hd.opt.%s%s", key, part);
    const char *t = ui_str(k);
    return t != k ? t : core ? core : "";
}

static void choice_text(const HdOption *o, int v, char *out, size_t cap) {
    char part[32];
    snprintf(part, sizeof part, ".choice.%d", v);
    char core[96] = "";   // the core's text: item v of "a|b|c"
    const char *c = o->choices ? o->choices : "";
    for (int i = 0; *c && i < v; i++) {
        const char *bar = strchr(c, '|');
        c = bar ? bar + 1 : "";
    }
    const char *end = strchr(c, '|');
    snprintf(core, sizeof core, "%.*s", (int)(end ? (size_t)(end - c) : strlen(c)), c);
    snprintf(out, cap, "%s", opt_text(o->key, part, core));
}

// The bridge's status line in the menu's language: its fixed sentences (renhdrum_recomp_bridge.c rh_status_line)
// have our texts; anything else (a load error naming the library) is shown as it comes.
static void status_text(char *out, size_t cap) {
    static const char *const LINES[] = {
        "HD Rumble is off: using normal rumble", "Connected: Pro Controller (USB), HD Rumble",
        "Connected: Pro Controller (Bluetooth), HD Rumble",
        "Connected: Switch 2 Pro Controller (USB, experimental), HD Rumble",
        "Connected: DualSense (USB), HD Rumble", "Connected: DualSense (Bluetooth), HD Rumble",
        "Connected: Xbox One S, HD Rumble (4 motors)", "Steam Controller: HD Rumble (experimental)",
        "No controller HD Rumble supports: normal rumble",
    };
    char line[256];
    pad_hd_page_status(line, sizeof line);
    for (int i = 0; i < (int)(sizeof LINES / sizeof *LINES); i++)
        if (!strcmp(line, LINES[i])) {
            char key[32];
            snprintf(key, sizeof key, "ui.hd.status.%d", i + 1);
            snprintf(out, cap, "%s", ui_str(key));
            return;
        }
    snprintf(out, cap, "%s", line);
}

int ui_hd_texts(const UiMenu *m, int index, char *label, size_t lcap, char *value, size_t vcap) {
    value[0] = 0;
    char tmp[64];
    switch (index) {
    case UI_HD_STATUS:
        snprintf(label, lcap, "%s", ui_str("ui.hd.status"));
        status_text(value, vcap);
        return 0;
    case UI_HD_TEST: snprintf(label, lcap, "%s", ui_str("ui.hd.test")); return 0;
    case UI_HD_OTHERS:
    case UI_HD_ADVANCED:
        snprintf(label, lcap, "%s", ui_str(index == UI_HD_OTHERS ? "ui.hd.others" : "ui.hd.advanced"));
        snprintf(value, vcap, "%s", ui_str((index == UI_HD_OTHERS ? m->hd_others : m->hd_advanced) ? "ui.hd.shown" :
                                                                                                    "ui.hd.hidden"));
        return 1;
    case UI_HD_RESET: {
        int custom = 0;
        for (int i = 0; i < pad_hd_page_count() && !custom; i++) custom = ui_hd_changed(i);
        snprintf(label, lcap, "%s", ui_str("ui.hd.reset"));
        snprintf(value, vcap, "%s", ui_str(custom ? "ui.hd.custom" : "ui.hd.recommended"));
        return 0;
    }
    case UI_HD_CREDIT: {
        uint32_t v = pad_hd_page_version();
        snprintf(tmp, sizeof tmp, "%u.%u.%u", (unsigned)(v >> 16), (unsigned)(v >> 8 & 0xff), (unsigned)(v & 0xff));
        ui_strf(label, lcap, "ui.hd.credit", "version", tmp, NULL);
        return 0;
    }
    case UI_HD_RUMBLE_TYPE:
        snprintf(label, lcap, "%s", ui_str("ui.hd.rumble-type"));
        snprintf(tmp, sizeof tmp, "ui.hd.rumble-type.choice.%d", type_value());
        snprintf(value, vcap, "%s", ui_str(tmp));
        return 1;
    default: break;
    }
    HdOption o;
    if (!pad_hd_page_option(index, &o)) return snprintf(label, lcap, "?"), 0;
    snprintf(label, lcap, "%s", opt_text(o.key, "", o.label));
    int v = value_of(index);
    if (o.kind == HD_OPT_BOOL) snprintf(value, vcap, "%s", ui_str(v ? "value.on" : "value.off"));
    else if (o.kind == HD_OPT_CHOICE) choice_text(&o, v, value, vcap);
    else snprintf(value, vcap, "%d %%", v);
    return 1;
}

void ui_hd_help(const UiMenu *m, int index, char *title, size_t tcap, char *help, size_t hcap, char *more,
                size_t mcap) {
    char value[128];
    ui_hd_texts(m, index, title, tcap, value, sizeof value);
    help[0] = more[0] = 0;
    if (index < 0) {
        static const char *const HELP[] = {"ui.hd.status.help", "ui.hd.test.help", "ui.hd.others.help",
                                           "ui.hd.advanced.help", "ui.hd.reset.help", "ui.hd.credit.help",
                                           "ui.hd.rumble-type.help"};
        if (-index - 1 < (int)(sizeof HELP / sizeof *HELP)) snprintf(help, hcap, "%s", ui_str(HELP[-index - 1]));
        if (index == UI_HD_RUMBLE_TYPE) {
            char k[48];
            snprintf(k, sizeof k, "ui.hd.rumble-type.choice.%d.help", type_value());
            snprintf(more, mcap, "%s", ui_str(k));
        }
        return;
    }
    HdOption o;
    if (!pad_hd_page_option(index, &o)) return;
    snprintf(help, hcap, "%s", opt_text(o.key, ".help", o.help));
    unsigned fam;
    int link;
    if (o.link && pad_hd_page_in_use(&fam, &link) && (o.devices & fam) && link && o.link != link)
        ui_strf(more, mcap, "ui.hd.not-in-use", "link", ui_str(link == HD_LINK_USB ? "ui.hd.link.usb" :
                                                               "ui.hd.link.bluetooth"), NULL);
}

void ui_hd_head(const UiMenu *m, int index, char *out, size_t cap) {
    (void)m;
    unsigned fam;
    int link;
    char family[64], k[32];
    if (index >= UI_HD_HEAD_FAMILY) {
        snprintf(k, sizeof k, "ui.hd.family.%u", FAMILIES[index - UI_HD_HEAD_FAMILY]);
        snprintf(out, cap, "%s", ui_str(k));
        return;
    }
    if (!pad_hd_page_in_use(&fam, &link)) {
        snprintf(out, cap, "%s", ui_str("ui.hd.none-in-use"));
        return;
    }
    snprintf(k, sizeof k, "ui.hd.family.%u", fam);
    snprintf(family, sizeof family, "%s", ui_str(k));
    ui_strf(out, cap, "ui.hd.in-use", "family", family, "link",
            ui_str(link == HD_LINK_BLUETOOTH ? "ui.hd.link.bluetooth" : "ui.hd.link.usb"), NULL);
}
