# What the other recomps changed from 12 to 22 December 2026

Read on 2026-12-22 to find improvements of the code and of the use of the hardware. Ideas only, except where the table names the notices.

| Source | Revision | Licence |
|---|---|---|
| mkw-recomp | c6628612 | MIT |
| totk-pc-recomp | 386de519 | MIT |
| super-odyssey-pc-recomp | 97bad84e | MIT |
| SavageWindRecomp | a1dbf05a | MIT |
| Longshot | 90d2936b | GPL-3.0 |

| Change there | Here |
|---|---|
| mkw 7a733f04: the surface's whole format list; totk 29d8084: a refused swapchain is tried again | taken, own code: `docs/dev/reference/vk-present.md#a-swapchain-refused` |
| mkw a6859ab3: a leftover of the save that cannot be deleted no longer ends the game | taken, own code: `docs/dev/reference/saves.md#the-store-on-the-host` |
| mkw ab07e02 and 42cfb71: `memset` and `powf` on the host | not taken: our stores mark no pages, which is what made theirs slow, and neither name showed in a profile of the practice court (sampled every 2 ms for 70 s; 158 of 142,413 busy samples were under any `memset`, the runtime's own included) |
| super-odyssey 7de9af5: the driver's cache named by its UUID | already so (`vk_pipe.c`) |
| super-odyssey 45fbe15: AVX-512 for three hot spots | not taken: the builds are x86-64-v3 |
| mkw 7e129dfb and 48814c24: whole-target clears as load operations, no barrier between dispatches | open: 52 passes and 13 dispatches a frame here; the gain has to be measured on an AMD or Intel GPU |
| mkw c433785b: automatic frame generation gives way when the GPU has no time | taken (MIT, adapted: `THIRD_PARTY_NOTICES.md`): `docs/dev/reference/vk-framegen.md#when-the-gpu-has-no-time` |
| mkw 521b6ee1: a display mode for full screen, and the monitor to open on | taken, own code: `docs/dev/reference/window.md#the-full-screen-mode`; ours gives the desktop its mode back itself, without SDL |
| super-odyssey c5184ee and b5c2d25: the driver told whether a swapchain may be exclusive | not taken: seen there only without V-Sync, and not measured here |
| mkw ba8ca50a: a line a minute with the machine's load and clock | taken (MIT): `docs/dev/reference/memory-budget.md#the-load-line` |
| dkb 04312a8b: an output device that stops asking for sound is opened again | idea only (GPL), own code and wider: also unplugged, replaced and plugged in: `docs/dev/reference/audio-sink.md#a-device-that-goes-away` |
| mkw 2e0e9939: a save from elsewhere imported | taken, own code: `docs/dev/reference/saves.md` |
| mkw 1d74d294: a stale `SSL_CERT_FILE` stops the setup's downloads | not needed: our downloads use Python's default context, which passes over a missing file |
| mkw: buttons bound by the player | idea only, own code: `docs/dev/reference/input.md#a-players-own-layout` |
| mkw d44ba714: motion from a DSU server | taken (MIT, adapted: `THIRD_PARTY_NOTICES.md`): `docs/dev/reference/input.md#motion-from-a-dsu-server` |
| mkw, totk, super-odyssey: Windows' power saving turned off for the game | taken, own code: `plat_power_full` |
| Longshot 68285f073: Reflex off without its calls makes every fourth picture slow | does not happen here: off, the match held 165 fps in every run on a quiet PC |
| mkw e48c4126: the late pictures' log lines name the game functions that held them | not taken: the frame table and the sampler answer that here |

Our own profile gave the larger gain, which no reference suggested: `docs/dev/reference/vk-pipelines.md#programs-from-the-game`.
