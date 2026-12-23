// The bytes of finished recordings: who holds them, lending them to the back end, and what is copied on the way.
// doc: docs/dev/reference/frame-pipeline.md#the-copies-of-a-recording
#pragma once
#include "nvn_cmdbuf.h"

// nvn-share: 0 every recording and submission copied, 1 handed over and lent, 2 also compared with a copy.
int nvn_share_mode(void);
int nvn_share_set(int mode);   // self-tests; returns the mode before

// ---- blocks of records: a power of two of at least NVN_BLOCK_MIN bytes
#define NVN_BLOCK_MIN 4096u
uint8_t *nvn_block_take(uint64_t cap);   // a kept block of exactly cap bytes, or a new one; its bytes are anything
void nvn_block_give(uint8_t *p, uint64_t cap);
int nvn_block_fits(uint64_t bytes, uint64_t cap);   // 1 when a recording takes its block over instead of being copied
uint64_t nvn_block_tight(uint64_t bytes, uint64_t cap);   // the size a block of cap should have had for it, 0: as it is

// ---- recordings. The records never change from EndRecording until the last holder lets go.
NvnRec *nvn_rec_make(uint8_t *ops, uint64_t cap, uint64_t bytes, uint32_t count);   // takes ops; one holder, the caller
void nvn_rec_hold(NvnRec *r);
void nvn_rec_drop(NvnRec *r);
void nvn_rec_watch(NvnRec *r);   // mode 2: keeps a copy now, or compares with the one kept (the work lock held)

// ---- the counters of the report
typedef struct {
    uint64_t submits, bytes, ns, max_ns, lock_ns;   // nvnQueueSubmitCommands
    uint64_t joined, left;                          // bytes it copied itself; bytes the back end did not keep
    uint64_t big, big_bytes, big_ns, waited, waited_ns;   // from NVN_BIG bytes; from the end of the game's wait to one
    uint64_t ended, end_copied, end_handed, calls, called;   // recordings and calls: counts, then bytes
    uint64_t blocks_kept, blocks_new, checks, changed;
} NvnStreamCounts;
#define NVN_BIG (256u << 10)
void nvn_stream_counts(NvnStreamCounts *out);
void nvn_stream_ended(uint64_t copied, uint64_t handed, uint64_t calls, uint64_t called);   // a recording ended
uint64_t nvn_stream_kept(void);   // how many times a back end kept a stream
typedef struct { uint64_t start, locked, bytes, joined; int kept; } NvnSubmitted;
void nvn_stream_submitted(const NvnSubmitted *s);   // the work lock held
void nvn_stream_waited(void);     // the game's wait for a sync ended
void nvn_stream_report(void);
