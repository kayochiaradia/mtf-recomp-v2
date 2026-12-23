// The pages the menu fills itself (see ui_pages.h). doc: docs/dev/reference/ui.md#the-pages
#include "ui_pages.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "input/pad_buttons.h"
#include "input/pad_map.h"
#include "nfc/nfc.h"
#include "ui_strings.h"

struct UiAmiibo {
    NfcAmiiboInfo list[UI_MAX_AMIIBO];
    int n;
};

void ui_pages_opened(UiMenu *m) {
    if (ui_menu_page_kind(m) != UI_PAGE_AMIIBO) return;
    if (!m->amiibo && !(m->amiibo = calloc(1, sizeof *m->amiibo))) return;
    m->amiibo->n = nfc_list(m->amiibo->list, UI_MAX_AMIIBO);
    if (m->amiibo->n > UI_MAX_AMIIBO) m->amiibo->n = UI_MAX_AMIIBO;
}

void ui_pages_free(UiMenu *m) {
    free(m->amiibo);
    m->amiibo = NULL;
}

static void push(UiMenu *m, UiItemKind k, int index) {
    if (m->nitems < UI_MAX_ITEMS) m->items[m->nitems++] = (UiItem){(uint8_t)k, (int16_t)index};
}

// ---- the keyboard's keys
void ui_pages_keys(UiMenu *m) {
    for (int t = 0; t < MAP_TARGETS; t++) push(m, UI_IT_KEY, t);
}

// The keyboard-map value as it is shown (a change waiting for a restart included).
static void key_spec(UiMenu *m, char *out, size_t cap) {
    CfgRowState st;
    cfg_menu_row_state(m->store, cfg_menu_row(m->store, "keyboard-map"), &st);
    snprintf(out, cap, "%s", st.value[0] ? st.value : "default");
}

int ui_menu_key_names(UiMenu *m, int target, char *out, size_t cap) {
    char spec[256], why[128];
    KeyMap km, def;
    key_spec(m, spec, sizeof spec);
    if (!pad_map_keyboard(spec, &km, why, sizeof why)) pad_map_keyboard("default", &km, why, sizeof why);
    pad_map_keyboard("default", &def, why, sizeof why);
    size_t n = 0;
    out[0] = 0;
    for (int k = 0; k < MAP_KEYS_PER_TARGET; k++)
        if (km.keys[target][k] != PLAT_KEY_NONE && n < cap)
            n += (size_t)snprintf(out + n, cap - n, "%s%s", n ? " / " : "", pad_map_key_name(km.keys[target][k]));
    if (!out[0]) snprintf(out, cap, "%s", ui_str("ui.keys.none"));
    return !memcmp(km.keys[target], def.keys[target], sizeof def.keys[target]);
}

void ui_pages_key_set(UiMenu *m, int target, int key, uint64_t now) {
    char spec[256], out[512] = "", items[256];
    key_spec(m, spec, sizeof spec);
    snprintf(items, sizeof items, "%s", strcmp(spec, "default") ? spec : "");
    const char *name = pad_map_target_name(target);
    size_t n = 0, len = strlen(name);
    for (char *save = NULL, *it = strtok_r(items, ",", &save); it; it = strtok_r(NULL, ",", &save))
        if (!(strncmp(it, name, len) == 0 && it[len] == '='))   // the target's old keys go
            n += (size_t)snprintf(out + n, sizeof out - n, "%s%s", n ? "," : "", it);
    if (key > PLAT_KEY_NONE && key < PLAT_KEY_COUNT)
        n += (size_t)snprintf(out + n, sizeof out - n, "%s%s=%s", n ? "," : "", name, pad_map_key_name((PlatKey)key));
    ui_menu_set(m, cfg_menu_row(m->store, "keyboard-map"), n ? out : "default", now);
}

// ---- a gamepad's buttons
void ui_pages_buttons(UiMenu *m) {
    for (int t = 0; t < PAD_BUTTON_COUNT; t++) push(m, UI_IT_BUTTON, t);
}

