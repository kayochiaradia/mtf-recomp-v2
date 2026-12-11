// The menu's texts: the text keys of the settings table and the menu's own (ui.*), in the menu's language, from
// assets/strings compiled in (tools/settings/strings_c.py). doc: docs/dev/reference/ui.md#texts
#pragma once
#include <stddef.h>

#include "ui_font.h"

// The menu's language: a code of assets/strings/languages.tsv ("en", "pt-BR", "zh-Hant", ...), or "auto" (any other
// value): the language the list gives the console's language (system_settings.c; both Portuguese pick pt-BR), English
// when none. Returns the code in use.
const char *ui_strings_language(const char *code);
const char *ui_strings_code(void);   // the language in use
UiFace ui_strings_face(void);        // the text font the language in use looks in first (ui_fonts_prefer)
// The text of key in the menu's language; English when that language lacks it; the key itself when no file has it.
const char *ui_str(const char *key);
// The text of key with its {name} placeholders replaced: args are name, value pairs ending with NULL. Returns out.
char *ui_strf(char *out, size_t cap, const char *key, ...);
// The languages the strings have (codes, in the list's order: English first); returns how many.
int ui_strings_languages(const char *const **codes);
// The keys (sorted), and one language's own text of key number `key` (the self-tests' glyph check); "" out of range.
int ui_strings_keys(const char *const **keys);
const char *ui_strings_text(int lang, int key);
