# Movies: nn::codec's video decoders

## What it is

The game plays its movies with its own player and the SDK's demuxer, both lifted; each video packet goes to
`nn::codec`'s video decoder API, which on the console is a client of the hardware decoder's service. That service is
reached through the graphics service, which this runtime does not boot (decision 0007), so the API is answered on the
host, by name, in the SDK-override registry (decision 0009): the client's entry points (`ov_codec.c`), the decoder image
pools (`ov_pool.c`), the sync point events and native sync handles the player waits on (`ov_syncpt.c`), with the
decoder service itself in `decoder.c` and the codec library behind the `VideoDecoder` seam (`video-decoder.md`).

What the game does with them (which movies, which calls, in which order) is `docs/dev/game/movies.md`.

## How it works

### The client

`nn::codec`'s decoder type is the SDK's own 0x260 bytes (`Vp9DecoderType`; the other three codecs share its layout),
and the overrides keep it, so the SDK's lifted functions that only read it run as they are
(`AcquireVp9DecoderOutputBuffer` pops the FIFO; `GetVp9DecoderSubmissionReadyEvent` returns the event at +0x08):

| Offset | Field | Written by |
|---|---|---|
| +0x00 | the service session; here the host decoder's id | `Initialize…Decoder`, cleared by `Finalize` |
| +0x08 | the submission-ready `SystemEventType` (0x30 bytes) | bound auto-clear to the decoder's kernel event (`Events`) |
| +0x38 + 8i | buffer i: u8 registered, u32 native image handle at +4 | `Register…DecoderBuffer` |
| +0x78 | FIFO of 8 u32 buffer indices; head at +0x98, count at +0x9c | `Register`, `Release` push; the SDK's `Acquire` pops |
| +0xa0 + 16i | buffer i's `NativeSyncHandle` (`Sync handles`) | `Register`, `Release` |
| +0x120 + 40i | buffer i's cached properties (u8 valid, sizes, time, end-of-stream) | `Get…OutputBufferProperties` |

| Call | What the override does |
|---|---|
| `nn::codec::video::Initialize`, `Finalize` | counts the library's users (a decoder made before `Initialize` stops the run) |
| `InitializeVp9Decoder` (work-buffer and remote-memory forms) | clears the type, makes a host decoder (`vdec_open`) and its kernel event, binds the event to +0x08 with the SDK's own `AttachReadableHandleToSystemEvent`, stores the decoder's id at +0x00 |
| `StartVp9Decoder` | the decoder accepts packets; the event is signalled |
| `StopVp9Decoder` | drops the queued packets and a picture waiting for a buffer; the next packet starts a new stream |
| `SubmitVp9DecoderInputBuffer` | copies the packet (time in microseconds, toward zero, as the SDK sends it) into the decoder's queue; 3603 (`0x1c266f`) only past 64 MiB of waiting input (`#the-input-queue`); stores the bytes taken at `*out` |
| `RegisterVp9DecoderBuffer` | marks index i registered with its pool's native image, gives the buffer to the decoder to fill, stores its new sync handle, pushes i on the FIFO; an index registered already answers `0xfa26f` (the SDK's own answer) |
| `ReleaseVp9DecoderOutputBuffer` | the buffer goes back to the decoder (after its `after` handle, which must be reached), with a new sync handle, onto the FIFO; its cached properties are dropped |
| `GetVp9DecoderOutputBufferProperties` | 3604 (`0x1c286f`) until the buffer holds an output; then its sizes (twice), time and end-of-stream flag, cached in the type |
| `FinalizeVp9Decoder` | destroys the event (`nn::os::DestroySystemEvent`), ends the host decoder, clears the fields the SDK clears |

VP8, H.264 and AV1 have the same nine entry points each: 27 overrides that stop the run naming the call (decision
0009: no movie of the game uses them).

### The decoder

`decoder.c` is the service's side. One host decoder per `Initialize`, each with a thread of its own
(`VP9 decoder <id>`, 1 MiB stack) that holds no virtual core: the game's six cores keep running while it decodes. The
thread takes packets from a queue in order, sends each to the `VideoDecoder` (libvpx), and puts every picture it shows
into the oldest buffer given to fill, then marks the buffer filled and its sync handle reached. A packet that shows
nothing gives no output, unless it carries the end-of-stream flag, which then gets an output of its own with the last
size.

