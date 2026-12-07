// Transfer memory (KO_TRANSFER_MEMORY): a process lends a range of its own memory to another process, which maps it.
// doc: docs/dev/reference/kernel.md#transfer-memory
//
// The checks are mesosphere's (svc_transfer_memory.cpp: CreateTransferMemory, MapTransferMemory, UnmapTransferMemory;
// kern_k_transfer_memory.cpp), read for behaviour. The owner is the process that created the object; the only other
// process here is the system process (threads.md#the-system-process), so only its threads can map an application's
// transfer memory, as only another process can on the console. The pages are memory/mem.c's (mem_transfer_*).
#include <stdlib.h>

#include "base/log.h"
#include "base/result.h"
#include "kern_int.h"
#include "memory/mem.h"

typedef struct {
    KObject obj;
    uint64_t addr, size;
    uint32_t owner_perm;
    int owner_sys;             // the owner process: 1 the system process, 0 the application
    uint64_t mapped;           // where the other process mapped it (0: not mapped)
} TransferMem;

static int perm_ok(uint32_t p) { return p == MEM_PERM_NONE || p == MEM_PERM_R || p == MEM_PERM_RW; }

static void tm_destroy(KObject *o) {
    TransferMem *m = (TransferMem *)o;
    if (m->mapped) mem_transfer_unmap(m->mapped, m->addr, m->size);   // the object ends with its mapping
    mem_transfer_unlock(m->addr, m->size);
    free(m);
}

uint32_t tm_create(RtThread *t, uint64_t a, uint64_t size, uint32_t perm, uint32_t *out) {
    if (a & 0xfff) return R_INVALID_ADDRESS;
    if (!size || (size & 0xfff)) return R_INVALID_SIZE;
    if (a + size <= a) return R_INVALID_CURRENT_MEMORY;
    if (!perm_ok(perm)) return R_INVALID_NEW_PERMISSION;
    if (perm != MEM_PERM_NONE)   // the owner would keep access to pages the host lends by copy (mem.c)
        rt_fatal("svcCreateTransferMemory with permission %u: lending memory its owner keeps using is not "
                 "implemented (docs/dev/reference/kernel.md#transfer-memory)", perm);
    TransferMem *m = calloc(1, sizeof *m);
    if (!m) return R_OUT_OF_RESOURCE;
    uint32_t r = mem_transfer_lock(a, size, perm);
    if (r) {
        free(m);
        return r;
    }
    obj_init(&m->obj, KO_TRANSFER_MEMORY, tm_destroy, NULL);
    m->addr = a;
    m->size = size;
    m->owner_perm = perm;
    m->owner_sys = t && t->sys;
    kern_lock();
    r = handle_add_locked(&m->obj, out);
    kern_unlock();
    kern_obj_unref(&m->obj);   // the handle holds it (or nothing does: destroyed, unlocked)
    rt_log("kernel: CreateTransferMemory %#llx+%#llx perm %u -> %#x handle %#x", (unsigned long long)a,
           (unsigned long long)size, perm, r, r ? 0 : *out);
    return r;
}

// mesosphere: the address and size checks, then the object, then "not the owner", then the region, then
// KTransferMemory::Map's size, permission and state checks.
uint32_t tm_map(RtThread *t, uint32_t h, uint64_t a, uint64_t size, uint32_t perm) {
    if (a & 0xfff) return R_INVALID_ADDRESS;
    if (!size || (size & 0xfff)) return R_INVALID_SIZE;
    if (a + size <= a) return R_INVALID_CURRENT_MEMORY;
    if (!perm_ok(perm)) return R_INVALID_STATE;   // svcMapTransferMemory's own check: InvalidState, not a permission
    KObject *o = kern_handle_get(h, KO_TRANSFER_MEMORY);
    if (!o) return R_INVALID_HANDLE;
    TransferMem *m = (TransferMem *)o;
    uint32_t r = R_OK;
    if (m->owner_sys == (t && t->sys)) r = R_INVALID_HANDLE;   // a process cannot map its own transfer memory
    else if (size != m->size) r = R_INVALID_SIZE;
    else if (perm != m->owner_perm) r = R_INVALID_STATE;   // the map names the owner's permission; it maps RW
    else if (m->mapped) r = R_INVALID_STATE;
    else r = mem_transfer_map(a, m->addr, size);
    if (!r) m->mapped = a;
    if (r) rt_log("kernel: MapTransferMemory %#x at %#llx+%#llx perm %u (memory %#llx+%#llx, owner perm %u) -> %#x", h,
                  (unsigned long long)a, (unsigned long long)size, perm, (unsigned long long)m->addr,
                  (unsigned long long)m->size, m->owner_perm, r);
    kern_obj_unref(o);
    return r;
}

uint32_t tm_unmap(RtThread *t, uint32_t h, uint64_t a, uint64_t size) {
    if (a & 0xfff) return R_INVALID_ADDRESS;
    if (!size || (size & 0xfff)) return R_INVALID_SIZE;
    if (a + size <= a) return R_INVALID_CURRENT_MEMORY;
    KObject *o = kern_handle_get(h, KO_TRANSFER_MEMORY);
    if (!o) return R_INVALID_HANDLE;
    TransferMem *m = (TransferMem *)o;
    uint32_t r = R_OK;
    if (m->owner_sys == (t && t->sys)) r = R_INVALID_HANDLE;
    else if (size != m->size) r = R_INVALID_SIZE;
    else if (m->mapped != a) r = R_INVALID_CURRENT_MEMORY;
    else r = mem_transfer_unmap(a, m->addr, size);
    if (!r) m->mapped = 0;
    kern_obj_unref(o);
    return r;
}
