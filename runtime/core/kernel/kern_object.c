// Kernel objects, the handle table and events. doc: docs/dev/reference/kernel.md#handles
// Adapted from mkw-recomp runtime/core/kernel/kernel.c (handles, events) @ 6de36c19aea8e8818a0b20ae403e7e72a40a162a
// (MIT, Copyright (c) 2026 Adrià). Changed: handle values in Horizon's format (linear id << 15 | slot) instead of
// 0x1000 + slot, a table as large as the NPDM's HandleTableSize capability, reference-counted objects, and the
// readable side of an event as its own object.
#include <stdlib.h>
#include <string.h>

#include "base/log.h"
#include "base/result.h"
#include "kern_int.h"
#include "memory/mem.h"

void obj_init(KObject *o, int type, void (*destroy)(KObject *), int (*signaled)(KObject *)) {
    memset(o, 0, sizeof *o);
    o->type = type;
    o->refs = 1;
    o->destroy = destroy;
    o->signaled = signaled;
}

int kern_obj_type(const KObject *o) { return o->type; }

void kern_obj_ref(KObject *o) {
    kern_lock();
    o->refs++;
    kern_unlock();
}

static void unref_locked(KObject *o, KObject **dead) {
    if (--o->refs == 0) *dead = o;
}

void kern_obj_unref(KObject *o) {
    KObject *dead = NULL;
    kern_lock();
    unref_locked(o, &dead);
    kern_unlock();
    if (dead && dead->destroy) dead->destroy(dead);   // outside G: a session's close reaches its service
}

// ---- handle table
typedef struct { KObject *o; uint16_t lid; } HandleEntry;
static HandleEntry *g_table;
static int g_size, g_used;
static uint16_t g_next_lid = 1;

static void table_init(void) {
    if (g_table) return;
    g_size = kern_process()->handle_table_size;
    g_table = calloc((size_t)g_size, sizeof *g_table);
    if (!g_table) {
        rt_say("kernel: no host memory for the handle table");
        plat_exit(70);
    }
}

uint32_t handle_add_locked(KObject *o, uint32_t *out) {
    table_init();
    for (int i = 0; i < g_size; i++) {
        if (g_table[i].o) continue;
        uint16_t lid = g_next_lid;
        g_next_lid = g_next_lid == 0x7fff ? 1 : g_next_lid + 1;
        g_table[i] = (HandleEntry){o, lid};
        o->refs++;
        g_used++;
        *out = ((uint32_t)lid << 15) | (uint32_t)i;
        return R_OK;
    }
    return R_OUT_OF_HANDLES;
}

uint32_t kern_handle_add(KObject *o, uint32_t *out) {
    kern_lock();
    uint32_t r = handle_add_locked(o, out);
    kern_unlock();
    return r;
}

static HandleEntry *entry_of(uint32_t h) {
    table_init();
    uint32_t i = h & 0x7fff, lid = (h >> 15) & 0x7fff;
    if (h >> 30 || i >= (uint32_t)g_size || !g_table[i].o || g_table[i].lid != lid) return NULL;
    return &g_table[i];
}

KObject *handle_get_locked(uint32_t h, int type) {
    KObject *o = NULL;
    if (h == HANDLE_PSEUDO_THREAD) {
        RtThread *t = kern_self();
        o = t ? &t->obj : NULL;
    } else if (h == HANDLE_PSEUDO_PROCESS) {
        static KObject process = {.type = KO_PROCESS, .refs = 1};
        o = &process;
    } else {
        HandleEntry *e = entry_of(h);
        o = e ? e->o : NULL;
    }
    return o && (!type || o->type == type) ? o : NULL;
}

KObject *kern_handle_get(uint32_t h, int type) {
    kern_lock();
    KObject *o = handle_get_locked(h, type);
    if (o) o->refs++;
    kern_unlock();
    return o;
}

uint32_t kern_handle_dup(uint32_t h, int type, uint32_t *out) {
    kern_lock();
    KObject *o = handle_get_locked(h, type);
    uint32_t r = o ? handle_add_locked(o, out) : R_INVALID_HANDLE;
    kern_unlock();
    return r;
}

uint32_t handle_close_locked(uint32_t h, KObject **closed) {
    *closed = NULL;
    HandleEntry *e = entry_of(h);
    if (!e) return R_INVALID_HANDLE;
    KObject *o = e->o;
    e->o = NULL;
    g_used--;
    unref_locked(o, closed);
    return R_OK;
}

