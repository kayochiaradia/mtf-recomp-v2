// The tables of host NVN objects: a tag in the guest object, a record here. doc: docs/dev/reference/nvn-objects.md#object-model
// Written for mtf-recomp-v2. mkw-recomp keeps its whole record inside the guest object; here the object holds only
// the tag, so a record never outgrows the game's SDK object size (nxnative: "Host records must fit the game's SDK
// object sizes") and copies of an object still find their record.
#include "nvn_obj.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The tag sits at +0, except in the command buffer: +0 is the driver's command cursor there, which the game's inlined
// SDK code reads, and +0x48 is a field no driver procedure touches (nvn_cmdbuf.c).
FAMILY_DEFINE(nvn_fam_device, "device", 0x56444e4eu, 0, NvnDevice);
FAMILY_DEFINE(nvn_fam_pool, "memory pool", 0x4c504e4eu, 0, NvnPool);
FAMILY_DEFINE(nvn_fam_texture, "texture", 0x58544e4eu, 0, NvnTexture);
FAMILY_DEFINE(nvn_fam_texpool, "texture pool", 0x50544e4eu, 0, NvnDescPool);
FAMILY_DEFINE(nvn_fam_samppool, "sampler pool", 0x50534e4eu, 0, NvnDescPool);
FAMILY_DEFINE(nvn_fam_program, "program", 0x47504e4eu, 0, NvnProgram);
FAMILY_DEFINE(nvn_fam_sync, "sync", 0x59534e4eu, 0, NvnSync);

static uint64_t g_serial;
uint64_t nvn_serial_next(void) { return __atomic_add_fetch(&g_serial, 1, __ATOMIC_RELAXED); }

#define ID_INDEX(id) ((id) & 0xFFFFFu)
#define ID_GEN(id) ((id) >> 20)

static void **slot(NvnFamily *f, uint32_t index) {
    void **page = f->pages[index >> 10];
    return page ? &page[index & 1023] : NULL;
}

void *nvn_obj_new(NvnFamily *f, void *guest) {
    if (!guest) nvn_fail(f->name, "initialize of a NULL object");
    plat_mutex_lock(&f->lock);
    uint32_t index, gen = 0;
    if (f->nfree) {
        uint32_t old = f->free_ids[--f->nfree];
        index = ID_INDEX(old), gen = (ID_GEN(old) + 1) & 0xFFF;
    } else {
        index = ++f->next;
        if (index >= 1024u * 1024u) nvn_fail(f->name, "more than %u live objects", 1024u * 1024u - 1);
        if (!f->pages[index >> 10] && !(f->pages[index >> 10] = calloc(1024, sizeof(void *))))
            nvn_fail(f->name, "out of host memory");
    }
    NvnHead *h = calloc(1, f->rec_size);
    if (!h) nvn_fail(f->name, "out of host memory");
    h->guest = guest, h->id = index | gen << 20, h->family_magic = f->magic, h->serial = nvn_serial_next();
    *slot(f, index) = h;
    f->live++, f->made++;
    plat_mutex_unlock(&f->lock);
    NvnTag t = {f->magic, h->id};
    memcpy((uint8_t *)guest + f->tag_off, &t, sizeof t);
    return h;
}

void *nvn_obj_find(NvnFamily *f, const void *guest) {
    if (!guest) return NULL;
    NvnTag t;
    memcpy(&t, (const uint8_t *)guest + f->tag_off, sizeof t);
    if (t.magic != f->magic) return NULL;
    void **s = slot(f, ID_INDEX(t.id));
    NvnHead *h = s ? *s : NULL;
    if (!h || h->id != t.id) return NULL;
    if (h->guest != guest) __atomic_fetch_add(&f->copies, 1, __ATOMIC_RELAXED);
    return h;
}

void *nvn_obj_get(NvnFamily *f, const void *guest, const char *proc) {
    void *h = nvn_obj_find(f, guest);
    if (h) return h;
    NvnTag t = {0, 0};
    if (guest) memcpy(&t, (const uint8_t *)guest + f->tag_off, sizeof t);
    nvn_fail(proc, "%p is not a live %s (tag %08x:%08x)", guest, f->name, t.magic, t.id);
}

