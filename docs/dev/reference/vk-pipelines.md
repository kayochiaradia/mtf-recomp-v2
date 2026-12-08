# Vulkan pipelines

## What it is

(Phase 5c.) How the Vulkan back end turns a draw's state into a `VkPipeline`: what is dynamic, what is in the key,
the pipeline layout, the module variants a pipeline may need, and the driver's pipeline cache on disk
(`runtime/gfx/vk/vk_pipe.c`, `vk_spirv.c`).

## How it works

### Dynamic state and the key

Everything Vulkan 1.3 can set at draw time is dynamic: viewports, scissors, cull mode, front face, topology within its
class, depth and stencil tests, vertex strides, depth bias, blend constants, stencil masks and reference, line width,
primitive restart, rasterizer discard. The key (`VkGfxKey`) holds the rest: the program's shader keys, the formats of
the vertex attributes the vertex shader reads, the attachments' formats, blending per target, the channel masks, the
sample count and mask, alpha to coverage, depth clamp, the polygon mode, the point size and the device's depth mode.
A pipeline is made on first use, on the replay thread, with dynamic rendering (no render pass objects), and kept for
the run in a hash table by key. A compute pipeline's key is its shader.

### The layout

One descriptor set per pipeline: each stage's bindings in its own range (`vk_shader.c` renumbers a module's bindings
into its stage's range), one layout per program (its shaders), shared by every pipeline of that program.

### Module variants

Vulkan checks the interface between stages and the vertex input types, where the console's driver does not. Three
cases in this game's shaders need the module changed for one pipeline (`vk_spirv.c`, on the SPIR-V words; a variant
is made once per shader and change, and the shader's own module is used when nothing changes):

- **Integer vertex formats.** The translation reads every attribute as `vec4`; an attribute whose format is an
  integer (`R8G8B8A8_UINT`, ...) must be read by an integer input (the validation layer's 08733). The variant retypes
  those inputs to `uvec4` or `ivec4` and puts a bitcast after each load, so the shader sees the same bits the
  console's `vec4` read gives.
- **A passthrough geometry program** copies all 32 generic outputs; Vulkan requires each input it reads to be written
  by the vertex program (VUID-RuntimeSpirv-OpEntryPoint-08743) and limits the total components (06272). The variant
  demotes to private variables the inputs the vertex program does not write and the outputs nothing reads after it.
  (The old project's translator patch 0019 did the same in its translator; here it is per pipeline, so one module
  serves every vertex program.)
- **Fragment programs** reading inputs no stage before writes and writing outputs to targets that are not set (the
  console drops them): those inputs and outputs become private variables.

A demoted input starts at (0, 0, 0, 1), the value a generic the stage before did not write has on the console (the
old project's 621e5b0 and its `vk_pipeline.c`: the ball trail's fragment program multiplies its opacity by such a w;
this page said "zeros" until 2026-12-08, and the variant left the variable undefined). The w is the bits of 1.0f in an
integer-typed input too: the console's attribute memory holds those bits whatever type the next stage reads them as.
The variant adds one `OpConstant` 0 and 1 per component type and an `OpConstantComposite` per vector or array type
(a geometry input is an array of vertices), and gives the private variable that initializer.
`--vk-unwritten-inputs 0` leaves it undefined as before, only to compare pictures. Components of a written generic
that the stage before leaves unwritten are the translator's part: it starts every generic output at (0, 0, 0, 1)
(`sm86-translator.md#attributes`).

A variant that cannot be made (a use of the variable the rewrite does not handle) is logged with the reason and the
shader's own module is used. The rewrite follows the SPIR-V 1.6 specification; for SPIR-V before 1.4 demoted
variables also leave the entry point's interface list.

### The pipeline cache

The driver's `VkPipelineCache`, read at the start from `<vk-cache-dir>/vk-pipelines-<vendor>-<device>-<driver>-<uuid>.bin`
(one file per device and driver; the driver checks its own header too) and written at the end of the run (replacing
the file whole). The log names the file and the bytes read and written.

## What the console does

NVN has no pipelines: the GPU's state is set by methods and shaders are bound per stage; nothing is compiled at draw
time (the game's shaders are already machine code).

## What we do the same and where we differ

- A first-time pipeline costs CPU on the replay thread. Measured (2026-12-07, RTX 5080, NVIDIA 621.47, route to the
  main menu, i9-11900K):

| Run | Cache | Pipelines | Time in all | Longest | Where |
|---|---|---|---|---|---|
| M4 | 12.5 MB read | 324 | 32.4 ms | 1.1 ms | spread, no frame over 20 ms from pipelines |
| M6 | empty | 324 | 229.9 ms | 11.4 ms | 17 at frame 1 (30 ms), 246 inside the court's load (140 ms), 12 + 12 + 8 later (about 11 ms each, no frame over 20 ms) |

  M6 emptied our cache only; NVIDIA's own shader cache on disk was warm, so a first run on a new PC costs more (not
  measured).
- Shaders: 378 loaded, 0 translated at run time, 0 missing on the route (`vk-shaders.md`).
- Compiling every one of the game's 35,045 shaders' pipelines ahead (as the old project's prewarm did) is not done:
  pipelines depend on draw state only known at run time.

## Options

`--vk-cache-dir DIR` (default `build/cache`); `--vk-skip KEYS` for debugging; `--vk-unwritten-inputs 0|1` (default 1:
a demoted input starts at (0, 0, 0, 1); 0 leaves it undefined, the behaviour before 2026-12-08).

## How to test it

`gfx-vk-spirv` (no GPU, `runtime/tests/test_vk_parts.c`): the variant of a fragment and a geometry module compiled
from GLSL, its demoted input a private variable with the (0, 0, 0, 1) initializer (the array one for each vertex),
none with the option off, none on a demoted output. `gfx-vk-replay` makes graphics pipelines (indexed 8-bit, quads,
textured) under the validation layer. The
live route under `--vk-validation 1` checks every pipeline the game makes (run L91: 0 messages); a cold run with a new
`--vk-cache-dir` measures creation.

## Known problems

- Pipelines are made on the replay thread on first use, not ahead on workers: a scene that makes many at once waits
  (the court's 246, inside its load screen today).
- No pipeline libraries or shader objects (`VK_EXT_graphics_pipeline_library`, `VK_EXT_shader_object`) to cut that
  cost; not needed on the route measured.

## Code files

| File | Contents |
|---|---|
| `runtime/gfx/vk/vk_pipe.c` | keys, layouts, graphics and compute pipelines, the cache file |
| `runtime/gfx/vk/vk_spirv.c` | module variants |
| `runtime/gfx/vk/vk_shader.c` | modules and their variants per shader |
