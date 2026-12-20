// Recording a command from its guest call, and decoding a record: one routine for every command procedure, driven
// by its signature (nvn_cmd_sig.inc). doc: docs/dev/reference/frame-pipeline.md#recorded-commands
// Written for mtf-recomp-v2: mkw-recomp writes one C function and one payload struct per command
// (nvn_api_cmd.c, nvn_obj.h); here the table is the single description a recorder, a back end and a capture reader
// share.
#include <string.h>

#include "nvn_cmdbuf.h"
#include "nvn_ids.h"

static const char *SIGS[NVN_ID_COUNT] = {
#define NVN_CMD(n, s) [NVN_ID_##n] = s,
#define NVN_CMD_OWN(n, s) [NVN_ID_##n] = s,
#include "nvn_cmd_sig.inc"
#undef NVN_CMD
#undef NVN_CMD_OWN
};
static const char *NAMES[NVN_ID_COUNT] = {
#define NVN_NAME(n, k) [NVN_ID_##n] = #n,
#include "nvn_names.inc"
#undef NVN_NAME
};

const char *nvn_cmd_sig(int id) { return id >= 0 && id < NVN_ID_COUNT ? SIGS[id] : NULL; }
const char *nvn_cmd_name(int id) { return id >= 0 && id < NVN_ID_COUNT ? NAMES[id] : NULL; }

static unsigned number(const char **s) {   // the digits after b/a/d
    unsigned n = 0;
    while (**s >= '0' && **s <= '9') n = n * 10 + (unsigned)(*(*s)++ - '0');
    return n;
}

static uint64_t words_of(uint64_t bytes) { return (bytes + 7) / 8; }

// ---- recording
typedef struct { Cpu *c; NvnCmdBuf *cb; int x, v; uint64_t last; const char *proc; int deferred; } Rec;

static uint64_t *put(Rec *r, uint64_t n) { return nvn_cmdbuf_grow(r->cb, n); }
static void put1(Rec *r, uint64_t v) { *put(r, 1) = r->last = v; }

static void put_bytes(Rec *r, const void *p, uint64_t n) {
    uint64_t *w = put(r, words_of(n));
    if (p && n) memcpy(w, p, n);
}

static uint32_t texview(Rec *r, const void *tex, const void *view) {
    if (!tex) return 0;
    return nvn_texdesc_intern(nvn_texture_of(tex, r->proc), view);
}

static void put_desc_pool(Rec *r, NvnFamily *f) {
    const void *g = arg_p(r->c, r->x++);
    const NvnDescPool *p = g ? nvn_obj_get(f, g, r->proc) : NULL;
    uint64_t *w = put(r, 2);
    w[0] = p ? p->gpu : 0, w[1] = p ? (uint64_t)p->count : 0;
}

static void put_targets(Rec *r) {
    int64_t n = (int64_t)r->last;
    const uint64_t *colors = arg_p(r->c, r->x), *views = arg_p(r->c, r->x + 1);
    const void *depth = arg_p(r->c, r->x + 2), *dview = arg_p(r->c, r->x + 3);
    r->x += 4;
    if (n < 0 || n > 8 || (n && !colors)) nvn_fail(r->proc, "%lld color targets at %p", (long long)n, (const void *)colors);
    uint64_t ids[9];
    for (int i = 0; i < n; i++)
        ids[i] = texview(r, (const void *)(uintptr_t)colors[i], views ? (const void *)(uintptr_t)views[i] : NULL);
    ids[n] = texview(r, depth, dview);
    memcpy(put(r, (uint64_t)n + 1), ids, ((uint64_t)n + 1) * 8);
}

static void put_array(Rec *r, unsigned elem, int deferred) {
    const void *p = arg_p(r->c, r->x++);
    int64_t n = (int64_t)r->last;
    if (n < 0 || n > (1 << 24) || (n && !p && !deferred))
        nvn_fail(r->proc, "an array of %lld elements at %p", (long long)n, p);
    if (deferred) r->deferred = 1, put1(r, (uint64_t)(uintptr_t)p);
    else put_bytes(r, p, (uint64_t)n * elem);
}

static void put_string(Rec *r) {
    const char *s = arg_p(r->c, r->x++);
    uint64_t n = s ? strnlen(s, 4096) : 0;
    put1(r, n);
    put_bytes(r, s, n);
}

static void put_event(Rec *r) {
    const uint8_t *e = arg_p(r->c, r->x++);
    if (!e) nvn_fail(r->proc, "NULL event");
    uint64_t *w = put(r, 2);
    memcpy(&w[0], e + 0, 8);   // the driver's NVNevent: GPU address of the value at +0, its CPU address at +8
    memcpy(&w[1], e + 8, 8);
}