void nvn_obj_free(NvnFamily *f, void *guest, const char *proc) {
    NvnHead *h = nvn_obj_get(f, guest, proc);
    plat_mutex_lock(&f->lock);
    *slot(f, ID_INDEX(h->id)) = NULL;
    if (f->nfree == f->free_cap) {
        f->free_cap = f->free_cap ? f->free_cap * 2 : 256;
        if (!(f->free_ids = realloc(f->free_ids, f->free_cap * sizeof *f->free_ids))) nvn_fail(proc, "out of host memory");
    }
    f->free_ids[f->nfree++] = h->id;
    f->live--;
    plat_mutex_unlock(&f->lock);
    NvnTag t = {0, 0};
    memcpy((uint8_t *)guest + f->tag_off, &t, sizeof t);
    free(h);
}

void nvn_obj_each(NvnFamily *f, void (*fn)(void *rec, void *ctx), void *ctx) {
    plat_mutex_lock(&f->lock);
    for (uint32_t i = 1; i <= f->next; i++) {
        void **s = slot(f, i);
        if (s && *s) fn(*s, ctx);
    }
    plat_mutex_unlock(&f->lock);
}

void nvn_label(NvnHead *h, const char *s) { snprintf(h->label, sizeof h->label, "%s", s ? s : ""); }

NvnDevice *nvn_device_of(const void *g, const char *proc) { return g ? nvn_obj_get(&nvn_fam_device, g, proc) : NULL; }
NvnPool *nvn_pool_of(const void *g, const char *proc) { return nvn_obj_get(&nvn_fam_pool, g, proc); }
NvnTexture *nvn_texture_of(const void *g, const char *proc) { return nvn_obj_get(&nvn_fam_texture, g, proc); }
NvnProgram *nvn_program_of(const void *g, const char *proc) { return nvn_obj_get(&nvn_fam_program, g, proc); }
NvnSync *nvn_sync_of(const void *g, const char *proc) { return nvn_obj_get(&nvn_fam_sync, g, proc); }

// ---- messages
void nvn_fail(const char *proc, const char *fmt, ...) {
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    rt_fatal("nvn: %s: %s", proc, msg);
}

#define NOTE_SLOTS 256
static struct { char key[96]; uint64_t n; } g_notes[NOTE_SLOTS];
static PlatMutex g_note_lock;

void nvn_note(const char *proc, const char *fmt, ...) {
    char msg[256], key[96];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    snprintf(key, sizeof key, "%s %.*s", proc, 48, fmt);
    plat_mutex_lock(&g_note_lock);
    int i = 0;
    while (i < NOTE_SLOTS && g_notes[i].key[0] && strcmp(g_notes[i].key, key)) i++;
    uint64_t n = 0;
    if (i < NOTE_SLOTS) {
        if (!g_notes[i].key[0]) snprintf(g_notes[i].key, sizeof g_notes[i].key, "%s", key);
        n = ++g_notes[i].n;
    }
    plat_mutex_unlock(&g_note_lock);
    if (n <= 4) rt_log("nvn: %s: %s%s", proc, msg, n == 4 ? " (further ones counted)" : "");
}

void nvn_notes_report(void) {
    for (int i = 0; i < NOTE_SLOTS && g_notes[i].key[0]; i++)
        if (g_notes[i].n > 4) rt_log("nvn: %llu times: %s", (unsigned long long)g_notes[i].n, g_notes[i].key);
}

static uint64_t g_t0;
uint64_t nvn_now_ns(void) {
    uint64_t now = plat_now_ns();
    uint64_t t0 = __atomic_load_n(&g_t0, __ATOMIC_RELAXED);
    if (!t0) {
        __atomic_compare_exchange_n(&g_t0, &t0, now, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
        t0 = __atomic_load_n(&g_t0, __ATOMIC_RELAXED);
    }
    return now - t0 + 1;
}
