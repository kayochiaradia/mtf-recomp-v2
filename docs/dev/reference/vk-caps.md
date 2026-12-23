# The Vulkan capability table

## What it is

(Phase 5c.) Everything the Vulkan back end relies on, read once from a physical device, in one table
(`runtime/gfx/vk/vk_caps.c`): each row a feature, extension or limit, either required (missing: the device is
refused, naming what it lacks) or optional with the fallback the back end then takes. The baseline renderer tests Vulkan capabilities. Vendor SDKs have separate optional eligibility rows.

## How it works

`vk_caps_probe` reads the device's properties, features (1.0 to 1.3 and the extensions'), subgroup properties,
subgroup size control, the host import alignment and the limits; then runs every row. The log lists the optional
rows (`vk caps: NAME: yes` or `no -> the fallback`) and one line of subgroup and descriptor limits. The device is
then created with every feature the table found and the shaders may use (features that cost on every draw and that
no translated shader asks for stay off).

### Required rows

| Row | What |
|---|---|
| vulkan-1.3 | the driver's API version |
| dynamic-rendering | `dynamicRendering` and `synchronization2` |
| timeline-semaphore | the fences of the GPU's progress |
| graphics-queue | a queue family with graphics and compute |
| core-features | `independentBlend`, fragment and vertex stores and atomics, `imageCubeArray`, `shaderClipDistance`, `fullDrawIndexUint32` |
| demote | `shaderDemoteToHelperInvocation` (discard keeps derivatives, as on the console) |
| bc-textures | `textureCompressionBC` (the game's BC1-BC7 textures; no CPU decode written) |

### Optional rows and their fallbacks

| Row | Without it |
|---|---|
| ngx-candidate | DLSS keeps original rendering. See [NGX super sampling](#ngx-super-sampling). |
| push-descriptors | allocate and bind a set from the submission pool. Layouts exceeding the device’s push limit use this path too |
| graphics-libraries | use complete pipelines when graphics pipeline libraries or fast linking are unavailable |
| pipeline-cache-control | skip [optional library restoration](vk-pipelines.md#programs-from-the-game) at normal startup. Setup can still compile on fast-link devices |
| host-import | pools are device copies (`vk-memory.md#copy-mode`) |
| memory-priority | `VK_EXT_memory_priority`: without it the system chooses what leaves full video memory (`vk-memory.md#priorities`) |
| memory-budget | `VK_EXT_memory_budget`: without it the memory account shows the heaps' sizes and no driver usage (`memory-budget.md#gpu-memory`) |
| depth-clip-control | [the last stage converts clip depth](#clip-depth) for draws in the -1..1 mode |
| custom-border-color | border colours become the closest of transparent black, opaque black, opaque white |
| robustness2 | `robustBufferAccess`: reads past a binding stay inside it (not zero, as the console's banks give) |
| index-uint8 | 8-bit indices widened to 16 bits on the replay thread |
| multi-draw-indirect | one indirect draw command per record (`vk-backend.md#indirect-draws`) |
| draw-indirect-first-instance | an indirect record's base instance must be 0: the arguments are the GPU's, so it is not checked (logged at the first indirect draw) |
| draw-indirect-count | `MultiDraw...IndirectCount` draws are not drawn (logged) |
| device-fault | a lost GPU is reported without the driver's fault addresses |
| nv-diagnostics | (debugging, with `--vk-serial`) a lost GPU's dump has no shader error details |
| swapchain | off-screen only |
| r11-blit-dst | Filter the source 2D colour view and draw into the R11G11B10F attachment when the packed format lacks `BLIT_DST`. See [transfers](vk-backend.md#transfers-reports-and-events). |
| d24s8 | `D32_SFLOAT_S8_UINT` (depth values keep their meaning; depth bias steps differ) |
| depth-blit | (the d24s8 row's format without `BLIT_SRC` and `BLIT_DST`) what the player gets: with an upscaler's quality below native the scene is the game's own picture, at the output size and without the upscaler's jitter (its anti-aliasing and its speed-up are lost); native quality is unaffected. The reduced view's depth is restored into the game's by a blit (`vk_scale.c` `vk_scale_finish`), and the refusal is logged once (`vk scene: depth format N cannot be restored after scaling`). No shader fallback: no driver lacking the feature was found or run, so the refusal stays (`vk-backend.md#rendering-at-the-requested-resolution`; `docs/tested`: not tested) |
| geometry-shader, tessellation | draws whose program has those stages are skipped (logged) |
| float64, int64, int16 | shaders that need them are refused (logged by key) |
| anisotropy, depth-bounds, logic-op, dual-source-blend, wide-lines | off, COPY, SRC instead of SRC1, 1-pixel lines (logged) |
| storage-image-read-without-format, storage-image-write-without-format | `shaderStorageImageRead/WriteWithoutFormat` (the translation declares storage images without a format; asked apart): the compute programs that need the missing one are refused (logged by key), the rest of the game runs. 4 programs write and 3 read (`game/rendering.md`); before 2026-12-10 the device was refused as a whole without both |
| subgroup-size-control | logical warps can also run when every possible subgroup size holds whole 32-lane warps |

### Shader needs

Each translated shader's description lists its needs (`sm86-interface.md#needs`): Vulkan feature names, subgroup
operation classes (`subgroup:ballot`, ...), `quad_lanes`, `warp32` (logical groups of 32 lanes) and per-stage limits
(`maxPerStageDescriptorSampledImages>=30`). `vk_caps_need` answers each against the table; a shader whose need is
missing is refused with the reason, its draws skipped and logged once. A need the table does not name is logged once
per name (with the first shader that had it) and left to the driver; every name the translator writes is in the table
(`tests/test_sm86_needs.py` reads both sources), so that line means a translator newer than the table. A compute
program's `LocalSize` and shared bytes are checked too, though no program lists them as a need
(`vk_caps_compute_fits`): its invocations against `maxComputeWorkGroupInvocations`, each side against
`maxComputeWorkGroupSize` and `shared_bytes` against `maxComputeSharedMemorySize`; refused with the reason. The game's
programs are 72 of 32 x 1 x 1, 4 of 16 x 16 x 1 and 1 of 32 x 32 x 1 (1,024), so a device at Vulkan's guaranteed 128
invocations refuses the last five (not tested on such a device).

SPIR-V 1.6 permits [varying subgroup sizes](https://docs.vulkan.org/spec/latest/chapters/shaders.html#shaders-scope-subgroup-size).
For `warp32`, check the stage and the full range. Fixed 32 runs directly. Request 32 if available
for the stage and the compute workgroup fits `32 * maxComputeWorkgroupSubgroups`
([VUID 02756](https://docs.vulkan.org/refpages/latest/refpages/source/VkPipelineShaderStageCreateInfo.html)).
The full-subgroups flag also requires the corresponding feature and an X size divisible by 32.
Without a size request the translator's lane masks and shuffle offsets handle 32, 64 and 128.
If a smaller size is possible, refuse the shader. Quad operations outside fragment and compute
also require `subgroupQuadOperationsInAllStages`. Run `gfx-vk-caps` for simulated stage and size limits.

### Uniform range

A constant bank is declared as 64 KiB of `uvec4` (`sm86-interface.md#needs`), but Vulkan guarantees only 16 KiB for
`maxUniformBufferRange` (NVIDIA: 65,536, measured; AMD and Intel: not tested). A guest range over the device's range is
bound cut to it (the shader sees no byte past it) and a back-end bank (driver or inline constants) is cut to it too;
each case is logged once (`vk exec: ... cut to this GPU's range`, `vk exec: a driver or inline bank ...`), where it was
silent before 2026-12-10. A bank read as words is a storage buffer and is cut to `maxStorageBufferRange`, not to the
uniform range as it was. Not done: binding such a range as a storage buffer, which would give the shader every byte
(`sm86-interface.md` fixes the binding's type).

### Vertex bindings

An attribute without a format reads (0, 0, 0, 1) from a buffer of its own, bound at one vertex binding with a
per-instance rate. NVN's streams are 0 to 15, so that binding was 16, which a device with Vulkan's guaranteed
`maxVertexInputBindings` of 16 does not have. Now it is 16 where the device has more than 16 (as before: no change for
today's desktop drivers), else the lowest binding no stream of the draw uses (`vk_state_default_binding`; the pipeline
and the draw ask the same function with the same key). A draw that uses all 16 streams on a 16-binding device has none
free: logged, and that attribute is left undescribed (the shader reads what the driver gives an attribute nothing feeds). Not done: the attribute offset (NVN up to 16,383, Vulkan
guarantees 2,047) and the binding stride (NVN 4,095, guaranteed 2,048) are not checked against
`maxVertexInputAttributeOffset` and `maxVertexInputBindingStride` (batch 1 of `plano-20`).

### State limits

State the game sets that Vulkan bounds by the device: a sampler's LOD bias is held inside
`+-maxSamplerLodBias` (Vulkan guarantees 2; NaN reads 0), and the depth bounds inside 0..1 (outside it is invalid
without `VK_EXT_depth_range_unrestricted`, which is not enabled), the upper never below the lower
(`vk_state_lod_bias`, `vk_state_depth_bounds`, tested by `gfx-vk-caps`). The test itself stays off unless the game and
the device have it (`depth-bounds` row).

### Host import

`VK_EXT_external_memory_host` with an import alignment of 64 KiB or less: the game's pools are imported in place
(and mirrored on a discrete GPU). Measured: NVIDIA 621.47 (alignment 4 KiB) and llvmpipe have it; AMD's, Intel's
and Mesa's hardware drivers: not tested. Without it pools are
copies (`vk-memory.md#copy-mode`), which needs the host's write tracking (Windows). The fallback
was run on the game with `--vk-pools copy` on a driver that has the extension; no driver without it was available.

### Clip depth

NVN can place the near plane at minus W. With `VK_EXT_depth_clip_control` the viewport state requests
`negativeOneToOne` directly. Without the extension the last vertex-producing stage writes
`(z + w) * 0.5` to the Z component of Position. Vulkan then clips at zero. Both paths map the same
near and far planes to the viewport's minimum and maximum depth. The zero-near-plane mode needs no change.

`vk_spirv_position.c` changes only the output position at the vertex or tessellation evaluation entry
point's returns, or at each geometry emit. The Z change needs no descriptor, push constant or viewport index.
If the [viewport also exceeds the device limit](#viewport-limits), both corrections share one load and
store. The equal-depth object pass uses the same Z conversion. Its previous-position varying and the camera's
projection keep the original coordinates for motion vectors. The ordinary pipeline key already includes the
game's clip convention, and the device capability stays fixed for the lifetime of its module cache.

`gfx-vk-viewport-fix` reads back a triangle at negative clip Z with the extension disabled. It must appear
only in the minus-W mode, including when XY also needs a correction. `gfx-vk-spirv` checks the geometry
emits with and without viewport indices. `gfx-vk-scene-recognition` checks the camera stays usable.

### Viewport limits

Camera jitter is applied after viewport correction. `vk_viewport_jitter` clamps the sub-pixel translation
so both ends of each axis stay within `viewportBoundsRange`. For a flipped viewport, the lower end is
`y + height`. The width and signed height stay fixed, and a shift that fits is applied in full.
Without a geometry stage, `vk_scene.c` shifts only viewport 0. With a geometry stage it applies the
clamp to each active viewport.

NVN allows viewports larger than a Vulkan device's `maxViewportDimensions` and `viewportBoundsRange`; the game's
shadow cascades zoom part of the sun's view with one. Measured on the RTX 5080 (limits 32,768, bounds +-65,536): the
practice court's first frame after its load (frame 2118 in run L94, 2441 in L95) has one shadow pass with a
54,391 x 61,604 viewport (690 draws); no other frame of the route does (runs L94 and L95, 2026-12-07). The sun shadow
pass of the tutorial's frames is 15,582 x 20,353: inside this device's limits, past the 16,384 of many others, where
it happens every frame.

Those passes are drawn by the passthrough geometry program that fans each caster out by its viewport mask
(`sm86-translator.md#viewport-mask-and-layer`), and that program corrects them (`vk_viewport.c`, the old project's
idea, `THIRD_PARTY_NOTICES.md`): on an axis past the limits the Vulkan viewport is the render target's own extent,
and the program moves each vertex so its window position is the one the game's viewport gives,
`x' = x k.x + w k.z`, `y' = y k.y + w k.w` with `k = {gw/hw, gh/hh, (2(gx-hx)+gw-hw)/hw, (2(gy-hy)+gh-hh)/hh}`
(g the game's viewport, h Vulkan's, heights signed by the window origin's flip). The 16 coefficients, one per
viewport, reach it through a binding of its own (`viewport_fix`, `sm86-interface.md#the-format`): no other program
has it, so they cost nothing; inside the limits they are the identity.

Any other program gets viewport 0's coefficients (since 2026-12-10). A draw whose viewport 0 is past the limits takes
a pipeline variant with the key's `vp_fix` set: its last stage before the rasteriser (geometry, else tessellation
evaluation, else vertex) is a module variant (`vk-pipelines.md#module-variants`, `vk_spirv_position.c`) that adds a
push-constant block `{ vec4 k; }` at offset 0 and applies the same formula to the position as each vertex leaves the
stage: before each `OpReturn` of the entry point, or each `OpEmitVertex` of a geometry program. The pipeline's layout
has that one 16-byte range (every Vulkan device has at least 128 bytes), and the draw pushes k after binding the
pipeline. Without a geometry stage only viewport 0 is drawn (no vertex or tessellation evaluation program of the game
writes a viewport index: checked on every translation, 2026-12-10), so one vec4 is the whole correction. Draws
inside the limits keep the pipelines they had: nothing is added to them. A module the rewrite refuses (one writing a
viewport index, or with push constants of its own) makes no variant; such a draw keeps the older answer, the viewport
kept inside the limits (its projection changes). Each case is logged once and counted at the end of the run, by kind
(kept inside, corrected by the fan-out program, corrected by a pushed constant). `--vk-viewport-fix 0` keeps every
viewport inside the limits, as before 2026-12-08; `--vk-viewport-max N` takes the device's limit as N (and the
bounds as +-2N) to see a smaller device's case on a larger one. A viewport kept inside the limits is logged once per
program, with its vertex and geometry keys.

Measured 2026-12-08 (RTX 5080, 97 s runs). Practice: on this GPU the court's first frame has 684 draws corrected and
6 kept inside (vertex program `487651b2...`, no geometry stage). With `--vk-viewport-max 16384`, the sun's pass is
past the limit every frame: 1,452,767 to 1,587,767 draws corrected in 3,306 to 3,613 frames and 33,056 to 36,126
kept inside (about 10 a frame, all `487651b2...`). With `--vk-viewport-fix 0` on that limit Mario has no shadow under
his feet on the court; with the correction he has it, as with this GPU's own limits (frames 3300, 4100, 4500, runs
r4-clamp, r4-fix, r4-ref). Tournament, the stadium's overview and the introductions (frames 4,240-5,371): 2,932 to
2,991 draws corrected and 16,950 to 24,433 kept inside (vertex programs `487651b2...`, `47754d50...`,
`b11776a0...`, none with a geometry stage); its overview frames, matched by scene, look the same with and without the
correction.

Those kept draws were the dark patches on the court as a player runs in (owner's report, 2026-12-10; RTX 5080, NVIDIA
621.47; Free Play, Mario, the stadium's walk-on; base `b487994` with this change). The character shadow map (1024 x 1024) is
drawn with viewports of 32,000 to 54,000 texels; the fan-out program's casters (the player) were corrected, the ~53
draws a frame of `487651b2...` (static scenery) were kept inside the limits, which moves casters the game put
thousands of texels outside the map into it: hard-edged dark shapes on the court and the player's shirt. Measured on
aligned frames of the walk-on (runs r4 before, r6 with the pushed correction, r7 with `--vk-viewport-fix 0`; share
of court pixels darker than luminance 95 in the bottom 30% of the frame): 68-71 % in r4 and r7 for the 17 frames
after the camera cut, 6-12 % in r6; 13 % against 8-10 % for the next 10 frames (a dark band left of the player);
from there the three runs measure the same. r6's log has no viewport kept inside the limits.

## What the console does

One GPU with fixed capabilities; NVN exposes them through device information the game reads
(`nvn-objects.md`). The game's shaders assume the console's GPU: 32-lane warps, its descriptor counts, unrestricted
viewports.

## What we do the same and where we differ

- Required rows are what the translation and the replay cannot do without; optional rows each have a fallback that
  keeps the game running and is logged.
- The device information the game reads stays the console's (`nvn_device.c`), whatever the PC's GPU.
- A capability missing on a device is a visible, logged difference (a skipped draw, a refused shader), never a
  silent one.

## Options

`--vk-devices` lists the devices with the table's verdict; `--vk-device N` picks one; `--vk-pools copy` runs the
host-import fallback on any device; `--vk-viewport-max N` a smaller viewport limit, `--vk-viewport-fix 0` the
clamp instead of the correction (above).

## How to test it

- `--vk-devices` on each PC.
- The self-tests on each device (`vk-backend.md#how-to-test-it`); the copy fallback with `--vk-pools copy`.
- Without a GPU: `gfx-vk-caps` (`runtime/tests/test_vk_parts.c`): the two storage-image needs answered apart, an unknown
  need (-1), a compute workgroup against Vulkan's least limits (and 1,024), the default binding of a 16-binding
  device, the LOD bias and depth bounds clamps; `tests/test_sm86_needs.py`: every need the translator writes is in the
  table. Not checkable without the hardware: the uniform-range log (it needs a draw bound past the device's range),
  and a real driver's answer to any row.
- Verdicts measured (2026-12-07): RTX 5080 (NVIDIA 621.47, Vulkan 1.4.357): every row yes; 32 lanes; per-stage sampled
  images and storage buffers 1,048,576; uniform range 65,536. llvmpipe (Mesa 25.2.8, LLVM 20.1.2, WSL Ubuntu-24.04,
  Vulkan 1.4.318): every required row; device-fault, nv-diagnostics and depth-bounds no; 8 lanes (size control 8-8):
  the five `warp32` programs would be refused there; bound sets 8. `docs/tested/README.md`.

## Known problems

- No CPU decode of BC textures: a device without `textureCompressionBC` is refused.
- A draw whose viewport 0 fits but whose other viewports do not, in a program without a fan-out binding, is not
  corrected past viewport 0 (only viewport 0's k is pushed); the geometry programs that write a viewport index are
  the fan-out ones, which have their own binding. None seen in the game.
- A program's first draw past the limits makes its `vp_fix` pipeline at that draw, like any pipeline no earlier run
  listed (`vk-pipelines.md#made-ahead`); the key list has it for the next start.
- Devices limited to subgroups smaller than 32 lanes still refuse `warp32` programs.
- Not run on AMD, Intel, Apple or mobile drivers: their verdicts are not tested.

## Code files

| File | Contents |
|---|---|
| `runtime/gfx/vk/vk_caps.c` | the table, the probe, the device features, shader needs, the compute workgroup check |
| `runtime/gfx/vk/vk_state.c` | NVN state as Vulkan's, with the default vertex binding, the sampler's LOD bias and the depth bounds held inside the device's limits |
| `runtime/gfx/vk/vk_exec_bind.c` | the uniform range cut and its log |
| `runtime/gfx/vk/vk_ctx.c` | device choice, `--vk-devices` |
| `runtime/gfx/vk/vk_viewport.c` | a viewport past the limits: the target's extent and the correction (`vk_exec_draw.c` `viewports` applies it) |
| `runtime/gfx/vk/vk_spirv_position.c` | the position variant: the pushed correction in the last stage before the rasteriser (`vk_exec_draw.c` `pushed_fix` asks for it) |

### NGX super sampling

| Row | Evidence | Consequence |
|---|---|---|
| `ngx-candidate` | The selected physical device reports NVIDIA's PCI vendor ID. | Permits the optional NGX probe only when DLSS is selected. All other devices use original rendering. |
| Super sampling availability | The worker checks the driver's capability parameters and update requirement. | Only a ready session may query render sizes or create a per-camera feature. |

The baseline instance establishes device eligibility before a second instance requests NGX extensions.
If Vulkan refuses the optional extension set, device creation retries with the original set.

### FidelityFX upscaling

The optional `fsr-storage` row checks optimal-tiling storage support for RGBA16 UNORM, AMD’s typed-load requirement. AMD’s two-pass version query takes the actual logical and physical Vulkan device. A worker verifies creation and the selected opaque provider ID. Missing storage support, an unavailable runtime, an empty device list and a refused context have separate log messages. Each leaves the scene on its original path. [AMD requirements](https://gpuopen.com/amd-fsr-sdk/)

When FSR is selected, `fsr-matrix`, `fsr-matrix-fp8` and `fsr-derivatives` enable the cooperative matrix, FP8 matrix and compute-derivative features the device advertises. Support for these optional paths varies by device. The Vulkan 1.2/1.3 feature chain already carries available float16, int8 and integer dot product features. The SDK chooses an implementation for that device. If Vulkan refuses the added feature set, the runtime logs the result and retries device creation with the ordinary feature chain.
