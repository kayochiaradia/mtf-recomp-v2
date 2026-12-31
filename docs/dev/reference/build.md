# Building and running the runtime

## What it is

`tools/build/build.py` turns the runtime (`runtime/`) and the game's generated C (`build/generated/<version>/`) into
one executable for the one CPU level, x86-64-v3: `build/bin/avx2/mtf-recomp.exe`. With `--no-game` it builds the
runtime and its self-tests only (`mtf-recomp-selftest.exe`), which is what the gate runs. The executable boots the
game from `build/game/<version>/` (prepared by `tools/prepare`), or runs the self-tests with `--selftest`.

**Requirement: 64-bit Windows 10/11** (x86-64), or 64-bit Linux. 32-bit Windows is out of scope: the guest address
space the runtime reserves (decision 0001) is over 130 GiB (alias 64 GiB, heap 8 GiB, stack 2 GiB, kernel 1 GiB,
map 64 GiB, the modules) and the game's pool alone is 9.6 GiB, far beyond the 4 GiB a 32-bit process can address.

## How it works

1. **Toolchain.** clang from `MTF_CLANG`, else the first one `tools/cpu/toolchain.py` finds (llvm-mingw on Windows,
   the system clang on Linux). The build prints the clang it used.
2. **Regenerate when stale.** When any input of the generated C is newer than it (the ExeFS modules, the patch table,
   `recomp/*.py`), `recomp/gen.py` runs first. It rewrites only the chunks whose text changed, so an unchanged chunk
   keeps its object. After the first link of a game build, the program's NVN probe (`mtf-recomp --nvn-probe`, 0.2 s)
   writes the driver's tables under `build/game/<version>/nvn/` when they are missing or older than `sdk` or the
   probe's code (`nvn-objects.md#the-probe`); before stage I2 the Unicorn survey `tools/survey/nvn_driver.py` wrote them
   before the compile, and it stays as the cross-check the gate runs. A game build also makes the project's font set
   into `build/fonts/` (`tools/fonts/build_fonts.py`, `fonts.md#rebuild`: 27 s the first time, kept while unchanged).
3. **Compile in parallel with cached objects.** One object per source in `build/obj/<target>-avx2[-nogame]/`, as
   many jobs as logical processors (`--jobs`). An object is rebuilt when its source, a header it includes (from
   clang's `-MD` dependency files) or its flags change (a flags hash is stored beside each object;
   `tools/build/objects.py`, which the link-only mode uses too).
4. **Third-party libraries.** Before compiling, `tools/build/deps.py` makes sure the pinned libraries are built for the
   CPU level (below); only `runtime/video/vdec_vpx.c` sees their headers.
