# Court entry and ambient occlusion

Review of 2026-12-18, following the [first comparison](rendering-performance-20261217.md).
The links pin the sources read. Only the techniques and their trade-offs informed this work.
The implementation in this tree is original. No external code, binaries, shader packs or histories
were imported. [Measurements on the local game](../tested/courts.md#startup-and-first-use)
use a different workload from any of the projects below.

## A frame late in loading

- [MKW Recomp texture preparation](https://github.com/adriadam10/mkw-recomp/blob/0c9b425cb672b7723b2dcb876acf757aef3bb9e4/runtime/gfx/vk/tex/vk_tex_prefetch.c)
  (MIT, `0c9b425cb672`) uses registration to start work on a helper. Image creation alone and
  creation with upload are separate experiments. CPU writes can invalidate the prepared contents.
  Its [texture directory](https://github.com/adriadam10/mkw-recomp/blob/0c9b425cb672b7723b2dcb876acf757aef3bb9e4/runtime/gfx/vk/tex/README.md) documents the cost in GPU
  memory and the opt-in setting. MTF already prepares compressed textures on helpers and paces
  their adoption on the replay thread. Removing preparation made the first heavy upload worse.
- [Longshot's selection rules](https://git.magicbean.dev/MagicBeanDev/Longshot/src/commit/1330cf14a512de4978eb040437569be68f288765/gpu/vk/texture_ahead.h)
  and [replay integration](https://git.magicbean.dev/MagicBeanDev/Longshot/src/commit/1330cf14a512de4978eb040437569be68f288765/gpu/vk/vk_texture.cpp#L5786)
  (GPL-3.0, `1330cf14a512`) use a persisted record of textures sampled early after a load.
  They limit work to light frames, with time and memory bounds. This is relevant because many
  images prepared in the tournament went unused in the measured section. A short run does not
  reveal which images a later point, replay or camera might need. A history filter would also
  need a first-visit policy. We kept the registration path and measured first-use work separately.
- [TotK PC Recomp texture storage](https://github.com/valentderah/totk-pc-recomp/blob/386de5197938bc5a3ffb706262a988f7f689a857/runtime/vk_texture.c)
  (MIT, `386de5197938`) keeps indices by key and by address, including multiple descriptions
  at one address. MTF previously walked every live image, sometimes twice on adoption. Its
  [ordered range index](../dev/reference/vk-backend.md#texture-addresses) serves exact lookups
  and writes that overlap earlier images. A match by address alone cannot prove compatible tiling.

## What survives a shader cache hit

Both [TotK](https://github.com/valentderah/totk-pc-recomp/blob/386de5197938bc5a3ffb706262a988f7f689a857/runtime/vk_pipeline.c) and
[DKB PC Recomp](https://github.com/Lucas-blip-png/dkb-pc-recomp/blob/a86b975f73fa3cbee8b836a7e2ba785544baa0a5/runtime/vk_pipeline.c)
(GPL-3.0, `a86b975f73fa`) prioritise a fast link for a draw waiting on a pipeline. They can
optimise a full pipeline later. MTF has the [known states and stage combinations](../dev/reference/vk-pipelines.md#programs-from-the-game)
at installation. Ordinary startup restores cached library parts only on capable devices. A miss
can still take the complete path. No new game pipelines were made at the measured tournament
entry. A separate first-use cost was creating an upscaler feature when the first menu size arrived
after the device probe. [The two possible orders](../dev/reference/vk-backend.md#ngx-abi) now have tests.

## Painted lines and contact shadows

[Super Odyssey PC Recomp](https://github.com/Simon3Sarkis/super-odyssey-pc-recomp/blob/d0bbc1e252ae1c3f8029fd33c5c9344bfa5f8916/runtime/nvn/vulkan/gtao.c)
(MIT, `d0bbc1e252ae`) reconstructs positions from camera projection, limits the radius in
scene units, filters visibility with a depth-aware neighbourhood and fades at a distance.
[DKB](https://github.com/Lucas-blip-png/dkb-pc-recomp/blob/a86b975f73fa3cbee8b836a7e2ba785544baa0a5/runtime/vk_gtao.c) also reuses the scene camera and validates the associated
depth dimensions before applying occlusion to the picture ahead of reconstruction.
[Intel XeGTAO](https://github.com/GameTechDev/XeGTAO/blob/a5b1686c7ea37788eeb3576b5be47f7c03db532c/README.md#denoising) (MIT, `a5b1686c7ea3`) uses
edge-aware spatial denoising and can benefit from temporal accumulation.

MTF must also work without temporal AA. The game has its own stencil-based contact volumes.
Identify the matching volume pair before suppressing native colour and leave shared blur intact.
Measure line pixels across identical camera motion with shading off and on, separately from the
contact step and background. A global reduction in shading could improve the noise score and
lose the contact shadow. The [scene quality rules](../dev/reference/vk-backend.md#optional-scene-quality)
describe the depth and image checks.
