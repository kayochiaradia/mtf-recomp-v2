// The decoder service nn::codec's video decoders talk to (VideoDecService on the console), on the host: one decoder
// per Initialize…Decoder, its packets decoded on a thread of its own through the VideoDecoder seam, its pictures
// written into the output buffers the game gives it, in the order it gives them. doc: docs/dev/reference/movies.md#the-decoder
//
// The client side (the SDK's own layout of Vp9DecoderType, its FIFO of acquirable buffers) is ov_codec.c's; this file
// knows nothing of guest memory except the pools it writes pictures into (image_pool.h).
//
// Packets and the submission-ready event (facts from nxnative docs/reference/movies.md, "The submission-ready event
// counted as packets"): the game's player sends one packet each time the event is signalled. Waiting work counts the
// packets queued, the one in decode and a decoded picture that waits for a buffer. After a submission the event is
// signalled while fewer than VDEC_READY wait, cleared otherwise; when the decoder's thread finishes a packet and fewer
// than VDEC_READY wait, it signals again. Start signals. The game does not always wait for the event: after a jump in
// the stream (the story's opening movie, a caption skipped) it sends up to 16 packets at once (measured), and it
// drops a packet that is refused (nn::codec 3603). So the queue takes packets up to VDEC_HOLD_BYTES of input; both
// numbers are host choices, the console's input capacity was not measured (docs/dev/reference/movies.md#assumptions).
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "kernel/kernel.h"
#include "video_decoder.h"

#define VDEC_BUFFERS 8   // output buffer indices (the SDK's FIFO and per-buffer arrays hold 8)
#define VDEC_READY 4
#define VDEC_HOLD_BYTES ((size_t)64 << 20)   // waiting input past which a packet is refused

#define VDEC_RESULT_BUSY 0x1c266fu       // nn::codec 3603: the decoder takes no more input now
#define VDEC_RESULT_NOT_READY 0x1c286fu  // nn::codec 3604: no output (empty FIFO, buffer not filled)

typedef struct VidDec VidDec;

typedef struct {
    uint16_t w, h, w2, h2;       // the picture's size twice (GetOutputBufferProperties' four sizes)
    int64_t time_ns;             // the packet's time, at the microsecond precision the service keeps
    int eos;
} VidProps;

// The implementation decoders use (vdec_vpx_class by default; the self-tests set vdec_script_class).
void vdec_set_class(const VideoDecoderClass *k);
const VideoDecoderClass *vdec_class(void);

// A decoder for codec k; event is the kernel event behind the client's submission-ready SystemEvent (the decoder keeps a
// reference). NULL with the reason when the codec cannot be decoded.
VidDec *vdec_open(VideoCodec k, uint32_t w, uint32_t h, KObject *event, char *why, size_t cap);
void vdec_close(VidDec *d);      // joins the thread; its sync handles become reached
uint32_t vdec_id(const VidDec *d);
VidDec *vdec_by_id(uint32_t id);   // NULL when closed

void vdec_start(VidDec *d);
void vdec_stop(VidDec *d);       // drops the waiting packets and a held picture; the next packet starts a new stream
int vdec_started(const VidDec *d);
// A packet (copied): time in microseconds, eos the end-of-stream flag. 0, or VDEC_RESULT_BUSY.
uint32_t vdec_submit(VidDec *d, const void *data, size_t size, int64_t time_us, int eos);
// Gives buffer index (image: its native image handle) to the decoder to fill: Register and Release. Returns the new
// generation of the buffer's sync handle (1, 2, ...).
uint32_t vdec_give(VidDec *d, uint32_t index, uint32_t image);
// The properties of a filled buffer: 1, or 0 while it is not filled.
int vdec_props(VidDec *d, uint32_t index, VidProps *out);
int vdec_pending(VidDec *d);     // packets queued + in decode + held pictures (tests)
// Waits until all work is published or stalled for lack of an output buffer (tests). Returns 0 on timeout.
int vdec_idle(VidDec *d, uint64_t timeout_ns);

// Counts for the report and the tests.
typedef struct {
    uint64_t packets, pictures, refused, errors, waited, eos_outputs, pending_max;
    uint64_t decode_ns, decode_max_ns;
} VidStats;
void vdec_stats(const VidDec *d, VidStats *out);
void vdec_report(void);          // every decoder still open, and the totals of the closed ones, to the log