The `vdec_idle` test helper waits for all work to finish or for the worker to block on an empty output buffer
queue. A returned buffer makes the worker busy again. The image write runs outside the lock and remains
pending until the properties and sync handle are published together under the lock.

### The input queue

What waits is counted together: packets queued, the packet in decode, a decoded picture waiting for a buffer. After a
submission the event is signalled while fewer than 4 wait (`VDEC_READY`) and cleared otherwise; when the thread finishes a packet with fewer than 4 waiting it signals
again; `Start` signals. A picture never waits for room: the thread holds it until the game gives a buffer back, so no
picture is dropped. `Stop` raises the decoder's epoch: the thread drops what belongs to the old stream and resets the
codec before the next packet. The game does not always wait for the event: after a jump in the stream (a caption skipped in the story's opening movie) its player sends up to 16 packets at once, and it never sends a refused packet again (measured 2026-12-08, the `adventure` route: 548 refusals, 0 sent again). A VP9 stream with a packet missing fails to decode until its next key frame, and a refused end-of-stream packet leaves the game waiting for the movie's end for ever. So the queue grows as needed and a packet is refused only when more than 64 MiB of input waits (`VDEC_HOLD_BYTES`, a guard for memory; the log says so once); the end-of-stream packet, which has no bytes, is always taken. Until 2026-12-08 the queue refused at 12 waiting, nxnative's host choice. These rules are nxnative's (facts, `docs/research/nxnative-movies-and-cra.md`); the
thresholds are its host choices, not console measurements (`Assumptions`).

### Events

The game waits with the SDK's own `nn::os` code, so the host's kernel events are bound to the game's
`SystemEventType`s by the SDK's own functions, called as guest code (`guest_os.c`): `AttachReadableHandleToSystemEvent`
(the submission-ready event auto-clear; a sync point event manual-clear), `DestroySystemEvent`, and
`InitializeMultiWaitHolder` for a sync point event's holder. They are found by name in the loaded modules on first use;
the self-tests set stand-ins.

### Image pools

`nn::codec`'s decoder image pools are guest memory the decoder writes pictures into, one image per index, each named by
a native image handle. The game makes a 64-byte preference (`MakeDecodeImagePreference`, lifted: a format descriptor
and the size minus one), asks the buffer's size (`CalculateDecoderImagePoolBuffer`), gives a buffer
(`InitializeDecoderImagePool`), and reads pictures out (`ReadDecoderOutputImageNv12` / `Rgba`).

Here the images lie one after the other in the game's buffer, pitch-linear: NV12 (a luma plane, then interleaved Cb Cr
at half height) for output formats 3 and 6, RGBA8 for format 2 (converted with the matrix the stream declares: BT.601
or BT.709; none declared: BT.709 from 720 lines up, else BT.601), each image rounded up to 4 KiB.
`CalculateDecoderImagePoolBuffer` answers that size with 4 KiB alignment. The pool type keeps the SDK's fields: +0 a
native memory handle, +4 the first native image handle, +8 the image count, +0x10 the buffer;
`GetDecoderImagePoolNativeImageHandle` (lifted) is +4 plus the index.

A read copies a region (x, y, w, h) of one image into the game's planes (the luma and chroma pitches and sizes it gives;
a region that does not fit is fatal, with the reason). Every write of the host into guest memory goes through the
write hook (`vpool_set_write_hook`) the composition root points at the NVN front end: a picture written into a pool
image, and each plane a read wrote. The game reads every picture into its own texture memory inside an NVN memory pool
(measured: `docs/dev/game/movies.md#what-the-game-does`), so the hook is how the graphics back end learns that the
host changed memory a texture reads (`gfx-backend.md#the-interface`).

### Sync handles

A `nn::gs::NativeSyncHandle` (16 bytes) names, on the console, a host1x sync point and a threshold. Here it is the
host's own: `{"MTFS", decoder id, buffer index, generation}` (`native_sync.c`). Each time the decoder takes a buffer to
fill (`Register`, `Release`) the buffer's generation goes up and a new handle is stored in the type. A handle is reached
once its buffer was filled in that generation, or given out again since, or its decoder is finalized; the all-zero
handle (`nn::gs::EmptyNativeSyncHandle`) is reached.

