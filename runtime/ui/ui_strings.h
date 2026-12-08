// The menu's texts: the text keys of the settings table and the menu's own (ui.*), in the menu's language, from
// assets/strings compiled in (tools/settings/strings_c.py). doc: docs/dev/reference/ui.md#texts
#pragma once
#include <stddef.h>

// The menu's language: "en", "pt-BR" (a language the strings have), or "auto": the console's language when the
// strings have it (Portuguese of either kind: pt-BR), English otherwise. Returns the code in use.
const char *ui_strings_language(const char *code);
const char *ui_strings_code(void);   // the language in use
// The text of key in the menu's language; English when that language lacks it; the key itself when no file has it.
const char *ui_str(const char *key);
// The text of key with its {name} placeholders replaced: args are name, value pairs ending with NULL. Returns out.
char *ui_strf(char *out, size_t cap, const char *key, ...);
// The languages the strings have (codes); returns how many.
int ui_strings_languages(const char *const **codes);