5. **The runtime kit.** Every runtime object but the game glue is archived into the runtime's static library, and
   the library, the glue's source and the few headers it and the generated C include are kept together in
   `build/lib/<target>-avx2[-nogame]/` ([the runtime kit](#the-runtime-kit)).
6. **Link.** One executable from that library, the glue and the game's generated objects, by the same
   function the link-only mode runs ([the link-only mode](#the-link-only-mode)), with
   `-Wl,--disable-high-entropy-va` on Windows (decision 0001). The libraries' DLLs and the shipped pipeline list
   (`assets/pipeline-states/pipeline-states.txt`, as `pipeline-states.txt`: `vk-pipelines.md#the-shipped-list`) are
   copied beside it, where an installation's runtime finds them.

### The CPU level

The project builds one CPU level, on Windows and on Linux: x86-64-v3. The reason is the owner's decision of
2026-12-11: one level, x86-64-v3, as Longshot; CPUs without AVX2 are not supported (decision 0016).

| Level | Flags | Needs | Output |
|---|---|---|---|
| x86-64-v3 | `-march=x86-64-v3` (`tools/cpu/toolchain.py` `MARCH`) | the x86-64-v2 set (SSE3 to SSE4.2, POPCNT, CMPXCHG16B, LAHF/SAHF) and AVX, AVX2, FMA, BMI1/2, F16C, LZCNT, MOVBE: Intel Core from 2013 (Haswell), AMD from 2015 (Excavator, every Ryzen); some later Pentium, Celeron and Atom models lack it | `build/bin/avx2/` (Linux: `build/bin/linux-avx2/`) |

The build's name in its folders and logs stays `avx2` (`tools/cpu/toolchain.py` `BUILD`), where the x86-64-v3 build
was when the project also had an x86-64-v2 one: `build/bin/avx2/`, `build/obj/<target>-avx2[-nogame]/`,
`build/lib/<target>-avx2[-nogame]/`, `build/deps/<target>-avx2/`. The lifted C calls `fma`/`fmaf` for AArch64's fused
multiply-add; at x86-64-v3 clang makes that one instruction (`vfmadd`), so no software `fma` is linked.

**Start-up check.** `runtime/app/cpucheck.c` holds the process's `main` and is compiled for baseline x86-64, so it
runs before any code compiled for x86-64-v3 (the C library's start-up code before it is prebuilt for baseline x86-64).
It reads CPUID (and XGETBV for the AVX state the OS saves) and lists each x86-64-v2 and x86-64-v3 feature the
processor lacks. When one is missing, the program exits with code 4, says that no build runs on that processor, and
names what is missing on its last line (the line the launcher shows; the output of
`MTF_TEST_CPU_LEVEL=2 build/bin/avx2/mtf-recomp-selftest.exe --selftest`):

```
mtf-recomp: this processor cannot run mtf-recomp, which is built for x86-64-v3 processors only (Intel Core from 2013, AMD from 2015, every Ryzen; some later Pentium, Celeron and Atom models are not): no build of it runs on older ones. Play on a PC with such a processor.
This processor lacks AVX (with the operating system's YMM state), AVX2, BMI1, BMI2, F16C, FMA, LZCNT, MOVBE.
```

`MTF_TEST_CPU_LEVEL=N` (1 or 2) makes the check believe the processor is at level N, lacking every feature above it
(tests only; the gate runs the build with level 2 and expects exit 4, `lacks`, `AVX2` and `x86-64-v3`).

### Code options

(Plano 4.) How the generated game code is compiled beyond the level's flags: one table, `CODE_OPTS` in
`tools/cpu/toolchain.py`, that the build (`--code-opts NAME=0|1,...`) and the differential test
(`tools/cpu/lift_diff.py --code-opts`) both read. Each option ports one change of a reference project
(`docs/research/lifter-speed-references.md`) and is on by default only where it measured better (`lifter.md#speed`).
An option is either LLVM flags for the generated C, probed once per build with the build's own clang command (a clang
that refuses them compiles without them and the build prints a note), or a macro of `runtime/cpu` set to 1 or 0 for
the runtime and the generated C alike. A build with an option away from its
default is a program of its own, named after what changed (`mtf-recomp-no-light-passes.exe`; `--no-pgo` adds `-nopgo` at
the end), with its own objects and kit: the normal program, its kit and the launcher stay as they were.

| Option | Kind | Default | What it does |
|---|---|---|---|
| `light-passes` | LLVM flags | on | `-O1` without LLVM's optional module passes (the inliner, ipsccp, globalopt, function-attrs and others: `LIGHT_PASSES`), mkw-recomp f3ed691; needs LLVM 22 or later. `runtime/cpu/cpu.h`'s helpers are `always_inline` whatever the option, so they stay expanded without the inliner. Measured (`lifter.md#speed`): 0.43 % less code, the 209 generated objects compile in 78.6 s instead of 89.3 s, CPU time the same within the runs' spread |

Tried and removed, 2026-12-23: the generated C at `-O2` with the `Cpu` pointer `restrict` in the generated functions
(SavageWindRecomp's `GENOPT` and `CPU_OWN`). 11 % fewer loads in six sample files, but no gain in the game: 120.7
against 122.1, 114.6 against 134.6 and 135.7 against 130.7 frames per second in three matches, with the slowest 1 % of
frames worse in two of them.

### The profile

(PGO.) The runtime is compiled with an execution profile: how often each function and branch of `runtime/` ran while
the game was played. clang then lays the hot paths out straight, inlines the hot calls and moves the branches that
never ran away from them. The profile is `tools/build/runtime.proftext`; while there is none, the build is the plain
`-O2` one. The way of working is SavageWindRecomp's (MIT), whose runtime measured 17 to 28 % more frames per second
from it (`tools/pgo/README.md` there); this project's gain is not measured yet.

**What it covers.** Only our own C. Never instrumented, and never compiled with a profile: the generated game code and
the glue (an installation compiles both, with the flags of `kit.json`), the synthetic guest, RenHDrum's bridge,
`ui_stb.c`, the self-tests, and `cpucheck.c` (it runs before the CPU is checked). The file holds function names (a
static function as `file.c:name`), a hash of each one's control flow and counters: no path, nothing of the game.
`--pgo-merge` refuses to store a file that names a generated function or holds a path.

**Three builds** of the same sources, each with its own objects, kit and program; the generated code, the same in all
three, is compiled once, in the normal build's object folder:

| Command | Program (`build/bin/avx2/`) | The runtime |
|---|---|---|
| `build.py` | `mtf-recomp.exe` | with the stored profile; what an installation and a release get |
| `build.py --no-pgo` | `mtf-recomp-nopgo.exe` | without it, for comparisons |
| `build.py --pgo-train` | `mtf-recomp-pgotrain.exe` | instrumented: slower, writes the profile as it ends |

The two variants name themselves in the log (`avx2-nopgo`, `avx2-pgotrain`), and do not touch the normal program, its
kit (the one `tools/release/make_release.py` packs) or the launcher.

**Making a profile.**

1. `uv run python tools/build/build.py --pgo-train`
2. Play with `build/bin/avx2/mtf-recomp-pgotrain.exe`, with the settings the game is played with: the menus, whole
   matches in several modes, the loads between them. End it normally (its window, the game's own exit, `--seconds`,
   the watchdog). Each run writes `build/pgo/raw/runtime-<process id>.profraw`; a program killed from outside writes
   nothing. `plat_exit` ends the process without atexit handlers, where clang's profile runtime writes, so in this
   build it writes the file first (`runtime/platform/plat_profile.h`, `MTF_PGO_TRAIN`).
3. `uv run python tools/build/build.py --pgo-merge`: merges the runs of the current training program (or the files
   named after the option) into `tools/build/runtime.proftext`, in place of the old one: SavageWindRecomp measured a
   merge of an old and a new profile slower than the new one alone.
4. `uv run python tools/build/build.py`: every object of the runtime is compiled again, because its flags name the
   profile by its hash (`build/pgo/runtime-<hash>.profdata`, the binary form each build makes with its own LLVM).

**What it does to code the training did not reach.** A function that never ran is left out of the file (`-sparse`) and
compiled as without a profile, not as cold code: an option, a controller or a GPU maker the training did not use
loses nothing. A branch that never ran inside a function that did is treated as cold.

**When to train again.** A function whose branches changed since loses its counts and is compiled as without a
profile; the build says nothing about it (`-Wno-profile-instr-out-of-date`, `-Wno-profile-instr-unprofiled`). Train
again after work on the hot paths (`runtime/gfx/vk`, `runtime/gfx/nvn`, `runtime/core/kernel`) and before a release.
`#ifdef MTF_PGO_TRAIN` must not add a branch to a function that is measured: the hash would not match.

The training counters are atomic (`-fprofile-update=atomic`: many threads run this code) and the targets of indirect
calls are not recorded (they are mostly generated functions). Linux: the same options; Ubuntu's `llvm` package brings
`llvm-profdata`, without which the build says so and goes on without the profile. Clang 18 there reads the profile
made on Windows; a function it hashes differently is compiled as without one.

### Third-party libraries

(Phase 5a3.) One library is linked: libvpx 1.17.0, the VP9 decoder behind `nn::codec` (decision 0009,
`video-decoder.md`). `tools/build/deps.py` fetches its release tarball once into `build/deps/dl/` and checks its SHA-256
against the pin (`1020f184…0dc0a`, also in `THIRD_PARTY_NOTICES.md`); a mismatch is refused, not used. It then
configures it with libvpx's own `configure` (VP9 decoder only: no VP8, no encoder, no high bit depth, no
post-processing, no tools or tests, run-time CPU detection, threads), reads the source list from libvpx's `.mk` files,
writes the CPU-dispatch headers with libvpx's `rtcd.pl`, and compiles with the project's clang and the level's
`-march` (the per-file SIMD flags of libvpx's Makefile on top), assembling its `.asm` files with nasm. The result is
`build/deps/<target>-avx2/include/vpx/` and `lib/libvpx.a` (668 KiB), kept while its stamp (the pin,
the clang, the flags, the configure line, the script's hash) is unchanged.

| Platform | What is needed | What is linked |
|---|---|---|
| Windows | Bash and Perl on PATH or from Git for Windows. The Bash search skips WSL launchers in WindowsApps and Windows system directories. The configure scripts inherit the selected Bash directory on their own PATH so they can run sed, awk and diff. The build fetches nasm 2.16.03 and checks its hash. | the pinned libvpx 1.17.0, built for x86-64-v3 |
| Linux with nasm | nasm, bash and perl (make is not used) | the same pinned build |
| Linux without nasm, and `--target linux` through WSL | the distribution's libvpx development package (`libvpx-dev` on Ubuntu) | the distribution's libvpx through `pkg-config vpx` (WSL Ubuntu 24.04: 1.14.0); the build says so |

libvpx picks its SIMD code by CPUID when a decoder starts, so it also uses its AVX-512 paths on a CPU that has them
(`video-decoder.md#libvpx`).

(Phase 9.) Three more are opened at run time, not linked (`input.md#gamepads`), each fetched and hash-checked the
same way:

| Library | Pin | Used how |
|---|---|---|
| SDL3 (the gamepads) | 3.4.22, the source release (`60311d7e…9427`) | its headers compile `runtime/input/pad_sdl.c` on both targets. On Windows `deps.py` `build_sdl3` builds `SDL3.dll` from it with RenHDrum 0.9.1's three SDL patches (plano-14 C2) with SDL's CMake, Ninja and the project's clang: the official MinGW release's arguments plus `SDL_HIDAPI_LIBUSB=ON`, `SDL_HIDAPI_LIBUSB_SHARED=ON` (the Switch 2 controllers' driver, libusb loaded at run time), about 65 s once, kept in `build/deps/windows-sdl3` while its stamp holds; it stops when the configuration does not load `libusb-1.0.dll` by name, when the DLL imports libusb, or when it has no Switch 2 driver. The DLL is copied beside the executables after each link when missing, older or of another size. On Linux the distribution's `libSDL3.so.0` (3.2 or later) is opened, and the game runs without gamepads when there is none |
| libusb (Switch 2 controllers) | 1.0.29, the Windows release (`964a3815…1521d`, a 7-Zip archive unpacked by Windows' own `tar.exe`) and the source release (`5977fc95…70a85`) | Windows only: its `libusb.h` and import library build `SDL3.dll`; `libusb-1.0.dll` (unmodified), its licence (`libusb-1.0.LICENSE.txt`) and the source release go beside the executables (LGPL-2.1: `THIRD_PARTY_NOTICES.md`). SDL opens the DLL when its HIDAPI layer starts and runs without it |
| RenHDrum (HD rumble) | 0.9.1, the tag archive (`9945eef8…6b93f`) and the release's `renhdrum.dll` (`4961f1d3…85bfc`) | Windows only: its recomp C bridge, with our two patches (`tools/build/renhdrum-bt-pulse.patch`, `renhdrum-speaker-pad.patch`), is compiled into the executables (`-DMTF_RENHDRUM=1`) and `renhdrum.dll` copied beside them; the bridge opens it at run time |

None needs anything installed on the player's computer (a Switch 2 controller may need a USB driver bound to it:
`input.md#gamepads`). CMake and Ninja are the project's dev tools (`pyproject.toml`, from PyPI), found on `uv run`'s
PATH or beside its Python. On Linux the player's user must be allowed to read the controllers' devices (the udev
rules distributions and Steam install).

(Decision 0011.) The fonts the runtime serves as the console's built-in fonts are made from pinned Noto fonts (OFL),
fetched and hash-checked the same way (`deps.py` `FONT_PINS`), by `tools/fonts/build_fonts.py`; nothing of them is
linked or compiled (`fonts.md#rebuild`).

### No paths of the builder

A release ships compiled code, and a compiler writes the paths of its sources into it: clang in the debug information
and in `__FILE__`, rustc in the place of every panic, the crates' under cargo's home. On Windows those start with
`C:\Users\<name>`. Until 2026-12-30 the kit's library held that name 1,963 times and each of the two Rust programs 233.
Both compilers now write short names instead:

| Folder | Written as | Where |
|---|---|---|
| the project's | `.` | `build.py` `path_maps` (`-ffile-prefix-map`), `launcher_exe.py` `remap_flags` (`--remap-path-prefix`) |
| llvm-mingw's | `llvm-mingw` | `path_maps` |
| cargo's home | `cargo` | `remap_flags` |
| the user's | `~` | both |

The folders are found when the build runs; no name is written in the project. The runtime's objects (the kit) get the
flag; the game's C does not: it is compiled where it is played, and the kit's `kit.json` lists its flags, which would
carry the folder's name themselves. The flag leaves the code alone: `sdk/services/account.c`, compiled with the stored
profile, disassembles the same with it and without (clang 23.1.5, 2026-12-30). The release packager checks the result
in every file ([what a package never holds](release-package.md#what-it-never-holds)).

`SDL3.dll` is built without these flags and holds no such path. nasm writes the first 18 characters of the path it is given into the
object, enough for part of the user's name: `deps.py` gives it each libvpx source by a path relative to the build's
folder, and the packager searches for the user's folder cut to those 18.

### The runtime kit

(Installer stage I1.) The runtime does not come from the game, so it can travel compiled; only the game's generated
C must be compiled where the game is installed. Each build therefore keeps, per
target, a kit (`tools/build/runtime_kit.py`):

| File | What |
|---|---|
| `libmtf-runtime.a` | every runtime object but the game glue (`runtime/core/boot/game_glue.c`, `game_none.c`), with RenHDrum's bridge (Windows) and the self-tests' synthetic guest. Linked whole (`-Wl,--whole-archive`), so the program holds every object a build from objects held, in the same way (the one constructor, `plat_win32_acct.c`, included) |
| `runtime/core/boot/game_glue.c`, `game.h`; `runtime/cpu/cpu.h`, `simd.h`, `simd_fp.h`, `dispatch.h` | the glue's source and every header of the runtime the glue and the generated C include (`runtime_kit.SOURCES`). The build checks each time that the glue's and the generated C's dependency files name nothing else under `runtime/`, and fails naming the header otherwise |
| `libvpx.a` | the pinned libvpx, when the build made it (Windows, Linux with nasm). Linux without nasm links the distribution's (`-lvpx` in `kit.json`) |
| `mtf-recomp-res.o` | Windows: the icon and the manifest (UTF-8 code page, DPI awareness: `window.md#the-manifest`), linked as an object after the game's |
| `kit.json` | format 2: the target, the CPU level its code needs (`x86-64-v3`; format 1 named the variant), the program's name, the include folders, the glue's and the generated C's flags (without `-I` and `GAME_VERSION`), the link flags and libraries, the lists above |

The library is made with the archiver of the target's clang (`llvm-ar` beside it, else the one `-print-prog-name`
names, else `llvm-ar` or `ar` on `PATH`), with only what both take: `qcsD` (no member lookup, so two objects of one
name could not replace each other; no dates, so the same objects make the same library) and a response file of
quoted forward-slash paths. It is written beside the old one and renamed over it, and made again only when an object
is newer or the list changed. A `--no-game` build has its own kit (`-nogame`), so the gate's build and a game build
never rebuild each other's library.

### The link-only mode

`tools/build/link_game.py` links the game from a kit alone, without the runtime's sources or objects (Python's
standard library and clang only):

```
python tools/build/link_game.py --kit KIT --generated build/generated/1.1.1 --out DIR/mtf-recomp.exe [--work DIR]
```

Its inputs, all of them: the kit (above) and the generated C of one version (`layout.json`, `layout.h`, `patches.h`
and, per lifted module, `manifest.json` and its `<module>_*.c`). It writes `game_lifted.h` (the lifted modules and
each lifted NRO's SHA-256, and the count of the match's step hooks) into the work folder, compiles the glue and every chunk with the kit's flags against the
kit's headers (objects kept in `--work`, so a run again compiles only what is missing) and links
`--whole-archive libmtf-runtime.a`, the glue, the chunks, the kit's objects and libraries. `build.py` links its own
program with the same function (`link_game.link`) and the same glue header, so a checkout and an installation link
alike; only their include folders differ (a checkout compiles against `runtime/`, which holds the kit's headers at
the same paths, so its objects stay cached).

Inputs on 2026-12-11 (Windows, `avx2`, game 1.1.1):

| Input | Size |
|---|---|
| `libmtf-runtime.a` | 5,519,316 bytes |
| `libvpx.a` | 681,708 bytes |
| `mtf-recomp-res.o` | 96,622 bytes |
| `game_glue.c`, `game.h`, `cpu.h`, `simd.h`, `simd_fp.h`, `dispatch.h` | 2,612 + 824 + 26,800 + 44,894 + 16,128 + 2,903 bytes |
| `kit.json` | 1,345 bytes |
| the generated C: `layout.json`, `layout.h`, `patches.h`, 3 manifests, 208 `.c` files | 478 MB |

Proved on 2026-12-11 by copying exactly those into a temporary folder whose path held a space and `é`, linking there
(209 compiled in 85 s, exit 0; the glue's dependency file names only the kit's and the generated folder's files) and
comparing the program with `build/bin/avx2/mtf-recomp.exe`: the same defined symbols (`llvm-nm`), the same sizes of
`.text`, `.rdata`, `.data`, `.pdata`, `.tls`, `.rsrc` and `.reloc`; only the debug sections differ (the paths in them).
The gate links a stand-in game the same way (`tools/build/link_check.py`: [how to test it](#how-to-test-it)).

Linux: the kit is made the same way (`build/lib/linux-avx2[-nogame]/`, Ubuntu's clang 18 and its
`llvm-ar`) and the gate's link check links and runs the stand-in from them; the game's own C is not compiled for Linux
yet (`#known-problems`).

### Running

```
build/bin/avx2/mtf-recomp.exe [--selftest[=NAME]] [--folders] [--nvn-probe[=DIR]] [--OPTION VALUE ...]
```

`--nvn-probe[=DIR]` (a boot without the game) writes the NVN driver's tables, `procs.tsv` and `devinfo.tsv`, into DIR
(default `<game-dir>/nvn`) by running the driver's lifted code, and exits 0, or 70 (a fatal runtime error) when a check fails
(`nvn-objects.md#the-probe`).

`--bench-romfs` (no boot) opens the prepared RomFS and measures reads of the archive `42` (`archive-42.md#measurements`).
`--folders` (no boot, no log) prints whether the run is in a checkout or an installation and every folder it would use
(`install-folders.md#seeing-what-a-run-would-use`).

Every run writes one log to `<log-dir>/<boot|selftest>-<date>-<time>-avx2-<pid>.log` (`build/logs` in a
checkout, `logs/` of the data folder in an installation: `install-folders.md`). A run has no time limit
unless it is given one (`--timeout N`); the watchdog ends a game that stops drawing (`#the-watchdog`). The exit code
says how it ended:

| Code | Meaning |
|---|---|
| 0 | the NRO was captured (setup's restricted boot ends here), the game exited, or `--frames` / `--seconds` was reached |
| 1 | a self-test failed |
| 2 | the game folder, the NPDM or a module cannot be read; the address space cannot be reserved; no such self-test |
| 3 | the watchdog ended the run: `--timeout` reached or the game hung (each guest thread's state is in the log) |
| 4 | the CPU lacks instructions this build needs (above) |
| 5 | an installation's data folder cannot be made or written (the message names it and what to do: `install-folders.md#a-folder-that-cannot-be-written`) |
| 70 | a fatal runtime error (the log names it; `--nvn-probe`: a check failed or the tables cannot be written) |
| 71 | a guest thread returned from its entry function |
| 72-74 | an unimplemented named port, GetInfo type or SVC was reached (the log names it) |
| 75 | the game aborted (`svcBreak`) |
| 76-78 | a guest BRK, an undefined instruction or a memory fault (crash report in the log) |
| 79 | an IPC request this build does not answer: unknown service, command or control request; malformed message |
| 80-81 | a RomFS read this build cannot serve, or a host read error |
| 82-84 | the NRO capture failed: not an NRO, cannot be written, not registered by the NRR |

### The watchdog

The thread `watchdog` (`runtime/app/watchdog.c`) looks once a second and has two rules (plano-10 T9):

- **A run limit**, only when one is given: `--timeout N` ends the run N seconds after its start. The default is 0, no
  limit: a player's session lasts as long as the player plays. Automated runs pass one: the gate's self-tests
  (`--timeout 60`), `tools/build/nro_setup.py`, `tools/gfx/hw_measure.py`, `tools/ui/render_pages.py` (120), every
  route's `Run:` line (`../game/boot.md#routes`). Before plano-10 every run ended at 30 s unless told otherwise.
- **A hang**: once the game has presented a frame, `--hang N` seconds (default 120) without another. A game that
  draws stops drawing when it is stuck: a thread that waits forever, a deadlock, a GPU wait that never ends. Not
  counted: the time before the first frame (the boot draws nothing for its first seconds), the time the settings menu
  is open (it holds the game) and the time between two looks more than 5 s apart (the computer asleep, the process
  stopped in a debugger). A minimized window still counts: the game keeps presenting then (the present thread drops
  the pictures, `vk-present.md`). `--hang 0` turns it off.

Either rule writes `watchdog: ...` with the reason, each guest thread's state (`kern_dump_threads`: the SVC it waits
in, its core) and ends the run with exit code 3. The threads' states need the kernel's lock, which a deadlocked thread
may hold: a helper thread writes them, and after 3 s without them the run ends anyway (`the threads' states could not
be written ...`) without the end-of-run report, which needs the same lock. The start line says what applies:
`watchdog: no limit on the run's length (--timeout); a hang is 120 s without a frame`.

Why 120 s: the longest gaps between two presented frames in 174 earlier game logs of this tree were 38.0 s (a
measuring run writing screenshots), 35.6 s (the last frame of runs capturing 2,500 frames: the capture's end) and
26.5 s (a stall of the Vulkan replay in a run with no capture, 2026-12-07 14:21); the owner's play sessions, 7.6 s.
A run that captures or traces many frames may need more: `--hang 0` or a larger N.

### Measurements

The measurements dated before 2026-12-11 include the `noavx2` (x86-64-v2) build the project had then; it was removed
that day (decision 0016) and the tables keep it as measured.

Intel Core i9-11900K (8 cores, 16 threads), 64 GB, Windows 11 Pro 26200, clang 23.1.5 (llvm-mingw 20261104), the
sources and `build/` on one NVMe SSD, 2026-12-07, tree not committed. The game build with the NRO lifted
(`build/logs/phase4/builds.txt`):

| Step | `avx2` | `noavx2` |
|---|---|---|
| `recomp/gen.py` for `main` and `sdk` (54 chunks, 150 MB of C) | 9.1 s | (the same C) |
| `recomp/gen.py --module <nro> --name nro0` (151 chunks, 338 MB of C) | 13.4 s | (the same C) |
| cold build (`--clean`): 272 objects compiled, linked | 97.2 s | 101.1 s |
| nothing changed: 272 cached | 0.28 s | 0.30 s |
| one runtime file changed (`touch runtime/sdk/services/aoc.c`): 1 compiled, linked | 0.76 s | 0.73 s |
| objects in all | 245,284,594 bytes | 248,315,616 bytes |
| of which `nro0` (151 chunks and the table) | 171,366,638 bytes | 173,787,865 bytes |
| of which `sdk` (50 chunks and the table) | 65,624,137 bytes | 65,885,424 bytes |
| of which `main` (4 chunks and the table) | 7,468,362 bytes | 7,818,969 bytes |
| `mtf-recomp.exe` | 206,296,064 bytes | 208,513,024 bytes |

**Optimisation level of the generated C**, measured on three `nro0` chunks compiled one at a time
(`build/logs/phase4/opt-levels.txt`):

| Level | Time | Objects |
|---|---|---|
| `-O0` | 9.3 s | 21.5 MB |
| `-O1` (kept) | 9.4 s | 3.6 MB |
| `-O2` | 12.4 s | 3.7 MB |

`-O1` compiles as fast as `-O0` with objects six times smaller; `-O2` costs a third more time for no smaller object.
Run-time speed at each level is not measured yet (the boot ends before the game loop).

**Chunk size**, measured on `nro0` compiled cold, 16 compiles at a time, `avx2` flags
(`build/logs/phase4/chunk-sizes.txt`):

| `--chunk-bytes` | Files | Wall time | Slowest file | Objects |
|---|---|---|---|---|
| 1,000,000 | 358 | 74.3 s | 7.9 s | 172.2 MB |
| 3,000,000 (kept) | 152 | 67.2 s | 13.7 s | 171.4 MB |
| 6,000,000 | 103 | 70.4 s | 25.4 s | 171.7 MB |

Smaller chunks add per-file work (headers, prologues: 1,173 s of compile time in all against 1,030 s); larger ones leave
the last minutes to a few long files. 3 MB is the shortest cold build of the three and is kept.

Phase 5a (2026-12-07, the same machine, the NVN2 front end, back ends, hid and the overrides added): the `noavx2` game
build compiled cold in 96.8 s; the gate ran in 1 min 42 s; the self-tests on Linux (WSL Ubuntu 24.04, kernel 6.18,
clang 18.1.3), cold, both variants: 92 objects each, 5.6 s for both. The NVN driver survey (`nvn_driver.py`) runs in
under 2 s when its tables are stale (1.7 s for it and a link that compiled nothing).

Phase 5a2 (2026-12-07, audio, fonts and the new self-tests added): the gate ran in 1 min 38 s; the self-tests on
Linux (WSL Ubuntu 24.04, kernel 6.18.33, clang 18.1.3), cold, both variants: 105 objects each, 3.0 s each, 54 tests
passed in each. The sources reach WSL as a tar stream into its `/tmp` (that WSL sees only part of the Windows
drive).

Phase 5a3 (2026-12-07, the video decoders and libvpx added): the gate passed with 174 Python tests and 59 self-tests
in each Windows variant; the self-tests on Linux (the same WSL, the distribution's libvpx 1.14.0), cold, both
variants: 116 objects each, 3.4 s and 3.2 s, 59 tests passed in each.

Installer stage I1 (2026-12-11, the same machine, from commit `ea93ac0` with the stage's changes not committed yet;
`avx2`, the game with the NRO lifted, the libraries already built): the runtime kit and the link through it against
the link from objects of `ea93ac0`'s `build.py`, on the same tree (`build/logs` of the stage are not kept):

| Step | Objects linked (before) | The kit (after) |
|---|---|---|
| cold build (`--clean`): 444 compiled, linked | 92.7 s, 116.1 s | 96.6 s, 99.3 s |
| nothing changed | 0.3 s (three runs) | 0.3 s (three runs) |
| one runtime file changed (`touch runtime/sdk/services/aoc.c`): 1 compiled, archived, linked | 0.8 s (three runs) | 0.9 s (three runs: 0.05 s of it the archive) |
| `mtf-recomp.exe` | the same defined symbols and the same code, data and resource sections | |

The cold builds differ by the machine's noise more than by the archive; a changed runtime file costs the library's
update (about 0.05 s) and a link of the same size. The kits: `windows-avx2` 5,519,316 bytes of library
(`libvpx.a` 681,708 and `mtf-recomp-res.o` 96,622 beside it), `linux-avx2-nogame` 7,135,066 and
`linux-noavx2-nogame` 7,006,852 (WSL Ubuntu 24.04, clang 18.1.3: 235 objects each, 19 s for both cold). The link-only
mode in an empty folder: 209 compiled (the glue and 208 chunks, 478 MB of C) and linked in 85 s.

One CPU level (decision 0016, 2026-12-11, the same machine and tree with the removal not committed yet): the whole
gate took 101 s against 136 s with both variants (the self-test build, the self-tests, the replay under the validation
layer, the link check and the compile check now run once). The first build after the change compiled every runtime
object again (their flags changed) and rebuilt libvpx and SDL3 once (`deps.py` changed, and its hash is in their
stamps): `--no-game` 234 compiled in 91 s; the game build then compiled 239 and kept the 204 objects of the generated
C (their flags did not change), 18 s. The `windows-avx2` library is 5,519,162 bytes (the empty `fma.c` object gone).
Linux (WSL Ubuntu 24.04, clang 18.1.3), `--no-game` cold: 233 compiled, 8.4 s; `linux-avx2-nogame` 7,135,142 bytes.

## What the console does

Nothing to compare: the console runs the game's own ARM code. The build's job is to keep the PC's output the same on
every x86-64 CPU it supports.

## What we do the same and where we differ

- Same as mkw-recomp: the x86-64-v3 flags; generated C at `-O1` (`tools/cpu/toolchain.py GEN_FLAGS`), runtime at
  `-O2`.
- Different: one CPU level only, as Longshot (mkw-recomp also builds an x86-64-v2 variant with a software `fma`, as
  this project did until decision 0016); the start-up check is ours and names what the processor lacks.
- Measured in phase 3, before the NRO was lifted (the build with it: Measurements, above), on an Intel Core i9-11900K
  (8 cores, 16 threads, x86-64-v3), 64 GB, NVIDIA GeForce RTX 5080 (driver 32.0.16.2147; no GPU work in this phase),
  Windows 11 Pro 26200, clang 23.1.5 (llvm-mingw 20261104), 2026-12-06, tree not committed (with the `noavx2` build
  the project had then, removed by decision 0016):

| Build | Objects | Time |
|---|---|---|
| game, `avx2`, cold (`--clean`) | 101 compiled | 31.5 s |
| game, `noavx2`, cold | 101 compiled | 31.8 s |
| game, either variant, nothing changed | 101 cached | 0.24 s |
| game, `avx2`, one runtime file changed | 1 compiled | 0.56 s |
| game, `avx2`, the C regenerated (`recomp/gen.py` touched) | 9 s generation, then 3 compiled, 98 cached | 10.1 s |
| self-tests (`--no-game`), cold, each variant | 45 compiled | 1.7 s |
| self-tests on Linux (WSL Ubuntu 24.04, kernel 6.18, clang 18.1.3), cold, both variants | 90 compiled | 2.7 s |
| the same, nothing changed | 90 cached | 0.15 s |

## Options

Build (`tools/build/build.py`):

| Option | Default | Meaning |
|---|---|---|
| `--no-game` | off | the runtime and its self-tests only |
| `--version` | `1.1.1` | the game version whose generated C is linked |
| `--target windows\|linux` | this OS | `linux` on Windows builds through WSL (`--no-game` only; that WSL must see the tree) |
| `--jobs N` | logical processors | parallel compiles |
| `--clean` | off | drop the cached objects and the runtime kit first |
| `--no-capture` | off | a game build stops after the first build when no NRO was captured yet (`nro-module.md#setup-order`) |
| `--code-opts NAME=0\|1,...` | the table's defaults | change code options of the generated code, as a program named after them ([Code options](#code-options)); a bad entry warns and keeps the default |
| `--no-pgo` | off | the runtime without its stored profile, as `mtf-recomp-nopgo` ([The profile](#the-profile)) |
| `--pgo-train` | off | the program that measures a profile, `mtf-recomp-pgotrain` |
| `--pgo-merge [FILE ...]` | | store the profile those runs wrote (default: `build/pgo/raw/`); builds nothing |
| `MTF_CLANG` | found | the clang to use |

Runtime (the table `runtime/core/base/cfg_table.toml`, `settings.md#the-table`; each is `--key value`,
`--key=value` or the environment variable; the command line wins over the environment, which wins over the player's
`settings.toml` for the player settings, which wins over the default; a bad value warns and keeps the default; the log
lists every value and where it came from; `mtf-recomp --help` lists every option and marks the player settings; in an
installation the folder options, `gpu` and `vk-translate` take the installation's defaults instead:
`install-folders.md#the-defaults`):

| Option | Variable | Default | Meaning |
|---|---|---|---|
| `timeout` | `MTF_TIMEOUT` | 0 | seconds before the watchdog ends the run (exit code 3), with each guest thread's state in the log; 0: no limit (`#the-watchdog`) |
| `hang` | `MTF_HANG` | 120 | seconds without a presented frame, after the first, before the watchdog calls the game stuck and ends the run (exit code 3); the settings menu's time not counted; 0: off |
| `log-dir` | `MTF_LOG_DIR` | `build/logs` | folder of the run's log |
| `game-dir` | `MTF_GAME_DIR` | `build/game/1.1.1` | the prepared game: `exefs/`, `romfs/`; `nro/` is written here |
| `save-dir` | `MTF_SAVE_DIR` | `build/save` | the console's own storage: the user account and the game's save data (`saves.md`) |
| `config-dir` | `MTF_CONFIG_DIR` | `build/config` | the folder of the player's `settings.toml` (`settings.md#where-the-file-is`) |
| `language` | `MTF_LANGUAGE` | `auto` | the console's system language: a LanguageCode (`en-US`, `pt-BR`, `ja`...) or `auto`, the computer's (`services.md#system-settings`) |
| `trace-svc` | `MTF_TRACE_SVC` | 0 | log every SVC with its arguments and result |
| `wait-stats` | `MTF_WAIT_STATS` | 0 | measure kernel sleeps, mutex hand-over time and kernel-lock contention per frame and over the run (`threads.md#wait-counters`) |
| `trace-ipc` | `MTF_TRACE_IPC` | 0 | log every IPC request (the first of each service and command is always logged) and each RomFS read with its offset and size; `tools/survey/cra.py reads <log>` names the files of `42` read, with the time of their first read |
| `fnprof` | `MTF_FNPROF` | 0 | record every guest function entered, in first-entry order with counts (`<log>-calls.tsv`) |
| `ipc-yield` | `MTF_IPC_YIELD` | 1 | a thread waiting for a service gives its virtual core up, as on the console (`threads.md#virtual-cores`) |
| `thread-start-wait` | `MTF_THREAD_START_WAIT` | 1000 | ms StartThread waits at most for the new thread to reach the scheduler, as on the console; 0: return at once, the earlier behaviour (`threads.md#creating-and-starting`) |
| `thread-start-delay` | `MTF_THREAD_START_DELAY` | 0 | development: ms each new guest thread's host thread sleeps before it reaches the scheduler, to make start-up races show at every run (`threads.md#what-we-do-the-same-and-where-we-differ`) |
| `frames` | `MTF_FRAMES` | 0 | end the run (exit 0) after this many presented frames; 0: no limit (`frame-pipeline.md#measuring-a-run`) |
| `seconds` | `MTF_SECONDS` | 0 | end the run (exit 0) at the first present this many seconds after the start; 0: no limit |
| `gpu` | `MTF_GPU` | `null` (an installation: `vulkan`) | the graphics back end: `null` (no GPU, for tests) or `vulkan` (`gfx-backend.md`, `vk-backend.md`) |
| `capture` | `MTF_CAPTURE` | 0 | write the graphics work of the first N presented frames to `<capture-dir>/<run>.nvncap` (`gfx-backend.md#capture-files`) |
| `capture-dir` | `MTF_CAPTURE_DIR` | `build/captures` | folder of the graphics captures |
| `shader-dump` | `MTF_SHADER_DUMP` | 1 | write each new shader to `<shader-dir>/<key>.ctl` and `.code` (`nvn-objects.md#programs`) |
| `shader-dir` | `MTF_SHADER_DIR` | `build/shaders` | folder of the dumped shaders |
| `tv-lines` | `MTF_TV_LINES` | 1440 | the docked console's TV output, 720 to 2160 lines (`vi.md`) |
| `pad-script` | `MTF_PAD_SCRIPT` | (none) | a pad script for player 1's Pro Controller (`input.md#pad-scripts`) |
| `amiibo-dir` | `MTF_AMIIBO_DIR` | `build/amiibo` | the folder of the player's own amiibo dumps (`amiibo.md#the-dump`) |
| `amiibo` | `MTF_AMIIBO` | (none) | a dump held to the reader at the first search for a tag (`amiibo.md#presenting-a-tag`) |
| `audio` | `MTF_AUDIO` | `device` | (phase 5a2) the audio sink: `device` (the default output device; `null` with a warning when none opens) or `null` (no sound, the console's timing kept) (`audio-sink.md`) |
| `audio-output` | `MTF_AUDIO_OUTPUT` | `auto` | the speaker layout the console reports: `auto` (the device's), `stereo`, `5.1`, `mono` (`audio.md#speaker-layout`) |
| `audio-capture` | `MTF_AUDIO_CAPTURE` | 0 | seconds of the mixed output to write to `<capture-dir>/<run>.wav` (`audio-sink.md#capture`) |
| `shared-font` | `MTF_SHARED_FONT` | (none) | other fonts for the console's built-in fonts: one TrueType or OpenType file, `system`, or `<type>=<file>` items; none: the project's set (`fonts.md#options`) |
| `font-dir` | `MTF_FONT_DIR` | `build/fonts` | the folder of the project's font set; `fonts/` beside the executable when it has none (`fonts.md#install`) |
| `button-glyphs` | `MTF_BUTTON_GLYPHS` | `auto` | the button icons: the device in player 1's hands, or `nintendo`, `xbox`, `xbox360`, `playstation`, `dualshock3`, `steam`, `generic`, `keyboard` (`fonts.md#button-glyphs`) |

## How to test it

- `uv run python -m unittest tests.test_build`: the one level and its flags, the source lists, the staleness rules
  (including paths with spaces in dependency files), the synthetic guest program, the start-up check with a simulated
  x86-64-v2 and x86-64-v1 processor (exit 4, the features it lacks).
- `uv run python tools/gate.py`: builds `--no-game`, runs the self-test executable, the link check below, and checks
  the refusal (`MTF_TEST_CPU_LEVEL=2` must exit 4 naming `x86-64-v3` and what is missing, `AVX2` among it).
- `uv run python tools/build/link_check.py` (the gate runs it; Windows and Linux): copies the
  `-nogame` kit into a temporary folder whose path holds a space and `é`, writes a stand-in for the
  generated C (one module, one function, its table), links it with the link-only mode, checks that no dependency file
  names the checkout's `runtime/`, and runs the program with `--folders` in each situation of `install-folders.md`
  (neither, the marker, `RECOMPLAUNCHER_DATA`, options over them, a data folder that cannot be made: exit 5).
  `--keep` leaves the folder.
- `uv run python -m unittest tests.test_build`: also the kit's description, its archiver's flags and the link-only
  mode's glue header and units, without a compiler.
- `uv run python -m unittest tests.test_pgo`: the profile's flags per source, its text form and what the merge refuses;
  with a clang, a small program instrumented, ended by several threads through `plat_exit`, merged and compiled with
  the result.
- By hand: `MTF_TEST_CPU_LEVEL=2 build/bin/avx2/mtf-recomp.exe --selftest` prints the refusal and exits 4.

## Known problems

- The Linux build was compiled and its self-tests run only in WSL from a copy under WSL's `/tmp` (the WSL of the
  development machine sees only another project's folder of the Windows drive, so `--target linux` from Windows
  cannot reach this tree); a native Linux machine runs `tools/build/build.py` directly. On 2026-12-11 (stage I1) the
  copy also held `build/brand` made on Windows, and `ui-golden` passed there; `mem-account` failed as before.
  That WSL has no numpy, so the synthetic guest's C (`synth_guest.c`, made by `recomp/gen.py`'s emitter) was made on
  Windows and copied with the sources. Nor has it skia-pathops, which `tools/fonts` needs since the project builds its
  own fonts: on 2026-12-11 `build/fonts` was made on Windows and copied too, and the copy's `build_fonts.py` replaced
  by a `main` that does nothing. There, then, `mem-account` (`test_account.c:43`, as `loader.md` notes) and
  `ui-golden` (`test_ui.c:82`; that build has no logo, numpy being missing; the cause not looked into) failed on
  `e698dd6` as well.
- The Linux target links the runtime and the self-tests only; the game's generated C is not built for Linux yet
  (installer stage I1b). So Linux has a runtime kit and a link-only mode proved with a stand-in game,
  but no game program: what the game's C needs on Linux (its compile flags there, the boot) is untried. A Linux kit
  made without nasm links the distribution's libvpx (`-lvpx`), so the PC that links and runs it needs libvpx's
  development and run-time packages; one made with nasm carries the pinned `libvpx.a` as Windows does.
- No zig toolchain was found, so no cross build from Windows to Linux without WSL.

## Code files

- `tools/build/build.py`: the build.
- `tools/build/objects.py`: the parallel compile with cached objects (the build's and the link-only mode's).
- `tools/build/runtime_kit.py`: the runtime kit (the library, its files, `kit.json`, the archiver).
- `tools/build/link_game.py`: the link-only mode (and the link `build.py` runs); `tools/build/link_check.py`: its
  check with a stand-in game.
- `tools/build/pgo.py`: the runtime's profile (its flags, the merge); `tools/build/runtime.proftext`: the profile;
  `runtime/platform/plat_profile.h`: its writing as the training program ends.
- `tools/build/deps.py`: the pinned third-party libraries (libvpx, and nasm on Windows; SDL3 and RenHDrum).
- `tools/cpu/toolchain.py`: clang search, the level's flag (`MARCH`), the build's folder name (`BUILD`), the generated
  code's flags.
- `runtime/app/cpucheck.c`, `runtime/app/cpucheck.h`: the start-up check.
- `runtime/app/main.c`: options, log, self-tests or boot; `runtime/app/watchdog.c`: the run limit and the hang rule.
- `runtime/core/base/folders.c`: a checkout or an installation, and its folders (`install-folders.md`).
- `runtime/core/base/cfg_table.toml`: the options table (`settings.md`); `cfg.c`: the reads.
- `tests/test_build.py`, `tests/test_pgo.py`.
