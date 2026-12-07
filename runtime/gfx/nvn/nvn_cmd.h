// Recorded NVN commands: the form a command buffer keeps, a queue submits and a back end or a capture reads.
// doc: docs/dev/reference/frame-pipeline.md#recorded-commands
//
// A command is one record: an 8-byte head {procedure id, size in 8-byte words with the head, flags} and the
// procedure's arguments as words, each argument encoded by one letter of the procedure's signature
// (nvn_cmd_sig.inc). A back end reads a record through nvn_cmd_decode; it never sees a guest object.
//
// Letters (the C argument after the command buffer, and what is recorded):
//   i u z I   int32 / uint32 / NVNboolean / 64-bit value (address, size, handle): one word
//   f         float: one word (its bits)
//   T         (const NVNtexture *, const NVNtextureView *): one word, the interned texture view (nvn_texdesc), 0 none
//   t         const NVNtexture *: one word, as T with the texture's whole view
//   R         SetRenderTargets' (colors, color views, depth, depth view), count = the previous argument:
//             count + 1 words of interned texture views
//   p s       NVNprogram * / NVNsync *: one word, the object's serial
//   e         const NVNevent *: two words, the event's GPU address and the host address of its value
//   P Q       texture pool / sampler pool: two words, the descriptors' GPU address and their count
//   m         memory pool: one word, its GPU address
//   bN        pointer to N bytes: ceil(N / 8) words (zeros for NULL)
//   aN        pointer to an array of N-byte elements, count = the previous argument: the elements, word-padded
//   dN        as aN but read when the commands are submitted (the Deferred procedures); recorded as the guest
//             pointer, replaced by the elements in the submitted copy (NVN_OP_RESOLVED)
//   c         const char *: one word of length, then the bytes, word-padded
#pragma once
#include <stdint.h>

typedef struct {
    uint16_t proc;     // nvn_ids.h NVN_ID_*
    uint16_t words;    // record size in 8-byte words, the head included
    uint32_t flags;    // NVN_OP_*
} NvnOp;
#define NVN_OP_RESOLVED 1u   // deferred arguments replaced by their data (every record a queue submits)

#define NVN_OP_NEXT(op) ((const NvnOp *)((const uint64_t *)(op) + (op)->words))
#define NVN_OP_WORDS(op) ((const uint64_t *)(op) + 1)

// One decoded argument: its letter, where its words are, how many elements (arrays, render targets, strings).
typedef struct { char kind; uint16_t elem; uint32_t count; const uint64_t *w; } NvnArg;

// The signature of a command procedure (NULL when id is not one).
const char *nvn_cmd_sig(int id);
const char *nvn_cmd_name(int id);
// Decodes op into args (at most max); returns the number of arguments, -1 when the record does not match its
// signature (a malformed stream).
int nvn_cmd_decode(const NvnOp *op, NvnArg *args, int max);

// A run of records: what a submit or a command handle holds.
typedef struct { const uint8_t *ops; uint64_t bytes; uint32_t count; } NvnStream;
