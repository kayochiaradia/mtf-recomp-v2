# SM86 translator: program to GLSL to SPIR-V

## What it is

The offline translation of one SM86 program into a Vulkan 1.3 SPIR-V module and its description
(`sm86-interface.md`): decode, GLSL 4.6, libshaderc, SPIRV-Tools validation, the device needs read from the module.
Every graphics stage the game has (vertex, tessellation control and evaluation, geometry, fragment) and compute.
Standard SPIR-V only: no vendor extension, no float64 or int64, no subgroup size assumed. Code: `sm86/pipeline.py`,
`sm86/glsl/`, `sm86/spirv/`, `sm86/front/flow.py`, `flow_sim.py`; the tool `tools/shaders/translate_all.py`.

## How it works

### The steps

`Pipeline.run(shader)` (`sm86/pipeline.py`), timed per step:

| Step | What | Fails when |
|---|---|---|
| decode | header and instructions (`sm86-decoder.md`) | a word has no single class |
| translate | GLSL from the Builder's statements and the program's flow (`sm86/glsl/translate.py`) | an instruction or construct is not translated (`Unsupported`, named) |
| compile | GLSL to SPIR-V, target Vulkan 1.3, in-process libshaderc (`sm86/spirv/shaderc.py`) | glslang refuses the GLSL (a translator bug) |
| validate | SPIRV-Tools' validator for `SPV_ENV_VULKAN_1_3`, in-process (`sm86/spirv/validate.py`) | the module is not valid Vulkan 1.3 SPIR-V |
| needs | capabilities and extensions read from the module (`sm86/spirv/features.py`) | a capability not in the table, a vendor extension, float64 or int64 |

The SDK's libraries are found by `sm86/spirv/sdk.py` (`MTF_VULKAN_SDK`, `VULKAN_SDK`, the newest `C:/VulkanSDK/*`,
then the system's: Ubuntu's `libshaderc-dev` and `spirv-tools`). `translate_all.py --cli N` also runs the
`spirv-val` program on about N outputs: it has agreed with the library on every one checked (685 of 685 of a dump,
2,017 of the static set).

A program kept as a `switch (pc)` is compiled at `-O0`, a structured one at `-O`: measured, the optimiser made the
largest switch programs twice the size and up to 100 times slower to compile (`sm86/spirv/shaderc.py`).

### The program header

A graphics stage's code starts with a 0x80-byte header (SPH, Maxwell's layout kept by Ampere; fields as Ryujinx 1.3.2
`ShaderHeader.cs` reads them, MIT, facts). What the translator reads (`sm86/front/program.py` `Sph`):

| Word, bits | Field | Used for |
|---|---|---|
| 0, 10..13 | stage | the program's type (`SPH_TYPES`) |
| 0, 15 | kills pixels | the interface (`state.kills`) |
| 0, 24 | passthrough geometry | the passthrough program (below) |
| 0, 28..31 | stream mask | the interface (`state.output_streams`) |
| 1, 0..23 | local memory bytes | the local array's size |
| 1, 24..31 | per-patch attribute count | (read, not needed) |
| 2, 24..31 | threads per input primitive | geometry: invocations; tessellation control: output vertices |
| 3, 24..27 | geometry output topology | 1 points, 6 line strip, 7 triangle strip |
| 4, 0..11 | most vertices a geometry program emits | `max_vertices` |
| 6..13 | fragment input map, 2 bits per component of 32 attributes | interpolation: 1 flat, 2 perspective, 3 linear |
| 13..17 | output map, 1 bit per attribute word from 0x40 | not used: the outputs are the words the program stores |
| 18 | fragment targets, 4 bits per target | `state.targets_mask` |
| 19, 0 / 1 | writes the sample mask / depth | `state` |

A graphics program whose code starts without a header is refused by name (none in the game since the BNSH walk:
`sm86-shaders.md#what-we-do-the-same-and-where-we-differ`).

