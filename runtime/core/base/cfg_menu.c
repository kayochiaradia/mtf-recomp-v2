// The settings menu's interface over a store: declarations in menu order, a row's state, set, restore, the lists.
// doc: docs/dev/reference/settings.md#the-menus-interface
#include "cfg_menu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int cfg_menu_tabs(const CfgStore *s, int *pages, int cap) {
    const CfgTable *t = cfg_store_table(s);
    int n = 0;
    for (int p = 0; p < t->npages; p++)
        if (t->pages[p].flags & CFG_PAGE_TAB) {
            if (n < cap) pages[n] = p;
            n++;
        }
    return n;
}

int cfg_menu_page_sections(const CfgStore *s, int page, int *sections, int cap) {
    const CfgTable *t = cfg_store_table(s);
    int n = 0;
    for (int i = 0; i < t->nsections; i++)
        if (t->sections[i].page == page) {
            if (n < cap) sections[n] = i;
            n++;
        }
    return n;
}

int cfg_menu_section_rows(const CfgStore *s, int section, int *rows, int cap) {
    const CfgTable *t = cfg_store_table(s);
    int n = 0;
    for (int i = 0; i < t->nrows; i++)
        if (t->rows[i].section == section) {
            if (n < cap) rows[n] = i;
            n++;
        }
    return n;
}

int cfg_menu_row(const CfgStore *s, const char *id) {
    const CfgTable *t = cfg_store_table(s);
    for (int i = 0; i < t->nrows; i++)
        if (!strcmp(t->rows[i].id, id)) return i;
    return -1;
}

int cfg_menu_page(const CfgStore *s, const char *id) {
    const CfgTable *t = cfg_store_table(s);
    for (int i = 0; i < t->npages; i++)
        if (!strcmp(t->pages[i].id, id)) return i;
    return -1;
}

// Two values of option o alike: as numbers for a number or a boolean (the command line may write 0x10 for 16).
static int same_value(const CfgOption *o, const char *a, const char *b) {
    if (o->type == CFG_STR) return !strcmp(a, b);
    char *ea, *eb;
    long long x = strtoll(a, &ea, 0), y = strtoll(b, &eb, 0);
    return *a && *b && !*ea && !*eb ? x == y : !strcmp(a, b);
}

// Portable settings can name an engine missing from this PC. Project the same effective value into the
// row, its child rules and the choice list, leaving the saved preference untouched.
// doc: docs/dev/reference/settings.md#values-a-pc-may-lack
static int menu_value(CfgStore *s, int option, char *value, size_t cap) {
    int waits = cfg_store_shown(s, option, value, cap);
    int row = cfg_store_table(s)->options[option].row;
    if (row >= 0 && !cfg_menu_offered(s, row, value))
        snprintf(value, cap, "%s", cfg_store_default(s, option));
    return waits;
}

// doc: docs/dev/reference/settings.md#when-a-row-is-shown
static CfgShown shown(CfgStore *s, const CfgRow *r, int *rule, int *about) {
    for (int k = 0; k < r->nrules; k++) {
        const CfgRule *u = &r->rules[k];
        *rule = k;
        if (u->kind == CFG_RULE_CAPABILITY) {
            *about = u->capability;
            if (cfg_store_has(s, (CfgCapability)u->capability) != 1) return CFG_HIDDEN_CAPABILITY;
            continue;
        }
        char v[256];
        menu_value(s, u->option, v, sizeof v);
        const CfgOption *o = &cfg_store_table(s)->options[u->option];
        int in = 0;
        for (int i = 0; i < u->nvalues; i++) in |= same_value(o, v, u->values[i]);
        *about = u->option;
        if (in == u->negate) return CFG_HIDDEN_SETTING;
    }
    *rule = *about = -1;
    return CFG_SHOWN;
}

// ---- presets: a row whose value is its rows'. doc: docs/dev/reference/settings.md#presets
// The level of preset p whose values its rows all show; -1: none (Custom).
static int preset_level(CfgStore *s, const CfgPreset *p) {
    const CfgTable *t = cfg_store_table(s);
    for (int l = 0; l < p->nlevels; l++) {
        int all = 1;
        for (int k = 0; k < p->nmembers && all; k++) {
            int o = t->rows[p->members[k]].option;
            char v[256];
            cfg_store_shown(s, o, v, sizeof v);
            all = same_value(&t->options[o], v, p->levels[l].values[k]);
        }
        if (all) return l;
    }
    return -1;
}

