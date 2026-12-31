# Audio: the renderer, its server and the ADSP

## What it is

How the game's sound reaches the PC (decision `docs/decisions/0008-audio-boundary.md`): `aud:u` and the interfaces
it hands out, answered by the SDK's own renderer server running lifted on a thread of the system process; the
`auddmg:u` service that server asks; the ADSP, replaced at `nn::audio::dsp`, which runs each frame's command lists and
writes the `DeviceSink` output to a host audio sink (`audio-sink.md`); the speaker layout the player picks.

## How it works

### aud:u

`runtime/sdk/services/aud.c`. `aud:u` answers `nn::audio::IUserClientSession`; its command 2,
`GetAudioRendererManager`, hands out the SDK's own server manager (`nn::audio::CreateAudioRendererManagerByDfc`, made
once on the server thread). Every command of `IAudioRendererManager`, `IAudioRenderer` and `IAudioDevice` is a line
`X(id, name, vtable slot, interface of a new object, step after the call, arguments)`; the handler builds the server
method's arguments from the CMIF request, calls the method on the server thread and writes the outputs back.

### The commands

The command ids are those this SDK's client proxies send (read from `CreateUserClientSessionByHipc`'s proxies); the
argument lists are the server methods' (their mangled names in the SDK). The argument kinds: a struct passed by
reference (the request's raw bytes copied to guest memory), a raw u64, u32, u8 or float (the float goes in `s0`), an
input or output buffer (`{address, size}`), a copied handle, an `Out<T>` appended to the reply's raw data, an
`Out<SharedPointer<I>>` (a new interface for the client) and an `Out<NativeHandle>` (a handle copied to the client).
The server's Result goes back unchanged.

- `IAudioRendererManager`: 0 `OpenAudioRenderer`, 1 `GetWorkBufferSize`, 2 `GetAudioDeviceService`, 4
  `GetAudioDeviceServiceWithRevisionInfo`.
- `IAudioRenderer`: 0 to 13, `GetSampleRate` to `GetVoiceDropParameter`.
- `IAudioDevice`: 0 to 8 and 10 to 20 (`ListAudioDeviceName` to `IsAudioDeviceOutputVolumeAutoTuneEnabled`).

A command outside these tables is exit 79 naming it (`services.md#messages`).

### The server

`runtime/sdk/services/aud_server.c`. One thread of the system process (`threads.md#the-system-process`) at kernel
priority 21, the one the server code gives its own rendering thread, runs every server call; `aud.c`'s handlers queue
a call and wait for it (one at a time). Before any server code runs, the thread gets the `nn::os` thread object every
SDK thread has (`SetupThreadObjectUnsafe`, the SDK's own), because the server's critical sections read the thread's
handle from it. The server's own threads (the render manager's) are created by the server code through the SDK's
`nn::os`, in the system process as well.

### What the SDK's server leaves out

The SDK carries the server for its in-app CPU renderer, which its client drives itself; two things the audio module
does with a new renderer are missing from it (measured on 1.1.1), so `audsrv_renderer_opened` does them after
`OpenAudioRenderer` returns:

- **An inter-process system event.** The SDK makes the renderer's event in-process (static init at `sdk+0x20fc00`:
  `CreateSystemEvent` with `interprocess` false, auto clear), so it has no kernel handle for `QuerySystemEvent` to
  copy. The host destroys it and makes it again inter-process, same clear mode, before the game asks.
- **Joining the render manager.** `AudioRenderSystemManager::Add` (`sdk+0x20e9c0`) has no caller in the SDK; without
  it the manager's thread (which renders every started renderer each 5 ms frame and signals its event) never renders
  the game's renderer. The host calls it, and sets the byte the server's close and error paths read to know it was
  added (`AudioRendererImpl + 0x49`, read at `sdk+0x20f9e8` and `sdk+0x20f03c`). Ryujinx adds a renderer to its manager
  at open too (behaviour only).

### auddmg:u

`runtime/sdk/services/auddmg.c`. The server's `OpenAudioRenderer` (`sdk+0x20f15c`) opens an `IUserSession` through
`IUserSessionManager` command 0 (its name is not in the SDK; in: u32 2, the applet resource user id, a u64 0 and the
client's process id) and asks `IsVirtualDeviceAvailable` (command 200: the device name in an input buffer, a u32
functionality) for `MainAudioOut` with functionality 1. That answer is "available" (Result 0): the PC has an output.
Any other device or functionality is a fatal error naming it: the console's answer for them is not established.