`nn::syncpt::sdk`'s sync point events dispatch, on the console, through a table the graphics initialization sets up
(`nv::InitializeGraphics`, overridden by decision 0007), so they are overridden too. A `SyncPointEventType` (0x80 bytes)
holds a `SystemEventType` at +0 bound manual-clear to a kernel event, and the slot of `native_sync.c`'s table at +0x30
(tag `SPEV`). `Request` arms it on a handle (signalled at once when it is reached), `Cancel` disarms and clears it,
`InitializeMultiWaitHolder` makes the holder `nn::os::WaitAny` takes, `Destroy` frees it. `nn::gs::TryWaitNativeSync`
answers whether a handle is reached without waiting.

## What the console does

Every call above except `Acquire…OutputBuffer` and `Get…SubmissionReadyEvent` is a request to the decoder service
(VideoDecService) through `nn::codec::video`'s shim over the graphics service's session; the hardware decoder writes
pictures into native images the graphics service allocated in the GPU's layout, and copies regions out on request
(gsv commands 927, 928, 977, 1007 for the pools). The sync point events are host1x sync points the decoder raises.
(`docs/dev/game/movies.md#the-sdk-protocol` has the protocol as the game's SDK, 20.5.17, implements it.)

## What we do the same and where we differ

- Same: the SDK's layouts of the decoder, pool and sync point event types; the results the game reads (0, 3603, 3604,
  `0xfa26f`); the event the player counts and the buffers in the order it gives them; the pictures, bit for bit
  (`video-decoder.md#what-we-do-the-same-and-where-we-differ`); the game's own waits, run by the SDK's `nn::os`.
- Different: the decoder runs on the CPU, on host threads; the images are pitch-linear in the game's buffer, not in
  the GPU's layout (the game only reads them through `ReadDecoderOutputImage*`, so it cannot tell); the pool size is
  ours; the sync handles are ours; `Submit`'s 64-bit answer is the bytes taken (the game does not read it).

## Assumptions

Each is a host choice the references or the game did not settle; what would verify it is given.

- The event's threshold (signalled below 4) is nxnative's host choice and the input limit (64 MiB) is ours; the
  console's input capacity was not measured. Verify: the console's service.
- `CalculateDecoderImagePoolBuffer`'s answer (the image size rounded up to 4 KiB, 4 KiB alignment) is ours; the
  console's (gsv command 1007) was not measured. The game only gives back the buffer it was told to make. Verify: the
  console's answer for 2560x1440 NV12.
- A stream that declares no matrix is converted to RGBA as BT.709 from 720 lines up, BT.601 below (nxnative's rule).
  The game reads NV12, never RGBA (measured), so no picture of the game goes through it.
- `Submit…InputBuffer`'s `*out` is answered with the packet's size; its meaning on the console was not measured. The
  game's movie library does not read it (`main+0x89258`).
- `Release` with an `after` handle not yet reached, or not this runtime's, stops the run (what the service does then
  was not established); the game's releases never stopped it (measured to the main menu).

## Coverage

The video area's 49 overrides are rows of `docs/coverage.tsv` (all 49 are names the game imports): the 22 of the
library, VP9, the pools, the sync point events and `TryWaitNativeSync` are `host`, with the override file and `runtime/video/video.c` in `where` and
`runtime/tests/test_video.c` as the test; the 27 VP8, H.264 and AV1 entry points are `todo` rows whose note says they
are traps. The gate's step 10 (`tools/gate.py`) checks every override of the runtime against those rows: each symbol
overridden once, with a why and a test, and an imported one marked `host` with its table's file or `todo` with "trap".

## Measurements

i9-11900K, Windows 11, null graphics, no window, the avx2 build, 2026-12-07 (run
`boot-20261207-061824-avx2-23516`: 120 s, the route to the main menu with a new save,
`docs/dev/game/routes/main-menu-new-save.txt`):

