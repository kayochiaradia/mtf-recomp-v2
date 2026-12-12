// Availability tasks finish locally because the console has no network clock source.
#include <stdlib.h>
#include <stdatomic.h>

#include "services.h"

typedef struct {
    KObject *finish;
    PlatMutex lock;
    uint32_t result;
} ClockTask;

static void destroy(IpcObject *o) {
    ClockTask *t = o->state;
    kern_obj_unref(t->finish);
    free(t);
}

// doc: docs/dev/reference/network.md#network-clock
static void task_command(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    ClockTask *t = o->state;
    plat_mutex_lock(&t->lock);
    switch (q->cmd) {
    case 0:
        t->result = R_MODULE(116, 1000);
        kern_event_signal(t->finish);
        break;
    case 1: {
        KObject *readable = kern_event_readable(t->finish);
        s->result = kern_handle_add(readable, s->copy);
        kern_obj_unref(readable);
        if (!s->result) s->ncopy = 1;
        break;
    }
    case 2: s->result = t->result; break;
    case 3:
        t->result = R_MODULE(116, 1003);
        kern_event_signal(t->finish);
        break;
    }
    plat_mutex_unlock(&t->lock);
}

static const IpcCommand TASK_CMDS[] = {
    {0, "StartTask", task_command}, {1, "GetFinishNotificationEvent", task_command},
    {2, "GetResult", task_command}, {3, "Cancel", task_command},
};
static const IpcInterface TASK = {"nn::ntc::detail::service::IEnsureNetworkClockAvailabilityService",
                                  TASK_CMDS, COUNT(TASK_CMDS), 0, 0, destroy};

static void open_task(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    if (q->in_size < 8) { s->result = R_INVALID_SIZE; return; }
    ClockTask *t = calloc(1, sizeof *t);
    if (!t) { s->result = R_OUT_OF_MEMORY; return; }
    t->finish = kern_event_new(0);
    ipc_object_return(s, ipc_object_new(&TASK, t));
}

// Automatic correction has no reachable time source in either state. Explicit tasks run independently.
static void correction(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    static atomic_bool suspended;
    atomic_store(&suspended, q->cmd == 100);
}

static const IpcCommand STATIC_CMDS[] = {
    {0, "OpenEnsureNetworkClockAvailabilityService", open_task},
    {100, "SuspendAutonomicTimeCorrection", correction}, {101, "ResumeAutonomicTimeCorrection", correction},
};
static const IpcInterface STATIC = {"ntc (nn::ntc::detail::service::IStaticService)", STATIC_CMDS,
                                    COUNT(STATIC_CMDS), 0, 0, NULL};
IpcObject *ntc_new(void) { return ipc_object_new(&STATIC, NULL); }