static void put_arg(Rec *r, const char **s) {
    char k = *(*s)++;
    switch (k) {
    case 'i': put1(r, (uint64_t)(int64_t)(int32_t)arg_x(r->c, r->x++)); break;
    case 'u': put1(r, (uint32_t)arg_x(r->c, r->x++)); break;
    case 'z': put1(r, (uint8_t)arg_x(r->c, r->x++) != 0); break;
    case 'I': put1(r, arg_x(r->c, r->x++)); break;
    case 'f': put1(r, (uint32_t)r->c->v[r->v++]); break;
    case 'T': put1(r, texview(r, arg_p(r->c, r->x), arg_p(r->c, r->x + 1))), r->x += 2; break;
    case 't': put1(r, texview(r, arg_p(r->c, r->x++), NULL)); break;
    case 'R': put_targets(r); break;
    case 'p': put1(r, nvn_program_of(arg_p(r->c, r->x++), r->proc)->h.serial); break;
    case 's': put1(r, nvn_sync_of(arg_p(r->c, r->x++), r->proc)->h.serial); break;
    case 'e': put_event(r); break;
    case 'P': put_desc_pool(r, &nvn_fam_texpool); break;
    case 'Q': put_desc_pool(r, &nvn_fam_samppool); break;
    case 'm': put1(r, nvn_pool_of(arg_p(r->c, r->x++), r->proc)->gpu); break;
    case 'b': {
        unsigned n = number(s);
        put_bytes(r, arg_p(r->c, r->x++), n);
        break;
    }
    case 'a': put_array(r, number(s), 0); break;
    case 'd': put_array(r, number(s), 1); break;
    case 'c': put_string(r); break;
    default: rt_fatal("nvn: signature letter '%c' of %s", k, r->proc);
    }
}

void nvn_cmd_record(Cpu *c, int id) {
    const char *sig = SIGS[id];
    Rec r = {.c = c, .cb = nvn_cmdbuf_of(arg_p(c, 0), NAMES[id]), .x = 1, .proc = NAMES[id]};
    if (!r.cb->recording) nvn_fail(r.proc, "the command buffer is not recording");
    uint64_t start = r.cb->rec_len;
    nvn_cmdbuf_grow(r.cb, 1);
    while (*sig) put_arg(&r, &sig);
    uint64_t words = (r.cb->rec_len - start) / 8;
    if (words > 0xFFFF) nvn_fail(r.proc, "a record of %llu words", (unsigned long long)words);
    NvnOp *op = (NvnOp *)(r.cb->rec + start);
    // doc: docs/dev/reference/frame-pipeline.md#queues
    op->proc = (uint16_t)id, op->words = (uint16_t)words, op->flags = r.deferred ? 0 : NVN_OP_RESOLVED;
    if (r.deferred) r.cb->rec_pending |= NVN_REC_DEFERRED;
    if (id == NVN_ID_nvnCommandBufferFenceSync) r.cb->rec_pending |= NVN_REC_FENCE;
    r.cb->rec_count++;
    nvn_cmdbuf_account(c, r.cb, words * 8, 0);
}

// ---- decoding
static int arg_words(char k, const char **s, const uint64_t *w, uint64_t prev, int resolved, NvnArg *a) {
    a->kind = k, a->elem = 0, a->count = 1, a->w = w;
    switch (k) {
    case 'i': case 'u': case 'z': case 'I': case 'f': case 'T': case 't': case 'p': case 's': case 'm': return 1;
    case 'e': case 'P': case 'Q': return 2;
    case 'R': a->count = (uint32_t)prev; return (int)prev + 1;
    case 'b': a->elem = (uint16_t)number(s); return (int)words_of(a->elem);
    case 'a': case 'd':
        a->elem = (uint16_t)number(s), a->count = (uint32_t)prev;
        if (k == 'd' && !resolved) return 1;
        return (int)words_of((uint64_t)a->elem * prev);
    case 'c': a->count = (uint32_t)w[0]; return 1 + (int)words_of(w[0]);
    }
    return -1;
}

int nvn_cmd_decode(const NvnOp *op, NvnArg *args, int max) {
    const char *s = nvn_cmd_sig(op->proc);
    if (!s || op->words < 1) return -1;
    const uint64_t *w = NVN_OP_WORDS(op), *end = (const uint64_t *)op + op->words;
    uint64_t prev = 0;
    int n = 0;
    while (*s) {
        if (n == max) return -1;
        char k = *s++;
        int used = arg_words(k, &s, w, prev, op->flags & NVN_OP_RESOLVED, &args[n]);
        if (used < 0 || w + used > end) return -1;
        if (used == 1) prev = w[0];
        w += used, n++;
    }
    return w == end ? n : -1;
}

// ---- the commands recorded by the table, each a host procedure
#define NVN_CMD(n, s) NVN_HOST(n) { nvn_cmd_record(c, NVN_ID_##n); }
#define NVN_CMD_OWN(n, s)
#include "nvn_cmd_sig.inc"
#undef NVN_CMD
#undef NVN_CMD_OWN

// The copy strides are also state the getters return.
NVN_HOST(nvnCommandBufferSetCopyRowStride) {
    nvn_cmdbuf_of(arg_p(c, 0), "nvnCommandBufferSetCopyRowStride")->copy_row_stride = (int64_t)arg_x(c, 1);
    nvn_cmd_record(c, NVN_ID_nvnCommandBufferSetCopyRowStride);
}
NVN_HOST(nvnCommandBufferSetCopyImageStride) {
    nvn_cmdbuf_of(arg_p(c, 0), "nvnCommandBufferSetCopyImageStride")->copy_image_stride = (int64_t)arg_x(c, 1);
    nvn_cmd_record(c, NVN_ID_nvnCommandBufferSetCopyImageStride);
}
