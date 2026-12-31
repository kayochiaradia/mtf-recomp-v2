# The game's movies

What Mario Tennis Fever 1.1.1 plays and how it asks for it. The runtime's side is
`docs/dev/reference/movies.md`; the choice of boundary and decoder is decision 0009.

## The movies

`tools/survey/movies.py` read every `.webm` in the archive `42` (its EBML header, tracks and the VP9 header of the first
frame; `build/survey/movies.tsv`): 164 files, 2,298 MiB, all WebM with VP9 profile 0, 8-bit 4:2:0, limited range. No
other video container or codec is in the game.

| Folder | Files | Size | Frame rate | Colour (VP9 header) | Seconds in all | Sound |
|---|---|---|---|---|---|---|
| `title` (`titlemovie.webm`, `titlemovie_en.webm`) | 2 | 2560x1440 | 60 | not declared | 236.7 | Vorbis 48 kHz stereo |
| `opening` | 2 | 2560x1440 | 60 | not declared | 267.1 | Vorbis in `op2.webm` |
| `ending` | 2 | 2560x1440 | 60 | not declared | 36.8 | Vorbis in `end2.webm` |
| `adventure` | 2 | 2560x1440 | 60 and 30 | not declared | 74.9 | Vorbis in `ship.webm` |
| `court_select` | 73 | 1066x600 | 59.94, 60, 25 | BT.709: 62; not declared: 11 | 754.4 | none |
| `mainmenu` (`mm_*.webm`) | 10 | 960x540 | 60, 59.986 | BT.709: 6; not declared: 4 | 115.7 | none |
| `menu_racket` | 32 | 960x540 | 60, 59.94 | BT.709: 31; not declared: 1 | 248.6 | none |
| `swing_racket` | 6 | 960x540 | 60, 59.94 | BT.709 | 35.1 | none |
| `how_to` | 8 | 796x440 | 60 | BT.709 | 146.1 | none |
| `special_battle` | 12 | 902x506 | 60, 59.94 | BT.709: 10; not declared: 2 | 173.8 | none |
| `special_challenge` | 8 | 902x506 | 60, 59.94 | BT.709 | 113.3 | none |
| `special_top` | 3 | 952x537 | 60, 59.94 | BT.709 | 47.6 | none |
| `rule_select` | 4 | 950x534 | 60 | BT.709 | 29.0 | none |

The game imports the decoders of four codecs (VP8, VP9, H.264, AV1: 36 entry points); only VP9 is used by a file.

## The SDK protocol

The game's SDK is 20.5.17 (`Ounce`). Its `nn::codec` client, read in `sdk` (2026-12-07), keeps a 0x260-byte decoder
type whose fields the overrides keep (`docs/dev/reference/movies.md#the-client`); every call except
`Acquire…OutputBuffer` and `Get…SubmissionReadyEvent` is a request to the decoder service through
`nn::codec::video`'s shim, which opens it through the graphics service's session (`nn::gsv::GetUserSession()`); the
pools' calls are gsv commands 1007 (the buffer's size), 927 (the images), 977 (an NV12 read) and 928 (free). With no
graphics service (decision 0007), `nn::codec::video::Initialize` read a null session: the phase 5a2 stop
(`boot.md#the-stop`). `nn::syncpt::sdk` dispatches through a table the graphics initialization sets up, null here for
the same reason.

The game's movie library (in `main`, `NintendoSDK_movie`'s player) calls, per movie:

1. `nn::codec::video::Initialize`, then `InitializeVp9Decoder` in its work-buffer form (the work size from the lifted
   `CalculateVp9DecoderWorkBuffer`), the movie's size, argument 60, input format 3, output format 3 (NV12);
2. three image pools of one image each (`MakeDecodeImagePreference`, `CalculateDecoderImagePoolBuffer`,
   `InitializeDecoderImagePool`), and `RegisterVp9DecoderBuffer` for indices 0 to 2, one pool each;
3. `CreateSyncPointEvent` and its `MultiWait` holder; `StartVp9Decoder`;
4. per packet: waits on the submission-ready event, then `SubmitVp9DecoderInputBuffer` (the library does not
   send a refused packet, 3603, again: measured, `docs/dev/reference/movies.md#the-input-queue`; after a jump in
   the stream it sends up to 16 packets without waiting for the event);
5. per frame shown: `AcquireVp9DecoderOutputBuffer` (lifted), `GetVp9DecoderOutputBufferProperties`, a sync point event
   armed on the buffer's handle (`Cancel`, `Request`, `WaitAny`) or `TryWaitNativeSync`, `ReadDecoderOutputImageNv12`
   of the whole picture, then `ReleaseVp9DecoderOutputBuffer` with a sync handle that is already reached (the override
   stops the run on any other; it never did);
6. at the end, `StopVp9Decoder`, `FinalizeVp9Decoder`, `FinalizeDecoderImagePool` and `DestroySyncPointEvent`.

## What the game does

Measured in a run to the main menu (2026-12-07, avx2, null graphics, `trace-ipc` for the files read, named with
`tools/survey/cra.py reads`):

- The title movie is `movie/title/titlemovie_en.webm`, not `titlemovie.webm`. The console's language was Portuguese
  (Brazil) (`language` auto, from the PC), and the game read the message files of `msg/i18n_us_po`. The movie is read
  from 1.62 s (1,023 reads by the time the route leaves it at 20 s) and decoded at 2560x1440 by decoder 1 from
  1.626 s.
- Its sound is not the WebM's Vorbis track: `snd/stream/song_movie_mtop_finalmix.dspadpcm.bfstm` is read from 1.67 s
  and played through the audio renderer, and the movie library's Vorbis decoder (`movie::detail::VorbisAudioDecoder`,
  whose virtual functions are `main+0x7f998` to `+0x8024c`, found from its type information) entered none of its
  functions in 15 s of the movie (`--fnprof`). The other three movies with Vorbis (`op2`, `end2`, `ship`) were not
  reached; nxnative reports the opening's sound fed from the movie (`docs/research/nxnative-movies-and-cra.md`).
- The game reads each picture whole into its own memory with `ReadDecoderOutputImageNv12` (luma pitch 2560, 0x384000
  bytes; chroma 0x1c2000 bytes), and that memory is texture memory inside an NVN memory pool ("the host wrote 0x384000
  bytes at 0x13e69da000, inside a memory pool"). It never uses `ReadDecoderOutputImageRgba` or the native images.
- Leaving the title (A at 20 s) stops and finalizes decoder 1 (1,037 pictures).
- The main menu (`layout/nxt/rm_main.narc`) first loads a still of each of its ten movies
  (`texture/nxt/movie_first/mainmenu/mm_*.ntex`), then plays the selected entry's movie at 960x540 with decoder 2:
  `mm_story.webm` from 52.9 s in that run, then `mm_swing.webm` from 70.3 s, on the same decoder 2 (no new decoder
  was made).

## How to reproduce

```
build/bin/avx2/mtf-recomp.exe --seconds 120 --audio null --save-dir build/save-route --trace-ipc 1 \
    --pad-script docs/dev/game/routes/main-menu-new-save.txt          (empty build/save-route first)
uv run python tools/survey/cra.py reads build/logs/<run>.log
uv run python tools/survey/movies.py
```

## Known problems

- The opening, ending and Adventure movies (the ones with sound) were not reached; whether their Vorbis track is
  decoded by the movie library is not measured here.
- `titlemovie.webm` was not played. Read in the code (2026-12-30, `NRO+0x1233E00` and `0xBE9B90`): the game plays it in
  Japanese, Simplified and Traditional Chinese and Korean, and `titlemovie_en.webm` in every other language.