### Attributes

ALD / AST (load and store of attribute words, per vertex and per patch), IPA (fragment inputs), ISBERD and OUT
(geometry and tessellation) by byte address (Ryujinx 1.3.2 `AttributeConsts.cs`, `AttributeMap.cs`,
`InstEmitAttribute.cs`, MIT, facts; `sm86/glsl/attrs.py`):

| Address | Meaning | GLSL |
|---|---|---|
| 0x00..0x0f, 0x10..0x17 (per patch) | tessellation levels | `gl_TessLevelOuter[k]`, `gl_TessLevelInner[k]` |
| 0x18.. (per patch) | per-patch generic k | `patch_attr<k>` at location 29 - k (below) |
| 0x60 | primitive id | `gl_PrimitiveIDIn` (geometry) or `gl_PrimitiveID` |
| 0x64, 0x68 | layer, viewport index | `gl_Layer`, `gl_ViewportIndex` |
| 0x6c | point size | `gl_PointSize` |
| 0x70..0x7f | position | `gl_Position` (`gl_in[v]` / `gl_out[gl_InvocationID]` as the stage has it) |
| 0x80..0x27f | generic k = (a - 0x80) / 16 | `in_attr<k>` / `out_attr<k>` at location k |
| 0x2c0..0x2df | clip distances | `gl_ClipDistance[k]` |
| 0x2e0, 0x2e4 | point coordinate | `gl_PointCoord` |
| 0x2f0, 0x2f4 | tessellation coordinate (evaluation) | `gl_TessCoord` |
| 0x2f8 | instance id (vertex) | `gl_InstanceIndex - gl_BaseInstance`: Maxwell's does not include the base instance |
| 0x2fc | vertex id (vertex) | `gl_VertexIndex` |
| 0x3a0 | viewport mask (passthrough geometry) | one invocation per viewport bit |
| 0x3fc | front facing | all ones or 0 |
| 0x5c | written by vertex programs, meaning unknown | dropped and listed in the interface (none of this game's) |

Rules: a fragment perspective input arrives multiplied by w; the pattern `IPA a[0x7c]`, `MUFU.RCP`, `IPA` generic,
`FMUL` by 1 / w is folded to the interpolated value (mkw-recomp), otherwise the input is multiplied by
`gl_FragCoord.w` as Ryujinx does. Vertex indices from ISBERD are bounded (`index < gl_in.length() ? index : 0`). A
tessellation control program writes its own invocation's outputs. Per-patch generics take locations from 29 down so
the control and evaluation programs, translated apart, agree; a collision with a per-vertex location is refused by
name. From 29, locations 0..29 stay inside the 120 per-patch output components Vulkan guarantees
(`maxTessellationControlPerPatchOutputComponents`, the RTX 5080's too: 30 vec4 locations). With 31 the stadium
grass (control `d2c0871c...` writes patch generic 0, evaluation `5db2b7a4...` reads it) lost the RTX 5080 two to four
seconds after its first draw, a page fault with no shader named, in every run; with 29 it draws (`symptoms.md`). The
old project's translator picked free locations when it linked the stages (Ryujinx's way), low ones. Whether the
validation layers flag a per-patch location of 31 was not checked (their location table names the per-vertex
limits). The vertex stage writes `gl_PointSize = POINT_SIZE` (a specialization constant) first and `gl_Position =
(0, 0, 0, 1)` before the program: components a program leaves unwritten are 0, 0, 0, 1 on the console. The same holds
for generics: every generic output a vertex, tessellation or geometry program declares starts at (0, 0, 0, 1) before
its body (`initial_outputs`; a tessellation control program its own invocation's vertex), so a component the program
never writes reaches the next stage as on the console, not undefined (the old project's 621e5b0: the ball trail's
fragment program multiplies its opacity by an input w the vertex program does not write). A geometry program's outputs
start so once, not again after each `EmitVertex` (GLSL leaves them undefined after an emit; what the console keeps there
is not known; none of the game's geometry programs was seen to rely on it). An input no stage writes at all is the
pipeline's part (`vk-pipelines.md#module-variants`).

The passthrough geometry program (header word 0 bit 24, 7 of the game's) hands its input primitive on: without
NV_geometry_shader_passthrough the translator emits it itself, copying all 32 generics and the position, applying the
layer and viewport mask the program wrote (its body runs first, from `LEPC`/`BMOV` to `OUT.FINAL` at its at-exit
handler; an at-exit handler that does anything else is refused).

One multiword ALD takes all components from the same vertex. Its index register may also be an
early destination. For an input array the translator then writes that destination last. Without this
ordering, loading x could change the vertex used for y, z and w. The synthetic test covers geometry
and both tessellation stages with the address in each of the first two destinations.

### Viewport mask and layer

A viewport mask (attribute 0x3a0) fans the primitive out over 16 invocations, invocation k emitting a copy to viewport
k when bit k is set. One of the game's 104 passthrough geometry programs (`b1b42244...`, the shadow casters' program)
writes the mask and no layer; the six others write the layer. On the console each copy goes to the viewport of its bit
and to the layer of the same number (NVIDIA's viewport-relative layer). Measured on frame 2500 of the tutorial
(2026-12-07, `--vk-trace`): the 441 draws with that program have viewports 1-3 equal to the rectangles of the
single-layer draws into layers 1-3 of the 4-layer cascade array; with every copy in layer 0 Mario's shadow lay about
600 pixels beside him. So a program that writes the mask and no layer writes `gl_Layer = gl_InvocationID % N` as well
(`passthrough_main`; its interface says `layer_is_viewport`; a geometry stage may write the layer in core Vulkan).
The back end logs once when a pass has fewer layers than the viewports used. Each copy's position is then moved by
its viewport's coefficients (`vec4 vpfix.k[16]`, the `viewport_fix` binding): the identity unless the game's viewport
is past the device's limits (`vk-caps.md#viewport-limits`); `Options.viewport_fix = False` leaves both out. Other
programs carry nothing for it: the back end gives the pipelines that need it a module variant with the correction
pushed (`vk_spirv_position.c`).

### Control flow

Every branch target starts a `case` of a `switch (pc)` in a loop: correct for any flow. When the branches nest, flow.py
turns them into if / else and do / while (SavageWindRecomp's idea, mkw-recomp's code); a structuring is used only when
`flow_sim` runs it against the branch graph on 4 sets of branch outcomes and the same instructions run. A subroutine
with one caller is inlined, one called from several places is copied into each call (`subroutines.py`). Loops stop
after `LOOP_CAP` passes (0x1000; compute 0x10000), so a wrong structuring cannot hang the GPU.

The flow check (`translate_all.py --flow-seeds 16`) asks again with 16 outcome sets: a structured program that runs
other instructions on any of them is a `DIFF` and fails the gate. It found one on 07/12/2026 (VS `bbf5b551...`: a
jump into the other part of an if, which mkw-recomp's structuring accepted); flow.py now refuses that shape
(`_check_gotos`) and the program stays a switch.

### EXIT

BRA and EXIT carry a predicate operand of their own besides the guard (`@!P0 EXIT P1`): the jump or the exit happens
when both hold. ptxas writes it after a `KILL` to end the lanes it killed: `@P1 KILL` on `P1 = t > 0 && !P0`, then
`P1 = t > 0` and `@!P0 EXIT P1`, so a lane that failed the test without being killed (`t == 0`) goes on to the program's
last EXIT with its outputs computed. A fragment EXIT exports the output registers as they stand (four per target
written in the header's output map, then the depth), which is why reading the exit by its guard alone is wrong in a
way that shows: the lanes export registers the program had not written yet. Measured 2026-12-07 (census of the 35,045
programs): 716 fragment programs have a guarded EXIT with its own operand; none has the operand without a guard, no RET
has one. In this game the grass court's shell program (`8386419e...`, instance 0 is the ground, instances 1-3 the
blades) wrote zeros to its four G-buffer targets wherever the ground's test failed, about half the court: black holes
between the blades (`symptoms.md`). mkw-recomp's translator, where ours came from, reads EXIT by its guard alone too.

### Instructions

The Builder (`sm86/glsl/builder.py`) dispatches by mnemonic through a table (`OPS`); an instruction it does not name
fails with its class. Registers are `uint`, predicates `bool`, floats through `uintBitsToFloat`. Families (each file
names its sources): arithmetic, compare, conversion and packing (`alu.py`), constant banks, global, shared and local
memory (`mem.py`), textures and images (`tex.py`), threads, warps and special registers (`thread.py`).

- No 64-bit integers: carries through `uaddCarry`, wide products through `umulExtended` / `imulExtended`, funnel
  shifts on `uvec2` pairs (`U64_FN`), so a device without `shaderInt64` runs every program.
- Global memory is a storage buffer per base address the program reads from bank 0 (the interface's `storage`
  bindings); an address that matches none is found at run time among them (`gfind`).
- A texture is named after the constant word holding its handle, `c[bank][index * 4]` (`t<bank>_<index>`); a handle
  sampled as two sampler types or from an unrecognised register source is refused by name. Register packing of TEX/TLD4 sources is
  Mesa NAK's (`nak_nir_lower_tex.c`, MIT, facts); `.SCR` with a lod uses the same split (hypothesis: to check on a
  picture).
- Warp operations (SHFL, VOTE, MATCH, REDUX, HMMA, LDSM, MOVM) act on the 32-lane logical warp inside the subgroup
  (`WARP_FN`): they need a subgroup of 32 or more lanes, a multiple of 32 (`warp32`). A SHFL confined to a quad
  (segment mask 0x1c, clamp 3) is a quad operation instead: `.BFLY 1 / 2 / 3` are Vulkan's quad swaps
  (`subgroupQuadSwapHorizontal` / `Vertical` / `Diagonal`), other forms a shuffle inside the quad (`SHFL4_FN`).
  FSWZADD picks its coefficients by the quad index (`gl_SubgroupInvocationID & 3`). Both need only quads
  (`quad_lanes`): the game's derivatives, `SHFL.BFLY 1` beside FSWZADD 1,100 times in 428 fragment programs, the
  only quad form it uses.
- Values are `precise`: no FMUL + FADD fused by the driver, so a depth pre-pass and its colour pass compute the same
  position bits.
- IABS is written as x times its sign (`x * (uint(int(x) >> 31) | 1u)`), not `abs()`: see [Integer abs](#integer-abs).

### Shared memory

A program's shared memory is a `uint` array of the size its control section gives, plus one spare word: every access
goes through `SMEM(i)`, which sends an index past the end (and a negative one, which wraps past it) to the spare word.
The console lets a program read outside its shared window without stopping; Vulkan leaves such an access undefined, and
NVIDIA with shader error reporting on (`VK_NV_device_diagnostics_config`) stops the GPU on it ("Out-Of-Range Address
Error", measured 2026-12-07: the SDF font compute `f8a28ef8...` reads the row above and below each pixel of its 16x16
tile at word `(lid.x * 64 + lid.y * 4 +- 64) / 4`, past both ends of its 1 KiB array at the tile's edges; the values
read there are used only for pixels whose distance is not 0 or 1). What the console's hardware returns for such a
read is not known; the spare word returns what an earlier out-of-range store left there, 0 at first (assumption: the
pixels that read it are on the tile's border, where the game's own result is not used).

### Integer abs

NVIDIA's compiler (driver 621.47 on an RTX 5080, measured 2026-12-07; mkw-recomp measured 610.74 and 621.24 on an RTX
2070 SUPER) narrows an `abs()` of a small select (0 / -1, -1 / 0 / 1) to 16 bits (`PRMT 0x9910`, `IABS`,
`PRMT 0x7710`) and writes an all-zero 16-byte instruction just before and just after it. The GPU executes the zeros:
"Shader Instruction Error" in Aftermath, `instruction pointer (invalid)` in `VK_EXT_device_fault`, the device is lost.
In this game: the main menu's particle vertex program `4f1836a3...` (`uint(abs(int(c ? 0u : ~0u)))`, the game's own
IABS), the device lost about 2 s after the menu opened, every run. The compiler also reads `x < 0 ? -x : x` and
`(x ^ m) - m` as that IABS (measured: the zeros stayed); the product `x * sign` it leaves alone (measured: no zero
slot in any of the 667 compiled programs of the run to the main menu, the menu draws). Ported from mkw-recomp
(`sm86/translate/glsl/alu.py`, MIT, 6de36c19). How it was found: `vk-backend.md#a-lost-gpu`.

### Indexed constant banks

In the 1.1.1 set, 360 LDC instructions in 255 programs have mode 2 (`.IS`). All are 32-bit loads with
immediate slot and byte offset zero. The high 16 bits of the address register select the additional
slot and the low 16 bits give the additional byte offset. `mem.py` separates the additions. `head.py`
selects among the bounded word views declared by the shader, including its inline constants (slot 1)
and the immediate slot. Missing slots and words outside a view read zero. An ordinary LDC continues
to use the entire address register. Other indexed modes and widths have no samples here and raise
`Unsupported` instead of silently performing a direct load. Programs using these loads need fresh
translations and a fresh pack. The guest shader key alone does not change when the translator changes.
See [the grass draw](../../research/rendering-performance-20261217.md#the-missing-grass-draw).

### Indexed compute textures

The compute control section gives the counts used by `vk_exec_bind.c` to build bank 0. After the 16-byte header,
push data rounded to 16 bytes and 16 bytes per uniform or storage buffer, the combined texture table holds
one handle every eight bytes. `Shader.compute_textures` checks the declared total including separate textures,
samplers and images. A table over 32 slots or one with inconsistent metadata is unavailable to indexed sampling.

For a 2D compute sample with explicit or zero LOD, the translator follows an unguarded eight-byte scaled ULEA
and an indexed 32-bit ULDC in the same block. It saves the byte address before the load overwrites the index.
Every case reads a fixed combined sampler through the existing Vulkan bindings. The shader still sees the
loaded register for arithmetic. Overwrites and jump targets invalidate the association. A low ULEA with carry
sets its uniform predicate for the high word of the output buffer address. See the
[layout comparison](../../research/runtime-review.md#compute-texture-follow-up).

### Float to integer

F2I gives the end of the integer's range for a value past it, and 0 for a NaN. GLSL leaves both undefined, and a clamp
to 2147483647.0 or 4294967295.0 does not help: neither is a float, so the constant is the power of two above it.
The 32-bit forms compare with the powers of two, and a NaN fails every compare; U16 and U8, whose ends are floats, use
one `NClamp`. Until 2026-12-31 the clamp was GLSL's, and a NaN or a large value was the host GPU's.

### The expression test

`tests/test_sm86_expr.py` runs the register instructions: 30 random words of each class, their GLSL compiled as C++
by the gate's clang, on 16 random register states each, against a model in Python written from PTX's and NAK's
descriptions. It compares every register and predicate, plain and uniform. The model covers IADD3, IMAD (the low
word), LEA, LOP3, PLOP3, SHF, SEL, IABS, IMNMX, PRMT, FLO, ISETP, FSETP, FSET, FMNMX, FADD, FMUL, FFMA, FSEL, F2I, I2F,
I2FP, FRND, P2R, R2P and their uniform forms; the class table in the test says which fields it pins. It does not run a
GPU, and it does not cover textures, attributes, memory, transcendental functions, the f16 instructions or the control
flow.

### Failures

A failure carries its step and a reason (`Result.step`, `Result.detail`); `translate_all.py` groups them by cause
(the reason with numbers as N) with a count and one key each. The gate accepts only the causes listed in
`KNOWN_GAPS` (`tools/shaders/translate_all.py`). The list is empty after the indexed compute correction.

## What the console does

The GPU runs the SM86 code directly; NVN2 binds constant banks, textures (by handle) and storage, and sets the draw's
state (topology, tessellation mode, point size, transform feedback).

## What we do the same and where we differ

- Same instructions, same results up to the differences named in each file (rounding of transcendental functions
  is the host GPU's).
- FMUL.RZ (rounding towards zero) and .FTZ on arithmetic are left out: GLSL has neither. FMUL.RZ is 344,135 of the
  static set's FMULs, in 28,935 programs (`build/shaders-static`, 2026-12-31): the last bit of the product can differ.
  With .FTZ the console turns a denormal result into zero and we may keep it; compares (FSETP, FSET) do flush.
- The draw-time state a program's GLSL depends on is an option (`sm86-interface.md#specialization`).
- No vendor extension: the passthrough geometry program and the viewport mask are emulated (above), not
  `NV_geometry_shader_passthrough` / `NV_viewport_array2`.
- Register handles outside the indexed compute case above remain unsupported.

## Options

`sm86.glsl.Options` (`gs_input`, `tess_domain`, `tess_spacing`, `tess_winding`; `init_outputs`, default True: generic
outputs start at (0, 0, 0, 1), False only to compare pictures with the translation before 2026-12-08;
`viewport_fix`, default True: a passthrough program that fans out by its viewport mask corrects each copy's position,
`#viewport-mask-and-layer`).
`translate_all.py`: `--shaders` (default `build/shaders`), `--out` (default `build/sm86/out/<folder>`), `--jobs`,
`--flow-seeds`, `--cli N`, `--only PREFIX`, `--glsl` (also write the GLSL of each, under `build/`), `--spec`, `--check`.

## How to test it

`python -m unittest discover -s tests -p "test_sm86_*.py"`: the translator on synthetic programs built from field
names (`tests/test_sm86_translate.py`: vertex outputs and the dropped word, unwritten output components starting at
(0, 0, 0, 1), carries and 64-bit shifts without int64,
the w fold, geometry inputs and emission, the passthrough program and a refused at-exit handler, tessellation levels
and patch locations, tessellation coordinates, texture handles and the descriptor limit, the needs table on made-up
modules, the validator against the program, a vertex program's interface), the flow structuring and its refusals
(`tests/test_sm86_flow.py`), and the arithmetic against a model of each instruction (`tests/test_sm86_expr.py`,
[the expression test](#the-expression-test)). On the game: `uv run python tools/shaders/translate_all.py [--shaders
build/shaders-static] --cli 2000`; the gate runs `--check` over a dump (step 11).

## Known problems

- The geometry input topology and the tessellation mode are options, not read from the draw (assumed: triangles;
  quads, equal spacing, counter-clockwise): `sm86-interface.md#specialization`.
- `.SCR` texture sources with a lod follow NAK's split for the other forms (hypothesis until checked on a picture).
- Transform feedback is not translated: the game looks up NVN's transform feedback procedures but calls none in the
  run to the main menu (`build/logs/<run>-nvn.tsv`); a program carries no layout for it.

## Code files

`sm86/pipeline.py`, `sm86/glsl/` (`translate.py`, `builder.py`, `head.py`, `attrs.py`, `alu.py`, `mem.py`, `tex.py`,
`thread.py`, `subroutines.py`, `common.py`), `sm86/front/flow.py`, `sm86/front/flow_sim.py`, `sm86/spirv/`,
`tools/shaders/translate_all.py`, `tests/test_sm86_translate.py`, `tests/test_sm86_flow.py`.
