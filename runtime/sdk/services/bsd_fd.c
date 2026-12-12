// One descriptor namespace for the game's process, including the counters used to wake a poll.
#include <stdlib.h>
#include <string.h>
#include "bsd_fd.h"

static PlatMutex g_lock = PLAT_MUTEX_INIT;
static BsdFd *g_fds[BSD_MAX_FDS];

static int install(BsdFd *d) {
    atomic_init(&d->refs, 1);
    plat_mutex_lock(&g_lock);
    int fd = 0;
    while (fd < BSD_MAX_FDS && g_fds[fd]) fd++;
    if (fd < BSD_MAX_FDS) g_fds[fd] = d;
    plat_mutex_unlock(&g_lock);
    if (fd < BSD_MAX_FDS) return fd;
    bsd_release(d);
    return -24;
}

BsdFd *bsd_acquire(int fd) {
    if ((unsigned)fd >= BSD_MAX_FDS) return NULL;
    plat_mutex_lock(&g_lock);
    BsdFd *d = g_fds[fd];
    if (d) atomic_fetch_add(&d->refs, 1);
    plat_mutex_unlock(&g_lock);
    return d;
}
void bsd_release(BsdFd *d) {
    if (!d || atomic_fetch_sub(&d->refs, 1) != 1) return;
    if (d->type) plat_socket_close(d->socket);
    free(d);
}
int bsd_close(int fd) {
    if ((unsigned)fd >= BSD_MAX_FDS) return -9;
    plat_mutex_lock(&g_lock);
    BsdFd *d = g_fds[fd];
    g_fds[fd] = NULL;
    if (d) atomic_store(&d->closed, 1);
    plat_mutex_unlock(&g_lock);
    if (!d) return -9;
    bsd_release(d);
    return 0;
}
int bsd_new_socket(PlatSocket socket, int type, int nonblock) {
    BsdFd *d = calloc(1, sizeof *d);
    if (!d) { plat_socket_close(socket); return -12; }
    d->socket = socket;
    d->type = type;
    atomic_init(&d->nonblock, nonblock);
    return install(d);
}
int bsd_new_event(uint64_t count, int flags) {
    if (flags & ~(1 | 0x800 | 0x80000) || count == UINT64_MAX) return -22;
    BsdFd *d = calloc(1, sizeof *d);
    if (!d) return -12;
    d->counter = count;
    d->semaphore = flags & 1;
    atomic_init(&d->nonblock, !!(flags & 0x800));
    return install(d);
}
int bsd_ready(BsdFd *d, int events) {
    if (!d || atomic_load(&d->closed)) return 32; // POLLNVAL
    if (d->type) return plat_socket_poll(d->socket, events, 0);
    plat_mutex_lock(&d->lock);
    int mask = (d->counter ? 1 : 0) | (d->counter < UINT64_MAX - 1 ? 4 : 0);
    plat_mutex_unlock(&d->lock);
    return mask & events;
}
int bsd_wait(BsdFd *d, int events) {
    while (!atomic_load(&d->closed)) {
        if (d->type) {
            int ready = plat_socket_poll(d->socket, events, 16);
            if (ready) return ready < 0 ? ready : 0;
        } else {
            if (bsd_ready(d, events)) return 0;
            plat_sleep_ns(1000000);
        }
    }
    return -9;
}

int bsd_counter_io(BsdFd *d, int write, void *data, int size) {
    if (size < 8) return -22;
    uint64_t n;
    if (write) memcpy(&n, data, 8);
    if (write && n == UINT64_MAX) return -22;
    plat_mutex_lock(&d->lock);
    int r = -11;
    if (write && n <= UINT64_MAX - 1 - d->counter) {
        d->counter += n;
        r = 8;
    } else if (!write && d->counter) {
        n = d->semaphore ? 1 : d->counter;
        d->counter -= n;
        memcpy(data, &n, 8);
        r = 8;
    }
    plat_mutex_unlock(&d->lock);
    return r;
}
