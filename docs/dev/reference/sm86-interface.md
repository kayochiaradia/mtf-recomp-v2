# SM86 interface: what the Vulkan back end reads beside the SPIR-V

## What it is

For every translated shader, `<key>.spv` (the module) and `<key>.json` (its description), both under `build/` (they
are made from the game's code). The description says what the module declares and where the console keeps it: which
constant word holds a texture's handle, which bank-0 words a storage buffer's address, the draw-time state the GLSL
assumed, and what the module asks of the device. It is the contract between phase 5b and the Vulkan back end (5c).
Code: `sm86/interface.py` (the description), `sm86/glsl/head.py` (bindings, written together with their GLSL
declarations), `sm86/spirv/features.py` (needs).

## How it works

### The key

The file name is the shader's key, `SHA-256(control section + code cut at the padding)`, the key the runtime computes
for every shader the game hands NVN (`sm86-shaders.md#the-key`). The back end looks a shader up by that name; no table
sits between the runtime and the translated files.

### The format

A JSON object (`FORMAT = 1`; a back end refuses a format it does not know):

| Field | Meaning |
|---|---|
| `format`, `key`, `stage`, `entry` | 1; the key; `vertex`, `tess_control`, `tess_eval`, `geometry`, `fragment` or `compute`; always `main` |
| `set` | always 0: every binding is in descriptor set 0 |
| `bindings` | the module's bindings in binding order (below) |
| `bindless` | whether any binding's handle comes from a bank of 3 or more (none in the game) |
| `io.inputs` | `{location, generic}` per generic input (location = generic index); fragment adds `interpolation`: `smooth`, `flat` or `noperspective` |
| `io.outputs` | `{location, generic}`, fragment `{location, target}` (colour target k at location k) |
| `io.builtins_written` | `Layer`, `ViewportIndex`, `PointSize` when the program writes them |
| `io.clip_distances` | how many clip distances the program writes |
| `io.patch` | `{location, patch_generic, direction}`: per-patch generic k at location 29 - k (`sm86-translator.md#attributes`) |
| `io.dropped_outputs` | outputs written but not translated, with why (address 0x5c; none in the game) |
| `state` | the stage's fixed state from the shader (below) |
| `specialization` | options and constants (below) |
| `needs` | what the module asks of the device (below) |
| `structured` | false when the program is a `switch (pc)` (slower to compile in a driver) |
| `spirv_bytes` | the module's size |

Bindings, numbered from 0 in this order:

| `kind` | Fields | The back end binds |
|---|---|---|
| `uniform_bank` | `bank`, `fixed_bytes` | constant bank N as a uniform buffer (declared as 4,096 `uvec4`, 64 KiB, std140); `fixed_bytes`: the byte offsets the program reads at a fixed address |
| `bank_words` | `bank` | the same bank as a read-only storage buffer of words, for reads at a computed address; reads past its bound range give 0 (the shader checks) |
| `storage` | `address {bank, byte}`, `written` | global memory as a storage buffer whose 64-bit address is at that bank-0 byte (low word, then high word); `written`: the program stores to it |
| `texture` | `type`, `handle {bank, byte}`, `bindless` | a combined image sampler (`sampler2D`, `sampler2DArray`, `samplerCube`, their `Shadow` forms, `sampler3D`...) whose NVN texture and sampler handle is the word at that bank byte |
| `image` | `type`, `handle`, `format`, `atomic`, `bindless` | a storage image; `format` `r32ui` for atomics, else none (read / write without format) |
| `viewport_fix` | none | a uniform buffer of 16 `vec4`, the back end's own: per viewport, the clip-space correction of one past the device's limits (`vk-caps.md#viewport-limits`); only a passthrough program that fans out by its viewport mask has it (last of its bindings) |

`state` per stage: compute `workgroup` [x, y, z] and `shared_bytes` (control +0x58, +0x64); every graphics stage
`local_memory_bytes`; fragment `targets_mask` (4 bits per target), `writes_depth`, `writes_sample_mask`, `kills`;
geometry `input_topology` and `input_vertices` (an option), `passthrough`, `invocations`, `output_topology`,
`max_vertices`, `output_streams` (the header's stream mask), `viewport_mask_fanout` (a passthrough program that writes
the viewport mask: one invocation per viewport, 16); tessellation control `output_vertices`; tessellation evaluation
`domain`, `spacing`, `winding` (options).

### Specialization

Draw-time state the GLSL depends on that the shader does not hold:

- **Options** (`sm86.glsl.Options`), fixed at translation; `specialization.options` holds the values used and
  `specialization.assumed` the ones chosen without the draw's state:
  - geometry `gs_input` (`points`, `lines`, `lines_adjacency`, `triangles`, `triangles_adjacency`; default
    `triangles`): the input primitive's vertex count is part of the GLSL. Assumed: the game's geometry programs (the
    atmosphere's and the 7 passthrough ones) draw triangles; to verify on the draws (5c: the topology of each draw
    that binds a geometry program).
  - tessellation evaluation `tess_domain` / `tess_spacing` / `tess_winding` (default `quads`, `equal_spacing`,
    `ccw`): NVN1 kept them in the program's control section (+0x738.. of its larger section); NVN2's 0xd8 bytes have
    no such fields (`sm86-shaders.md#the-container`) and where NVN2 keeps them is not established. Assumed; to verify
    on the draws, or in the control section of the program the game links with the evaluation program.
  A back end that meets a draw whose state differs asks for the shader again with those options (a translation
  takes 0.1 s on one core).
- **Constants**: vertex programs declare `POINT_SIZE` (constant id 0, float, default 1.0): the draw's point size,
  written to `gl_PointSize` before the program runs (a program that writes its own overrides it).

### Needs

Read from the module's capabilities and extensions (`sm86/spirv/features.py`), plus what the translator knows the
GLSL assumes (`Builder.needs`). The names are Vulkan 1.3's feature or property names:

| Need | Meaning |
|---|---|
| `geometryShader`, `tessellationShader`, `shaderClipDistance`, `shaderDrawParameters`, `shaderDemoteToHelperInvocation`, `multiViewport`, `shaderStorageImageReadWithoutFormat`, `shaderStorageImageWriteWithoutFormat` | the feature of that name |
| `subgroup:basic`, `:vote`, `:ballot`, `:shuffle`, ... | `VkPhysicalDeviceSubgroupProperties.supportedOperations` bit; the program's stage must be in `supportedStages` |
| `warp32` | the program's warp operations assume a subgroup of 32 lanes or more, a multiple of 32 (`subgroupSize`, or a required subgroup size of 32 with `subgroupSizeControl`) |
| `quad_lanes` | the program uses quad operations or the quad index (`gl_SubgroupInvocationID & 3`) as Vulkan's quad operations define it: `subgroup:quad` in the program's stage (fragment in the game). Assumption: the quad index is the fragment's place in its 2x2 quad (the "Quad Group Operations" order); to verify by 5c on each vendor with a derivative picture |
| `maxGeometryInputComponents>=128`, `maxGeometryOutputComponents>=128` | the passthrough program's 32 vec4 in and out (Vulkan guarantees 64 each way) |
| `maxPerStageDescriptorSampledImages>=N`, `...Samplers>=N`, `...StorageBuffers>=N`, `...UniformBuffers>=N`, `...StorageImages>=N` | the program binds more than Vulkan guarantees (16, 16, 4, 12, 4) |

Refused outright (the shader fails at the `needs` step): a capability the table does not know, any vendor extension,
float64, int64. Every program also assumes, without a per-shader need: a constant bank bound with the bank's real size,
at most `maxUniformBufferRange` (Vulkan guarantees 16 KiB; NVN's banks are up to 64 KiB; the back end logs a bank it cuts, `vk-caps.md#uniform-range`). A compute program's workgroup is checked too, though it is no need (`vk-caps.md#shader-needs`).

## What the console does

NVN binds constant banks, textures and storage by slot, and the driver patches what the program reads; there is no
per-shader description.

## What we do the same and where we differ

- Handles: the console reads a texture's handle from the constant word at draw time and so must the back end: the
  description names the word, not a texture.
- Options instead of the console's draw-time state for the geometry input and the tessellation mode (above).

## Options

`translate_all.py --out DIR` (default `build/sm86/out/<folder>`). `Options` from Python for other values.

## How to test it

`tests/test_sm86_translate.py` `PipelineTest` (a vertex program's description: format, key, set, outputs, its bank,
the point-size constant) and `NeedsTest` (the needs table on made-up modules: known, neutral, forbidden and unknown
capabilities, a vendor extension). On the game the counts are in `docs/dev/game/rendering.md#shaders`.

## Known problems

- `gs_input` and the tessellation mode are assumed (above).
- The needs of 3 tessellation programs are conservative: they read the lane id (`SR_LANEID`), which gives them
  `subgroup:basic` and `warp32`; in the two read by hand the value only feeds the hardware's attribute addressing,
  which the translation replaces with `gl_InvocationID`.
- No transform feedback description: the program has none, and the game calls no transform feedback procedure in
  the run to the main menu.

## Code files

`sm86/interface.py`, `sm86/glsl/head.py`, `sm86/spirv/features.py`, `sm86/pipeline.py`.
