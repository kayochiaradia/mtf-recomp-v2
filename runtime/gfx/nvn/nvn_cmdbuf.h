// NVNcommandBuffer records and command handles (nvn_cmdbuf.c, nvn_cmdrec.c). doc: docs/dev/reference/frame-pipeline.md#command-buffers
#pragma once
#include "nvn_cmd.h"
#include "nvn_obj.h"

// The tag of a command buffer: +0x48, a field no driver procedure touches (+0 and +8 are its command cursor and end,
// which the game's inlined SDK code reads).
#define NVN_CMDBUF_TAG_OFF 0x48

// Work left for the queue. Ordinary commands are ready to submit as a block.
enum { NVN_REC_DEFERRED = 1, NVN_REC_FENCE = 2 };

struct NvnCmdBuf {
    NvnHead h;
    uint64_t device, callback, callback_data;
    int recording, in_callback, cmd_cb_on, ctl_cb_on, mode;
    int64_t copy_row_stride, copy_image_stride;
    uint8_t *rec;                       // the recording in progress (records, nvn_cmd.h)
    uint64_t rec_len, rec_cap;
    uint64_t rec_want;                  // with no block: the size the next one starts at
    uint64_t calls, called;             // handles copied into this recording, and their bytes (nvn_stream.h)
    uint32_t rec_count, rec_pending;
    uint64_t cmd_size, cmd_used, cmd_chunks;   // the game's command memory: counted, never written
    uint8_t *ctl;                       // the game's control memory
    uint64_t ctl_size, ctl_used;
};

// A finished recording: what a command handle is.
typedef struct NvnRec {
    uint8_t *ops;         // never written after EndRecording (nvn_stream.c)
    uint64_t cap, refs;   // ops is a block of cap bytes (0: a plain allocation); who holds it: the handle, submissions
    uint8_t *check;       // nvn-share 2: the bytes as first submitted
    uint64_t bytes, serial;
    uint32_t count, pending;
    const uint8_t *ctl;   // the control memory it was ended in: adding that memory again retires it
    struct NvnRec *page_next;   // the next recording whose ctl hashes to the same page bucket (nvn_cmdbuf.c)
} NvnRec;

NvnCmdBuf *nvn_cmdbuf_of(const void *guest, const char *proc);
const NvnRec *nvn_rec_of(uint64_t handle, const char *proc);   // fatal for a handle that is not live
NvnRec *nvn_rec_take(uint64_t handle, const char *proc);   // the same, held for the caller (nvn_rec_drop)
int nvn_rec_is_live(uint64_t handle);   // 1 while the handle names a recording (tests)
uint64_t nvn_rec_live(void);
// Room for words more words at the end of the recording (zeroed).
uint64_t *nvn_cmdbuf_grow(NvnCmdBuf *cb, uint64_t words);
// Counts bytes of the game's command and control memory; calls its memory callback when there is no command memory at
// all, or when the control memory would run out.
void nvn_cmdbuf_account(Cpu *c, NvnCmdBuf *cb, uint64_t cmd_bytes, uint64_t ctl_bytes);
// Records the command procedure id from the guest call in c (its signature from nvn_cmd_sig.inc).
void nvn_cmd_record(Cpu *c, int id);
