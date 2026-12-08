// The menu's texts (see ui_strings.h). doc: docs/dev/reference/ui.md#texts
#include "ui_strings.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "services/services.h"

#if __has_include("ui_strings_data.h")
#include "ui_strings_data.h"
#else   // a build that did not run tools/settings/strings_c.py: the keys show as they are
#define UI_NLANGS 1
#define UI_NKEYS 1
static const char *const UI_LANG_CODES[UI_NLANGS] = {"en"};
static const char *const UI_KEYS[UI_NKEYS] = {""};
static const char *const UI_TEXTS[UI_NLANGS][UI_NKEYS] = {{""}};
#endif

static int g_lang;   // index into UI_LANG_CODES (atomic: the applier sets it on the changing thread)

static int find_lang(const char *code) {
    for (int i = 0; i < UI_NLANGS; i++)
        if (!strcmp(UI_LANG_CODES[i], code)) return i;
    return -1;
}

const char *ui_strings_language(const char *code) {
    int i = code ? find_lang(code) : -1;
    if (i < 0) {   // auto: the console's language, as its code
        uint64_t c = settings_language_code(settings_language());
        char tag[9] = {0};
        memcpy(tag, &c, 8);
        i = !strncmp(tag, "pt", 2) ? find_lang("pt-BR") : find_lang(tag);
        if (i < 0) i = 0;
    }
    __atomic_store_n(&g_lang, i, __ATOMIC_RELAXED);
    return UI_LANG_CODES[i];
}

const char *ui_strings_code(void) { return UI_LANG_CODES[__atomic_load_n(&g_lang, __ATOMIC_RELAXED)]; }

static int cmp_key(const void *k, const void *e) { return strcmp((const char *)k, *(const char *const *)e); }

const char *ui_str(const char *key) {
    if (!key) return "";
    const char *const *e = bsearch(key, UI_KEYS, UI_NKEYS, sizeof *UI_KEYS, cmp_key);
    if (!e) return key;
    const char *t = UI_TEXTS[__atomic_load_n(&g_lang, __ATOMIC_RELAXED)][e - UI_KEYS];
    return t[0] ? t : UI_TEXTS[0][e - UI_KEYS];
}

char *ui_strf(char *out, size_t cap, const char *key, ...) {
    const char *t = ui_str(key);
    size_t n = 0;
    while (*t && n + 1 < cap) {
        const char *close = *t == '{' ? strchr(t, '}') : NULL;
        const char *val = NULL;
        if (close) {
            va_list ap;
            va_start(ap, key);
            for (const char *name; (name = va_arg(ap, const char *));) {
                const char *v = va_arg(ap, const char *);
                if (strlen(name) == (size_t)(close - t - 1) && !strncmp(name, t + 1, (size_t)(close - t - 1))) val = v;
            }
            va_end(ap);
        }
        if (val) {
            while (*val && n + 1 < cap) out[n++] = *val++;
            t = close + 1;
        } else {
            out[n++] = *t++;
        }
    }
    if (cap) out[n] = 0;
    return out;
}

int ui_strings_languages(const char *const **codes) {
    *codes = UI_LANG_CODES;
    return UI_NLANGS;
}
