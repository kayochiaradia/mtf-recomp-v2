# 0008. Audio: the SDK's own renderer server answers aud:u, and the ADSP is replaced at nn::audio::dsp

Status: accepted (phase 5a2, 2026-12-07). Follows `0003-lifted-sdk-first.md` (SDK code runs lifted; host code only
where lifted code cannot run) and `0004-services-at-the-ipc-boundary.md` (services are answered at IPC).

## Question

The game plays sound through the audio renderer: it opens one through `aud:u` (`OpenAudioRenderer`), sends voice,
mix and effect state with `RequestUpdate` every frame, and waits for the renderer's system event. On the console the
audio system module serves `aud:u`: its server code (`nn::audio::server`) keeps the renderers, generates each one's
command list every 5 ms frame, and hands the lists to the ADSP, a DSP that runs them and sends the mixed output to the
speakers. The SDK carries a copy of that server code for its own CPU renderer (`nn::audio::server`,
`CreateAudioRendererManagerByDfc`), whose `nn::audio::dsp` functions are empty. Where does the PC answer, and how does
the output reach the PC's speakers?

## Options weighed

1. **Replace the SDK's client functions by name** (`nn::audio::OpenAudioRenderer`, `RequestUpdate`...) with a host
   mixer. This is nxnative's approach for most games (it runs the CPU renderer). It replaces SDK code that runs fine
   lifted (against 0003) and needs a host reimplementation of the server's update parsing and command generation:
   every voice, effect, splitter and performance format the game uses, a large surface to get wrong.
2. **Write a host `aud:u` server from scratch** at the IPC boundary (Ryujinx's approach, MIT, which reimplements the
   server in C#). Faithful in principle, but the same large reimplementation, for behaviour the SDK already carries.
3. **Serve `aud:u` with the SDK's own server code, run lifted, and replace only the ADSP.** The host's `aud:u`
   interfaces forward each command to the SDK's `IAudioRendererManager` / `IAudioRenderer` / `IAudioDevice` server
   objects (the DFC calling convention: an sf object called through its vtable), on a thread of the system process,
   as the audio module does. Below the server, the hardware is the ADSP: `nn::audio::dsp::Start`, `Stop`,
   `SendCommandBuffer`, `Signal`, `Wait`, `GetRemainCommandCount`, `ClearRemainCommandCount`,
   `GetRenderingStartTick` are SDK overrides (0003: hardware lifted code cannot reach); `Signal` runs each command
   list with the SDK's own `CommandListProcessor` (lifted), and takes `DeviceSink` itself, writing the frame to a host
   audio sink.

## Choice

Option 3. The renderer is the console's own code end to end, at the same boundary the console has (IPC); the host
writes only the ADSP's two jobs that are hardware: running the lists on time and the output device. Mixing, effects,
voices and command generation are the SDK's.

What the SDK's in-app copy leaves out, and the host therefore does in the module's place (measured; details in
`docs/dev/reference/audio.md#what-the-sdks-server-leaves-out`):

- the renderer's system event is made in-process (the SDK's server never gives it to another process), so the host
  makes it an inter-process event before `QuerySystemEvent` copies its handle;
- `AudioRenderSystemManager::Add`, which makes the render thread render a renderer each frame, has no caller in the
  SDK (the CPU renderer is driven by its client); the host calls it when `OpenAudioRenderer` returns, as the module
  does (Ryujinx registers a renderer at open, behaviour only).

`auddmg:u` (the audio device manager the server asks whether `MainAudioOut` is available) is served with the two
commands the server reaches. Transfer memory (the renderer's work buffer, lent by the game to the server) is
implemented in the kernel with mesosphere's checks, because the server maps it from another process.

## Measured

On 1.1.1, `--timeout 30 --audio null`: the game opens one renderer (48 kHz, 240 samples, 30 mix buffers, 1 sub mix,
96 voices, 2 sinks, 14 effects, voice drop on), its work buffer of 0x6f000 bytes lent with permission None, and its
first `DeviceSink` sends 6 inputs (mix buffers 24 25 28 29 26 27) to `MainAudioOut`; 380 frames render in 1.9 s with
0 underruns and 0.032 ms of host time a frame (`docs/dev/game/audio.md`).

## Revisit when

- the game reaches a server path that needs a part of the module the SDK does not carry (a command of `auddmg:u` not
  served, `AudioOut`, `AudioIn`, the final output mix's device notifications): each is a named stop today;
- a measured difference in what the ADSP does (its time budget: every command runs here, so
  `GetRemainCommandCount` is 0) shows up in the game.