static void preset_state(CfgStore *s, const CfgPreset *p, CfgRowState *out) {
    const CfgTable *t = cfg_store_table(s);
    int l = preset_level(s, p);
    snprintf(out->value, sizeof out->value, "%s", l >= 0 ? p->levels[l].value : CFG_PRESET_CUSTOM);
    out->value_text = l >= 0 ? p->levels[l].label : p->custom_label;
    out->at_default = 1;
    for (int k = 0; k < p->nmembers; k++) {
        int o = t->rows[p->members[k]].option;
        char v[256];
        out->pending_restart |= cfg_store_shown(s, o, v, sizeof v);
        out->at_default &= same_value(&t->options[o], v, cfg_store_default(s, o));
    }
}

// Every row's check first, then the rows set: a level is all of its values or none.
static CfgSetResult preset_set(CfgStore *s, const CfgRow *r, const char *value, char *why, size_t cap) {
    const CfgTable *t = cfg_store_table(s);
    const CfgPreset *p = r->preset;
    if (!strcmp(value, CFG_PRESET_CUSTOM)) return CFG_SET_SAME;
    int l = 0;
    while (l < p->nlevels && strcmp(p->levels[l].value, value)) l++;
    if (l == p->nlevels) return snprintf(why, cap, "not one of %s's levels", r->id), CFG_SET_BAD_VALUE;
    for (int k = 0; k < p->nmembers; k++)
        if (!cfg_store_valid(s, t->rows[p->members[k]].option, p->levels[l].values[k], why, cap))
            return CFG_SET_BAD_VALUE;
    int n = 0;
    for (int k = 0; k < p->nmembers; k++)
        n += cfg_store_choose(s, t->rows[p->members[k]].option, p->levels[l].values[k]);
    return n ? CFG_SET_DONE : CFG_SET_SAME;
}

void cfg_menu_row_state(CfgStore *s, int row, CfgRowState *out) {
    const CfgTable *t = cfg_store_table(s);
    memset(out, 0, sizeof *out);
    if (row < 0 || row >= t->nrows) return;
    const CfgRow *r = &t->rows[row];
    out->shown = shown(s, r, &out->rule, &out->about);
    if (r->preset) preset_state(s, r->preset, out);
    if (r->option < 0) return;
    const CfgOption *o = &t->options[r->option];
    out->pending_restart = menu_value(s, r->option, out->value, sizeof out->value);
    out->at_default = same_value(o, out->value, cfg_store_default(s, r->option));
    cfg_store_from(s, r->option, out->from, sizeof out->from);
    if (r->kind == CFG_KIND_LINK) out->value_text = out->at_default ? r->value_default : r->value_changed;
    for (int c = 0; c < r->nchoices; c++)
        if (same_value(o, r->choices[c].value, out->value)) out->value_text = r->choices[c].label;
}

// A value offered only while this PC has a capability. doc: docs/dev/reference/settings.md#values-a-pc-may-lack
static int offered(CfgStore *s, const CfgChoice *c) {
    return !c->needs || cfg_store_has(s, (CfgCapability)(c->needs - 1)) == 1;
}

int cfg_menu_offered(CfgStore *s, int row, const char *value) {
    const CfgTable *t = cfg_store_table(s);
    if (row < 0 || row >= t->nrows) return 0;
    const CfgRow *r = &t->rows[row];
    if (r->option < 0) return 1;
    for (int c = 0; c < r->nchoices; c++)
        if (same_value(&t->options[r->option], r->choices[c].value, value)) return offered(s, &r->choices[c]);
    return 1;   // not one of its choices: a list's item, a slider's number, a command line's own value
}

int cfg_menu_choices(CfgStore *s, int row, CfgChoiceItem *out, int cap) {
    const CfgTable *t = cfg_store_table(s);
    if (row < 0 || row >= t->nrows) return 0;
    const CfgRow *r = &t->rows[row];
    int n = 0;
    if (r->preset) {
        const CfgPreset *p = r->preset;
        for (int l = 0; l < p->nlevels; l++, n++)
            if (n < cap) {
                out[n] = (CfgChoiceItem){.label = p->levels[l].label, .help = p->levels[l].help};
                snprintf(out[n].value, sizeof out[n].value, "%s", p->levels[l].value);
            }
        if (preset_level(s, p) < 0) {
            if (n < cap)
                out[n] = (CfgChoiceItem){.value = CFG_PRESET_CUSTOM, .label = p->custom_label, .help = p->custom_help};
            n++;
        }
        return n;
    }
    for (int c = 0; c < r->nchoices; c++) {
        if (!offered(s, &r->choices[c])) continue;
        if (n < cap) {
            out[n] = (CfgChoiceItem){.label = r->choices[c].label, .help = r->choices[c].help};
            snprintf(out[n].value, sizeof out[n].value, "%s", r->choices[c].value);
        }
        n++;
    }
    if (r->list < 0) return n;
    for (int i = 0;; i++, n++) {
        CfgChoiceItem item = {0};
        if (!cfg_store_list_item(s, (CfgList)r->list, i, item.value, sizeof item.value, item.name, sizeof item.name))
            break;
        if (n < cap) out[n] = item;
    }
    return n;
}

