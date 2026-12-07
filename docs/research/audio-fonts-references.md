# Audio, transfer memory and fonts: what phase 5a2 read

What was read for phase 5a2 (audio, the system process's transfer memory, `pl:u`, the boot's next commands), with
source, commit and licence. No code was copied in this phase: every file was written for this project, so
`THIRD_PARTY_NOTICES.md` gains no entry.

## mkw-recomp (MIT, `<home>\mkw-recomp-src` at 97364a25)

- `runtime/audio/` (read, not ported): mkw-recomp replaces `nn::audio::CreateAudioRendererManager(bool)` by name with
  host-made sf objects (`audren_sf.c`) and runs its own renderer server and mixer (`audren.c`, `audio_mixer.c`,
  adapted from MacNativeGames' TotK runtime and Ryujinx's voice code), output through SDL3. Not taken: this SDK carries
  the console's own server code, which can run lifted at the IPC boundary (`docs/decisions/0008-audio-boundary.md`);
  a host reimplementation of voices and effects is the larger, less faithful path.
- What was useful as a fact: the `nn::sf` object ABI it documents (an sf object is a vtable pointer; methods take the
  object in `x0` and `Out<T>` as pointers), which this SDK's server objects follow (checked on their mangled names).

## nxnative (`<home>\MarioKart8DeluxeRecomp\refs\nxnative`; facts only)

- `docs/reference/audio.md`: the SDK's renderer can run on the CPU (`CreateAudioRendererManagerByDfc`, manual
  execution); nxnative drives it that way and does not serve `auddmg:u`. Read as the alternative weighed in 0008.
- `docs/reference/services.md`, "Shared font address: BFTTF header or bare TTF": the font engine's `Decode` skips a
  font whose first word is the "already decoded" marker (LE `0x18029a7f`), the size word is `bswap(size ^
  0x49621806)`, and `pl:u`'s offset points past the 8-byte header. Used for `pl_fonts.c`'s header and offset.
- "Built-in fonts and the audio device notification of SDK 21": `GetBuiltInFontData` (a Switch 1 and a Switch 2
  overload) and `GetBuiltInFontDataSet` (at most 6 Switch 2 types). Used for the type range 0 to 5.
- `dm/host/hle_oe.c`: `GetDefaultDisplayResolution` answers 1920x1080 docked, 1280x720 handheld for every game,
  Switch 2 ones included; agrees with switchbrew's Switch value (an assumption for the Switch 2, `services.md`).

## Longshot (GPL-3, `build/reference/longshot` at 802ab11; ideas and facts only, no code)

The other PC port of this game. Read for facts about the game; nothing was taken in code or structure.

- `host/nn_audio.c`: answers the `nn::audio` client functions by name with its own mixer (the approach not taken).
- `host/nn_applet.c`: `nn::pl` answers "loaded" with an empty font of size 0. A fact about the game's tolerance (it
  runs with no font data), not the console's answer; this project gives a real font instead.
- `host/dav1d_av1.c`, `host/nn_video.c`: its notes say the game's movies (`romfs/Movie`, the intro among them) are
  1080p AV1, and it replaces `nn::codec::video` at the SDK API with a host AV1 decoder (dav1d, or Media Foundation).
  Not measured here: the movie this run stops at is not read yet (`docs/dev/game/boot.md#the-stop`). It is the first
  fact the movie decision (0009) needs to verify.

## mesosphère (Atmosphère's kernel, GPL-2; behaviour and values only)

`kern_svc_transfer_memory.cpp` and `kern_k_transfer_memory.cpp`: the order of `svcCreateTransferMemory`,
`svcMapTransferMemory` and `svcUnmapTransferMemory`'s checks, which permission a map must name (the owner's, else
InvalidState), that the mapping is read-write and its state Transfered, that unmapping checks no permission
(`kernel.md#transfer-memory`). Read after the first version answered InvalidNewPermission wrongly
(`docs/dev/symptoms.md`).

## Ryujinx (MIT; behaviour only)

`Ryujinx.Audio` `AudioRendererManager` / `AudioProcessor`: a renderer is registered with the render manager when it
opens; the processor runs a frame's command lists in order and the output's DMA paces the frames. Used to confirm
the step the SDK's server leaves out (`audio.md#what-the-sdks-server-leaves-out`) and the ADSP's role; no code read
into this project.

## Platform documentation

- Microsoft's WASAPI documentation (`IMMDeviceEnumerator`, `IAudioClient`, `IAudioRenderClient`, shared mode,
  `AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM`); the interface ids are the Windows SDK's values.
- PulseAudio's public headers (`pulse/simple.h`, `sample.h`, `channelmap.h`, LGPL-2.1): the structures and enum values
  `plat_linux_audio.c` declares to call the library through `dlopen` (an interface, not code).
- switchbrew: `ICommonStateGetter` 60/61, `ISelfController` 1/2, `pl:u`'s Switch 1 commands (for comparison: the
  Switch 2 commands 2000 and 2010 were read from this SDK's client).