void handle_count(int *used, int *max) {
    *used = g_used;
    *max = g_size;
}

// ---- events: the writable side (KO_EVENT) signals, the readable side (KO_READABLE_EVENT) is waited on and cleared.
// doc: docs/dev/reference/kernel.md#events
typedef struct { KObject obj; int signaled; } Readable;
typedef struct { KObject obj; Readable *r; } Event;

static int readable_signaled(KObject *o) { return ((Readable *)o)->signaled; }
static void readable_destroy(KObject *o) { free(o); }
static void event_destroy(KObject *o) {
    Event *e = (Event *)o;
    kern_obj_unref(&e->r->obj);
    free(e);
}

KObject *kern_event_new(int autoclear_unused) {
    (void)autoclear_unused;
    Event *e = calloc(1, sizeof *e);
    Readable *r = calloc(1, sizeof *r);
    if (!e || !r) {
        rt_say("kernel: no host memory for an event");
        plat_exit(70);
    }
    obj_init(&r->obj, KO_READABLE_EVENT, readable_destroy, readable_signaled);
    obj_init(&e->obj, KO_EVENT, event_destroy, NULL);
    e->r = r;
    return &e->obj;
}

KObject *kern_event_readable(KObject *ev) {
    Readable *r = ((Event *)ev)->r;
    kern_obj_ref(&r->obj);
    return &r->obj;
}

static void signal_locked(Readable *r) {
    if (r->signaled) return;
    r->signaled = 1;
    obj_wake_waiters(&r->obj);
}

void kern_event_signal(KObject *ev) {
    kern_lock();
    signal_locked(((Event *)ev)->r);
    kern_unlock();
}

void kern_event_clear(KObject *ev) {
    kern_lock();
    ((Event *)ev)->r->signaled = 0;
    kern_unlock();
}

uint32_t kern_handle_pair(KObject *first, KObject *second, uint32_t *a, uint32_t *b) {
    kern_lock();
    uint32_t res = handle_add_locked(first, a);
    if (!res) {
        res = handle_add_locked(second, b);
        if (res) {
            KObject *dead;
            handle_close_locked(*a, &dead);
        }
    }
    kern_unlock();
    return res;
}

uint32_t event_create(uint32_t *w, uint32_t *r) {
    KObject *ev = kern_event_new(0);
    KObject *rd = kern_event_readable(ev);
    uint32_t res = kern_handle_pair(ev, rd, w, r);
    kern_obj_unref(rd);   // the handles hold their own references
    kern_obj_unref(ev);
    return res;
}

uint32_t event_signal_handle(uint32_t h) {
    kern_lock();
    Event *e = (Event *)handle_get_locked(h, KO_EVENT);
    if (e) signal_locked(e->r);
    kern_unlock();
    return e ? R_OK : R_INVALID_HANDLE;
}

uint32_t event_clear_handle(uint32_t h) {
    kern_lock();
    KObject *o = handle_get_locked(h, 0);
    uint32_t r = R_OK;
    if (o && o->type == KO_EVENT) ((Event *)o)->r->signaled = 0;
    else if (o && o->type == KO_READABLE_EVENT) ((Readable *)o)->signaled = 0;
    else r = R_INVALID_HANDLE;
    kern_unlock();
    return r;
}

uint32_t event_reset_handle(uint32_t h) {
    kern_lock();
    KObject *o = handle_get_locked(h, KO_READABLE_EVENT);
    uint32_t r = R_INVALID_HANDLE;
    if (o) {
        r = ((Readable *)o)->signaled ? R_OK : R_INVALID_STATE;
        ((Readable *)o)->signaled = 0;
    }
    kern_unlock();
    return r;
}

// ---- shared memory (KO_SHARED_MEMORY). The object holds its bytes; each guest mapping holds a copy (memory/mem.c),
// which a host write updates too. doc: docs/dev/reference/kernel.md#shared-memory
#define SHM_MAX_MAPS 8
typedef struct {
    KObject obj;
    uint64_t size;
    uint32_t user_perm;
    uint8_t *bytes;
    uint64_t maps[SHM_MAX_MAPS];
    int nmaps;
} SharedMem;