CfgSetResult cfg_menu_set(CfgStore *s, int row, const char *value, char *why, size_t cap) {
    const CfgTable *t = cfg_store_table(s);
    if (row < 0 || row >= t->nrows) return snprintf(why, cap, "no such row"), CFG_SET_NO_ROW;
    const CfgRow *r = &t->rows[row];
    if (r->preset) return preset_set(s, r, value, why, cap);
    if (r->option < 0) return snprintf(why, cap, "%s has no value to set", r->id), CFG_SET_NO_VALUE;
    if (!cfg_store_valid(s, r->option, value, why, cap)) return CFG_SET_BAD_VALUE;
    if (!cfg_menu_offered(s, row, value))
        return snprintf(why, cap, "[not-offered] %s: %s cannot run on this PC now", r->id, value), CFG_SET_BAD_VALUE;
    return cfg_store_choose(s, r->option, value) ? CFG_SET_DONE : CFG_SET_SAME;
}

// The pages a restore of page covers: it and the pages its links open, and theirs.
static void covered(const CfgTable *t, int page, unsigned char *in) {
    in[page] = 1;
    for (int grew = 1; grew;) {
        grew = 0;
        for (int i = 0; i < t->nrows; i++) {
            const CfgRow *r = &t->rows[i];
            if (in[r->page] && r->kind == CFG_KIND_LINK && r->opens >= 0 && !in[r->opens]) in[r->opens] = 1, grew = 1;
        }
    }
}

// doc: docs/dev/reference/settings.md#restoring-defaults
int cfg_menu_restore(CfgStore *s, CfgRestore what, int index) {
    const CfgTable *t = cfg_store_table(s);
    unsigned char pages[256] = {0};
    const CfgPreset *p = what == CFG_RESTORE_ROW && index >= 0 && index < t->nrows ? t->rows[index].preset : NULL;
    if (p) {
        int n = 0;
        for (int k = 0; k < p->nmembers; k++) {
            int o = t->rows[p->members[k]].option;
            n += cfg_store_choose(s, o, cfg_store_default(s, o));
        }
        return n;
    }
    if (what == CFG_RESTORE_PAGE) {
        if (index < 0 || index >= t->npages || t->npages > (int)sizeof pages) return 0;
        covered(t, index, pages);
    }
    int n = 0;
    for (int i = 0; i < t->nrows; i++) {
        const CfgRow *r = &t->rows[i];
        if (r->option < 0) continue;
        int skip = what == CFG_RESTORE_ROW ? i != index
                                           : (r->flags & CFG_ROW_NO_RESTORE) || (what == CFG_RESTORE_PAGE && !pages[r->page]);
        if (!skip) n += cfg_store_choose(s, r->option, cfg_store_default(s, r->option));
    }
    return n;
}

int cfg_menu_restart_list(CfgStore *s, int *rows, int cap) {
    const CfgTable *t = cfg_store_table(s);
    int n = 0;
    for (int i = 0; i < t->nrows; i++) {
        char v[256];
        if (t->rows[i].option < 0 || !cfg_store_shown(s, t->rows[i].option, v, sizeof v)) continue;
        if (n < cap) rows[n] = i;
        n++;
    }
    return n;
}

int cfg_menu_advanced_changed(CfgStore *s, int *rows, int cap) {
    const CfgTable *t = cfg_store_table(s);
    int n = 0;
    for (int i = 0; i < t->nrows; i++) {
        const CfgRow *r = &t->rows[i];
        if (!(r->flags & CFG_ROW_ADVANCED) || r->option < 0) continue;
        if (same_value(&t->options[r->option], cfg_store_get(s, r->option), cfg_store_default(s, r->option))) continue;
        if (n < cap) rows[n] = i;
        n++;
    }
    return n;
}

// doc: docs/dev/reference/settings.md#appliers-and-capabilities
int cfg_menu_live_unwatched(CfgStore *s, int *rows, int cap) {
    const CfgTable *t = cfg_store_table(s);
    int n = 0;
    for (int i = 0; i < t->nrows; i++) {
        const CfgRow *r = &t->rows[i];
        if (r->option < 0 || r->applies != CFG_APPLIES_LIVE || cfg_store_watchers(s, r->option)) continue;
        if (n < cap) rows[n] = i;
        n++;
    }
    return n;
}
