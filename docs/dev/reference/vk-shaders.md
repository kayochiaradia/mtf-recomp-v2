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
the test); the live route's end line counts loaded, translated and missing shaders.

## Known problems

- The compute program `2e1f4f9c...` takes its texture handle from a register: its translation fails
  (`sm86-translator.md#failures`), so its dispatches would be skipped (logged). The game makes it on the route to the
  main menu but never dispatches it there (0 draws or dispatches skipped, run L94). A binding whose handle comes from
  a bank of 3 or more (`bindless`, none in the game) is refused.
- Transform feedback is not translated (`sm86-translator.md#known-problems`).

## Code files

| File | Contents |
|---|---|
| `runtime/gfx/vk/vk_shader.c` | lookup, needs, renumbering, modules, run-time translation |
| `runtime/core/base/json.c/.h` | the JSON reader |
