// The tag source, the virtual amiibo and the listeners. doc: docs/dev/reference/amiibo.md#the-tag-source
// Lock order: the notify lock (calls to listeners), then a listener's own locks, then `lock` here. `lock` is never
// held while a listener runs.
#include "nfc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "amiibo_record.h"
#include "base/cfg.h"
#include "base/log.h"
#include "platform/platform.h"

#define MAX_LISTENERS 16

static int none_held(const NfcSource *self, AmiiboTag *out) {
    (void)self, (void)out;
    return 0;
}
const NfcSource NFC_SOURCE_NONE = {"nothing presented", none_held};

static PlatMutex g_lock, g_notify;
static const NfcSource *g_src = &NFC_SOURCE_NONE;
static struct { NfcListener fn; void *ctx; } g_lis[MAX_LISTENERS];
static int g_watchers, g_option_done, g_thread;
static char g_last_line[300], g_have_line;

static void notify(void) {
    plat_mutex_lock(&g_notify);
    for (int i = 0; i < MAX_LISTENERS; i++) {
        NfcListener fn;
        void *ctx;
        plat_mutex_lock(&g_lock);
        fn = g_lis[i].fn, ctx = g_lis[i].ctx;
        plat_mutex_unlock(&g_lock);
        if (fn) fn(ctx);
    }
    plat_mutex_unlock(&g_notify);
}

const NfcSource *nfc_source(void) {
    plat_mutex_lock(&g_lock);
    const NfcSource *s = g_src;
    plat_mutex_unlock(&g_lock);
    return s;
}

void nfc_use_source(const NfcSource *s) {
    plat_mutex_lock(&g_lock);
    g_src = s ? s : &NFC_SOURCE_NONE;
    plat_mutex_unlock(&g_lock);
    notify();
}

int nfc_held(AmiiboTag *out) {
    const NfcSource *s = nfc_source();
    return s->held(s, out);
}

int nfc_listen(NfcListener fn, void *ctx) {
    int id = -1;
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < MAX_LISTENERS && id < 0; i++)
        if (!g_lis[i].fn) g_lis[i].fn = fn, g_lis[i].ctx = ctx, id = i;
    plat_mutex_unlock(&g_lock);
    return id;
}

void nfc_unlisten(int id) {
    if (id < 0 || id >= MAX_LISTENERS) return;
    plat_mutex_lock(&g_notify);   // waits for a notification in progress
    plat_mutex_lock(&g_lock);
    g_lis[id].fn = NULL, g_lis[id].ctx = NULL;
    plat_mutex_unlock(&g_lock);
    plat_mutex_unlock(&g_notify);
}

// ---- the virtual amiibo
static AmiiboTag g_tag;
static int g_has_tag;

static int virtual_held(const NfcSource *self, AmiiboTag *out) {
    (void)self;
    plat_mutex_lock(&g_lock);
    int on = g_has_tag;
    if (on) *out = g_tag;
    plat_mutex_unlock(&g_lock);
    return on;
}
static const NfcSource VIRTUAL = {"virtual amiibo", virtual_held};

int nfc_present_tag(const AmiiboTag *tag) {
    int had;
    plat_mutex_lock(&g_lock);
    had = g_has_tag;
    plat_mutex_unlock(&g_lock);
    if (had) nfc_remove();   // the listeners see the old figure leave before the new one arrives
    plat_mutex_lock(&g_lock);
    g_tag = *tag, g_has_tag = 1;
    plat_mutex_unlock(&g_lock);
    nfc_use_source(&VIRTUAL);
    char hex[AMIIBO_UID_LEN * 2 + 1];
    amiibo_uid_hex(tag->uid, hex);
    rt_log("amiibo: presented %s (character %#06x, variant %u, figure type %u, model %u, series %u)", hex,
           tag->model.character, tag->model.variant, tag->model.figure_type, tag->model.number, tag->model.series);
    return 1;
}

void nfc_remove(void) {
    plat_mutex_lock(&g_lock);
    int had = g_has_tag;
    g_has_tag = 0;
    plat_mutex_unlock(&g_lock);
    if (!had) return;
    nfc_use_source(NULL);
    rt_log("amiibo: removed from the reader");
}

static int is_absolute(const char *p) { return p[0] == '/' || p[0] == '\\' || (p[0] && p[1] == ':'); }

static int read_dump(const char *path, AmiiboTag *t, char *why, size_t cap) {
    uint64_t n = 0;
    uint8_t *raw = plat_file_read(path, &n);
    if (!raw) {
        snprintf(why, cap, "%s cannot be read", path);
        return 0;
    }
    int ok = amiibo_parse(raw, (size_t)n, t, why, cap);
    free(raw);
    return ok;
}

