// System services the host implements, answered at the IPC boundary: the game's SDK code runs lifted down to
// svcSendSyncRequest, and these answer the HIPC/CMIF (or TIPC) message as the console's service would.
// doc: docs/dev/reference/services.md
//
// A service is an IpcInterface (a command table) per interface it serves; sessions and domains, control requests,
// buffer descriptors and handle transfer are this module's job, so a service file holds only its commands.
#pragma once
#include <stdint.h>

#include "kernel/kernel.h"

#define IPC_MAX_DESC 8

typedef struct { uint64_t addr, size; } IpcBuf;

// One request, parsed from the message in guest memory.
typedef struct {
    uint32_t type;                        // HIPC message type: 2 close, 4/6 request, 5/7 control, 16+ TIPC
    uint32_t cmd;
    uint64_t pid;                         // the client's process id when it sent one
    int send_pid;
    uint32_t copy[IPC_MAX_DESC], move[IPC_MAX_DESC];
    int ncopy, nmove;
    IpcBuf x[IPC_MAX_DESC], a[IPC_MAX_DESC], b[IPC_MAX_DESC], w[IPC_MAX_DESC], c[IPC_MAX_DESC];
    uint32_t x_index[IPC_MAX_DESC];
    int nx, na, nb, nw, nc;
    const uint8_t *in;                    // the command's input arguments (after the CMIF header)
    uint32_t in_size;
    uint32_t in_objects[IPC_MAX_DESC];    // domain object ids sent with the request
    int nin_objects;
    void *domain;                         // the domain those ids belong to (ipc_in_object); NULL outside a domain
} IpcRequest;

typedef struct IpcObject IpcObject;

// What a command writes back.
typedef struct {
    uint32_t result;
    uint8_t out[0x100];
    uint32_t out_size;
    uint32_t copy[IPC_MAX_DESC], move[IPC_MAX_DESC];   // handles, already in the client's table
    int ncopy, nmove;
    IpcObject *objects[IPC_MAX_DESC];                  // new objects: moved as sessions, or domain ids
    int nobjects;
    uint64_t c_written[IPC_MAX_DESC];                  // bytes the command wrote to each C buffer (X descriptors back)
} IpcResponse;

typedef struct IpcCommand IpcCommand;
typedef void (*IpcHandler)(IpcObject *self, const IpcRequest *rq, IpcResponse *rs);
struct IpcCommand { uint32_t id; const char *name; IpcHandler fn; };

typedef struct {
    const char *name;                     // e.g. "ldr:ro" or "nn::am::service::IApplicationProxy"
    const IpcCommand *cmds;
    int ncmds;
    uint16_t pointer_buffer_size;         // QueryPointerBufferSize's answer on the root session
    int tipc;                             // 1: the TIPC protocol (sm: since firmware 12)
    void (*destroy)(IpcObject *self);
} IpcInterface;

struct IpcObject {
    const IpcInterface *iface;
    int refs;
    void *state;                          // the service's own state, freed by iface->destroy
};

IpcObject *ipc_object_new(const IpcInterface *iface, void *state);
void ipc_object_unref(IpcObject *o);
IpcObject *ipc_object_ref(IpcObject *o);   // one more reference; returns o

// A new session (kernel object) whose root is o; takes a reference to o.
KObject *ipc_session_new(IpcObject *o);

// Services by name, for sm's GetServiceHandle: create returns the root object of a new session; a service whose
// root keeps no state can register its interface instead.
typedef IpcObject *(*IpcServiceCreate)(void);
void ipc_service_register(const char *name, IpcServiceCreate create);
void ipc_service_register_iface(const char *name, const IpcInterface *iface);
IpcObject *ipc_service_open(const char *name);   // the root of a new session, or NULL when nothing serves name

// Starts the IPC layer: the "sm:" port and every service file's registration (services.c).
void ipc_init(void);

// Helpers for command handlers
void ipc_out(IpcResponse *rs, const void *data, uint32_t n);      // appends output arguments
#define IPC_OUT(rs, v) ipc_out((rs), &(v), sizeof(v))
int ipc_in(const IpcRequest *rq, void *dst, uint32_t off, uint32_t n);   // 1 when the input holds [off, off+n)
// The k-th input / output buffer of a command declared with auto-select (A or X / B or C) or a fixed kind.
IpcBuf ipc_in_buffer(const IpcRequest *rq, int k);
IpcBuf ipc_out_buffer(const IpcRequest *rq, int k);
void ipc_object_return(IpcResponse *rs, IpcObject *o);            // a new interface for the client (one reference)
// The k-th object the client sent with a domain message (am's PushInData sends an IStorage), with a new reference the
// caller drops; NULL when there is none or its id names no object of the domain.
IpcObject *ipc_in_object(const IpcRequest *rq, int k);
// Copies up to the buffer's size of data into output buffer k (B, or C, whose written size goes back to the client);
// returns the bytes copied, 0 when the buffer is absent or not writable guest memory.
uint64_t ipc_write_out(const IpcRequest *rq, IpcResponse *rs, int k, const void *data, uint64_t n);
void ipc_report(void);                                            // every service and command reached, to the log
