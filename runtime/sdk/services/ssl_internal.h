// The context stays alive until its last connection closes.
#pragma once
#include <stdatomic.h>
#include "services.h"

#define SSL_MAX_SERVER_PKI 71   // switchbrew "SSL services": ImportServerPki "returns an Id (max 71)"
// What a context holds: the imports are kept as ids only (no TLS session is ever made from them).
typedef struct {
    atomic_uint connections, crl_date_check;
    PlatMutex lock;
    uint64_t next_id, server[SSL_MAX_SERVER_PKI], client, crl[16];
    unsigned servers, crls;
} SslContext;
void ssl_create_connection(IpcObject *ctx, const IpcRequest *q, IpcResponse *s);
// The only two ssl results with a source (Ryujinx's Ssl/ResultCode.cs, read through Recompia's network_internal.h; the
// primary file could not be fetched: docs/research/network-base.md). Every other failure uses one of these, the
// nearest documented one, rather than an invented number. doc: docs/dev/reference/network.md#ssl
#define SSL_INVALID_SOCKET R_MODULE(123, 106)
#define SSL_INVALID_OPTION R_MODULE(123, 126)