static void shm_destroy(KObject *o) {
    SharedMem *m = (SharedMem *)o;
    free(m->bytes);
    free(m);
}

KObject *kern_shmem_new(uint64_t size, uint32_t user_perm) {
    SharedMem *m = calloc(1, sizeof *m);
    uint8_t *b = calloc(1, (size_t)size);
    if (!m || !b) {
        rt_say("kernel: no host memory for a shared memory of %#llx bytes", (unsigned long long)size);
        plat_exit(70);
    }
    obj_init(&m->obj, KO_SHARED_MEMORY, shm_destroy, NULL);
    m->size = size;
    m->user_perm = user_perm;
    m->bytes = b;
    return &m->obj;
}

void kern_shmem_write(KObject *o, uint64_t off, const void *src, uint64_t n) {
    SharedMem *m = (SharedMem *)o;
    if (off > m->size || n > m->size - off) {
        rt_say("kernel: a write of %#llx bytes at %#llx outside a shared memory of %#llx", (unsigned long long)n,
               (unsigned long long)off, (unsigned long long)m->size);
        plat_exit(70);
    }
    kern_lock();
    memcpy(m->bytes + off, src, (size_t)n);
    for (int i = 0; i < m->nmaps; i++) mem_shared_write(m->maps[i] + off, src, n);
    kern_unlock();
}

void kern_shmem_batch(KObject *o, int begin) {
    SharedMem *m = (SharedMem *)o;
    kern_lock();
    for (int i = 0; i < m->nmaps; i++) mem_shared_open(m->maps[i], begin);
    kern_unlock();
}

// svcMapSharedMemory: the checks of mesosphere's svc::MapSharedMemory and KSharedMemory::Map (the process maps an
// object it does not own: the user permission bounds it).
uint32_t shm_map(uint32_t h, uint64_t a, uint64_t size, uint32_t perm) {
    if (a & 0xfff) return R_INVALID_ADDRESS;
    if (!size || (size & 0xfff)) return R_INVALID_SIZE;
    if (a + size <= a) return R_INVALID_CURRENT_MEMORY;
    if (perm != MEM_PERM_R && perm != MEM_PERM_RW) return R_INVALID_NEW_PERMISSION;
    KObject *o = kern_handle_get(h, KO_SHARED_MEMORY);
    if (!o) return R_INVALID_HANDLE;
    SharedMem *m = (SharedMem *)o;
    uint32_t r = R_OK;
    if ((size + 0xfff) / 0x1000 != (m->size + 0xfff) / 0x1000) r = R_INVALID_SIZE;
    else if (perm & ~m->user_perm) r = R_INVALID_NEW_PERMISSION;
    else if (m->nmaps == SHM_MAX_MAPS) r = R_OUT_OF_RESOURCE;
    if (!r) {
        kern_lock();   // the bytes do not change while they are copied in
        r = mem_map_shared(a, size, perm, m->bytes);
        if (!r) m->maps[m->nmaps++] = a;
        kern_unlock();
    }
    kern_obj_unref(o);
    return r;
}

uint32_t shm_unmap(uint32_t h, uint64_t a, uint64_t size) {
    if (a & 0xfff) return R_INVALID_ADDRESS;
    if (!size || (size & 0xfff)) return R_INVALID_SIZE;
    if (a + size <= a) return R_INVALID_CURRENT_MEMORY;
    KObject *o = kern_handle_get(h, KO_SHARED_MEMORY);
    if (!o) return R_INVALID_HANDLE;
    SharedMem *m = (SharedMem *)o;
    // mesosphere's KSharedMemory::Unmap: the whole object or InvalidSize, then a view of it at a or
    // InvalidCurrentMemory
    uint32_t r = (size + 0xfff) / 0x1000 != (m->size + 0xfff) / 0x1000 ? R_INVALID_SIZE : R_INVALID_CURRENT_MEMORY;
    kern_lock();
    for (int i = 0; r == R_INVALID_CURRENT_MEMORY && i < m->nmaps; i++)
        if (m->maps[i] == a) {
            r = mem_unmap_shared(a, size, m->bytes);   // what the guest wrote stays in the object
            if (!r) m->maps[i] = m->maps[--m->nmaps];
            break;
        }
    kern_unlock();
    kern_obj_unref(o);
    return r;
}
