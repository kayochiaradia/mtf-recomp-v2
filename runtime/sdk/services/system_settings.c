// The console's system settings that the services answer from: the system language. A console asks for it at
// setup; here the option `language` picks it, and its default `auto` takes the language of the computer's user
// when the console has it, else American English. doc: docs/dev/reference/services.md#system-settings
//
// Written for mtf-recomp-v2 from switchbrew's "Settings services" (the LanguageCode list: an 8-byte string, the
// language's index in that list is its Language value); no code copied.
#include <stdio.h>
#include <string.h>

#include "base/cfg.h"
#include "base/log.h"
#include "platform/platform.h"
#include "services.h"

// nn::settings::Language order: a LanguageCode's index here is its Language number
static const char *const CODES[SETTINGS_LANGUAGE_COUNT] = {
    "ja", "en-US", "fr", "de", "it", "es", "zh-CN", "ko", "nl", "pt", "ru", "zh-TW", "en-GB", "fr-CA", "es-419",
    "zh-Hans", "zh-Hant", "pt-BR",
};

int settings_language_index(const char *tag) {
    for (int i = 0; i < SETTINGS_LANGUAGE_COUNT; i++)
        if (!strcmp(tag, CODES[i])) return i;
    return -1;
}

// A BCP 47 tag to the console's language: an exact code first, then by the language and its region as the console's
// list splits them (the English, French, Spanish, Portuguese and Chinese variants); -1 when the console has none.
int settings_language_from_tag(const char *tag) {
    int i = settings_language_index(tag);
    if (i >= 0) return i;
    char lang[8] = {0};
    size_t n = strcspn(tag, "-_");
    if (n >= sizeof lang) return -1;
    memcpy(lang, tag, n);
    const char *rest = tag[n] ? tag + n + 1 : "";
    if (!strcmp(lang, "en")) return settings_language_index(!strcmp(rest, "US") || !strcmp(rest, "CA") ? "en-US" : "en-GB");
    if (!strcmp(lang, "fr")) return settings_language_index(!strcmp(rest, "CA") ? "fr-CA" : "fr");
    if (!strcmp(lang, "es")) return settings_language_index(!*rest || !strcmp(rest, "ES") ? "es" : "es-419");
    if (!strcmp(lang, "pt")) return settings_language_index(!strcmp(rest, "BR") ? "pt-BR" : "pt");
    if (!strcmp(lang, "zh"))
        return settings_language_index(strstr(rest, "TW") || strstr(rest, "HK") || strstr(rest, "MO") ||
                                               strstr(rest, "Hant") ? "zh-Hant" : "zh-Hans");
    return settings_language_index(lang);   // ja, de, it, ko, nl, ru
}

int settings_language(void) {
    static int chosen = -1;
    if (chosen >= 0) return chosen;
    const char *opt = cfg_str("language");
    char tag[64] = "";
    if (!strcmp(opt, "auto")) plat_user_language(tag, sizeof tag);
    else snprintf(tag, sizeof tag, "%s", opt);
    int i = *tag ? settings_language_from_tag(tag) : -1;
    if (i < 0) {
        if (strcmp(opt, "auto")) rt_say("settings: the console has no language \"%s\": American English", opt);
        i = 1;
    }
    rt_log("settings: system language %s (option %s, the computer's %s)", CODES[i], opt, *tag ? tag : "unknown");
    chosen = i;
    return i;
}

// The languages of the game's own list (NRO+0x1448B6C, 1.1.1), by the console's index. The game looks for the code it is
// given there and keeps 0, Japanese, when it finds none (NRO+0x11FCBC0); a console never gives it such a code, as it
// picks from the list in the title's control data, which a .nup does not carry.
// doc: docs/dev/reference/services.md#the-games-language
int settings_title_language(int system) {
    switch (system) {
        case 6: return 15;    // zh-CN, the older code of zh-Hans
        case 9: return 17;    // pt: the game's only Portuguese is Brazil's
        case 10: return 1;    // ru: none of the game's; American English, its first language outside Japan
        case 11: return 16;   // zh-TW, the older code of zh-Hant
        default: return system;
    }
}

uint64_t settings_language_code(int index) {
    uint64_t code = 0;
    if (index < 0 || index >= SETTINGS_LANGUAGE_COUNT) return 0;
    memcpy(&code, CODES[index], strlen(CODES[index]));
    return code;
}
