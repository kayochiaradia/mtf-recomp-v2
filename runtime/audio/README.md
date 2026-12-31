# runtime/audio

(Phase 5a2.) The audio hardware below the SDK's own renderer server (`docs/decisions/0008-audio-boundary.md`): the
ADSP, the speaker layout and the audio sinks. The server itself is the SDK's code, served by
`runtime/sdk/services/aud.c` and `aud_server.c`. References: `docs/dev/reference/audio.md`,
`docs/dev/reference/audio-sink.md`.

Layer: beside `sdk` (`ARCHITECTURE.md` section 3); the composition root registers the ADSP's overrides and reports it.

| File | Contents |
|---|---|
| `adsp.c/.h` | The ADSP: the `nn::audio::dsp` overrides; each frame's command lists through the SDK's own processor, `DeviceSink` to the sink, pacing on the sink's clock; the exit report; self-test hooks |
| `layout.c/.h` | The speaker layout (`auto`, `stereo`, `5.1`, `mono`) and the channel conversion (6 to 2 with ITU coefficients) |
| `volume.c/.h` | The player's volume and the silence in the background, on the samples that leave for the sink |
| `sound_group.c/.h`, `sound_groups_table.h` | The volume of the game's sounds by group (music, ball and racket...), called where the game works out each sound's volume; the table is written by `tools/survey/sound_groups.py` |
| `sound_start.c/.h` | When one of the game's sounds starts, for who asks (`docs/dev/reference/audio.md#when-a-sound-starts`) |
| `pad_sounds.c/.h` | The game's hit sounds, decoded from the player's sound archive into memory for the controller's speaker |
| `sink.h` | `AudioSink`, the Audio output seam (`ARCHITECTURE.md` section 4) |
| `sink_null.c` | No device: the host clock plays the frames (and `sink_close`) |
| `sink_device.c` | The default output device through `platform.h` (WASAPI, PulseAudio) |
| `sink_follow.c` | Keeps the sound on the default device while the game runs: unplugged, frozen, replaced, plugged in |
| `sink_capture.c` | Writes the first N seconds to a WAV file, wrapping another sink |
