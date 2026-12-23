# Audio sinks

## What it is

Where the console's audio output goes on the PC: the interface `AudioSink` (`runtime/audio/sink.h`) the ADSP writes
5 ms frames of interleaved 16-bit PCM to, and its three kinds: the null sink, the device sink and the capture
decorator. The ADSP paces itself on the frames a sink has played (`audio.md#the-adsp`), so the renderer's period
follows the sink's clock and never drifts from it.

## How it works

`AudioSinkOps`: `write(frames, n)` queues frames and returns how many it took (the ADSP counts the rest as dropped);
`played()` is the frames played since the open, monotonic; `close`. One sink is open at a time, chosen at the first
frame from the options (`audio`, `audio-output`, `audio-capture`).

### Null

`sink_null.c`. No device: the host's monotonic clock "plays" 48 frames a millisecond. When the writer falls behind,
the clock waits for it (as a device that ran dry starts again from silence), so `played` never passes `written`.
Chosen by `--audio null`, and while no device opens (the reason is said once and the game runs on).

### Device

`sink_device.c` over the platform's audio (`platform.h`): the default output device, shared mode, 16-bit PCM at
48 kHz with the layout's channel count (front left, front right, then for 6 channels centre, LFE, back left, back
right).

- Windows: WASAPI (`plat_win32_audio.c`), `IAudioClient` in shared mode with automatic PCM conversion, a 100 ms
  buffer; played frames are those written minus the padding still queued. `plat_audio_device_channels` reads the
  device's mix format. The audio engine takes the buffer a pass at a time (`GetDevicePeriod`'s default: 10 ms, 480
  frames, on the development PC's 8-channel output), so the padding falls in steps of a pass, and a queue of 20 ms ran
  dry 26 times in the game's first 1.3 s (measured 2026-12-07). The sink therefore asks for two passes queued
  (`AudioSink.queue`); the ADSP keeps the larger of that and its own 3 frames before rendering the next frame (25 ms
  ahead with a 10 ms pass): 1 underrun in 1.4 s, at the start (three runs). (Phase 5a3.) 30 s through the title
  movie, whose sound plays from about 1.7 s (2026-12-07 06:48:29, `avx2`): 6 channels (`auto`, the device has 8),
  5,946 frames rendered, 1 underrun, the one at the start (0.30 s, before frame 1), 0 frames dropped, ADSP 0.031 ms a
  frame (1.6 ms the longest).
- Linux: PulseAudio's simple API, loaded at run time with `dlopen` (PipeWire serves it too), so the runtime needs no
  audio library to build or start; played frames are those written minus the latency the server reports. The
  stream asks (`plat_audio_queue`) to start playing with 10 ms queued, for a target of 30 ms and for requests of
  5 ms. The start has to be said: PulseAudio's own choice is about the whole target, and with 40 ms asked and only 20 ms kept
  queued by the ADSP the stream could wait for its start forever. The ADSP is told a period of 10 ms, so it keeps 20 ms
  queued ahead of the next frame (25 ms with it), one server period and a block with room to spare, and the target has
  room for all of it, so a write does not block. The device's channel count is not asked (`auto` gives stereo).

### A device that goes away

`sink_follow.c` wraps the device sink. The ADSP waits for the frames the sink has played, so a device that vanished took
the game's audio clock with it: writes fail, "played" equals "written", the renderer runs with nothing to wait for, and
the sound stayed off until the game was started again. Now:

| What happens | What the sink does |
|---|---|
| The device refuses a frame (unplugged: WASAPI's `DEVICE_INVALIDATED`, a PulseAudio write error) | The null sink's clock from that frame on |
| Frames are queued and none is played for a second | The same: the device is given up |
| No device, now or at the start | The default device is tried every 2 s, on a thread of its own |
| Another device becomes Windows' default (looked at every 2 s) | It is opened, and takes over when it is ready |

Frames the old device had queued count as played, so the count never goes back. The channel count stays the one chosen
at the start: Windows converts it. On Linux the sound server moves a stream to the new default by itself. dkb-pc-recomp
also reopens a frozen output; that was the idea, the code is ours.

### Capture

`sink_capture.c`. Wraps another sink and also writes the first `audio-capture` seconds to
`<capture-dir>/<run>.wav` (RIFF, PCM 16-bit, the sink's rate and channels); the header gets its final length when the
sink closes at exit. For checking the game's mix without listening.

## What the console does

The ADSP sends `MainAudioOut` to the console's output (HDMI, the speakers or headphones) through the audio driver,
whose DMA clock paces the frames.

## What we do the same and where we differ

- Same: one 5 ms frame at a time, paced by the output's clock; 20 ms queued ahead, or more when the PC's audio
  engine takes its buffer in larger steps (25 ms with WASAPI's 10 ms pass).
- Different: the PC's mixer may resample or remix the stream (shared mode); the output's latency is the PC's.

## Options

`audio`, `audio-output`, `audio-capture`, `capture-dir`: `audio.md#options` and `gfx-backend.md`.

## How to test it

`audio-null-sink`, `audio-follow-sink` (a made-up device unplugged, replaced, frozen and plugged in), `audio-pulse-queue`
(what is asked of PulseAudio against what the ADSP keeps queued) and `audio-wav`
(`runtime/tests/test_audio.c`). The device back ends are checked by running the game
with `--audio device` and reading the log line `audio: device sink, 48000 Hz, N channels`.

## Known problems

- Following the device was tested with a made-up device only: no real one was unplugged, and Linux was not tried.
- Not verified by ear: the WASAPI back end has run 30 s of the title movie with its sound (phase 5a3, 1 underrun at
  the start), but nobody listened; the WAV capture of the same stretch has sound (from 1.44 s into the file, peak
  -13.5 dBFS, `audio.md`). The PulseAudio back end was built for Linux and never opened on a machine with a
  sound server (`audio.md#known-problems`). A device that refuses 16-bit PCM in shared mode falls back to the null
  sink.
- An underrun is counted when the device's buffer is empty as the next frame arrives. With WASAPI the engine may
  still hold the frames it took on its last pass, so a counted underrun is not always an audible gap; the one at the
  start (the engine takes the first frame before the second is written) is counted in every run.
- Linux: the 10 ms period is what is asked for. The simple API does not say what the server gave, so a device with a
  longer one (a Bluetooth headset) may still run dry.
- Linux reports no device channel count, so `auto` is stereo there.

## Code files

`runtime/audio/sink.h`, `sink_null.c` (also `sink_close`), `sink_device.c`, `sink_follow.c`,
`sink_capture.c`;
`runtime/platform/win32/plat_win32_audio.c`, `runtime/platform/linux/plat_linux_audio.c`.
