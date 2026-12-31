# The step runner: preparing the game in an installation

(installer I3) `tools/setup/`: what turns the player's copy into a playable game in an installation, as steps that
are skipped when current, resume after any interruption and report through one event stream
(`setup-events.md`). The setup program (installer I5, `MTF-Setup`) and the RecompLauncher's `prepare` step run it
with the Python the installation brings; a developer runs it from a checkout.

## What it is

A checkout builds the game with `tools/build/build.py` into `build/`. A player has no checkout: the installation
holds the runtime kit (the runtime as a static library, `build.md#the-runtime-kit`), clang, the shader translator's
libraries, the fonts and a Python with this code. The runner does, in the installation's own folders, what
`build.py` does in `build/`: extract the copy, index its data, translate the game's code to C, compile and link the
program from the kit, capture and translate the NRO, write the NVN tables, translate and pack every shader. It
reuses the build's functions; it holds no build logic of its own.

## How it works

### Where things go

Everything goes under the installation folder in the layout of `ARCHITECTURE.md` section 11 and
`install-folders.md`. The data folder is `--data`, else `RECOMPLAUNCHER_DATA`, else the installation itself (the
runtime's own rule, `runtime/core/base/folders.c`).

```
<install>/
  vendor-libs/                  accepted vendor libraries and their licences
  tmp/vendor/                   private staging files while optional downloads run
  mtf-recomp(.exe)              the game's program, put in place by `finish`
  mtf-recomp-new(.exe)          (while preparing) the program with the NRO, renamed over the one above at the end
  mtf-recomp-capture(.exe)      (while preparing) the program without the NRO: the capture and probe boots
  mtf-recomp-install.txt        the marker (the release puts it there; the runner refuses a folder without it)
  kit/  fonts/  pipeline-states.txt  SDL3.dll ...   shipped with the release, only read
<data>/
  game/
    exefs/  state.json          the copy's modules (extract)
    romfs/                      the index of the game's data (the .nup or the dump's romfs/ is read in place)
    nro/                        the captured NRO and capture.json
    nvn/                        procs.tsv, devinfo.tsv
    shaders/shaders.pack        the translated shaders; loose files only for keys the pack could not hold
    code/                       (while preparing) generated C and objects
    shaders/work/               (while preparing) extracted shaders and translations
    setup-state.json            the steps' keys and records
    setup.lock                  held while a preparation runs
    setup-run/                  (while preparing) each step's context and result
    ready.json                  written last: the game is prepared
  logs/setup-<date>-<time>.log  every tool's output
```

The programs sit beside the marker and the libraries they load because the runtime finds its folders from its own
place: a program in `<data>` would not be an installation. The optional libraries and their staging folder also sit under the installation. Game data lives under `<data>`. The programs hold the
game's code (its lifted C, compiled): removing them and `<data>/game` returns the installation to a state with
nothing of the game in it.

A developer runs the same against a checkout's build by assembling an installation folder first
(`#trying-it-from-a-checkout`); `build/` is never written.

### The tools

`tools/setup/toolbox.py` finds every tool before any step runs and reports every missing one at once
(`tool-missing`, with each place it looked and what to do). In an installation everything is in a fixed place; a
checkout adds its own places, and explicit overrides come first:

| Tool | Looked for, in order |
|---|---|
| python | the interpreter the runner runs under |
| python-zstd | its `compression.zstd` (Python 3.14): only when the copy is a `.nup` (its archive `42` is zstd) |
| numpy | its numpy: the lifter and the shader extraction |
| clang | `--clang`, `MTF_CLANG`, `<install>/tools/llvm/bin/clang(.exe)`; in a checkout `PATH`, `build/toolchain/*/bin` |
| kit | `--kit`, `MTF_SETUP_KIT`, `<install>/kit`; in a checkout `build/lib/<target>-avx2` (a folder with `kit.json`) |
| shaderc | `MTF_VULKAN_SDK`, `<install>/tools/vulkan`, then `sm86/spirv/sdk.py`'s own order |
| fonts | `<install>/fonts`; in a checkout `build/fonts` |
| pipeline-list | `<install>/pipeline-states.txt` |
| sdl3 | Windows: `<install>/SDL3.dll` (the capture and probe boots load it); Linux: the system's |

Only the tools of the steps that will run are required (`Step.tools`). Fonts, the pipeline list and the libraries
beside the program are not made by any step: they ship prebuilt, and `finish` requires them.

### A step

A step is a class in a file of its own under `tools/setup/steps/` and a row of `tools/setup/registry.py`'s `STEPS`
(the order they run in). It declares:

- `id`, `title` (English, for the log and the plain front ends), `weight` (its share of the overall progress:
  `#the-measured-table`);
- `inputs` (the steps whose outputs it reads: their keys are part of its key) and `needs` (steps that must have run
  for it to run, such as the program it boots, without being part of its key);
- `peak` and `space`: the most bytes it adds to the drive while running, and what it leaves (negative when it
  removes more than it writes);
- `transient`: its outputs are removed by a later step (generated C, objects, extracted shaders) and it runs again
  only when a step that must run reads them;
- `live`: it rewrites in place files the installed game reads (`#what-an-interrupted-run-leaves`);
- `optional` and `enabled(ctx)` for opt-in work after readiness. Optional work retains its receipts on retry;
- `sources`: globs of the code it runs (its own file is always in);
- `key_extra(ctx)` (what else its outputs depend on: the copy, the kit's files, clang's version), `tools(ctx)`,
  `present(ctx, record)` (its outputs are there, checked against what it recorded), `run(ctx)` (returns its record)
  and optionally `cleanup(ctx)`.

### Keys and resume

A step's key is the SHA-256 of its id and version, the contents of its sources, its `key_extra` and the keys of its
inputs. Every key can be computed before anything runs, so the plan is known at the start (`tools/setup/plan.py`). A
step runs when:

1. it is forced (`--force STEP`, or `--from STEP` for it and every step after it), or
2. it has no record, or its recorded key differs (its copy, code, kit or an input changed), or
3. it is not transient and its outputs are not there (`present` is false);
4. it reads the outputs of a step that runs because it was forced or has no record (directly or through others):
   such a step may leave other outputs than the ones its readers were made from (a program linked again must be put
   in place again);
5. a transient step whose outputs are gone runs when a step that runs reads them (a backward pass over `inputs` and
   `needs`, so a whole chain comes back: the NVN tables gone bring back the program without the NRO, which brings
   back the generated C).

A required step's record is removed from the state when it starts and written again when it ends: a step stopped while
running has no record, so the next run runs it again (rule 2) with every step that reads it (rule 4).

The environment step runs whenever another required preparation step runs. Otherwise a step is skipped and says why (`step` event,
`state: skip`); when no step runs the run is `current` (`progress 1 Already built`).

The state is `<data>/game/setup-state.json`: the copy used (path, size, date) and per step its key, its record, its
seconds, its process tree's peak memory and when it ran. It is written (to a temporary name, flushed, renamed) after
every step, never before the step's outputs are whole. A state file that cannot be read is a warning
(`state-reset`) and every step is checked again.

The copy: `--game` gives it; without it the runner uses the recorded one. A recorded copy no longer at its path is
`copy-moved` (the game reads its data in place, so it cannot go on); a copy at the same path whose size or date
changed is `copy-changed` and prepared again (its key changed). A folder's own date does not move when a file inside it
does, so a folder copy also records `files`, a digest of the name, size and date of every file of its ExeFS and RomFS
(`GameSource.files_stamp`); a folder prepared before that was recorded is checked again once.

A state whose parts have the wrong shape (a list where the copy goes, a step without its key: a file someone edited) is
`state-reset` as well, not an error at every run.

### Stopping and resuming

A run can end at any instant (Ctrl+C, Ctrl+Break, SIGTERM, `--cancel-file`, a killed process, a power cut):

- Each step runs in a process of its own (`#how-a-step-runs`) in a Windows job object (killed with its whole tree
  when the job closes) or a POSIX session (the step's process dies with the runner and kills its process group). A
  cancel stops the tree, records nothing for the running step, and exits 124 (`cancelled`); the step runs again next
  time. On Windows the step's process is started suspended and put in its job before it runs: a venv's `python.exe`
  is a launcher that starts the real interpreter at once, and that one escaped the job when it was assigned after the
  start (measured 2026-12-11: the runner killed during `link-nro` left 16 clang processes compiling).
- A step's outputs are written whole or not at all where the tools allow it (temporary names and renames: the ExeFS
  state, the RomFS index's files, each shader translation, the shader index, the pack, the state, `ready.json`).
  Where they are not, the step starts from scratch: the shader extraction removes its folder first; the link removes
  its program before linking; a compile reuses only objects whose key file matches.
- Two runs never overlap: `setup.lock` is locked (an operating-system lock, released when the process dies) and a
  second run ends with `in-use` (exit 123). The game running from this installation is also `in-use`.

The shader translation resumes inside the step: each translation is written whole, so a stopped run translates
only the shaders not translated yet (the record says how many were reused).

### What an interrupted run leaves

A first preparation stopped before `finish` leaves no ready marker. A preparation of an
installation that already played (an update, a changed copy) keeps the earlier game as far as the tools allow:

- The program is linked as `mtf-recomp-new` and renamed over `mtf-recomp` by `finish` in one rename; the
  program without the NRO has its own name. A stop before `finish` leaves the earlier program.
- The generated C, the objects, the extracted shaders and the translations are in folders the game never reads.
- Where the tools write in place, the earlier game is not kept: the ExeFS (`extract`), the RomFS index (`romfs`), the
  NVN tables (`nvn`), the NRO (`capture`) and the shader pack (`shader-pack`: the earlier loose files removed, the
  new pack renamed over the old). Each file is written whole, but the set is not swapped at once. These steps are
  marked `live`: the runner removes `ready.json` before one of them runs, so a run stopped after it is a game that
  is not prepared (the RecompLauncher asks for the preparation again) rather than a program beside data it was not
  made from. The next run finishes it. Keeping the earlier game here too needs each of these tools to write into a
  new folder swapped at the end: left to installer I6 (repair and update).

### How a step runs

The runner (`tools/setup/runner.py`) writes the step's context to `<data>/game/setup-run/<id>.json` and starts
`tools/setup/child.py` under the same Python. The child sends its progress and warnings as JSON lines on a private
pipe (its original standard output); its own standard output is the tools' output, which the runner writes to the
log. It writes its result (a record, or a code, a text and fields) to `<id>.result.json` atomically and exits. The
runner turns messages into events (`setup-events.md`), saves the state, then runs the step's `cleanup` the same way.
A child that ends without a result is `step-crashed` with its last lines.

The programs a step boots (the probe and the capture) get the installation's environment: `RECOMPLAUNCHER_DATA` is
set to the data folder when it is not the installation, so the program writes where the runner does. The capture
boots without graphics (`--gpu null`).

### The steps

| Step | What | Reads | Writes | Transient |
|---|---|---|---|---|
| `environment` | the folders are writable, the path is short enough (Windows), the tools of the steps to run are there, the processor is x86-64-v3 (clang's `-march=native`, else `/proc/cpuinfo`), a Vulkan 1.3 device exists (a warning only) | | | |
| `check` | the copy is the game's, in the version this release prepares (`tools/prepare/gamesource.py`) | the copy | | |
| `extract` | the ExeFS (`tools/prepare/extract.py`) | the copy | `game/exefs`, `game/state.json` | |
| `romfs` | the RomFS index, the block index of the archive `42` (`tools/prepare/romfs.py`); its key holds the copy's path, size and date | the copy | `game/romfs` | |
| `lift` | main and sdk to C (`recomp/gen.py --exefs`) | `exefs` | `game/code/generated` | yes |
| `link` | compile and link the program without the NRO from the kit (`tools/build/link_game.py`, link-only) | generated C, kit, clang | `mtf-recomp-capture`, `game/code/objects` | yes |
| `nvn` | the NVN tables by the program's probe (`--nvn-probe`, `nvn-objects.md#the-probe`) | `exefs` | `game/nvn` | |
| `capture` | boot once to capture the NRO (`tools/build/nro_setup.py`) | the program, `romfs`, `nvn` | `game/nro` | |
| `lift-nro` | the NRO to C in slot nro0 | the NRO | `game/code/generated/nro0` | yes |
| `link-nro` | compile and link the program with the NRO; its cleanup removes `game/code` | generated C, objects | `mtf-recomp-new` | yes |
| `shader-extract` | every shader by key (`tools/shaders/extract.py`) | `romfs`, the NRO | `game/shaders/work/static` | yes |
| `shader-translate` | every shader to checked SPIR-V (`tools/shaders/translate_all.py`), workers by `#the-memory-rule` | the extracted shaders | `game/shaders/work/out` | yes |
| `shader-pack` | publish the translations and program index, then remove `shaders/work` | the translations and static index | `game/shaders/shaders.pack`, `game/shaders/programs.bin` | |
| `graphics` | prepare Vulkan pipelines for the selected device | linked program, shader pack, pipeline list | driver cache and preparation counts | |
| `finish` | rename the new program over the old, remove what is left of the run, write `ready.json` last | everything | `mtf-recomp`, `game/ready.json` | |
| `vendor` | optional graphics files, after readiness | manifest and vendor receipts | `vendor-libs/` | |

The NVN probe runs before the capture because the capture boot needs the tables. The program without the NRO is a
transient output: `finish` removes it, and a later run that needs it (the tables or the NRO gone) links it again.

### Graphics preparation

After linking and packing, the runner verifies the linked program and calls it with `--prepare-graphics`.
The program selects a Vulkan device, reads the shipped draw states and the pack, builds pipelines and
saves the driver cache. This path opens no game window, save or controller. It needs no vendor downloads.
The progress records cover the module and pipeline workers. The final `mtf-graphics-result` separates
shader modules, complete pipelines, motion variants and [stage libraries](vk-pipelines.md#programs-from-the-game).
A program can share libraries with many other programs.

The disk estimate allows 320 MiB for the retained device cache and 640 MiB during replacement.
Cache sizes depend on the device and driver. See [the court measurements](../../tested/courts.md#startup-and-first-use).

Setup checks the counts and the saved file's Vulkan header, vendor, device and full pipeline cache UUID.
The driver version is part of the file name. A different list, driver or missing cache requires another
graphics step. Playing can grow the file without invalidating it. A missing result or incompatible file
fails the step. Missing translations, skipped program work or compilation failures produce
`graphics-incomplete` with counts. On machines without a usable Vulkan device this step can be deferred.
Run `uv run python tools/setup/run.py --install FOLDER --force graphics` to repeat preparation.

### Optional vendor downloads

The packaged manifest selects the host operating system and architecture and supplies a GitHub repository, a full commit and relative source path. Setup requests
`https://raw.githubusercontent.com/{owner}/{repo}/{commit}/{source}`. If the response is a Git LFS v1 pointer
whose OID and size match the pin, it reads `https://media.githubusercontent.com/media/{owner}/{repo}/{commit}/{source}`.
It never follows a URL from a pointer. These exact forms and Range responses were exercised over a loopback
transport. The live binary endpoints, redirects and LFS status of individual binaries were not verified in this
environment. Pointer detection uses the response bytes on either kind of repository.
[GitHub LFS pointer format](https://docs.github.com/en/repositories/working-with-files/managing-large-files/about-git-large-file-storage) ·
[Raw and media URL examples](https://stackoverflow.com/questions/45117476/access-download-on-git-lfs-file-via-raw-githubusercontent-com)

Only HTTPS on exact hosts listed in the manifest is accepted. urllib follows up to four redirects with a
15-second socket timeout. Connection errors, 408, 429, 5xx and short bodies get up to three attempts with
0.5 and 1 second backoff. A permanent HTTP error such as 404 ends that vendor. Parts are named by expected
SHA-256 under the install temp directory. A 206 must describe the requested suffix of the pinned size.
A 200 restarts from zero. The final read checks the complete SHA-256, including any resumed prefix.

The runner registers `vendor` immediately after `finish`. Default `--vendor none` skips it, including on older
installations. Select `--vendor fsr,dlss,xess` or a subset. Repeated selections accumulate. Windows x86-64
has all three. Linux x86-64 has DLSS. The optional Intel package supplies `libxess.dll` and
`LICENSE-Intel-XeSS.txt`. Super resolution and native AA share the same package for each vendor.
The ready file belongs to game preparation and is already in place when downloads start. No game step reads
the vendor key. A vendor-only run skips the environment probe and checks install-drive space during transfer.
A warning leaves game preparation successful (exit 0). Explicit cancellation retains exit 124 and readiness.

The vendor key includes its code, manifest, platform, requested engines and removal flag. On an otherwise
current installation, setup checks consent and rehashes every selected file. With preparation pending it
defers those hashes until after finish. Missing or changed bytes are checked again on the next requested run.
`--accept-licenses` takes explicitly accepted vendor IDs (`amd`, `nvidia`, `intel`, comma separated or repeated). A refusal
leaves the vendor untouched. The text and JSON front ends describe the question in [setup events](setup-events.md).
A persisted acceptance belongs only to the pair (full commit, SHA-256 of the licence).

In `setup-state.json`, `steps.vendor.record` is keyed by `amd`, `nvidia` or `intel`. Each entry has
`accepted: {commit, license_sha256}` and `files: {installed_name: {sha256, owned}}`. The child checkpoints consent
before fetching under the runner's setup lock. It stages the whole engine before publishing, licence first.
Before each atomic rename it checkpoints `pending: {name, part, sha256}` with an empty step key. A consumed
part and matching destination complete that receipt on resume. The parent writes the normal key at the end.
The install-local vendor lock serializes simultaneous downloaders even with different data folders.

Setup verifies matching hand-installed bytes and records them with `owned: false`. A differing file skips the
whole engine unless its current bytes match an owned receipt from an earlier pin. An explicit
`--vendor none --remove-vendor` rehashes names from receipts, removes only matching owned files (including their
licences) and clears consent. Changed files are reported and retained. Ordinary deselection removes nothing.
Setup validates ownership flags and digests before removing any file. Temporary downloads can survive interruption and be reused. No temporary file is a final runtime filename.

#### Security review

A network peer can deny service, stall a request or send an error, a false pointer, a false range or different
bytes. Socket timeouts, bounded retries, size limits and the pinned file digest protect publication. The same
digest covers the prefix of a resumed transfer. The LFS fallback flag enables a fixed media URL built from the
same immutable source. Redirect destinations are checked before contacting them. Credentials, alternate ports,
downgrades and off-list hosts are refused. TLS uses Python's normal certificate verification.

The packaged manifest and setup program are trusted installation inputs. Source components and output names
are validated before joining paths. Absolute names, traversal, alternate data streams and reserved device names
are rejected. Existing staged files must be regular, single-link files. Setup rejects symlinks and Windows
reparse points in the vendor directories. It checks destination contents again after staging, then renames within
the install filesystem. Downloaded code is never executed, loaded or probed by setup.

Someone with concurrent write access to the installation can still swap a path between checks, edit the manifest
or receipts, or replace a library after setup exits. The runtime deliberately supports local libraries. Use an
installation writable only by trusted accounts. Publication is atomic per file. A stop during several renames
can leave a mix of whole old and new files until the next accepted run finishes. State and context writes create exclusive temporary files before renaming, so a pre-existing temp link cannot redirect
a write. An existing usable library may
therefore remain available following a refusal or warning.

### Names in a package

A `.nup` is a file from anywhere, and extraction writes files under the names its table gives. `tools/prepare/nup.py`
checks every name when the package is opened (`name_problem`): an empty one, one that ends in a dot or a space (so `.` and
`..`, which Windows also finds behind trailing spaces), one with a separator, a colon or a control character makes the
package damaged, and nothing of it is written. The ExeFS has no folders: a name with one is
refused at extraction (`tools/prepare/extract.py`).

### The memory rule

`tools/setup/workers.py` budgets three quarters of the available logical processors, rounded down,
with at least one slot and at most 61 on Windows. `--jobs` can lower the ceiling. For work that scales
with memory, keep at least 1.5 GiB and a quarter of available memory free. Divide the remaining bytes
by the estimate per worker and stay within the CPU budget, always allowing one worker. With no memory
report use at most four workers. Estimates are 896 MiB for lifting, 384 MiB for compilation,
1 GiB for extraction and 512 MiB for translation. The historical measurements below used older limits.

Pack readers use at most half the CPUs and eight slots, dropping to one below 2 GiB available or when
unknown. Graphics preparation divides the slots between two Vulkan worker groups and a motion worker.
Each group gets one to six threads, even on systems with fewer than three slots.

### Running it

```
python tools/setup/run.py --install FOLDER [--data FOLDER] [--game COPY] [--output text|json|recomplauncher]
                          [--force STEP]... [--from STEP] [--status] [--cancel-file PATH] [--jobs N]
                          [--clang PATH] [--kit FOLDER] [--echo] [--steps FILE]
```

`--status` plans only: exit 0 when everything is current, 120 when a step would run. The exit codes and the output
are `setup-events.md`.

### Trying it from a checkout

```
uv run python tools/build/build.py                        # the kit, fonts and libraries in build/
uv run python tools/setup/dev_install.py "D:/test install é"   # an installation folder (outside the checkout)
uv run python tools/setup/run.py --install "D:/test install é" --game COPY
"D:/test install é/mtf-recomp.exe" --folders              # where the installed game reads and writes
```

`tools/setup/dev_install.py` copies the marker, the kit, the fonts, the pipeline list and the libraries beside the
program into a new folder: an installation before its first preparation. It is a developer aid, not [the release
package](release-package.md): the runner still runs from the checkout and finds clang and the Vulkan SDK there or through
`MTF_CLANG` and the SDK's variables. The folder then holds game-derived files: delete it after the test.

### The measured table

Measured 2026-12-11 on the owner's PC (Intel Core i9-11900K, 8 cores and 16 threads, 64 GB; GeForce RTX 5080,
driver 621.47; Windows 11 Pro 26200), commit f5f2987 with this stage's work, Python 3.14.7, clang 23.1.5
(llvm-mingw 20261104), the 1.1.1 `.nup` (14.7 GiB) on the same SSD as the installation, an empty installation made
by `dev_install.py` (50.5 MB: kit, fonts, libraries). The run stopped once at `shader-extract` (a bug of this
stage's, fixed) and was resumed: each step's time is its own. Seconds include the step's cleanup.

| Step | Seconds | Folder after (MB) | What it adds or removes | Weight |
|---|---|---|---|---|
| `environment` | 0.4 | 50.5 | | 0.5 |
| `check` | 0.2 | 50.5 | | 0.5 |
| `extract` | 0.6 | 72 | ExeFS 21.4 MB | 1 |
| `romfs` | 15.0 | 299 | the index and side file 248.7 MB (8.2 GB image) | 15 |
| `lift` | 9.0 | 455 | generated C of main and sdk 156 MB | 9 |
| `link` | 27.1 | 593 | 57 objects, the program without the NRO 65 MB | 27 |
| `nvn` | 0.4 | 618 | the tables 36 KB (and the probe's log) | 0.5 |
| `capture` | 5.3 | 618 | the NRO 24.8 MB | 5 |
| `lift-nro` | 13.6 | 962 | the NRO's C 344 MB | 14 |
| `link-nro` | 55.4 | 597 | 153 objects compiled (56 reused), the program 207.8 MB; then the C and objects (about 0.75 GB) removed | 55 |
| `shader-extract` | 178.5 | 772 | 35,045 shaders 175 MB, 16 workers | 178 |
| `shader-translate` | 298.4 | 1,534 | 35,044 translations 762 MB, 16 workers (one failure, `shaders-untranslated`) | 298 |
| `shader-pack` | 78.9 | 1,283 | the pack 686 MB; then the work folder removed (24.6 s of the 78.9: 70,000 files) | 79 |
| `finish` | 0.2 | 1,218 | the program without the NRO removed | 0.5 |
| **total** | **691 (11.5 min)** | **1,218 final** | peak 2,183 MB, during `shader-pack` | |

The final installation holds 1,218 MB: the program 207.8 MB, the shader pack 686.3 MB, the RomFS index 248.7 MB,
the NRO 24.8 MB, the ExeFS 21.4 MB, the kit, fonts, libraries and pipeline list 30 MB. The installed program booted
from it (`--folders` shows the installation's folders, Vulkan, no translator; a 20 s boot with `--timeout 20` read
35,044 translations from the pack and presented 787 frames, exit 3: the time limit).

The memory rule's figures, from the same run (each worker's peak working set, the largest of all): an extraction
worker 527.5 MiB, a translation worker 297.1 MiB; `workers.py` keeps 560 MiB and 320 MiB. With 45 GB free both
steps ran 16 workers. On a PC with 8 GB free: 11 extraction and all 16 translation workers; with 4 GB free, 4 and 8.

The peak was sampled every 2 s over a second fresh installation the same day (its times: `romfs` 17.0 s,
`link-nro` 63.0 s, `shader-extract` 183.6 s, `shader-translate` 296.1 s, `shader-pack` 60.7 s): 2,182,660,931
bytes, while the pack is written beside the translations and the extracted shaders. The final folder was 1,218,153,519 bytes. The plan's estimate from the steps' `peak` and `space`
(`plan.needed_space`) is 2,185 MB for a fresh installation: the `space` event's `needed`.

The weights are these seconds (rounded); the steps' `peak` and `space` are these sizes rounded up.

Stopping and resuming, measured the same day on the same installations:

- The runner killed (`TerminateProcess`, no cleanup of its own) during `link-nro` at 100 of 209 files: its 16
  clang processes ended with it (none 3 s later); the next run planned `link-nro` (not run yet) and `finish` (it
  reads `link-nro`), reused the 100 objects and took 18.1 s instead of 55.
- Cancelled with the cancel file during `shader-translate` (written at 15,000 translations; stopped at 15,025 of
  35,045): exit 124 (`cancelled`), the step's record removed, every other record kept. The next run planned
  `shader-translate` (not run yet), `shader-pack` and `finish` (they read it), took 15,053 translations from the
  stopped run and ran 181.8 s instead of 296; the game prepared, the folder 1,218,156,143 bytes.
- A failure: one run stopped at `shader-extract` with `shaders-extract-failed` (`#known-problems`); the next run
  planned `shader-extract` and every later step, and prepared the game.

## What the console does

Nothing like it: the console installs a game that is already built for it.

## What we do the same and where we differ

The steps produce what `tools/build/build.py` produces in `build/`, from the same functions, and the program is the
same program (`build.md#the-runtime-kit`). Differences:

- The capture boot runs from the installation, with the installation's defaults (no shader translator), and
  without graphics, as the build's does.
- The shaders: a checkout translates on demand and keeps loose files; an installation translates all ahead and
  reads one pack (`vk-shaders.md`).
- The build keeps the generated C and the objects for the next build; the runner removes them (0.6 GB a player
  never needs again; an update that changes the kit compiles again from the C, which it lifts again).

## Options

| Option | Default | What |
|---|---|---|
| `--install` | (required) | the installation folder (with its marker) |
| `--data` | `RECOMPLAUNCHER_DATA`, else the installation | game data, setup state and logs |
| `--game` | the recorded copy | the player's copy: a `.nup` or a dump folder |
| `--force STEP`, `--from STEP` | | run a step again, with the steps that read its outputs (with `--from`, every later one) |
| `--status` | | plan only |
| `--cancel-file PATH` | | stop as soon as this file exists |
| `--jobs N` | the processors the runner may use | compile jobs and the most shader workers |
| `--clang`, `--kit` | the installation's | a developer's tools (also `MTF_CLANG`, `MTF_SETUP_KIT`, `MTF_VULKAN_SDK`) |
| `--vendor` | `none` | wanted engines (`fsr`, `dlss`, `xess`, comma separated) |
| `--accept-licenses` | empty | vendors explicitly accepted in the front end for this pin (`amd`, `nvidia`, `intel`, comma separated) |
| `--remove-vendor` | off | with no engines selected, remove matching owned files and forget vendor consent |
| `--echo` | off | the log to standard error too |
| `--steps FILE` | `tools/setup/registry.py` | another file's `STEPS` (the tests' made-up steps) |
| `MTF_SETUP_HEARTBEAT` | 25 | seconds of silence before a heartbeat event |

## How to test it

- `uv run python -m unittest tests.test_setup_vendor tests.test_vendor_runtimes` exercises the real runner with a
  stand-in readiness step, a loopback server, invented pins and generated byte streams. It also checks the shipped
  platform rows and licence ticks against the documented RecompLauncher fragment. No vendor or game files are needed.

- Without the game (in the gate's unit tests, Windows and Linux): `tests/test_setup_units.py` (the code table, the
  exit codes, the plan and its keys, transient steps, the space a plan needs, the memory rule, the processor check's
  parsing, the front ends, the emitter, the tool lookup's failures, the state file, the layout's marker and data
  rule) and `tests/test_setup_runner.py` (a step's process tree stopped whole when its process starts a child at
  once, and whole runs of the made-up steps of `tests/_setup_fake.py` in folders with spaces and accents: a first
  run and a current one, a failure then a resume, a crash, a cancel by file and by signal with the step's grandchild
  stopped then a resume, a refused copy, the RecompLauncher's lines, heartbeats, `--force`/`--from`, a stopped step
  run again with its readers, the ready file removed before a `live` step, a changed and a moved copy, bad options,
  the lock).
- With the game: `#trying-it-from-a-checkout` into an empty folder, then boot the installed program with `--folders`
  and a short `--timeout`; stop a run during `link-nro` and during `shader-translate` (`--cancel-file`, or end the
  process) and run again: it resumes at that step.

## Known problems

- Linux: the runner and its tests run on Linux (WSL Ubuntu 24.04 tested, its Python 3.12), but a full preparation
  cannot yet: the game's C is not built for Linux (installer I1b), so `link` fails there.
- `python-zstd` needs Python 3.14: a `.nup` copy cannot be indexed under an older interpreter (a dump folder can).
- What an interrupted run leaves: `#what-an-interrupted-run-leaves`.
- Once in five measured runs (2026-12-11, the second fresh installation), `shader-extract` stopped with
  `shaders-extract-failed`: one 13 MB file of the archive `42` failed the game's own checksum
  (`tools/survey/cra.py`). The RomFS index and side file were byte for byte the checkout's, the same file read back
  300 times through them without a failure, and the next run (the resume) extracted every shader. The cause is not
  known: a read that returned other bytes once. The step does not retry a file; the player is told to try again.

## Code files

| File | What |
|---|---|
| `tools/setup/run.py`, `__main__.py` | Entry points (a script, `python -m tools.setup`) |
| `tools/setup/runner.py` | Options, the plan, the lock, the steps' processes, the state, cancel, exit codes |
| `tools/setup/registry.py` | The steps in order (a new step: a file and a row) |
| `tools/setup/step.py` | `Step`, `Context` (progress, warnings, running a tool), the step's channel |
| `tools/setup/plan.py` | Keys, what runs and why, the space a plan needs |
| `tools/setup/state.py` | The state file, atomic writes |
| `tools/setup/child.py` | A step's process |
| `tools/setup/host.py` | Everything that differs by system: process trees, signals, the lock, free memory, a running program |
| `tools/setup/layout.py` | The folders |
| `tools/setup/toolbox.py` | The tools and the lookup's failures |
| `tools/setup/cpu_level.py`, `vulkan.py` | The processor check, the Vulkan device check |
| `tools/setup/workers.py` | The memory rule |
| `tools/setup/codes.py`, `events.py`, `frontends.py` | `setup-events.md` |
| `tools/setup/vendor_manifest.py`, `vendor_transfer.py` | Platform pins, HTTPS policy, resumable staging and verification |
| `tools/setup/steps/*.py` | One file per step; `_tools.py` and `_link.py` what steps share |
| `tools/setup/dev_install.py` | An installation folder from a checkout's build |
