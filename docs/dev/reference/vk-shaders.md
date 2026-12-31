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

`vk_shader.c` takes the translation from its folder's pack when that has one in use (`#the-pack`), else reads both
files; either way the interface description reaches one function (`iface_apply`) as the same struct (`VkIface`), which
checks the format, the stage and the bindings, then the needs against the capability table (`vk-caps.md#shader-needs`);
it renumbers the module's bindings into its stage's range of the one descriptor set (`VK_STAGE_BINDINGS` each) and
makes the module. Vertex, fragment and passthrough geometry shaders keep their words for module variants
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

### The pack

`<folder>/shaders.pack` holds every translation of a folder in one file, written by `tools/shaders/pack.py`
(`tools/shaders/translate_all.py` runs it after every run that writes translations, for any folder; the static
extraction of all the game's shaders has one too, read differently: `#the-static-pack`). The idea is mkw-recomp's
(MIT, `docs/research/shader-pack.md`); the format is this project's, little endian:

- header 16 bytes: `MTFSHPK\0`, version (1), count; then count entries of 56 bytes sorted by key: the key (32
  bytes, binary), the offset of its data (8), the bytes of SPIR-V (4), of its record (4), of the loose `.json` (4), the
  stage (1: vertex 0, fragment 1, geometry 2, tess control 3, tess evaluation 4, compute 5), 3 zeros;
- an entry's data is its SPIR-V, then its record, each padded to 8. The record is the interface description already
  read: a 40-byte head (stage, binding count, flags `writes_depth` `kills` `layer_is_viewport` `passthrough`, the
  geometry input class, format, the targets mask, the generics read and written, shared bytes, workgroup, the lengths of
  the two texts that follow), then 40 bytes a binding (`VkBinding`'s fields), the needs as NUL-ended names, and the
  text of a refusal the JSON reading decides (a kind this build does not implement, a bindless handle) when there is
  one. `runtime/gfx/vk/vk_shader.c` `iface_from_json` and `tools/shaders/pack.py` `iface_record` are the same reading;
  `tests/test_shader_pack.py` holds the Python to one fixture and to the C sources' tables, and `gfx-vk-shader-pack` holds
  the C reader to the same bytes.

A translation the record cannot hold (a needs list over 255 bytes, a stage name this build does not know, a file that is
not JSON) is left out and the loose files serve it, as they serve every key a pack lacks (a run-time translation, a
key made since).

The runtime reads a pack whole when the device exists (`vk_pack_open_all`: one read, then the checks: the magic and
version, every entry inside the file, keys in order, stages 0 to 5) and **uses it only if no loose file of a key it
holds has another size than the pack recorded**: the file is then older than its folder, the reason is logged
(`vk shader pack: ... is older than its folder (<file> is N bytes, the pack's M)`) and the folder's loose files are read as
before. A cut or changed pack is refused with the reason in the log (`cannot be used (...)`), and one whole pack with one
record that does not add up refuses only that translation (`its record ... cannot be read`: its loose files are
read). The pack carries no checksum: a flipped byte in SPIR-V or a record is not seen until the module is made (the
module's magic and instruction lengths are checked then); the loose files have none either. The platform layer gives no
file times, so the size is the comparison; the translator writes the pack again after each run, so a retranslated key
leaves no older pack. The pack holds the game's translations: it stays under `build/`.

The pack's memory (11 MB here) is given back when the preload is done (`vk_pack_close_all`): later lookups find none and
the loose files serve any key a pack did not.

### The static pack

`build/sm86/out/shaders-static` holds every shader of the game translated ahead (35,045 translations, 70,088 loose files).
A shader that no earlier run drew and that is not in the pipeline key list used to be read from there as two loose files
and its JSON parsed on the thread that draws: in the run of 2026-12-11 (main at ff1d6a6, the key list left from an older
build) 15 translations were loaded at first use, 8 to 18 ms each, 131.6 ms in all, 13 of them in one burst at 87.9 s
(a hitch of about 115 ms). Listing that folder takes more than two minutes on the disk it was measured on, so nothing
can scan it at a start. It has a `shaders.pack` of its own (the same format, `translate_all.py` and `pack.py` write it
for any folder) and the runtime reads it differently from the 10 MiB one:

- A pack over 64 MiB (`g_lazy_over`; the run's own is 10 MiB) is opened lazily: the header and the index (35,045 x 56
  bytes, 1.9 MiB) are read and checked, the file handle stays open, and a lookup finds the entry by binary search and reads
  its SPIR-V and record with one positioned read (`plat_file_pread`: an overlapped read at an offset on Windows, `pread`
  on Linux, one handle for every thread; the platform layer already had it, so no mapping was added). The record is the
  same binary record, so no JSON is parsed. It is not preloaded and its bytes are not kept: a translation costs memory
  only once it is used.
- Stale rule. The pack of a small folder is checked against a listing of its folder at the start (`#the-pack`), which
  cannot be done here. A lazy pack is checked per entry at its first use instead: the entry's loose `.spv` and `.json`
  are opened and their sizes compared with the sizes the pack recorded (two opens, no read). A loose file that is absent
  is fine (the pack alone holds the translation), one of another size means the pack is older than that file, and then
  that entry is read from its loose files, with a log line for the first (`is older than its folder`) and a count at the
  end of the run. Why this is enough: the translator writes the pack again after every run that writes the folder
  (`translate_all.py`), so a loose file that is not what the pack recorded can only come from a tool that wrote a
  translation without the pack; a file of the same size and other content is not seen, as with the small pack's check.
  A pack that is cut, has another magic or version, an entry past its end or an index out of order is refused at the
  start as before (the index is read whole and checked in 0.8 ms).
- `--vk-shader-preload 0` restores the loose-file path for both packs: no pack is opened.
- The end of the run says what the lazy pack served: `vk shader pack: <folder>/shaders.pack: N first uses read from it
  (X ms in all, longest Y ms), K refused as older than their loose files`.
- Writing it: `pack.py` reads every `.json` into its record and only measures the `.spv` in a first pass (8 threads),
  then writes the file under a temporary name in chunks of 256 translations and replaces the pack at the end, so memory
  stays at the records plus one chunk. Measured on 2026-12-11 (warm file cache, 8 threads): 35,044 translations (the 35,045th
  is the known failure with no files), 654.5 MiB (686,291,320 bytes; the index is 1.9 MiB of it), written in 42 s. That is the cost to a player's
  install of making the static extraction's pack, on top of the extraction and its translations; the loose files stay
  (`vk-translate` and the stale rule read them).

Measured the same day on the practice court route (`run_court.py 1 2`, 127 s, main at ff1d6a6 merged, the version 1 key list of
`build/cache`, 2,466 records), the file cache warm because the pack had just been written from those files, so these are
not cold numbers and the 8 to 18 ms of the 2026-12-11 morning run could not be reproduced: with the pack file moved aside
(the earlier behaviour) 3 runs loaded 26, 0 and 0 translations at first use on the draw thread (6.1 ms in all, longest 0.4 ms
in the first run) and the prewarm's 1,123 loads from the static folder took 222 to 227 ms (0.2 ms each, warm); with the pack,
4 runs loaded 0 at first use, and the 1,123 translations were read from it in 90.5, 94.3 and 97.8 ms (0.08 to 0.09 ms
each, longest 0.21 ms; 0 refused). `loading took` lines after 15 s: 0 in all 7 runs. First frame (`present_ms` of frame
1): 786.0 (first run, cold), 441.5, 437.3 ms without the pack; 396.2, 420.4, 427.7 ms with it. Pipelines made on the draw
thread: 194, 160, 150 without; 150, 196, 154 with. Frames over 40 ms after the first 15 s: 24, 28, 15 without; 18, 20, 16
with (the longest 680 to 895 ms in both, at the same places, none of them a translation load). A cold first use (a file
the disk has not read since the start) was not measured: it needs a restart of the machine; the read is one positioned
read of about 18 KB from one file instead of two reads in a 70,000-file folder.

### Loaded at the start

`vk_shader_preload.c` (`--vk-shader-preload 1`, the default) reads the packs when the device exists and starts
background threads (below normal priority, the count of the prewarm's: `--vk-prewarm-threads`, else half the logical
processors less one, 1 to 6) that take the keys of the packs held in memory in turn and load each translation by key
(`vk_shader_preload_one`, the loader of `#translations-and-front-end-shaders`). Plano 15 measured 88 loads of 7 to 9 ms
each on the replay thread in a play session, half a frame each; with the preload a draw finds its shader loaded. A
draw that needs a translation no thread has reached loads it itself; one being loaded is waited for, never loaded
twice. The preload logs how many it loaded, refused and how long it took; a refusal is said for the first eight, then
counted. The end of the run logs how many translations were loaded at first use, by the pipelines made ahead and by
the preload, each with its time (`vk shader: translation loads: ...`). `--vk-shader-preload 0` restores the earlier
behaviour exactly: no pack read, every translation read from its loose files at its first use.

The static pack is held and loaded whole only by Setup (`--prepare-graphics`), which makes every program's parts, and
only when `vk_shader_preload_budget` finds the memory. A start reads from it by key, the listed pipelines' shaders on
the prewarm's threads and a new draw's on the draw thread (2026-12-22, warm file cache: 332 of them in 23.9 ms, the
longest 0.3). From 17 to 22 December a start loaded all 35,045: a translation is kept twice, our words and the driver's
module, about 1.4 GiB together, and a match used 693 of them. A cold disk was not measured.

Without a pack in use nothing is preloaded (the log says so): to learn the loose files' stages their JSON would have
to be read, which is the cost this removes; `tools/shaders/pack.py --dir <folder>` makes the pack.

### On a hard disk

The listed pipelines' translations lie all over the 655 MiB pack (its order is the keys'), and by key each is a seek of
about 10 ms on a hard disk whose cache is empty. When the pack's drive reports a seek penalty (`plat_path_seeks`:
`IOCTL_STORAGE_QUERY_PROPERTY` on Windows, `queue/rotational` on Linux; a drive that does not say counts as none), the
first `vk-prewarm` worker reads the listed entries once in the file's order, those at most 512 KiB apart in one read,
before any worker asks for one. The bytes are dropped: the system's file cache serves the reads by key that follow, which
are the same as ever, with the same checks and the same pipelines in the same order. `--vk-shader-disk-order auto|on|off`
(default auto). On an SSD nothing changes. After SavageWindRecomp's `cache_pack.c`, which reads its whole pack.
The gain on a hard disk is not measured.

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

`--vk-shaders`, `--vk-translate`, `--shader-dump` (`gfx-backend.md`); `--vk-shader-preload 0|1` (default 1: the packs
read and every translation loaded at the start on background threads; 0: neither, each translation read from its loose
files at its first use, as before 2026-12-11; menu: Advanced, Shaders). `tools/shaders/translate_all.py --pack
auto|yes|no` (default auto: the pack of any folder, and after a run over some keys only when the folder has one).

`--vk-shader-disk-order auto|on|off` (`#on-a-hard-disk`).

## How to test it

`gfx-vk-shader-pack-order` (no GPU): the reads sorted, neighbours joined, a repeated entry read once, two packs apart;
`gfx-vk-shader-pack-lazy` also reads the golden pack's entries ahead and counts the bytes.


The self-test `gfx-vk-replay` loads its own two shaders through this path (their interface files are written by
the test); the live route's end line counts loaded, translated and missing shaders. `gfx-vk-shader-by-key`
(`runtime/tests/test_vk.c`): eight threads asking for two keys at once load each once and get the same translation; a
wrong stage, a key with no files, an upper-case digit, a `../` and a 63-digit key give none; eight threads asking for
16 module variants of one translation at once get one module per change and the translation holds 16 (with the lock
removed the test failed or crashed in 5 runs of 5); the replay's front-end shaders with the two keys then take the
loaded translations (the same module and `tid`), the third is loaded as before. `gfx-vk-shader-pack-lazy` (no GPU): the same golden pack read lazily (the size threshold lowered): only the index held,
not listed for the preload, an entry read at its first use equal to the eager reading's, an entry whose loose file is
another size refused alone, a cut pack or an entry past the end refused at the start, the handle given back by
`vk_pack_shutdown`. `gfx-vk-shader-pack` (no GPU,
`runtime/tests/test_vk_pack.c`): a pack of two translations written by `tools/shaders/pack.py` (the same bytes
`tests/test_shader_pack.py` checks the writer against) is read back, each record's fields and a record's refusal text
as written, a key the pack lacks and a folder the list lacks give none, the memory given back gives none, and the
pack is refused (loose files read) when a loose file has another size, it is cut, its magic, version, count, a stage or
an offset is wrong or its index is out of order; a whole pack with one bad record refuses that translation only.
`tests/test_shader_pack.py`: the writer's bytes, the record's fields and defaults, what it leaves out, and that its tables
are the C sources' (the binding kinds, the stage names, the limits). With a game's translations a comparison of each
translation read from its pack against its loose files was run once by hand on 2026-12-11 (`#timing-the-translated-shader-load`).

## Known problems

- The audience program needs 32 sampled images and samplers in its compute stage, subgroup shuffles and a
  32-lane warp. See [indexed compute textures](sm86-translator.md#indexed-compute-textures). Devices below these
  limits still refuse the shader. General bindless handles from a bank of 3 or more remain unsupported.
- Transform feedback is not translated (`sm86-translator.md#known-problems`).

## Code files

| File | Contents |
|---|---|
| `runtime/gfx/vk/vk_shader.c` | translations and front-end shaders, lookup by id and by key, the interface description from JSON, its checks, needs, renumbering, modules and their variants, run-time translation |
| `runtime/gfx/vk/vk_shader_pack.c` | the pack of a folder: its reader (held, or lazy for a big one), the checks against the loose files, the interface record's decoder |
| `runtime/gfx/vk/vk_shader_preload.c` | every translation of the packs loaded at the start on background threads |
| `tools/shaders/pack.py` | the writer of `shaders.pack` (the record is the JSON reading of `vk_shader.c`, in Python) |
| `runtime/core/base/json.c/.h` | the JSON reader |

## Timing the translated shader load

Plan 15 P0, 2026-12-10, Windows 11, i9-11900K, RTX 5080, NVIDIA 621.47, avx2.
A local timing build of the shader-by-key device self-test loaded all 734 translated keys in sorted order on one
thread, with validation off. Each pass started a new process. The loader objects used the shader code from
f93e74a. The key/stage list was generated before the run. Timers bracketed the two file reads together, the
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

### With the pack and the preload (2026-12-11, warm only)

Same machine, avx2, a piloted run of 127 s on the practice court (route 1 2, `build/scratch/run_court.py` of the plan),
the file cache warm: the cold read of 1.6 s above could not be measured again without restarting the machine, so
nothing here is a cold number.

| Run | Translation loads | Where | Pipelines made on the draw thread | First frame (present of frame 1) |
|---|---|---|---:|---:|
| before: the commit before this change, list of 2,466 | 728 loaded; 0 lines `loading took` | prewarm threads, loose files | 204 (35.2 ms) | 445.8 ms |
| `--vk-shader-preload 0`, list of 2,636 | 1,572 | prewarm threads (297 ms of loading in all, longest 0.8 ms) | 32 (0.3 ms) | 432.5 ms |
| preload on, old (version 1) list, 2,466 | 4 at first use (1.0 ms) + 1,123 ahead + 734 preload | 12 ms wall for the 734 on 6 threads (38.5 ms of loading, longest 0.8 ms) | 170 (102.1 ms; compute not yet listed) | 438.1 ms |
| preload on, list with compute, 2,636 | 50 at first use (11.3 ms, longest 0.3 ms) + 1,127 ahead + 734 preload | 13 ms wall (43.5 ms of loading) | 52 (16.9 ms) | 441.9 ms |

The 88 loads of 7 to 9 ms in plan 15's session were on a cold file cache and a short key list; this route with a
2,000-key list finds every shader loaded by the prewarm already, so before and after both show no `loading took` line
over the threshold. What the change does is bounded and visible in the counters: the pack is read and checked in 4.8 ms
(10.5 MiB), the 734 translations are loaded in 12 to 13 ms of wall time on 6 threads before the first frame needs any, and
the 15 compute pipelines the list now holds (plan 15 counted 6 to 7 made on the replay thread per run) are made first by the
prewarm. The 50 loads at first use in the last run were not explained by a measurement: the preload had loaded all 734
keys by 13 ms, so they are probably keys outside the pack that the loose files serve (each 0.3 ms at most).

