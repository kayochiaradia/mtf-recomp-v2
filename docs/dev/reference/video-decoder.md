# The video decoder seam

## What it is

`VideoDecoder` (`runtime/video/video_decoder.h`) is the seam between `nn::codec`'s decoder service, which the runtime
answers on the host (`movies.md`), and a library that decodes one compressed video stream. It is one of the seams of
`ARCHITECTURE.md` section 4: the service never names a codec library, and a test can put a scripted decoder in its
place. Two implementations exist:

- **libvpx** (`vdec_vpx.c`): VP9 profile 0, 8-bit 4:2:0, the format of all 164 movies of the game
  (`docs/dev/game/movies.md`, decision 0009);
- **scripted** (`vdec_script.c`): packets that describe their own picture, for the self-tests.

Decision 0009 chose this seam over the alternatives; this page is the contract and the measurements.

## How it works

### The contract

A `VideoDecoderClass` is a table of functions:

| Function | Contract |
|---|---|
| `available(k, why, cap)` | 1 when codec `k` can be decoded; else 0 and the reason in `why` (the service logs it and the run stops naming the codec) |
| `open(k, threads, why, cap)` | a decoder for codec `k` using up to `threads` threads of its own; NULL with the reason |
| `send(d, data, size, err, cap)` | decodes one packet (a whole compressed frame or a VP9 superframe); 0 with the library's reason when the packet is bad. The stream goes on: the next key frame recovers it |
| `receive(d, out)` | the next picture the packets sent so far show: 1 and `*out` filled, 0 when there is none |
| `reset(d)` | forgets the stream: the next packet must be a key frame (`Stop…Decoder`) |
| `close(d)` | frees the decoder |

A `VdecPicture` is 8-bit 4:2:0 in three planes (Y, then Cb and Cr at half size rounded up), with its stride per plane,
the matrix the stream declares (VP9's colour space code: 0 unknown, 1 BT.601, 2 BT.709) and its range. The planes
belong to the decoder and stay valid until its next `send`, `reset` or `close`: the decoder service copies them into
the game's image pool (`movies.md#image-pools`) before it sends the next packet.

Every call comes from the decoder service's own thread for that decoder (`movies.md#the-decoder`), a host thread that
holds no virtual core: decoding never takes a core from the game's threads. The library's own threads are host threads
too.

### libvpx

libvpx 1.17.0 (BSD-3-Clause and Google's patent grant: `THIRD_PARTY_NOTICES.md`) is built from its release source by
`tools/build/deps.py` with the project's clang, once per CPU variant (`build.md#third-party-libraries`): VP9 decoder
only, no VP8, no encoder, no high bit depth, no post-processing, run-time CPU detection. Each variant carries libvpx's
SIMD paths up to AVX-512 and picks them by CPUID when the decoder starts, so the noavx2 build uses AVX2 paths on a CPU
that has them; only the code around it is compiled for x86-64-v2.

Each decoder is opened with `vdec_threads_for(logical processors)` threads, 4 on a PC with 8 or more logical
processors and 2 below, and libvpx's row multithreading on (`VP9D_SET_ROW_MT`). That is the setup mkw-recomp and
nxnative use (their `vpx_open`; ideas and facts, `docs/research/nxnative-movies-and-cra.md`): libvpx spreads a 1440p
picture's tile columns, and the rows inside them, over the threads.

A picture that is not 8-bit 4:2:0 (VP9 profiles 1 to 3) stops the run naming its layout: no movie of the game is one,
and a silent drop would show a frozen movie.

### The scripted decoder

`vdec_script.c`. A packet is 12 bytes: `MTFV`, u16 width, u16 height, u8 seed, u8 flags (bit 0: the packet shows a
picture; bit 1: corrupt, `send` fails with a reason). Its picture is a pattern any test can recompute
(`vdec_script_luma`, `vdec_script_chroma`): Y = (x + 2y + seed) & 0xff, Cb = (x + seed) & 0xff and Cr = (y + seed) &
0xff at chroma coordinates. Its pictures declare BT.709. The decoder service's protocol (queueing, refusals, the
submission-ready event, sync handles, end of stream) is tested on it, without libvpx and without the game
(`vdec_set_class(&vdec_script_class)`).

## What the console does

The Switch 2 decodes movies in hardware (NVDEC): the decoder service feeds it the packets and it writes the pictures
into images the graphics service allocated. Its speed and threading are not the game's concern: the game only sees
`nn::codec`'s queue (`movies.md`).

## What we do the same and where we differ

- Same: the pictures, bit for bit. libvpx is the VP9 reference decoder; for the first 600 frames of
  `movie/title/titlemovie.webm` its I420 planes equal FFmpeg's (per-frame checksums, both variants). The console's
  decoder is a conforming VP9 decoder, so its output is the same (VP9 decoding is exact by specification).
- Different: the CPU does the work the console's NVDEC does, on threads of its own (see Measurements).

## Measurements

i9-11900K (8 cores, 16 logical processors), Windows 11, 2026-12-07:

| What | avx2 | noavx2 |
|---|---|---|
| `titlemovie.webm` 2560x1440, first 600 frames, alone (a test program on libvpx, 4 threads): average a frame | 2.88 ms | (not run alone) |
| the same, rerun while other builds ran | 3.14 ms | 3.18 ms |
| the same: the slowest frame | 19 ms | 19 ms |
| in the game: the whole title movie, 7,101 pictures (`titlemovie_en.webm`), average / longest a packet | 3.04 ms / 19.3 ms; 3.14 ms / 23.4 ms (another run) | (see `docs/dev/game/movies.md`) |
| in the game: the main menu's `mm_story.webm`, 960x540, average / longest a packet | 0.97 ms / 8.4 ms; 0.80 ms / 8.1 ms | |

At 60 fps a picture has 16.7 ms; 1440p decoding takes about a fifth of that on 4 host threads. A PC with fewer cores
decodes on 2 threads: not measured (`movies.md#known-problems`).

## Options

None: the decoder is not a player choice. The self-tests choose the scripted one in code.

## How to test it

`mtf-recomp-selftest --selftest=video-decoders` (both variants): the libvpx decoder decodes an embedded 64x48 lossless
VP9 key frame (193 bytes) to its exact planes, refuses VP8, H.264 and AV1 with a reason, reports a bad packet with
libvpx's reason and goes on; the scripted decoder's pictures, its corrupt packets and its reset; `vdec_threads_for`.
The rest of the service is tested on the scripted decoder (`movies.md#how-to-test-it`).

## Known problems

- AV1, VP8 and H.264 have no implementation: no movie of the game uses them (decision 0009); their `nn::codec` entry
  points stop the run naming the call.
- The time a PC below the minimum takes to decode 1440p VP9 was not measured.

## Code files

- `runtime/video/video_decoder.h`: the seam, the scripted decoder's packet helpers, `vdec_threads_for`.
- `runtime/video/vdec_vpx.c`: libvpx.
- `runtime/video/vdec_script.c`: the scripted decoder.
- `tools/build/deps.py`: libvpx's pinned build.
