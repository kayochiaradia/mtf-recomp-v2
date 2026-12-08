// ectx:aw: the error context writer (nn::err::context::IWriterForApplication and IContextRegistrar). The console
// keeps the context an application attaches to an error for the error report it shows and, with the player's
// consent, sends to Nintendo. This host has the registrar accept the context and keep nothing: no report is shown
// or sent, and nothing is written to disk. doc: docs/dev/reference/services.md#ectxaw
// Written for mtf-recomp-v2 from switchbrew's "Glue services" page (ectx:aw: 0 CreateContextRegistrar, 1
// CommitContext; IContextRegistrar 0 Complete) and the request shapes measured from the game's code (Complete: a u32
// and one A buffer); what the console answers to a bad context is not documented, so none is refused.
#include "base/log.h"
#include "services.h"

#define CONTEXT_MAX 0x40000   // sanity bound for a log line's size; the console states none

static uint64_t g_completed;

uint64_t ectx_completed_count(void) { return g_completed; }

// IContextRegistrar 0 Complete(u32 result, A buffer: the context): accepted and dropped.
static void registrar_complete(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rs;
    uint32_t result = 0;
    ipc_in(rq, &result, 0, 4);
    IpcBuf ctx = rq->na ? rq->a[0] : (IpcBuf){0, 0};
    g_completed++;
    rt_log("ectx: error context for result %#x (%llu bytes) completed and dropped", result,
           (unsigned long long)(ctx.size > CONTEXT_MAX ? CONTEXT_MAX : ctx.size));
}

static const IpcCommand REGISTRAR_CMDS[] = {
    {0, "Complete", registrar_complete},
};
static const IpcInterface REGISTRAR = {"nn::err::context::IContextRegistrar", REGISTRAR_CMDS, COUNT(REGISTRAR_CMDS),
                                       0, 0, NULL};

// IWriterForApplication 0 CreateContextRegistrar() -> IContextRegistrar
static void create_context_registrar(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    ipc_object_return(rs, ipc_object_new(&REGISTRAR, NULL));
}

static const IpcCommand WRITER_CMDS[] = {
    {0, "CreateContextRegistrar", create_context_registrar},
};
static const IpcInterface WRITER = {"ectx:aw (nn::err::context::IWriterForApplication)", WRITER_CMDS,
                                    COUNT(WRITER_CMDS), 0, 0, NULL};

IpcObject *ectx_aw_new(void) { return ipc_object_new(&WRITER, NULL); }
