// lm: the log manager (nn::lm::ILogService, ILogger). The SDK's diagnostics send their log packets here; a retail
// console keeps them nowhere the game can see. Here each packet's text goes to the run's log.
// doc: docs/dev/reference/services.md#lm
// Written for mtf-recomp-v2 from switchbrew's "Log services" and Atmosphère's lm (the packet header and the chunk
// keys of lm_log_packet_parser.cpp); no code copied.
#include <stdio.h>
#include <string.h>

#include "base/log.h"
#include "base/result.h"
#include "memory/mem.h"
#include "services.h"

static uint64_t uleb(const uint8_t **p, const uint8_t *end) {
    uint64_t v = 0;
    for (int sh = 0; *p < end && sh < 64; sh += 7) {
        uint8_t b = *(*p)++;
        v |= (uint64_t)(b & 0x7f) << sh;
        if (!(b & 0x80)) break;
    }
    return v;
}

// A log packet: a 0x18-byte header (process id, thread id, flags, severity, verbosity, payload size), then chunks of
// (ULEB128 key, ULEB128 size, bytes): 2 the text, 3 the line, 4 the file, 5 the function.
static void log_packet(const uint8_t *d, uint64_t n) {
    if (n < 0x18) return;
    uint32_t size;
    memcpy(&size, d + 0x14, 4);
    const uint8_t *p = d + 0x18, *end = d + (0x18 + (uint64_t)size < n ? 0x18 + size : n);
    char text[512] = "", where[256] = "";
    while (p < end) {
        uint64_t key = uleb(&p, end), len = uleb(&p, end);
        if (len > (uint64_t)(end - p)) break;
        if (key == 2) snprintf(text + strlen(text), sizeof text - strlen(text), "%.*s", (int)len, (const char *)p);
        else if (key == 4 || key == 5)
            snprintf(where + strlen(where), sizeof where - strlen(where), "%s%.*s", *where ? " " : "", (int)len,
                     (const char *)p);
        p += len;
    }
    size_t t = strlen(text);
    while (t && (text[t - 1] == '\n' || text[t - 1] == '\r')) text[--t] = 0;
    if (t) rt_log("guest log: %s%s%s%s", text, *where ? " (" : "", where, *where ? ")" : "");
}

static void logger_log(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rs;
    IpcBuf b = ipc_in_buffer(rq, 0);
    if (b.addr && b.size && mem_guest_ok(b.addr, b.size, 0)) log_packet((const uint8_t *)(uintptr_t)b.addr, b.size);
}

static void logger_set_destination(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    (void)rs;
}

static const IpcCommand LOGGER_CMDS[] = {
    {0, "Log", logger_log},
    {1, "SetDestination", logger_set_destination},
};
static const IpcInterface LOGGER = {"nn::lm::ILogger", LOGGER_CMDS, COUNT(LOGGER_CMDS), 0, 0, NULL};

static void lm_open_logger(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    ipc_object_return(rs, ipc_object_new(&LOGGER, NULL));
}

static const IpcCommand LM_CMDS[] = {
    {0, "OpenLogger", lm_open_logger},
};
static const IpcInterface LM = {"lm (nn::lm::ILogService)", LM_CMDS, COUNT(LM_CMDS), 0, 0, NULL};

IpcObject *lm_new(void) { return ipc_object_new(&LM, NULL); }