int nfc_present(const char *path, char *why, size_t cap) {
    char full[1200], local[300];
    if (!why || !cap) why = local, cap = sizeof local;
    snprintf(full, sizeof full, "%s", path);
    if (!plat_file_exists(full) && !is_absolute(path)) snprintf(full, sizeof full, "%s/%s", cfg_str("amiibo-dir"), path);
    AmiiboTag t;
    if (!read_dump(full, &t, why, cap)) {
        rt_log("amiibo: %s: %s", full, why);
        return 0;
    }
    return nfc_present_tag(&t);
}

int nfc_register_held(const char *nickname) {
    AmiiboTag t;
    AmiiboRecord r;
    if (!nfc_held(&t) || amiibo_record_load(t.uid, &r) < 0) return 0;
    amiibo_record_register(&r, nickname);
    return amiibo_record_save(&r);
}

typedef struct { NfcAmiiboInfo *out; int cap, n; const char *dir; } ListCtx;
static int list_one(void *ctx, const char *name, int is_dir, uint64_t size) {
    ListCtx *c = ctx;
    if (is_dir || (size != 532 && size != 540 && size != 572) || strlen(name) >= sizeof c->out->file) return 1;
    char path[1200], why[200];
    AmiiboTag t;
    snprintf(path, sizeof path, "%s/%s", c->dir, name);
    if (!read_dump(path, &t, why, sizeof why)) return 1;
    if (c->n < c->cap) {
        NfcAmiiboInfo *o = &c->out[c->n];
        snprintf(o->file, sizeof o->file, "%s", name);
        amiibo_uid_hex(t.uid, o->uid);
        o->model = t.model;
    }
    c->n++;
    return 1;
}

int nfc_list(NfcAmiiboInfo *out, int cap) {
    ListCtx c = {out, cap, 0, cfg_str("amiibo-dir")};
    plat_dir_list(c.dir, list_one, &c);
    return c.n;
}

// ---- the development trigger
static void apply_line(const char *line) {
    char why[200];
    if (!strcmp(line, "remove") || !*line) {
        nfc_remove();
        return;
    }
    if (!nfc_present(line, why, sizeof why)) rt_log("amiibo: present.txt asks for %s, which is not usable: %s", line, why);
}

static void poll_control(void) {
    char path[1200];
    snprintf(path, sizeof path, "%s/present.txt", cfg_str("amiibo-dir"));
    uint64_t n = 0;
    uint8_t *raw = plat_file_read(path, &n);
    if (!raw) return;
    char line[300];
    size_t k = 0;
    while (k < n && raw[k] != '\n' && raw[k] != '\r' && k < sizeof line - 1) line[k] = (char)raw[k], k++;
    line[k] = 0;
    free(raw);
    while (k && (line[k - 1] == ' ' || line[k - 1] == '\t')) line[--k] = 0;
    plat_mutex_lock(&g_lock);
    int same = g_have_line && !strcmp(line, g_last_line);
    if (!same) snprintf(g_last_line, sizeof g_last_line, "%s", line), g_have_line = 1;
    plat_mutex_unlock(&g_lock);
    if (!same) apply_line(line);
}

static void watcher(void *arg) {
    (void)arg;
    for (;;) {
        plat_sleep_ns(200 * 1000000ull);
        plat_mutex_lock(&g_lock);
        int on = g_watchers > 0;
        plat_mutex_unlock(&g_lock);
        if (on) poll_control();
    }
}

void nfc_watch(int on) {
    int first_option = 0, start = 0;
    plat_mutex_lock(&g_lock);
    g_watchers += on ? 1 : -1;
    if (g_watchers < 0) g_watchers = 0;
    if (on && !g_option_done) g_option_done = first_option = 1;
    if (on && !g_thread) g_thread = start = 1;
    plat_mutex_unlock(&g_lock);
    if (first_option && *cfg_str("amiibo")) {
        char why[200];
        if (!nfc_present(cfg_str("amiibo"), why, sizeof why)) rt_log("amiibo: option amiibo: %s", why);
    }
    if (start) {
        PlatThread *t = plat_thread_start(watcher, NULL, 1 << 20, "amiibo-watch");
        if (t) plat_thread_detach(t);
        else rt_log("amiibo: the watcher thread did not start; present.txt is read at each search only");
    }
    if (on) poll_control();
}
