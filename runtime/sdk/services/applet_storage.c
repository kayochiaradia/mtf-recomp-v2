// Applet storages (nn::am::service::IStorage and IStorageAccessor): the byte buffers AM hands between programs, such
// as the launch parameters an application pops. doc: docs/dev/reference/services.md#applet-storages
//
// Written for mtf-recomp-v2 from switchbrew's "Applet Manager services" (IStorage 0 Open; IStorageAccessor 0 GetSize,
// 10 Write, 11 Read; one accessor open per storage) and "Error codes" (module 128: 502 already opened by another
// accessor, 503 Read/Write out of bounds); no code copied.
#include <stdlib.h>
#include <string.h>

#include "base/log.h"
#include "dispatch.h"
#include "base/result.h"
#include "memory/mem.h"
#include "platform/platform.h"
#include "services.h"

#define R_AM_STORAGE_OPENED R_AM(502)
#define R_AM_OUT_OF_BOUNDS R_AM(503)

typedef struct {
    PlatMutex lock;
    uint8_t *data;
    uint64_t size;
    int accessor_open;
    IpcObject *self;   // the storage, kept alive by each accessor
} Storage;

// ---- IStorageAccessor
static void acc_get_size(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)rq;
    Storage *s = ((IpcObject *)self->state)->state;
    int64_t n = (int64_t)s->size;
    IPC_OUT(rs, n);
}

// 10 Write(s64 offset, A buffer) and 11 Read(s64 offset, B buffer): the buffer's whole size at offset
static void acc_rw(IpcObject *self, const IpcRequest *rq, IpcResponse *rs, int write) {
    Storage *s = ((IpcObject *)self->state)->state;
    int64_t off;
    IpcBuf b = write ? ipc_in_buffer(rq, 0) : ipc_out_buffer(rq, 0);
    if (!ipc_in(rq, &off, 0, 8) || off < 0 || (uint64_t)off > s->size || b.size > s->size - (uint64_t)off) {
        rs->result = R_AM_OUT_OF_BOUNDS;
        return;
    }
    if (!b.size) return;
    plat_mutex_lock(&s->lock);
    if (write) {
        if (mem_guest_ok(b.addr, b.size, 0)) memcpy(s->data + off, (const void *)(uintptr_t)b.addr, b.size);
        else rs->result = R_INVALID_ADDRESS;
    } else if (!ipc_write_out(rq, rs, 0, s->data + off, b.size)) {
        rs->result = R_INVALID_ADDRESS;
    }
    plat_mutex_unlock(&s->lock);
}
static void acc_write(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) { acc_rw(self, rq, rs, 1); }
static void acc_read(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) { acc_rw(self, rq, rs, 0); }

static void acc_destroy(IpcObject *self) {
    IpcObject *storage = self->state;
    Storage *s = storage->state;
    plat_mutex_lock(&s->lock);
    s->accessor_open = 0;
    plat_mutex_unlock(&s->lock);
    ipc_object_unref(storage);
}

static const IpcCommand ACCESSOR_CMDS[] = {
    {0, "GetSize", acc_get_size},
    {10, "Write", acc_write},
    {11, "Read", acc_read},
};
static const IpcInterface ACCESSOR = {"nn::am::service::IStorageAccessor", ACCESSOR_CMDS, COUNT(ACCESSOR_CMDS), 0, 0,
                                      acc_destroy};

// ---- IStorage
static void storage_open(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)rq;
    Storage *s = self->state;
    plat_mutex_lock(&s->lock);
    int busy = s->accessor_open;
    s->accessor_open = 1;
    plat_mutex_unlock(&s->lock);
    if (busy) {
        rs->result = R_AM_STORAGE_OPENED;
        return;
    }
    ipc_object_return(rs, ipc_object_new(&ACCESSOR, ipc_object_ref(self)));   // the accessor holds the storage
}

static void storage_destroy(IpcObject *self) {
    Storage *s = self->state;
    free(s->data);
    free(s);
}

static const IpcCommand STORAGE_CMDS[] = {
    {0, "Open", storage_open},
};
static const IpcInterface STORAGE = {"nn::am::service::IStorage", STORAGE_CMDS, COUNT(STORAGE_CMDS), 0, 0,
                                     storage_destroy};

int am_storage_read(IpcObject *o, void *out, uint64_t cap, uint64_t *size) {
    if (!o || o->iface != &STORAGE) return 0;
    Storage *s = o->state;
    plat_mutex_lock(&s->lock);
    *size = s->size;
    memcpy(out, s->data, s->size < cap ? s->size : cap);
    plat_mutex_unlock(&s->lock);
    return 1;
}

IpcObject *am_storage_new(const void *data, uint64_t size) {
    Storage *s = calloc(1, sizeof *s);
    uint8_t *copy = malloc(size ? size : 1);
    if (!s || !copy) rt_fatal("applet: out of host memory for a storage of %llu bytes", (unsigned long long)size);
    memcpy(copy, data, size);
    s->data = copy;
    s->size = size;
    return ipc_object_new(&STORAGE, s);
}