| What | Value |
|---|---|
| title movie (`titlemovie_en.webm`, 2560x1440), until the route leaves it at 20 s | 1,037 packets, 1,037 pictures, 0 refused, 0 failed; 3.29 ms a packet, 18.87 ms the longest |
| main menu (`mm_story`, `mm_swing`, 960x540), 75 s | 4,036 packets, 4,036 pictures, 0 refused; 0.89 ms a packet, 8.41 ms the longest; 4,030 pictures waited for a buffer (the decoder ahead of the movie) |
| pictures read back | 5,071 NV12, 0 RGBA |
| host writes reported to the graphics front end | 10,142 inside NVN memory pools (each read: luma and chroma), 5,073 outside any pool (the decoded pictures, in the decoder's pools) |
| image pools, sync point events in use | 3 pools of one image each; 1 event |

A whole title movie (7,101 pictures, a run with no input): 3.04 ms a packet, 19.3 ms the longest; another run 3.14 /
23.4 ms (`video-decoder.md#measurements`).

## Options

None. `trace-ipc` (`build.md#options`) also logs the RomFS reads, which show the movie files read.

## How to test it

### Self-tests

`mtf-recomp-selftest --selftest` runs five video tests, without the game:

| Test | What it checks |
|---|---|
| `video-decoders` | libvpx on an embedded 64x48 lossless VP9 key frame (exact planes), the codecs it refuses, a bad packet, the scripted decoder, `vdec_threads_for` |
| `video-pools` | image sizes, pool registration, the YCbCr-to-RGBA conversion (both matrices, both ranges), writes, NV12 and RGBA reads and their refusals, the write hook's addresses and sizes |
| `video-sync` | handles, reached rules, generations, sync point events armed before and after, cancel, forget |
| `video-service` | the decoder on the scripted codec: `Start` signals, outputs in the order buffers were given, a hidden packet, end of stream alone, 40 packets taken with no buffer to fill and none refused, the event down at 4, input past the byte limit refused and the end-of-stream packet taken all the same, a held picture going into a buffer given back, `Stop` |
| `video-codec` | the overrides on the SDK's 0x260-byte type as the movie library calls them: 27 traps, pools, `Register` (and `0xfa26f`), properties (3604 then the values), a sync point event and its holder, `Submit` (time in microseconds), the NV12 read, `Release`, end of stream, `Stop`, `Finalize`, both `Initialize` forms |

### In the game

`mtf-recomp --seconds 30 --audio null` plays the title movie: the log has `video: VP9 decoder 1 (2560x1440) with libvpx
on 4 threads` and, at exit, `report: video:` lines with the counts above. The route to the main menu
(`docs/dev/game/boot.md#routes`) adds the 960x540 menu decoder.

## Known problems

- VP8, H.264 and AV1 are traps: a movie in those codecs (an update, an add-on) stops the run naming the call.
- `ReadDecoderOutputImageRgba` and the RGBA conversion are tested but no movie of the game reads RGBA.
- Decoding 1440p VP9 on a PC with fewer than 8 logical processors (2 libvpx threads) was not measured.
- The decoder's pictures are copied twice on the CPU (into the pool, then by the read into the game's texture
  memory); the console's copy is the GPU's. The copies' time was not measured apart from the decode.

## Code files

- `runtime/video/video.c/.h`: the area's registration and report.
- `runtime/video/ov_codec.c`: `nn::codec`'s decoder entry points (VP9 served, 27 traps).
- `runtime/video/ov_pool.c`: the decoder image pools and the reads.
- `runtime/video/ov_syncpt.c`: `nn::syncpt::sdk`'s sync point events and `nn::gs::TryWaitNativeSync`.
- `runtime/video/decoder.c/.h`: the decoder service.
- `runtime/video/image_pool.c/.h`: the pools' images, writes, reads, the YCbCr conversion, the write hook.
- `runtime/video/native_sync.c/.h`: sync handles and sync point event slots.
- `runtime/video/guest_os.c/.h`: the SDK's `nn::os` functions the overrides call.
- `runtime/video/video_decoder.h`, `vdec_vpx.c`, `vdec_script.c`: the seam (`video-decoder.md`).
- `runtime/tests/test_video.c`: the self-tests.
