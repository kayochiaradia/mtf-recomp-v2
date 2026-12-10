# Vulkan shaders: translated modules by key

## What it is

(Phase 5c.) How the Vulkan back end finds and loads the game's shaders: the SM86 translation's SPIR-V and interface
description per shader key (`sm86-translator.md`, `sm86-interface.md`), checked against the device, its bindings
renumbered into the pipeline's descriptor set, and a module made (`runtime/gfx/vk/vk_shader.c`).

## How it works

### Keys and folders

The front end names every shader by its key (`sm86-shaders.md#the-key`: SHA-256 of the control section and the
code). `--vk-shaders` is a `;`-separated list of folders searched in order (default `build/sm86/out/shaders` for
shaders the running game handed over, then `build/sm86/out/shaders-static` for the 35,045 extracted from the game's
files and translated ahead by `tools/shaders/translate_all.py`). A shader is looked up the first time a program that
uses it is drawn with.

### Interface files

Beside each `<key>.spv` the translation writes `<key>.json` (format 1, `sm86-interface.md#the-format`): the stage,
the bindings (constant banks, storage buffers, textures, images and their sampled types, written or atomic), the
vertex inputs and outputs it reads and writes (`generic` masks), whether a geometry program is a passthrough, the
workgroup size, the needs and the specialization constants. `runtime/core/base/json.c` reads it (a small reader for
files this project writes). The back end refuses a file of another format, a stage other than the front end's, or a
binding it does not implement (a bindless handle), with the reason.

### Loading

`vk_shader.c` reads both files, checks the needs against the capability table (`vk-caps.md#shader-needs`), renumbers
the module's bindings into its stage's range of the one descriptor set (`VK_STAGE_BINDINGS` each) and makes the
module. Vertex, fragment and passthrough geometry shaders keep their words for module variants
(`vk-pipelines.md#module-variants`). A refused shader's draws are skipped and logged once with the reason.

### Translations and front-end shaders

What is loaded is a translation: one per key and stage, with its module, interface and module variants. A
front-end shader (the game's, by run-unique id) keeps what is its own (its constants in bank 1, its control section,
read for a compute program's bank-0 table) and takes its translation's fields when that is loaded. Two front-end
shaders with one key and different constants share one translation: it is loaded once, not once each (before
2026-12-08 each loaded and kept its own module). A translation has a number (`tid`) that is the same for every
front-end shader with its key, which pipelines made ahead use (`vk-pipelines.md`).

`vk_shader_by_key(key, stage)` loads a translation by key alone, on any thread, before the game made a shader with
that key; the first front-end shader with the key then takes the loaded translation instead of reading its files
again (counted at the end of the run: "N loaded by key ahead of their first use, M shaders took one already loaded").
The key is checked where it enters: 64 lower-case hex digits and nothing else (the files' names are made from it),
the stage 0 to 5. A key with no files is looked for again at its next use; a refused one (a wrong stage, a need the
GPU lacks) is logged and stays refused. A translation that two threads ask for at once is loaded once: the second
waits for the first. A key being translated at run time (`--vk-translate`) is left alone by a load ahead.

A translation's module variants (`vk-pipelines.md#module-variants`) are made under a lock of its own, since
pipelines may be made on more than one thread; before 2026-12-08 the list of variants was grown without one (only
the replay thread made pipelines then).

### A shader not translated yet

`--vk-translate` decides: 0 skips its draws (logged); 1 (the default on a development PC) writes the shader's bytes
to the dump folder and runs `tools/shaders/translate_all.py` on that key on the `vk-translate` worker thread, the draws
needing it skipped until it is ready; 2 translates before the draw (replays: the picture of a frame does not depend
on timing). A player's PC has no translator: every shader is translated at setup.

## What the console does

The game's shaders are NVIDIA SM86 machine code, loaded into GPU memory and bound per stage; the console's driver
compiles nothing.

## What we do the same and where we differ

- Every shader the game uses is translated ahead (phase 5b); on the route to the main menu 378 are loaded, 0
  translated at run time, 0 missing (2026-12-07, M4).
- A translated shader reads the console driver's banks at the same offsets (`vk-backend.md#driver-banks`).

## Options

`--vk-shaders`, `--vk-translate`, `--shader-dump` (`gfx-backend.md`).

## How to test it

The self-test `gfx-vk-replay` loads its own two shaders through this path (their interface files are written by
the test); the live route's end line counts loaded, translated and missing shaders. `gfx-vk-shader-by-key`
(`runtime/tests/test_vk.c`): eight threads asking for two keys at once load each once and get the same translation; a
wrong stage, a key with no files, an upper-case digit, a `../` and a 63-digit key give none; eight threads asking for
16 module variants of one translation at once get one module per change and the translation holds 16 (with the lock
removed the test failed or crashed in 5 runs of 5); the replay's front-end shaders with the two keys then take the
loaded translations (the same module and `tid`), the third is loaded as before.

## Known problems

- The compute program `2e1f4f9c...` takes its texture handle from a register: its translation fails
  (`sm86-translator.md#failures`), so its dispatches would be skipped (logged). The game makes it on the route to the
  main menu but never dispatches it there (0 draws or dispatches skipped, run L94). A binding whose handle comes from
  a bank of 3 or more (`bindless`, none in the game) is refused.
- Transform feedback is not translated (`sm86-translator.md#known-problems`).

## Code files

| File | Contents |
|---|---|
| `runtime/gfx/vk/vk_shader.c` | translations and front-end shaders, lookup by id and by key, needs, renumbering, modules and their variants, run-time translation |
| `runtime/core/base/json.c/.h` | the JSON reader |

## Timing the translated shader load

Plan 15 P0, 2026-12-10, Windows 11, i9-11900K, RTX 5080, NVIDIA 621.47, avx2.
A local timing build of the shader-by-key device self-test loaded all 734 translated keys in sorted order on one
thread, with validation off. Each pass started a new process. The loader objects used the shader code from
9e35ac8. The key/stage list was generated before the run. Timers bracketed the two file reads together, the
interface parser, binding renumbering and module preparation, and the Vulkan module creation call.
The passthrough rewrite is included in preparation. Total time also includes lookup and bookkeeping.

| Pass | Loaded | Total ms | File reads ms | JSON ms | Prepare ms | Create module ms |
|---|---:|---:|---:|---:|---:|---:|
| First observed | 734 | 1606.7 | 1569.8 | 14.7 | 3.0 | 10.2 |
| Repeat 1 | 734 | 81.9 | 63.4 | 7.7 | 2.2 | 7.5 |
| Repeat 2 | 734 | 73.6 | 55.1 | 7.7 | 2.1 | 7.6 |

The filesystem cache was left under Windows' control. File access accounted for 97.7% on the first pass and
75?77% on repeat passes. These measurements support comparing a packed store with the loose files before
changing the JSON format. The experiment measured device-side setup from disk, with no match or frame rate sample.
