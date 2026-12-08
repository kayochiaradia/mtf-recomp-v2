# SM86 shaders: the container, the key, the extraction

## What it is

How the game's shaders are stored (NVN2's control section and code), the key a shader is known by everywhere (the
runtime, a run's dump, the static extraction, the translator's outputs), and how every shader of the game is found
without running it. Code: `sm86/front/container.py`, `sm86/front/bnsh.py`, `sm86/front/store.py`,
`tools/shaders/extract.py`, `tools/survey/shader_census.py`.

## How it works

### The container

A shader is a 0xd8-byte control section and a code area. Fields read (measured on the 686 shaders a run dumped,
2026-12-07; NVN1's layout, which mkw-recomp checked on another NVN2 game):

| Control offset | Field |
|---|---|
| +0x00 | magic `0x98761234` |
| +0x30 | 0xe0 in every BNSH copy (nxnative: the section's length in BNSH files, 0 in memory; its key hashes it as zero) |
| +0x38 | the instruction bytes, program header included: decoding stops there |
| +0x3c, +0x40 | the size and the start of the shader's own constants (bank 1, `c1`) in the code area; 0 in most |
| +0x44 | the code area's size (instructions, padding, c1) |
| +0x56 | the stage (u16): 0 vertex, 1 fragment, 2 geometry, 3 tess control, 4 tess eval, 5 compute, 6 task, 7 mesh |
| +0x58, +0x64 | compute: the workgroup size x, y, z and the shared memory bytes |
| +0x58.. | tessellation stages: 4 (control) / 7 (eval) at +0x58, bytes `00 00 02 02` at +0x5c, `01 09` at +0x64; the tessellation mode is not readable from them (NVN1 had mode, spacing and winding at +0x738/+0x73c/+0x744) |

A graphics stage's code starts with a 0x80-byte program header (SPH, `sm86-translator.md#the-program-header`); compute
code is bare. Instructions are 16 bytes.

### The key

`SHA-256(control section [0xd8 bytes] + code cut where the game's padding starts)`, hex: `shader_key`. The cut
(`code_length`) is the first all-zero instruction, or the start of another program's header right after a NOP
(low 16 bits `0x7918`). The runtime computes the same key (`runtime/gfx/nvn/nvn_shader.c` `code_length`) and names a
dumped shader `<key>.ctl` / `<key>.code`; the translator writes `<key>.spv` / `<key>.json`. So a shader the runtime
meets is found by name, with no table between them. The shader's own constants (bank 1, +0x3c / +0x40) are not in the
key: they lie past the cut, in the padding's place (107 of the 1,628 shaders of a tournament run), and both the runtime
and `from_area` take them from the whole code area when they fit in it (`<key>.c1`).

nxnative keys a shader differently (facts, its `shader_split.py` / `shader_binary.py`): the first 16 hex digits of
SHA-256(the first 0x48 control bytes with +0x30..+0x33 as zero + the whole code area, c1 and padding included). Over
this game both keys give 35,045 distinct shaders (`index.tsv`'s `nx_key` column).

### Finding them: the BNSH walk

The game's shaders are BNSH files inside the archive `42` (FSHA model shaders, `ssg_system`, VFXB effects, layouts,
`shader/`) and in the NRO's data. `bnsh.records` walks a BNSH as its tables say (facts read in nxnative's
`bnsh_shaders`; pointers relative to the BNSH): `grsc` at +0x60, the variation count (u32) at +0x7c and the table
(u64) at +0x80; a variation is 0x40 bytes with its program's pointer at +0x10; a program has 6 stage pointers from
+0x08 (vertex, hull, domain, geometry, pixel, compute) and NVN2 task / mesh pointers at +0x40 / +0x48; a stage
descriptor holds the control section's pointer at +0x08, the code area's at +0x10, the code length (u32) at +0x18 and
the control length (u32) at +0x1c. A descriptor whose control section has no magic, or whose code length differs from
the control section's +0x44, is an error naming the BNSH and the variation.

`tools/shaders/extract.py` writes every distinct shader into `build/shaders-static` through `ShaderStore` (the same
`<key>.ctl` / `<key>.code` / `<key>.c1` as a run's dump: `.c1` when the shader has constants, where BRX jump tables
live) and `index.tsv` (key, stage, folder, first file, nxnative's key). `ShaderStore.load`
refuses a file whose bytes do not hash to its name.

## What the console does

The game hands NVN the control section and the code's GPU address per stage (`nvnProgramSetShaders`); the console's
driver loads the code as it is. Nothing is translated.

## What we do the same and where we differ

- Same bytes, same key as the runtime (above).
- The census searched, until 2026-12-07, for any three words that looked like a stage descriptor (a control section's
  offset, a code offset, a length equal to its +0x44). That matched 98 places in `ssg_system` that are no descriptor
  (90 fragment, 5 geometry, 3 vertex keys), 75 of them code areas with no program header where they start, and gave
  35,143. The walk gives 35,045, nxnative's count in every folder (`docs/dev/game/rendering.md`).

## Options

`extract.py --game-dir build/game/<version> --out build/shaders-static --jobs N`; `shader_census.py` for counts only.

## How to test it

`python -m unittest discover -s tests -p "test_sm86_front.py"`: the key and the trim, c1, refused control sections,
the store, a made-up BNSH (the walk and a look-alike descriptor it must ignore), the program header's fields. On the
game: `uv run python tools/shaders/extract.py` prints 35,045 distinct shaders and 35,045 distinct nxnative keys.

## Known problems

- The tessellation mode (domain, spacing, winding) is not in the NVN2 control section where NVN1 kept it; the
  translator takes it as an option (`sm86-interface.md#specialization`).
- The compute c[0] layout of NVN2 (where a compute shader's texture handles sit) is in the control section but not
  read yet (nxnative names it `QueryAmpereComputeC0Layout`); one shader needs it (`sm86-translator.md#failures`).

## Code files

`sm86/front/container.py`, `sm86/front/bnsh.py`, `sm86/front/store.py`, `tools/shaders/extract.py`,
`tools/survey/shader_census.py`, `tools/gfx/shader_stats.py`.