static PadLayout layout_shown(UiMenu *m) {
    CfgRowState st;
    char why[256];
    PadLayout l;
    cfg_menu_row_state(m->store, cfg_menu_row(m->store, "gamepad-map"), &st);
    pad_layout_parse(st.value[0] ? st.value : "default", &l, why, sizeof why);   // the usual one when it does not parse
    return l;
}

int ui_menu_button_name(UiMenu *m, int target, char *out, size_t cap) {
    int source = pad_layout_source(layout_shown(m), target);
    char key[32];
    snprintf(key, sizeof key, "ui.target.%s", pad_map_target_name(source));
    snprintf(out, cap, "%s", ui_str(key));
    return source == target;
}

void ui_pages_button_set(UiMenu *m, int target, int source, uint64_t now) {
    if (source < 0 || source >= PAD_BUTTON_COUNT) return;
    char text[256];
    pad_layout_text(pad_layout_bind(layout_shown(m), target, source), text, sizeof text);
    ui_menu_set(m, cfg_menu_row(m->store, "gamepad-map"), text, now);
}

// ---- amiibo
void ui_pages_amiibo(UiMenu *m) {
    push(m, UI_IT_AMIIBO, -1);
    for (int i = 0; m->amiibo && i < m->amiibo->n; i++) push(m, UI_IT_AMIIBO, i);
}

const char *ui_menu_amiibo(const UiMenu *m, int i, char *model, size_t cap) {
    if (!m->amiibo || i < 0 || i >= m->amiibo->n) return NULL;
    const NfcAmiiboInfo *a = &m->amiibo->list[i];
    snprintf(model, cap, "%04X-%02X-%04X  ·  %s", a->model.character, a->model.variant, a->model.number, a->uid);
    const char *slash = strrchr(a->file, '/'), *bslash = strrchr(a->file, '\\');
    if (bslash > slash) slash = bslash;
    return slash ? slash + 1 : a->file;
}

const char *ui_menu_amiibo_held(const UiMenu *m) {
    AmiiboTag t;
    if (!nfc_held(&t)) return NULL;
    char uid[AMIIBO_UID_LEN * 2 + 1];
    amiibo_uid_hex(t.uid, uid);
    for (int i = 0; m->amiibo && i < m->amiibo->n; i++)
        if (!strcmp(m->amiibo->list[i].uid, uid)) {
            char model[96];
            return ui_menu_amiibo(m, i, model, sizeof model);
        }
    return ui_str("ui.amiibo.held-other");
}

void ui_pages_amiibo_hold(UiMenu *m, int i, uint64_t now) {
    char text[320], why[256] = "";
    if (i < 0) {
        nfc_remove();
        snprintf(m->note, sizeof m->note, "%s", ui_str("ui.note.amiibo-removed"));
    } else if (m->amiibo && i < m->amiibo->n && nfc_present(m->amiibo->list[i].file, why, sizeof why)) {
        char model[96];
        snprintf(m->note, sizeof m->note, "%s", ui_strf(text, sizeof text, "ui.note.amiibo-held", "name",
                                                         ui_menu_amiibo(m, i, model, sizeof model), NULL));
    } else {
        snprintf(m->note, sizeof m->note, "%s", why[0] ? why : ui_str("ui.amiibo.none"));
    }
    m->note_until_ns = now + 4000000000ull;
}

// ---- About
void ui_pages_about(UiMenu *m) {
    for (int f = 0; f < UI_FACTS; f++) push(m, UI_IT_FACT, f);
}

void ui_menu_fact(const UiMenu *m, UiFact f, char *out, size_t cap) {
    const UiAbout *a = &m->about;
    const char *v = f == UI_FACT_VERSION ? a->version : f == UI_FACT_GPU ? a->gpu : f == UI_FACT_DRIVER ? a->driver :
                    f == UI_FACT_DATA ? a->data_dir : f == UI_FACT_SETTINGS ? a->settings : ui_str("ui.about.licences");
    snprintf(out, cap, "%s", v && v[0] ? v : "-");
}
