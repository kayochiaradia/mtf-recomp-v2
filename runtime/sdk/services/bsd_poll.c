// Select and Poll wait on the same borrowed sockets and event counters as read and write.
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include "bsd_io.h"
#include "memory/mem.h"

typedef struct { int fd; int16_t events, returned; } PollEntry;

static int wait_many(PollEntry *p, int n, int ms) {
    BsdFd **fds = calloc(n ? (size_t)n : 1, sizeof *fds);
    if (!fds) return -12;
    for (int i = 0; i < n; i++) fds[i] = bsd_acquire(p[i].fd);
    uint64_t start = plat_now_ns();
    int count;
    do {
        count = 0;
        for (int i = 0; i < n; i++) {
            int r = p[i].fd < 0 ? 0 : bsd_ready(fds[i], p[i].events);
            if (r < 0) { count = r; break; }
            p[i].returned = (int16_t)r;
            count += r != 0;
        }
        if (count || (ms >= 0 && plat_now_ns() - start >= (uint64_t)ms * 1000000)) break;
        plat_sleep_ns(1000000);
    } while (1);
    for (int i = 0; i < n; i++) bsd_release(fds[i]);
    free(fds);
    return count;
}
static int valid(IpcBuf b, uint64_t n, int write) {
    return b.size >= n && (!n || mem_guest_ok(b.addr, n, write));
}

static int poll_fds(const IpcRequest *q, IpcResponse *s, int n) {
    int ms;
    if (!ipc_in(q, &ms, 4, 4)) return -22;
    size_t size = n * sizeof(PollEntry);
    IpcBuf in = ipc_in_buffer(q, 0);
    if (!valid(in, size, 0) || !valid(ipc_out_buffer(q, 0), size, 1)) return -14;
    PollEntry *p = calloc(n ? (size_t)n : 1, sizeof *p);
    if (!p) return -12;
    if (size) memcpy(p, (void *)(uintptr_t)in.addr, size);
    int r = wait_many(p, n, ms);
    if (r >= 0) ipc_write_out(q, s, 0, p, (uint32_t)size);
    free(p);
    return r;
}

static int select_fds(const IpcRequest *q, IpcResponse *s, int n) {
    int64_t tv[2];
    uint8_t infinite;
    if (!ipc_in(q, tv, 8, sizeof tv) || !ipc_in(q, &infinite, 24, 1)) return -22;
    if (!infinite && (tv[0] < 0 || tv[1] < 0 || tv[1] >= 1000000)) return -22;
    int ms = infinite ? -1 : tv[0] >= INT_MAX / 1000 ? INT_MAX : (int)(tv[0]*1000 + (tv[1]+999)/1000);
    uint8_t sets[3][BSD_MAX_FDS / 8] = {{0}};
    size_t bytes = (n + 7u) / 8u;
    for (int k = 0; k < 3; k++) {
        IpcBuf b = ipc_in_buffer(q, k);
        if (!b.size) continue;
        if (!valid(b, bytes, 0) || !valid(ipc_out_buffer(q, k), bytes, 1)) return -14;
        memcpy(sets[k], (void *)(uintptr_t)b.addr, bytes);
    }
    PollEntry *p = calloc(n ? (size_t)n : 1, sizeof *p);
    if (!p) return -12;
    static const int events[] = {1, 4, 2};
    int used = 0;
    for (int i = 0; i < n; i++) {
        int mask = 0;
        for (int k = 0; k < 3; k++)
            if (sets[k][i/8] & (1u << (i%8))) mask |= events[k];
        if (mask) p[used++] = (PollEntry){i, (int16_t)mask, 0};
    }
    int r = wait_many(p, used, ms);
    if (r >= 0) {
        memset(sets, 0, sizeof sets);
        r = 0;
        for (int i = 0; i < used; i++) {
            if (p[i].returned & 32) { r = -9; break; }
            for (int k = 0; k < 3; k++) {
                if ((p[i].events & events[k]) && (p[i].returned & (events[k] | (k < 2 ? 24 : 0)))) {
                    sets[k][p[i].fd/8] |= 1u << (p[i].fd%8);
                    r++;
                }
            }
        }
        if (r >= 0) for (int k = 0; k < 3; k++) ipc_write_out(q, s, k, sets[k], (uint32_t)bytes);
    }
    free(p);
    return r;
}

void bsd_poll_command(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    int n;
    if (!ipc_in(q, &n, 0, 4) || (unsigned)n > BSD_MAX_FDS) { bsd_reply(s, -22); return; }
    bsd_reply(s, q->cmd == 5 ? select_fds(q, s, n) : poll_fds(q, s, n));
}
