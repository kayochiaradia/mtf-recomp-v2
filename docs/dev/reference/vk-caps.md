# The Vulkan capability table

## What it is

(Phase 5c.) Everything the Vulkan back end relies on, read once from a physical device, in one table
(`runtime/gfx/vk/vk_caps.c`): each row a feature, extension or limit, either required (missing: the device is
refused, naming what it lacks) or optional with the fallback the back end then takes. Nothing in the back end is
gated on a vendor: a row tests a capability, so any vendor's driver that has the required rows runs the game.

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
| host-query-reset | the completion thread resets the occlusion queries it read (`vk-backend.md#counters-and-render-conditions`; Vulkan 1.2 requires it) |
| graphics-queue | a queue family with graphics and compute |
| core-features | `independentBlend`, fragment and vertex stores and atomics, `imageCubeArray`, `shaderClipDistance`, `fullDrawIndexUint32` |
| storage-image-without-format | `shaderStorageImageRead/WriteWithoutFormat` (the translation declares images without a format) |
| demote | `shaderDemoteToHelperInvocation` (discard keeps derivatives, as on the console) |
| bc-textures | `textureCompressionBC` (the game's BC1-BC7 textures; no CPU decode written) |

### Optional rows and their fallbacks

| Row | Without it |
|---|---|
| host-import | pools are device copies (`vk-memory.md#copy-mode`) |
| memory-budget | `VK_EXT_memory_budget`: without it the memory account shows the heaps' sizes and no driver usage (`memory-budget.md#gpu-memory`) |
| depth-clip-control | draws in NVN's -1..1 depth mode are drawn with 0..1 depth (wrong depth range; logged) |
| custom-border-color | border colours become the closest of transparent black, opaque black, opaque white |
| robustness2 | `robustBufferAccess`: reads past a binding stay inside it (not zero, as the console's banks give) |
| index-uint8 | 8-bit indices widened to 16 bits on the replay thread |
| multi-draw-indirect | one indirect draw command per record (`vk-backend.md#indirect-draws`) |
| draw-indirect-first-instance | an indirect record's base instance must be 0: the arguments are the GPU's, so it is not checked (logged at the first indirect draw) |
| draw-indirect-count | `MultiDraw...IndirectCount` draws are not drawn (logged) |
| occlusion-query-precise | a samples-passed count is 0 or some non-zero number: enough for the game's visibility tests, not for a count it would scale by |
| device-fault | a lost GPU is reported without the driver's fault addresses |
| nv-diagnostics | (debugging, with `--vk-serial`) a lost GPU's dump has no shader error details |
| swapchain | off-screen only |
| d24s8 | `D32_SFLOAT_S8_UINT` (depth values keep their meaning; depth bias steps differ) |
| geometry-shader, tessellation | draws whose program has those stages are skipped (logged) |
| float64, int64, int16 | shaders that need them are refused (logged by key) |
| anisotropy, depth-bounds, logic-op, dual-source-blend, wide-lines | off, COPY, SRC instead of SRC1, 1-pixel lines (logged) |
| subgroup-size-control | programs that need 32 lanes run only where the default subgroup size is 32; elsewhere refused |

### Shader needs

Each translated shader's description lists its needs (`sm86-interface.md#needs`): Vulkan feature names, subgroup
operation classes (`subgroup:ballot`, ...), `quad_lanes`, `warp32` (the program assumes 32 lanes) and per-stage limits
(`maxPerStageDescriptorSampledImages>=30`). `vk_caps_need` answers each against the table; a shader whose need is
missing is refused with the reason, its draws skipped and logged once. A need the table does not name is logged and
left to the driver. A `warp32` program gets `requiredSubgroupSize` 32 (and full subgroups for compute) where the
default size differs and size control allows 32.

### Host import

`VK_EXT_external_memory_host` with an import alignment of 64 KiB or less: the game's pools are imported in place
(and mirrored on a discrete GPU). Measured: NVIDIA 621.47 (alignment 4 KiB) and llvmpipe have it; AMD's, Intel's
and Mesa's hardware drivers list it in their published extension lists (not measured here). Without it pools are
copies (`vk-memory.md#copy-mode`), which needs the host's write tracking (Windows). The fallback
was run on the game with `--vk-pools copy` on a driver that has the extension; no driver without it was available.

### Viewport limits

NVN allows viewports larger than a Vulkan device's `maxViewportDimensions` and `viewportBoundsRange`. A viewport past
them is kept inside them (`viewport_limit` in `vk_exec.c`), which changes that pass's projection, logged once with
the viewport and counted at the end of the run. Measured on the RTX 5080 (limits 32,768, bounds +-65,536): the
practice court's first frame after its load (frame 2118 in run L94, 2441 in L95) has one shadow pass with a
54,391 x 61,604 viewport (690 draws); no other frame of the route does (runs L94 and L95, 2026-12-07). The sun shadow pass of the tutorial's frames is
15,582 x 20,353, inside this device's limits but over 16,384, a common limit elsewhere: on such a device it would be
clamped every frame. The exact answer is a position correction in the last vertex stage (each vertex moved so its
window position is the one the game's viewport gives); it is not written.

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
host-import fallback on any device.

## How to test it

- `--vk-devices` on each PC.
- The self-tests on each device (`vk-backend.md#how-to-test-it`); the copy fallback with `--vk-pools copy`.
- Verdicts measured (2026-12-07): RTX 5080 (NVIDIA 621.47, Vulkan 1.4.357): every row yes; 32 lanes; per-stage sampled
  images and storage buffers 1,048,576; uniform range 65,536. llvmpipe (Mesa 25.2.8, LLVM 20.1.2, WSL Ubuntu-24.04,
  Vulkan 1.4.318): every required row; device-fault, nv-diagnostics and depth-bounds no; 8 lanes (size control 8-8):
  the five `warp32` programs would be refused there; bound sets 8. `docs/tested/README.md`.

## Known problems

- No CPU decode of BC textures: a device without `textureCompressionBC` is refused.
- The viewport correction (above).
- A device whose subgroups cannot be 32 lanes refuses the `warp32` programs (5 in the game's shaders known so far).
- Not run on AMD, Intel, Apple or mobile drivers: their verdicts are not tested.

## Code files

| File | Contents |
|---|---|
| `runtime/gfx/vk/vk_caps.c` | the table, the probe, the device features, shader needs |
| `runtime/gfx/vk/vk_ctx.c` | device choice, `--vk-devices` |
| `runtime/gfx/vk/vk_exec.c` | `viewport_limit` |
