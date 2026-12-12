// IPC 29/30 pack the address, iovecs, ancillary data and result length inline in one B buffer.
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include "bsd_io.h"
#include "memory/mem.h"

typedef struct { uint8_t *p; size_t left; } Cursor;

static uint8_t *take(Cursor *c, uint64_t n) {
    if (n > c->left) return NULL;
    uint8_t *p = c->p;
    c->p += n;
    c->left -= n;
    return p;
}

static int word(Cursor *c, uint32_t *out) {
    uint8_t *p = take(c, 4);
    if (!p) return 0;
    memcpy(out, p, 4);
    return 1;
}

static int one_message(Cursor *c, BsdFd *d, int send, int flags) {
    uint32_t name_size, count, control_size;
    if (!word(c, &name_size)) return -22;
    uint8_t *name = take(c, name_size);
    if (!name || !word(c, &count) || count > 1024) return -22;
    Cursor iovs = *c;
    size_t total = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint64_t size;
        void *field = take(c, 8);
        if (!field) return -22;
        memcpy(&size, field, 8);
        if (size > INT_MAX - total || !take(c, size)) return -22;
        total += (size_t)size;
    }
    if (!word(c, &control_size) || !take(c, control_size)) return -22;
    uint8_t *trailer = take(c, 8);
    if (!trailer) return -22;
    if (send && control_size) return -95;
    BsdAddress addr = {.length = 16, .family = 2};
    if (send && name_size) {
        if (name_size < sizeof addr) return -22;
        memcpy(&addr, name, sizeof addr);
        if (addr.family != 2) return -97;
    }
    uint8_t *data = malloc(total ? total : 1);
    if (!data) return -12;
    int r = 0;
    if (!send) r = bsd_transfer(d, 0, data, (int)total, flags, name_size ? &addr.address : NULL);
    size_t off = 0;
    for (uint32_t i = 0; r >= 0 && i < count; i++) {
        uint64_t size;
        memcpy(&size, take(&iovs, 8), 8);
        void *segment = take(&iovs, size);
        if (send) memcpy(data + off, segment, size);
        else if (off < (size_t)r) memcpy(segment, data + off, size < r-off ? size : r-off);
        off += size;
    }
    if (send) r = bsd_transfer(d, 1, data, (int)total, flags, name_size ? &addr.address : NULL);
    if (r >= 0) {
        memcpy(trailer + 4, &r, 4);
        if (!send) {
            memset(trailer, 0, 4);
            memcpy(name, &addr, name_size < sizeof addr ? name_size : sizeof addr);
        }
    }
    free(data);
    return r;
}

void bsd_mmsg(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    int args[3];
    if (!ipc_in(q, args, 0, sizeof args)) { s->result = R_INVALID_SIZE; return; }
    IpcBuf b = ipc_out_buffer(q, 0);
    if (args[1] < 1 || args[1] > 1024 || !b.size || b.size > INT_MAX) { bsd_reply(s, -22); return; }
    if (!mem_guest_ok(b.addr, b.size, 1) || !mem_guest_ok(b.addr, b.size, 0)) { bsd_reply(s, -14); return; }
    BsdFd *d = bsd_acquire(args[0]);
    if (!d) { bsd_reply(s, -9); return; }
    uint8_t *copy = malloc(b.size);
    int done = 0, r = -12;
    if (copy) {
        memcpy(copy, (void *)(uintptr_t)b.addr, b.size);
        Cursor c = {copy + 1, b.size - 1};
        for (; done < args[1]; done++) {
            r = one_message(&c, d, q->cmd == 30, args[2]);
            if (r < 0) break;
        }
        if (done) ipc_write_out(q, s, 0, copy, b.size - c.left);
        free(copy);
    }
    bsd_release(d);
    bsd_reply(s, done ? done : r);
}
