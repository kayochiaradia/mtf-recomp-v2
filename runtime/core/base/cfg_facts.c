// doc: docs/dev/reference/settings.md#the-facts-file
#include "cfg_facts.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cfg_file.h"
#include "log.h"
#include "platform/platform.h"

// A device's name is one field of a line: its tabs and line ends become spaces.
static void one_field(char *s) {
    for (; *s; s++)
        if ((unsigned char)*s < ' ') *s = ' ';
}

static void compose(CfgStore *s, CfgText *t) {
    cfg_text_add(t, "facts\t1\n");
    for (int i = 0; i < CFG_CAP_COUNT; i++) {
        cfg_text_add(t, "capability\t"), cfg_text_add(t, CFG_CAPABILITY_NAMES[i]);
        cfg_text_add(t, cfg_store_has(s, (CfgCapability)i) == 1 ? "\t1\n" : "\t0\n");
    }
    static const struct { CfgList list; const char *head; } LISTS[] = {
        {CFG_LIST_GPUS, "gpus\t"}, {CFG_LIST_DISPLAYS, "displays\t"}, {CFG_LIST_DISPLAY_MODES, "display-modes\t"}};
    char value[128], name[256];
    for (size_t l = 0; l < sizeof LISTS / sizeof *LISTS; l++)
        for (int i = 0; cfg_store_list_item(s, LISTS[l].list, i, value, sizeof value, name, sizeof name); i++) {
            one_field(value), one_field(name);
            cfg_text_add(t, LISTS[l].head), cfg_text_add(t, value), cfg_text_add(t, "\t"), cfg_text_add(t, name);
            cfg_text_add(t, "\n");
        }
}

static int same_as_file(const char *path, const CfgText *t) {
    uint64_t n = 0;
    void *old = plat_file_read(path, &n);
    int same = old && n == t->n && !memcmp(old, t->p, t->n);
    free(old);
    return same;
}

int cfg_facts_save(CfgStore *s) {
    const char *settings = cfg_store_path(s);
    const char *a = strrchr(settings, '/'), *b = strrchr(settings, '\\');
    const char *cut = a > b ? a : b;
    if (!cut) return 0;   // a run without a settings file (the self-tests)
    char path[1300];
    snprintf(path, sizeof path, "%.*s/" CFG_FACTS_FILE, (int)(cut - settings), settings);
    CfgText t = {0};
    compose(s, &t);
    int ok = !t.failed;
    if (ok && !same_as_file(path, &t)) {
        char dir[1200];
        snprintf(dir, sizeof dir, "%.*s", (int)(cut - settings), settings);
        ok = plat_mkdir_p(dir) && plat_file_replace(path, t.p, t.n);
        if (ok) rt_log("cfg: this PC's facts for the launcher are in %s", path);
        else rt_log("cfg: %s cannot be written: the launcher offers fewer graphics options", path);
    }
    cfg_text_free(&t);
    return ok;
}
