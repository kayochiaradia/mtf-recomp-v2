# What the game asks of audio

Mario Tennis Fever 1.1.1's audio, as the runtime measured it (`--timeout 60 --audio null --audio-capture 10`, `avx2`
build, 2026-12-07, Intel Core i9-11900K, Windows 11 Pro 26200; the log's `aud:`, `audio:` and `audio server:` lines).
The run ends at 1.63 s at the movie decoder (`boot.md#the-stop`), so this is the boot's audio only.

## The renderer the game opens

Sizes first: `GetWorkBufferSize` three times with the same parameter, then one `OpenAudioRenderer` with it
(`AudioRendererParameterInternal`, 13 words; the names are the SDK's fields as the server reads them):

| Field | Value |
|---|---|
| sample rate | 48000 |
| sample count (a frame) | 240 (5 ms) |
| mix buffers | 30 |
| sub mixes | 1 |
| voices | 96 |
| sinks | 2 |
| effects | 14 |
| performance frames | 0 |
| voice drop | 1 (on) |
| splitters, splitter destinations | 0, 0 |
| words 11, 12 | 0, `0x3f764552` |

Word 12 reads as the revision magic `REV?` with `?` = 0x3f (assumption: revision 15, the renderer revision of this SDK;
the server's revision check would verify it). The work buffer is 0x6f000 bytes, lent with `svcCreateTransferMemory`
permission None and mapped by the server in the stack region; the renderer's event comes back through
`QuerySystemEvent`.

## What it sends

- `RequestUpdate` about every 5 ms from its audio thread (273 in the first 1.4 s): the renderer is driven by the
  server's render thread, not by the game (no `ExecuteAudioRendererRendering`).
- `Start` once, after two updates.
- The first `DeviceSink`: to `MainAudioOut`, 6 inputs, mix buffers 24 25 28 29 26 27 (in the sink's channel order:
  front left, front right, centre, LFE, back left, back right, as the input order is the channel order). No
  `DownMix6chTo2ch` command in the frames reached: the game's sink is not set to downmix.
- `IAudioDevice`: `GetAudioDeviceServiceWithRevisionInfo` three times, `SetAudioDeviceOutputVolumeAutoTuneEnabled`
  twice, `ListAudioOutputDeviceName` once. No `GetActiveChannelCount` (the 5.1 question) and no
  `SetDownMixParameter` in the run.

## Channels

The game mixes 6 channels and sends all six to `MainAudioOut` whatever the output is; the console's output stage
downmixes for a stereo TV. On the PC that is the speaker layout (`../reference/audio.md#speaker-layout`). Measured at
5.1 over 185 s of the title, the menus and a tournament match (2026-12-31, `../reference/audio.md#speaker-layout`): the
front pair carries nearly everything, the back pair starts with the match, 18 dB lower over the run, and the centre and
the LFE are digital zero. Whether
the game changes its mix after asking the channel count (later than the boot) is not measured.

## What it sounds like

Phase 5a2: the capture of the first 1.9 s (91,200 frames, stereo, 16-bit, 48 kHz) had peak 0 and RMS 0 on both
channels: the game plays no sound before the movie, which stopped that run.

Phase 5a3 (the route's run, 2026-12-07 06:18:24, `--audio null --audio-capture 10`): the first 10 s, 480,000 frames,
stereo, 16-bit, 48 kHz (`build/captures/boot-20261207-061824-avx2-23516.wav`, 1,920,044 bytes). Silent until 1.44 s
into the file, then the title movie's music (`song_movie_mtop_finalmix.dspadpcm.bfstm`, `movies.md#what-the-game-does`):
peak -13.51 dBFS left, -13.74 dBFS right; RMS -32.25 and -32.11 dBFS over the 10 s. Not verified by ear.

## The sounds of a hit

**Read** in `snd/-oco-.bfsar` (2026-12-30): the archive holds 7,532 sounds over 53 sound players. Player 6 has the
ordinary hits (29 sounds), 7 the bounces, 9 the court's effects, among them the Fever Rackets' own hits (26). Each hit
is one mono DSP-ADPCM wave of 0.4 to 3.6 s inside the archive, not a stream. Which number plays for which shot was not
measured (`MTF_DIAG_SOUND_STARTS`, `../reference/audio.md#when-a-sound-starts`).

## Timing

380 frames rendered in 1.9 s of run (the run's exit report continues them), 0 underruns, 0 frames dropped; ADSP host
time 0.032 ms a frame on average, 0.146 ms at most; a second run (04:37:22): 381 frames, 0 underruns, 0.029 ms
(0.136 at most). The server's render thread is paced by the sink's clock.

With `--audio device` (the development PC's default output, 8 channels, so 5.1 with `auto`; three runs of 2026-12-07):
about 276 frames in 1.4 s, 1 underrun at the start (`../reference/audio-sink.md#device`), 0 dropped, 0.024 ms a
frame. Before the sink asked for two of WASAPI's 10 ms passes, the same run counted 26 underruns. Phase 5a3, 30 s
through the title movie with its music (06:48:29): 5,946 frames, 1 underrun (the one at the start), 0 dropped, 0.031
ms a frame, 1.6 ms the longest. The route's 120 s with `--audio null`: 23,948 frames, 0 underruns, 0.034 ms a frame.

## How this was measured

`--audio-capture 10` writes `build/captures/<run>.wav`; the parameter, the first `DeviceSink` and the first
`DownMix6chTo2ch` (none) are logged by `aud.c` and `adsp.c`; the counts are the IPC report at exit.

## Known problems

- The game's sound is reached (the title movie's music) but nobody has listened to it, through WASAPI or the WAV.
- `GetActiveChannelCount` and a downmix setting are not asked in the boot: the channel behaviour after the title is
  not measured.