### The ADSP

`runtime/audio/adsp.c`. The SDK's `nn::audio::dsp` functions are empty; the host's replace them by name:

- `SendCommandBuffer(session, list, size, ...)` keeps the session's command list for the next frame;
- `Signal` runs each pending list: every command but `DeviceSink` through the SDK's own `CommandListProcessor`
  (`DispatchCommand`, lifted), then the frame's `DeviceSink` output, converted to the player's layout, goes to the
  sink; a frame with no `DeviceSink` sends silence so the output keeps its pace;
- `Wait` returns when the sink has played all but 3 frames of what was written (20 ms queued at most), or all but
  the sink's own need when it is larger (`audio-sink.md#device`: two passes of the PC's audio engine), which paces
  the server's render thread on the sink's clock (the device's, or the host clock for the null sink);
- `GetRemainCommandCount` is 0 (every command runs: the console's time budget is not modelled);
  `GetRenderingStartTick(session)` is the tick the session's last list started at.

A `DeviceSink` names its device; one to another device than `MainAudioOut` is logged once and not played. A list
whose rate is not 48000 or whose sample count is not 240 stops the run (the only form measured). Mix buffers are
int32; the sink takes int16 with clamping.

### Speaker layout

`runtime/audio/layout.c`. The option `audio-output` picks the output's channels: `auto` (the device's: 6 when it has
at least 6, else 2), `stereo`, `5.1` or `mono`. The game's `DeviceSink` sends what its renderer mixes (6 inputs here);
the conversion to the output is:

- 6 to 2: `L = FL + (C + BL) * 0.7071`, `R = FR + (C + BR) * 0.7071`, the LFE dropped (the ITU-R BS.775 coefficients;
  assumption: the console's own downmix coefficients are not measured);
  In this game the LFE and the centre carry nothing: digital zero over 185 s of the title, the menus and a
  tournament match (185 s at 5.1, 2026-12-31, `--audio null --audio-output 5.1 --audio-capture 185`, a tournament route
  with A every few seconds, Windows 11, tree on 3771e51); the back pair's RMS was 18 dB under the front's. So only the back pair's weight is a guess;
- 2 to 1: the average; 2 to 6: the front pair, the rest silent; equal counts: as they are.

`auto` believes the channel count Windows gives. A device set up as 5.1 or 7.1 with two real speakers then loses the back
pair (the crowd, the court's echo); `stereo` folds it in. Which default is right is a choice made by ear, not made yet:
the setting is the player's way out.

The console's `GetActiveChannelCount` answer is the server's (it asks its own state); the game has not asked it in
the measured run.

### Volume

`volume` (0 to 100) and `background-mute` act on the 16-bit samples between the speaker layout and the sink
(`runtime/audio/volume.c`), so the game's mix is untouched. The gain is the square of
the setting, closer to how loudness is heard. It moves linearly over one 5 ms frame, so neither the slider nor a change
of window clicks. At 100 the samples pass bit for bit. With `background-mute` on, the gain is 0 while the game's window is
open without the keyboard focus; the renderer and its pacing go on. A WAV capture records what the device gets.

### Sound groups

The game's sounds belong to six groups with a volume each: music, ball and racket, effects, voices, umpire (with the
talking flower) and crowd. `only-ball-sounds` silences every group but the ball's.

The game plays sounds with `nn::atk`, linked into the NRO. Its sound archive (`snd/-oco-.bfsar`, 7,532 sounds) gives
each sound a number and a sound player: 53 of them, among them music, umpire, ball, ball bounce, feet and one for each
character. `NRO+0x306E0` works out the volume of each playing sound in every pass of the
game's sound, one a step: its own volume, times its
player's, times its fades. The generator rewrites that function's load of the player's volume
(`recomp/versions.py` `SOUND_GAIN_SITES`) to multiply it by the group's gain (`sound_group_gain_bits`,
`runtime/audio/sound_group.c`). So a change reaches sounds that are already playing, and what the game does to its own
volumes still works.

Number to group is `runtime/audio/sound_groups_table.h`, runs of numbers written by `tools/survey/sound_groups.py` from
the player's copy: the sound player decides, with these exceptions by name:

- applause, cheers and boos are the crowd's although most use the menus' player;
- the fever rackets' own hits count as the racket's;
- the movies' soundtracks are effects, not music: each holds the whole sound of its scene;
- four character voices that use the music's player are voices.

The game's console version has no such setting; at 100 with `only-ball-sounds` off the load gives the game's own bits.
Measured on the captured mix of the tutorial (2026-12-22, two runs of 80 s with the same buttons): with
`only-ball-sounds` the mix is silent until the first serve and between rallies, and sounds at the hits and bounces;
without it, music plays throughout.

`uv run python tools/survey/sound_groups.py --check` compares the table with the archive.

### When a sound starts

The same load tells when a sound starts: the generated code also hands over the game's object of the playing sound and
its serial, a count the game gives each sound as it starts (`NRO+0x2EEE0` writes it at +0x11C, one more each time). An
object with another serial than when it was last seen is a new start (`runtime/audio/sound_start.c`). A sound that plays
is seen once a step, and the same object can play the same number again on the next one, so neither a gap in time nor
the number would tell. It compares nothing unless someone asked for the starts
([the hits on the controller's speaker](input.md#hits-on-the-controllers-speaker)) or `MTF_DIAG_SOUND_STARTS=<file>`
writes every one: the match's step, the time in ms, the number, the group. Its time column is
`MTF_DIAG_MATCH_EVENTS`'s, so the two files can be laid side by side.

### Sounds by the step

The game's own sound code (NRO) counts in passes, and a pass is one a step: a job of the step runs `NRO+0x124FEE0`
(`0x11FC230` jumps to it). It counts there the delay of a sound asked for later, of a stop or of a volume, a sound's own
delay and all its fades (volume, start, stop, pause in and out), and the waits of its two queues of sounds. Above 60
steps a second they lasted 60/N of their time: at 120 a fade-out of a second took half of one.

The pass still runs on every step, so the sounds in the scene follow their places and a new one starts at once; only its
counts wait for a step that begins a game step (`recomp/versions.py` `STEP_SOUND_SITES`: the job's jump, the pass's
start, fifteen counts, eight of them the fades of a streamed track, `0x42084` to `0x42148`, and three float ones; `step_rate_sound_begin`). The loops of a load or a movie call the pass by
themselves (`0x9C7994`, `0x1058928`, `0x1230910` and others), where no step begins: a pass the job did not ask for
always counts, as on the console. At 60 every pass counts. The counts of passes that say "the first one" (+0x110,
+0x114 of a sound) are the game's. Read in the code on 2026-12-30, not yet heard above 60: with `frame-rate-cap` 60 and
then 120, time the music's fade from the end of a game to silence; it is the same in both. Self-test `step-rate`.

### The hit sounds in memory

`runtime/audio/pad_sounds.c` reads the hits' sounds from the player's own sound archive while the game runs, once, on a
thread of its own, when a player with a DualSense first asks for them; nothing of them is written anywhere. They are
the sounds of player 6 (the ordinary hits) and those of the ball's group of player 9 (the Fever Rackets' own):
`PLAYER_HITS` and `PLAYER_FEVER` in the table above. In 1.1.1 they are 55, mono DSP-ADPCM at 28,000 to 48,000 Hz, each
one wave: `FSAR` → `FWSD` (which wave) → `FWAR` → `FWAV`. The archive is reached through
`runtime/sdk/fs/archive_file.c`, so a mod's sound archive counts here too. An archive it does not know leaves the
speaker without them, said once.

## What the console does

The audio system module serves `aud:u` and `auddmg:u`, renders every 5 ms on the ADSP within a time budget (commands
that do not fit are dropped and counted), and sends `MainAudioOut` to the speakers (HDMI or the console's own),
downmixing to the output's channels as the system settings say.

## What we do the same and where we differ

- Same: the server code, its update parsing, command generation, mixing and effects (the SDK's, lifted); the commands'
  arguments and results; the 48 kHz, 240-sample frame and its pacing from the output's clock.
- Different: the ADSP's time budget (none here); the module's own state the SDK does not carry (the two steps above,
  done by the host); the downmix coefficients (ITU, an assumption); the system process shares the game's `nn::os`
  and heap state (one host process: the server's allocations come from the SDK's copy in the game's memory, which
  the console keeps in another process).

## Options

| Option | Variable | Default | Meaning |
|---|---|---|---|
| `audio` | `MTF_AUDIO` | `device` | `device`: the default output device; `null`: no sound, the console's timing kept |
| `audio-output` | `MTF_AUDIO_OUTPUT` | `auto` | speaker layout: `auto`, `stereo`, `5.1` or `mono` |
| `volume` | `MTF_VOLUME` | 100 | the whole game's sound in percent (`#volume`), live |
| `only-ball-sounds` | `MTF_ONLY_BALL_SOUNDS` | 0 | only the ball and the racket are heard (`#sound-groups`), live |
| `volume-music`, `-ball`, `-effects`, `-voices`, `-umpire`, `-crowd` | `MTF_VOLUME_MUSIC`... | 100 | each group's sound in percent (`#sound-groups`), live |
| `background-mute` | `MTF_BACKGROUND_MUTE` | 0 | no sound while another window is active, live |
| `audio-capture` | `MTF_AUDIO_CAPTURE` | 0 | seconds of the mixed output to write to `<capture-dir>/<run>.wav` |

## How to test it

`mtf-recomp-selftest --selftest audio` (`runtime/tests/test_audio.c`), on Windows and on Linux:

### Self-tests

- `audio-layout`: every conversion with exact values, clamping, the option's names.
- `audio-volume`: the gain for each setting and window state, 100 bit for bit, the ramp to silence with no step past 1/240.
- `audio-groups`: every group has sounds, unknown numbers are effects, each setting reaches its own group only,
  `only-ball-sounds` and back.
- `audio-sound-starts`, `audio-hit-sounds` (`runtime/tests/test_pad_sounds.c`): a sound told once however long it plays, again
  when it comes back, nothing while nobody asks; a made-up archive's two hits decoded sample by sample, cut at many
  lengths and damaged.
- `audio-wav`: the WAV header's 44 bytes; a capture written through the capture sink, cut at its frame limit.
- `audio-null-sink`: the null sink's clock waits for the writer and plays 480 frames in 10 ms.
- `audio-adsp`: a command list made in the test: a `DeviceSink` of buffers 7 and 2 to a stereo sink (a value past
  16 bits clamped), a disabled one and one to another device not sent, six inputs folded to stereo and passed whole
  to 5.1, a frame without `DeviceSink` sent as silence; the depth `Wait` keeps: 3 frames, or two passes of a sink
  that takes 10 ms at a time.
- `audio-transfer-memory`: the kernel's transfer memory between the application and the system process
  (`kernel.md#transfer-memory`).
- `audio-auddmg`: `OpenSession` and `IsVirtualDeviceAvailable("MainAudioOut", 1)`.
- `audio-aud`: the forwarding of every argument kind to a fake server object made of host functions: `Out<int>`,
  three buffers, a copied handle (a copy for the client, not the server's own), a float in `s0`, a failing Result
  passed back, the object released on its last reference, a raw struct by pointer with `Out<long>`, a new interface.

With the game: `--timeout 30 --audio null`, then the log's `aud:`, `audio:` and `audio server:` lines and the exit
report (`audio: N frames rendered ..., underruns, ADSP time`).

## Known problems

- The game asks nothing of `GetActiveChannelCount` or a downmix in the measured run, so the console's channel
  behaviour for this game (5.1 or stereo mix) is not measured: its first `DeviceSink` sends 6 inputs.
- (Phase 5a3) The game's own sound reaches the sinks (the title movie's music from about 1.7 s: the WAV's peak
  -13.5 dBFS, `docs/dev/game/audio.md#what-it-sounds-like`); its correctness is not verified by ear.
- WASAPI opens and runs (the development PC: 8-channel output, `auto` gives 5.1) but has not been listened to;
  PulseAudio was built for Linux and never opened with a sound server: the WSL used for the Linux self-tests has
  none (`audio-sink.md`).
- `AudioOut`, `AudioIn`, `hwopus` and the spatial downmix manager are not reached and not served.

## Code files

`runtime/sdk/services/aud.c`, `aud_server.c/.h`, `auddmg.c`; `runtime/audio/adsp.c/.h`, `layout.c/.h`, `volume.c/.h`, `sound_group.c/.h`,
`sound_groups_table.h`, `sound_start.c/.h`, `pad_sounds.c/.h`; `tools/survey/sound_groups.py`;
`runtime/core/kernel/kern_transfer.c`; `runtime/tests/test_audio.c`, `test_pad_sounds.c`.
