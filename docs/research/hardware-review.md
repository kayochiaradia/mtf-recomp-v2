# Hardware and launcher review

Checked on 2026-12-17, v2 based on `05d5282`. The [other MTF repository](https://github.com/rafael-fj/mtf-recompiled/issues)
had 23 open and 19 closed issues and 33 comments across those issues. The list excludes pull requests.
The local source examined was MIT, `abdf720b1285003651f9c241af340116874a9d11`. Reports describe
other binaries. Shared symptoms alone cannot establish a common cause.

## Issue coverage

| Issues | Evidence and disposition in v2 |
|---|---|
| 1, 2, 3, 4, 5, 6, 8, 10, 11 | Intro, title, tutorial, audio and banner reports. The local Vulkan route crossed the intro and title into gameplay. v2 has its own video, audio and command recording paths. This does not establish audio balance or banner pixel identity. |
| 7, 13 | Colour and gamma. The presentation path copies compatible eight-bit pictures as bytes before display. Reference colour matching remains unverified. |
| 9, 18, 21, 38 | Prompts, automatic pad assignment and motion. See [gamepads](../dev/reference/input.md#gamepads). The test suite covers software input and disconnects. Two real Xbox pads and paired Joy-Con motion were not tested. |
| 12 | Movement hitches. See the measured [court entry comparison](runtime-review.md#court-entry-follow-up). Other stalls remain possible. |
| 14, 17, 23, 28, 31, 32, 40, 45 | Setup and packaging. The attached logs for 14 and 23 show a missing Python module and an unrecognised launcher argument respectively. The response on 17 identifies a mismatching module hash. The v2 manifest now runs its own setup, accepts the game argument and external managed data folder, and checks its actual ready marker and shader pack. See [setup](../dev/reference/setup-program.md#options). |
| [16](https://github.com/rafael-fj/mtf-recompiled/issues/16) | Both reported NRO targets, `0x7002d436a0` and `0x7002d447e0`, exist as labels and switch destinations in the local 1.1.1 lift. The two tour stages were not replayed. |
| 19, 24, 26, 34, 35, 36, 37, 41, 42 | Access violations, tutorial transitions and boss crashes. The same exit code includes a driver fault and guest faults. 26 and 36 share a code offset, with the other build's dynamic FPS option implicated in 36. No matching v2 stack or specific fix established. |
| [20](https://github.com/rafael-fj/mtf-recompiled/issues/20), 25, [27](https://github.com/rafael-fj/mtf-recompiled/issues/27), 33, [43](https://github.com/rafael-fj/mtf-recompiled/issues/43) | Radeon rectangles, broken gameplay and Vega exits. The log on 27 reports default 64 lanes, range 32–64, size requests on stages 0xf0. The previous v2 check could reject a warp-using tessellation evaluation shader on that profile. The translator already splits wide lanes. Fixed the [device gate](../dev/reference/vk-caps.md#shader-needs) and [memory allocation](../dev/reference/vk-memory.md#device-memory). The other project's float texture clear in `ad1fb7a` concerns bound pool aliases. v2 allocates images independently and already has `clear_new`. No proof these fixes resolve the original Radeon symptoms. |
| 22 | DLSS camera and effects. The v2 engine selection path differs. No real vendor reconstruction test in this review. |
| 39, 44 | LAN and community requests are outside this bug review. |

## Comparisons

- [MKW](https://github.com/adriadam10/mkw-recomp), MIT, `97364a250b653bbfb0e747d75cedef3d0c3b2346`.
  The failure in `23ec0a90` suggested checking the overlay. v2 aborted on a buffer allocation
  failure. It now skips the overlay and keeps pending uploads. The AMD prewarm stall in `60a6bc4b`
  involved a different compilation queue. v2 caps automatic workers at six. A stuck driver can
  still block a requested pipeline. The memory reserve in `d48f47b3` needs measurements on small cards.
- [Longshot](https://git.magicbean.dev/MagicBeanDev/Longshot), GPL-3.0, `8fd3b3beab772a38d0dd5c660281a3ad2a9e9951`.
  The RADV path in `0d8bf81` falls back when the preferred allocation or mapping fails.
  The compaction accounting in `607200d` distinguishes reusable holes from releasable memory.
  v2 now retries compatible allocations, releases failed maps and reuses empty blocks. No VMA policy was imported.
- [TotK](https://github.com/valentderah/totk-pc-recomp), MIT, `1657c6b4409dbc9d5a3d56029886d6d8e216c72e`.
  The Mesa descriptor policy in `c17a8f6` targets discrete Intel Arc. No vendor-wide switch was
  applied without measurements. v2 already has a descriptor pool fallback.
- [Super Odyssey](https://github.com/Simon3Sarkis/super-odyssey-pc-recomp), MIT,
  `219fd134e43492b3a39284847813079a33ae112e`. Its manifest passes the game as one argument.
  `runtime/nvn/vulkan/device.c` has workarounds for dynamic vertex input on older Intel and AMD
  drivers. v2 does not enable that extension. Old Intel dynamic rendering remains a hardware check.
  The strongest graphics candidates for a later comparison are filtering mipmapped court textures
  at oblique angles and filtering the scene before the HUD. v2 already respects the game's requested
  anisotropy and the device limit. Test line stability and HUD text before changing defaults.
  Odyssey's `gtao.c` needs a known scene depth and camera projection before glow. Applying it blindly
  could double existing shading. Its 720-line HUD sharpening is also scene-specific.
  Its [shadow quality comparison](https://github.com/Simon3Sarkis/super-odyssey-pc-recomp#shadows)
  suggests measuring the hem with different shadow resolution before attributing flicker to
  the shadow map. A 2x increase on each axis takes four times the texels for the same layers.
  Do not reuse shadows across moving frames without checking the delay. In MTF the
  [recorded shirt edge](runtime-review.md#spatial-filters-and-the-shirt-hem) changes even before AA.

### What to measure first

Odyssey's `runtime/nvn/vulkan/textures.c` selects tiled, linearly filtered, mipmapped surfaces
without depth comparison. In the December 17 Academy clay trace linked above, count ordinary
`sampler2D` bindings with min filter 3 or 5, mag 1 and repeat or mirrored repeat on either axis.
At frame 5214, 5,647 of 5,701 such bindings requested 1x anisotropy, two requested 2x, 20
requested 4x and 32 requested 16x. These are repeated bindings, not unique textures or time
spent sampling. A blanket override could affect thousands of bindings per frame. Compare 1x and
4x on the same distant court markings first, recording GPU time and checking the net and text.
Keep depth comparisons, clamped screen images and unfiltered data maps unchanged. Defaults remain unchanged. See the later
[opt-in comparison](runtime-review.md#optional-scene-effects-across-modes) for the four settings.

## RecompLauncher and Linux

Validated the repository manifest against the [published format 1 schema](https://recomplauncher.com/schema/recomplauncher.json).
The release needs the portable programs beside the manifest. The generator keeps the non-settings
keys. The original two-argument copy option remains available alongside the single-argument form.
See [preparation and play](../dev/reference/setup-program.md#options). No catalogue was published.

On Ubuntu 24.04 under WSL the isolated build used Rust 1.97.1. Both launcher programs and the
headless tests ran. The runtime kit linked a stand-in and passed the install folder checks.
With Python 3.14, Ubuntu libshaderc1 and spirv-tools extracted in a private tools folder,
a synthetic compute shader compiled and passed the external validator. With the real runner,
a deliberately invalid input in a path with spaces returned exit 122 and the expected
`wrong-input game` response under an external managed data folder. The tests also checked
the missing ready marker and restoring the executable permission. The checkout overrides for
Python and the runner were used in that smoke test. A release still needs all packaged tools.

## Verification boundaries

Windows 11, i9-11900K, RTX 5080 driver 621.47. A 115 s Vulkan tournament run with pool copies,
two preparation threads, low latency off and validation enabled drew 6,023 overlays, with zero
validation messages, zero missing shaders and zero skipped draws or dispatches. All 478 shipped-only
pipelines prepared. Two entries in the local list lacked loadable shaders. This is a functional check.
CPU feature detection still requires x86-64-v3 in both Rust and C. The gate exercises refusal at
a lower simulated CPU level. Linux tests ran on Ubuntu 24.04 under WSL with software Vulkan.
These checks do not cover actual AMD or Intel graphics, another physical CPU, SteamOS, the external
RecompLauncher client, or a full Linux installation from a player dump.

## Packed colour copies

2026-12-17, tree based on `05d5282`, Core i9-11900K. The synthetic 64 x 64 Vulkan replay with
`--vk-validation 1 --smaa high` originally passed its colour checks on Ubuntu 24.04 under WSL,
but the validation layer rejected the R11G11B10F destination (VUID 02000). On llvmpipe, Mesa
25.2.8, LLVM 20.1.2, Vulkan 1.4.318, the [filtered draw](../dev/reference/vk-backend.md#transfers-reports-and-events)
now runs with `r11-blit-dst: no`. All 86 checks passed, with no validation messages. The Windows 11
run on the same CPU with RTX 5080 and NVIDIA 621.47 used the direct blit. It passed 87 checks.
Both check sRGB decoding, exact RGB unit values in the packed storage, a mirrored region, adjacent texels and the
following draw. This tests the pause copy with synthetic data. No game run on Mesa was required.
