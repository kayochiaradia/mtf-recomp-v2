// BSD IPC reply and the socket I/O shared with packed multi-message requests.
#pragma once
#include "bsd_fd.h"
#include "services.h"

typedef struct { uint8_t length, family; PlatEndpoint address; uint8_t pad[8]; } BsdAddress;
void bsd_reply(IpcResponse *s, int ret);
int bsd_transfer(BsdFd *d, int send, void *data, int size, int flags, PlatEndpoint *peer);
void bsd_poll_command(IpcObject *o, const IpcRequest *q, IpcResponse *s);
void bsd_mmsg(IpcObject *o, const IpcRequest *q, IpcResponse *s);
