# Movies, the archive's members and shaders: what phase 5a3 read

What was read for phase 5a3 (the movie decoders, the archive `42`'s containers, the static shader count), with source,
commit and licence. Code taken is listed in `THIRD_PARTY_NOTICES.md`: libvpx (linked, built from its release source);
nothing was copied from the three projects below in this phase. Every file of `runtime/video/` was written for this
project.

## nxnative (`<home>\MarioKart8DeluxeRecomp\refs\nxnative`; facts only, no code)

Read first, as the brief asks.

- `docs/reference/movies.md`, "The Switch 2's decoder API":
  - "`nn::codec` video decoders taken over": the Switch 2 SDK decodes video through `nn::codec` (H.264, AV1, VP8, VP9
    over a decoder service, image pools, NV12 / RGBA readback); the four decoder types share one layout with the event at
    +8; one image pool per output picture, registered under an index. Used for decision 0009's boundary and the
    client's layout (`docs/dev/reference/movies.md#the-client`), then checked in this game's `sdk` (20.5.17).
  - "The submission-ready event counted as packets": this game's player sends one packet per signal and ignores the
    submission's result; `Start` must signal; the event goes down at 4 waiting and packets are refused only at 12, what
    waits counted as queued packets, the one in decode and pictures without a buffer; 3603 is the movie library's retry.
    Taken as the decoder's rules (`movies.md#the-decoder`); the thresholds are marked as assumptions (host choices).
  - "`nn::codec` packets decoded inside the submission": decode on a thread of the decoder's own, so the player's
    thread is not held. Taken: `decoder.c`'s thread, which holds no virtual core.
  - "One libvpx setup for both decoder paths": 4 threads on 8 or more cores (2 below) and row multithreading; with
    fewer this game's 1440p title fell behind and its movie sound was chopped. Taken: `vdec_threads_for`.
  - "Registered decoder buffers signalled before a picture was decoded": `Register` has `Release`'s protocol (a new
    sync handle, the buffer queued to fill, the handle reached only once a picture is in it). Taken: generations from
    1, `vdec_give` for both.
  - "AV1 movies through SDK 22's decoder": a stream with no colour matrix is BT.601 below 720 lines, BT.709 from
    there. Taken for the RGBA path (`vpool_matrix`), marked as an assumption.
- `dm/games/0400D4201C6EA000/README.md` (this game): `42` holds 8,671 files listed only in the NRO, 164 WebM movies;
  "VP9 WebM with Vorbis, up to 2560x1440 at 60 fps"; the route "with no save, A from 25 s goes through the movie into
  the practice, and Plus twice leaves it for the main menu" (this project's route, `docs/dev/game/boot.md#routes`,
  measured the same: A, then Plus and A at the practice's question, then A); 35,045 shaders in its `shader_map.tsv`
  (26,096 from models, 5,331 `ssg_system`, 3,316 effects, 138 `shader/`, 124 layouts, 40 in the NRO's data).
- `docs/reference/shaders.md`, "One scrambled archive indexed by the NRO" and `dm/gfx/tools/cra.py` (read as facts,
  not ported): a NARC's members are packed by their first byte (`MMMM` chunks, `0x94` LZ4, `Z\0\0\0` zstd, `0x50` /
  `0x60` the game's own LZ, `0x70` / `0x80` stored, `0x00` to `0x30` zlib or deflate) as `nro0+0x1237c80` does, and the
  shaders are BNSH inside FSHA, VFXB and layouts. Written for this project in `tools/survey/cra.py` (`narc_members`,
  `unpack`, `camelot_lz`) from those descriptions and checked on the game's files; the stage records inside a BNSH
  ({control offset, code offset, code size, control size}) were found here, from the shaders a run dumped
  (`tools/survey/shader_census.py`).

## mkw-recomp (MIT, `<home>\MarioKart8DeluxeRecomp\refs\mkw-recomp` at 6de36c19)

- `runtime/sdk/ov/ov_codec.c` (read, not ported): Mario Kart World's player calls the same SDK video API, which mkw-recomp
  replaces by name with libvpx (VP9 only; another codec stops the run naming itself), `nn::syncpt`'s events included.
  Facts and ideas that agree with this project's: `Submit` only queues, a host thread per decoder runs libvpx (4
  threads) outside the lock (decoding inside `Submit` cut the movie's sound); 3603 is retried after the
  submission-ready event; a sync point event is a guest `SystemEvent` bound to a kernel event the decoder's thread
  signals. Where this project differs: mkw-recomp overrides `Acquire…OutputBuffer` and fills slots in the order they are
  acquired, with a sync handle `{decoder id, k}`; here the SDK's own FIFO and `Acquire` run lifted on the SDK's layout of
  the decoder type, buffers are filled in the order they are given (`Register`, `Release`), and the handle carries a
  generation per buffer (nxnative's fix for buffers signalled before their picture).
- Its CHANGELOG mentions Linux builds that need the system's libvpx; here the Linux build makes its own libvpx when
  nasm is present, else links the distribution's through `pkg-config` (`build.md#third-party-libraries`).

## Longshot (GPL-3, `build/reference/longshot` at 802ab11; ideas and facts only, no code)

- `host/nn_video.c`: answers `nn::codec`'s video decoders at the same API with FFmpeg's libavcodec (VP8, VP9) and a
  host AV1 decoder (dav1d or Media Foundation, `host/dav1d_av1.c`, `host/mf_av1.c`). Facts used: 3603 (`0x1c266f`) is
  the "input full" answer the movie library takes as "not now" and retries; without a limit the player submitted a
  whole movie at once and dropped pictures while doing it. Its own limit is 16 submissions (a host choice, like
  nxnative's 12). Its pool size is width x height x 4 a picture rounded to 4 KiB (its own choice; this project's is the
  picture's NV12 or RGBA size rounded to 4 KiB).
- Its notes say "the game's movies are AV1". Measured false for Mario Tennis Fever 1.1.1: all 164 movies are VP9
  (`tools/survey/movies.py`, `docs/dev/game/movies.md`); the note appears to be about another game the project serves
  (its comments name Mario Kart World's library). So dav1d is not built (decision 0009).

## libvpx (BSD-3-Clause with Google's patent grant; 1.17.0, sha256 in `THIRD_PARTY_NOTICES.md`)

- Built from its release tarball by `tools/build/deps.py` (VP9 decoder only, run-time CPU detection) and linked; its
  `vpx/vp8dx.h` and `vpx/vpx_decoder.h` API used as documented. Its output was compared with FFmpeg's on the title
  movie's first 600 frames (`video-decoder.md#what-we-do-the-same-and-where-we-differ`).
