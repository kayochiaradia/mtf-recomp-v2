# 0009. Movies: nn::codec's video API is answered by a host decoder; the demuxer and the game's player stay lifted

Status: accepted (phase 5a3, 2026-12-07). Follows `0003-lifted-sdk-first.md` (SDK code runs lifted; host code only
where lifted code cannot run), `0004-services-at-the-ipc-boundary.md` and `0007-graphics-at-nvn2.md` (the graphics
system below NVN2 is not booted).

## Question

The game plays its movies with its own player (`movie::VideoDecoder` and the rest of `main`'s movie library): the
SDK's `nn::movie::MediaExtractor` demuxes the WebM file, and each video packet goes to `nn::codec`'s video decoder
API (`InitializeVp9Decoder`, `Submit…InputBuffer`, `Acquire…OutputBuffer`, `ReadDecoderOutputImageNv12`, decoder
image pools, `nn::gs::NativeSyncHandle`s). On the console every one of those calls is a request to the hardware
decoder's service, reached through `nn::codec::video`'s shim over the graphics service's session
(`nn::gsv::GetUserSession()`); the decoded pictures land in images the graphics service allocates in the hardware's
layout. The graphics service is never booted here (0007), so the first call, `nn::codec::video::Initialize`, read a
null session (the phase 5a2 stop, `docs/dev/game/boot.md#the-stop`). Where does the PC answer, and with what decoder?

## Options weighed

1. **The graphics service's video IPC, below `nn::codec`.** Boot a GraphicsSupervisor session and answer its
   decoder and image commands (the SDK's shim uses gsv commands 927, 928, 977 and 1007 for the pools alone). It is
   the lowest boundary, but it needs the part of the graphics system 0007 chose not to build (native memory, native
   images in the hardware's layout, the supervisor session), and none of the references documents those commands:
   each layout would be guessed.
2. **Replace the game's movie player** (`movie::VideoDecoder`, `main`). Game code, not SDK: it hides what the game
   does with the pictures, and the player's own logic (timing, looping, audio sync) would have to be rewritten.
3. **`nn::codec`'s video API by name, in the SDK-override registry, with a host decoder behind a seam.** The
   overrides keep the SDK's own layout of the decoder and pool types, so the API's plain-data functions run as
   they are, lifted (`Acquire…OutputBuffer`, `Get…SubmissionReadyEvent`, `MakeDecodeImagePreference`,
   `GetDecoderImagePoolNativeImageHandle`, `CalculateVp9DecoderWorkBuffer`); the demuxer and the game's player run
   lifted. The decoder's sync handles are waited on through `nn::gs::TryWaitNativeSync` and `nn::syncpt::sdk`'s
   sync point events, whose library table the graphics initialization sets up (overridden by 0007): those are
   overridden too. nxnative takes this boundary for Switch 2 games (facts: its "The Switch 2's decoder API").

## Choice

Option 3. The area is `runtime/video/` (one file per part: the client overrides `ov_codec.c`, `ov_pool.c`,
`ov_syncpt.c`; the decoder service `decoder.c`; the image pools `image_pool.c`; the sync handles `native_sync.c`;
the host decoders behind the `VideoDecoder` seam, `vdec_vpx.c` and the scripted `vdec_script.c`). It registers its
tables itself (`video_register`, as `adsp_register` does), sits beside `sdk` and `audio` in the layers, and reaches
the graphics front end only through a hook the composition root sets (`vpool_set_write_hook`).

Which decoder follows from the files, measured, not from the imports (the game imports H.264, VP8, VP9 and AV1
decoders): `tools/survey/movies.py` read every `.webm` in the archive `42` (`docs/dev/game/movies.md`).

| Container | Video | Profile, depth, range | Colour (VP9 header) | Sizes | Audio | Files |
|---|---|---|---|---|---|---|
| WebM | VP9 | 0, 8-bit, limited | BT.709: 138; not declared: 26 | 2560x1440 (8), 1066x600 (73), 960x540 (48), 902x506 (20), 950x534 (4), 952x537 (3), 796x440 (8) | Vorbis 48 kHz stereo: 5 (`title/titlemovie*`, `opening/op2`, `ending/end2`, `adventure/ship`); none: 159 | 164 |

So the host decoder is libvpx (1.17.0, BSD-3-Clause, built from its pinned release source with the project's clang
for both CPU variants: `tools/build/deps.py`). dav1d is not built: no file is AV1. VP8, H.264 and AV1 stay without a
decoder: each of their 27 `nn::codec` entry points is an override that stops the run naming itself (a trap), so a
patch or add-on that brings such a movie fails loudly at its first call instead of playing black. The Vorbis sound is
not `nn::codec`'s either way: the movie library has its own decoder in `main` (`movie::detail::VorbisAudioDecoder`,
lifted), and its output would go through the audio renderer (0008). Measured since: the title movie's sound is a
stream of its own (`song_movie_mtop_finalmix.dspadpcm.bfstm`), and that Vorbis decoder was not entered; the other
four movies with Vorbis were not reached (`docs/dev/game/movies.md#what-the-game-does`).

The service, as the host keeps it (`docs/dev/reference/movies.md`): one decoder thread per decoder, holding no
virtual core; libvpx with 4 threads (2 on a CPU with fewer than 8) and row multithreading; packets queue and are
refused with `nn::codec` 3603 while 12 packets and pictures wait; the submission-ready event is signalled while fewer
than 4 wait; pictures go into the buffers the game gives back, in the order it gives them; each buffer's sync handle
is the host's own 16 bytes. Those numbers are nxnative's host choices (facts), not the console's: the console's
queue depth was not measured (an assumption).

## Measured

The libvpx build decodes the first 600 frames of the title movie (`movie/title/titlemovie.webm`, 2560x1440 60 fps)
to the same I420 planes as FFmpeg (per-frame checksums equal, both variants), at 2.88 ms a frame on average with 4
threads on the i9-11900K (`avx2`). In the game (2026-12-07, null graphics, no window): the player opens one VP9
decoder (2560x1440, the work-buffer form, output format 3 = NV12) with three image pools of one image each, and
plays the 118.35 s title movie whole: 7,101 packets, 7,101 pictures, no refusal, 3.04 ms of decode a packet on
average and 19.3 ms at most (another run: 3.14 and 23.4 ms; `docs/dev/game/movies.md`).

On the route to the main menu (2026-12-07 06:18:24, 120 s, `docs/dev/game/boot.md#phase-5a3-to-the-main-menu`): the
title movie is `titlemovie_en.webm` (the console's language Portuguese), 1,037 pictures until the route leaves it,
3.29 ms a packet, 18.87 ms the longest; the main menu's decoder 2 (960x540, `mm_story` then `mm_swing`) 4,036 pictures,
0.89 ms a packet, 8.41 ms the longest. The game reads every picture back as NV12 (5,071, never RGBA or native images)
into texture memory that lies inside an NVN memory pool, so the read reaches the graphics back end as a host write
(10,142, luma and chroma; `GfxBackend.host_write`). 0 refusals, 0 decode failures, 7,159 frames presented in the
120 s.

## Revisit when

- a movie arrives that is not VP9 (an update or add-on): its codec's trap names the call; then that codec's decoder
  joins the seam (dav1d for AV1);
- the game takes the pictures as native images (`nvnTextureInitializeFromNativeImage`) instead of reading them back:
  the decoder's own pools then become textures (not reached; the read-back already lands in NVN pool memory and
  reaches the back end through `GfxBackend.host_write`);
- the console's own answers are measured (the pool sizes, the queue depth, the meaning of `Submit`'s 64-bit output):
  the host's become those;
- decoding 1440p VP9 on the CPU is too slow on a supported PC (the minimum CPU decodes it in budget? not measured).
