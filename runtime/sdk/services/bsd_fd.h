// Process-owned descriptor namespace shared by BSD sessions. A borrowed entry survives close and descriptor reuse.
#pragma once
#include <stdatomic.h>
#include "platform/plat_socket.h"
#include "platform/platform.h"

#define BSD_MAX_FDS 1024
typedef struct {
    PlatSocket socket;
    int type;                         // 1 stream, 2 datagram, 0 event counter
    atomic_int refs, closed, nonblock;
    PlatMutex lock;
    uint64_t counter;
    int semaphore;
} BsdFd;
BsdFd *bsd_acquire(int fd);
void bsd_release(BsdFd *d);
int bsd_close(int fd);
int bsd_new_socket(PlatSocket socket, int type, int nonblock);
int bsd_new_event(uint64_t count, int flags);
int bsd_ready(BsdFd *d, int events);
int bsd_wait(BsdFd *d, int events);
int bsd_counter_io(BsdFd *d, int write, void *data, int size);
