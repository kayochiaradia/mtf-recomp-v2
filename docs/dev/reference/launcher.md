# The launcher (MTF Recomp.exe)

Decision: [0014](../../decisions/0014-launcher-in-rust.md). For players: [docs/user/launcher.md](../../user/launcher.md).

## What it is

`MTF Recomp.exe` is the program the player double-clicks. Without arguments it opens [its window](#the-window): Play,
the game's settings, and the game's state while it runs. With `--play`, or with any option of the game, it opens the
game at once and shows no window of its own; a message box says, in the player's language, why a run failed.

It is a Windows GUI program (no console window), written in Rust. It does not install or prepare the game: that is the
separate [setup program](setup-program.md), which the window offers to open when there is no game to start and
`MTF-Setup.exe` is beside it.

## What it does

`mtf_launcher_core::flow::start` reads the arguments: none opens the window; `--play` alone or before the game's
options, or those options without it, start the game directly. A window that cannot open (its fonts are missing, no
display) says so on standard error and the game starts directly, so a damaged package still plays.

The direct start is `mtf_launcher_core::flow::run`, in this order:

1. the language (`texts::choose` over the system's interface languages);
2. the installation and the processor ([finding the game](#finding-the-game), [the processor](#the-processor));
   nothing to run is told and the launcher ends with code 100 (no game) or 101 (the processor cannot run the game);
3. one instance per installation: a second launcher, or a game started some other way, brings the running game's
   window to the front and ends with code 0 without starting anything. An open launcher window with no game does not
   count: its lock is another one, so Steam and shortcuts start the game beside it;
4. the command line ([what it passes](#what-it-passes));
5. the start and the wait ([watching the game](#watching-the-game));
6. the telling ([messages](#messages)): nothing after a normal end; a start the system refused ends with code 102;
   a failure ends with the game's exit code (so `start /wait "MTF Recomp.exe"` in a script sees it).

## How it is built: five parts over one seam

| Part | Where | What it knows |
|---|---|---|
| (a) finding the installation | `core/src/install.rs`, `core/src/cpu.rs` | the two layouts, the game's program in each, the CPU level it needs; whether this processor runs it. |
| (b) the game's command line | `core/src/command.rs` | the two options it may pass and the player's own arguments. |
| (c) starting and watching | `app/src/windows/` (the platform), `app/src/portable.rs` (std alone), `core/src/output.rs` (the game's report) | processes, the job object, windows; nothing about messages. |
| (d) telling the player | `core/src/report.rs`, `core/src/texts.rs` | the message of each outcome, the language; nothing about processes. |
| (e) the window | `core/src/home.rs`, `settings.rs`, `facts.rs`, `toml_lines.rs`, `folders.rs`, `rows.rs`, `save_import.rs`, `mods.rs`, `steam.rs`, `zip.rs` (what it knows and changes), `app/src/home/` (how it looks), `launcher/ui/` (what it shares with setup) | the states of a run, the settings file; nothing about processes. |

The launcher itself uses three of the workspace crates: `mtf-launcher-core` (pure logic, `#![forbid(unsafe_code)]`, no operating
system: `cargo test` runs it anywhere), `mtf-ui` ([the shared look](#the-shared-look)) and `mtf-launcher` (the program and its platform). The fourth is the separate [setup program](setup-program.md).

### The platform seam

`core::platform::Platform` is what the flow asks of the system: the interface languages, the CPU level, environment
variables, whether a file exists, the one-instance lock, whether the game runs, bringing its window forward, running
the game, telling the player. The Windows platform is `app/src/windows/` (compiled under `cfg(windows)`); the portable
one (`app/src/portable.rs`: std alone, a file lock for the one instance, messages on standard error, no window to bring
forward) serves any other system until it has its own, and Windows takes its process start and its reading of the
game's report from it. The tests' platform is a script (`flow.rs`). For the window the trait also asks the game's
window to close, ends the game, and says whether the system can do either (`reaches_the_window`: the portable platform
cannot, so its window shows no such buttons).

## Finding the game

Two layouts (`install::find`), told apart by where the launcher is:

| Layout | The launcher is | The game | Working folder | Save folder |
|---|---|---|---|---|
| development (a checkout) | `<root>/build/MTF Recomp.exe`, with `<root>/ARCHITECTURE.md` (the file the runtime itself looks for: `runtime/core/base/folders.c`) | `<root>/build/bin/avx2/mtf-recomp.exe` (Linux: `linux-avx2`) | `<root>` | `<root>/build/save-dono`, as `jogar.bat` kept it |
| installed | the installation's folder | `mtf-recomp.exe` beside it | that folder | the game's own default (`<data>/save`: `install-folders.md`) |

Neither is guessed from the working folder: the launcher's own path decides, so a double-click from Explorer, a
shortcut and a start from another folder behave the same.

An installed folder is `marked` when the runtime's marker, `mtf-recomp-install.txt`, is beside the launcher
(`install::INSTALL_MARKER`, the runtime's `FOLDERS_MARKER`; a test keeps them equal). The game then takes the
installation's defaults itself, Vulkan among them (`install-folders.md#the-defaults`); a folder without it is an older
or hand-made one, run as before.

### The processor

The game is built for one CPU level, x86-64-v3 (`build.md#the-cpu-level`, decision 0016); there is no build for an
older processor. The launcher counts the processor's level as the game counts it (`runtime/app/cpucheck.c`): `cpu.rs`
asks `is_x86_feature_detected!` for each feature of the level. std reports AVX, AVX2, FMA and F16C only when CPUID says
XSAVE/OSXSAVE exist and `XGETBV(0)` says the operating system saves the XMM and YMM state, which is the operating
system check the game makes, so the launcher never starts a game that would refuse the processor (exit 4). Below
x86-64-v3 (`install::GAME_LEVEL`, kept equal to `toolchain.py`'s `MARCH` and `cpucheck.h`'s `MTF_CPU_LEVEL` by a test)
nothing starts and the message says plainly that this processor cannot run the game and what it needs
(`launcher.cpu.too-old`). `MTF_TEST_CPU_LEVEL=1..3` lowers the level for tests, read as the game reads it.

## What it passes

Only what must be passed (`command.rs`); each is an option of the settings table without a menu row (a test reads
`runtime/core/base/cfg_table.toml` and fails if that changes):

| Option | When | Why |
|---|---|---|
| `--gpu vulkan` | a checkout, or an installed folder without the marker | there the table's default is `null`, the back end without a GPU, meant for tests; playing needs Vulkan. A marked installation's default is already `vulkan` (the table's `installed` value, its one owner), so nothing is passed |
| `--save-dir <root>/build/save-dono` | development layout only | the player's saves apart from the tests' `build/save` (what `jogar.bat` did) |
| `--save-backup-dir <root>/save-backups` | development layout only | copies of that save outside `build/`, which may be deleted whole (`saves.md#backups`) |

A value is not passed when the player already gave it: on the command line (`--gpu null`, `--gpu=null`) or in the
environment (`MTF_GPU`, `MTF_SAVE_DIR`, `MTF_SAVE_BACKUP_DIR`); the game reads those itself. The launcher's own arguments are none: every
argument is the game's and goes after these, unchanged and in order (`MTF Recomp.exe --fullscreen 1`). Nothing the
settings table owns is hard-coded: window mode, audio, the present mode, graphics and the rest come from `settings.toml` and the
game's defaults (`settings.md#precedence`).

## Watching the game

The game is a console program; the launcher has no console, so it starts it with `CREATE_NO_WINDOW`: no console window
appears, and the game's own window is the only one. Standard input is closed and standard output dropped; standard
error goes to the launcher through a pipe, read on a thread of its own to its end, so the game never waits on it
([what the game reports](#what-the-game-reports)).

**One instance.** A named mutex in the user's session, named by a hash of the installation's folder
(`MTF-Recomp-launcher-<hash>`), is held while the launcher has a game: a direct start's whole life, and in the
window from Play to the game's end. The window itself holds `...-window`, for one window. A second launcher of the same installation, or one
that finds the game's program already running (started from a terminal), looks for a visible top-level window of
that program (up to 20 s, as the game opens it a few seconds in) and brings it to the front the way Windows allows a
program started by the one in front (`window.md#the-focus`): restore if minimised, `SetForegroundWindow`; no attached
input queues, no simulated keys. Two checkouts or installations have separate locks.

**The job object.** Before the game starts, the launcher creates an unnamed job with
`JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE` and puts itself in it; the game is born inside it. If the launcher is ended in
any way (the Task Manager, a crash, logging off), Windows closes the job's last handle and ends the game with it: no
game left running with no one to tell what happened. The choice over a plain child process is that a child survives a
killed parent; over a watcher thread, that nothing needs to survive for the rule to hold. The job also holds the run
the game restarts from its settings menu (`runtime/ui/ui_main.c`: a new process with the same arguments, then the old
one exits 0): the launcher follows the job's processes that run the game's program until none is left, so a restart
is not mistaken for the end. When the game has ended the rule is lifted (`release`) before the launcher exits: the
launcher is in the job too, and closing its last handle with the rule on would end the launcher and lose its exit
code. If Windows refuses a job, the game runs without one and the first process alone is watched.

**The runtime's close and hang rules stay the runtime's.** The launcher never closes the game's window, never sends it
a message, never ends it while the launcher lives, and sets no run limit: closing the window asks the game to close
and waits for it, and a game that stops drawing is ended by the runtime's watchdog with exit 3
(`window.md#closing`, `build.md#the-watchdog`). The launcher only waits and reports.

`panic = "abort"` in the release profile is safe because nothing in the launcher catches an unwind: the wait is plain
blocking calls and no panic is used for control flow. The Rust rules forbid `unwrap`, `expect` and `panic!` outside
tests (AGENTS.md, "Rust").

## What the game reports

The launcher reads the game's standard error for the few facts it tells the player. The lines are the runtime's own;
a test per line finds its wording in the runtime's sources, so a changed wording fails there instead of silently
turning a message into the generic one:

| Line | Source | Used for |
|---|---|---|
| `mtf-recomp <build> build (x86-64-vN; this CPU x86-64-vN), log <path>` (`<build>`: `avx2`) | `runtime/app/main.c` | the log's path |
| `kernel: process exit <code>: <why>` | `kernel/kern_thread.c` | the reason |
| `fatal: <message>` | `main.c` `on_fatal`, `dispatch.c` `rt_fatal` | the detail (comes before the kernel's generic reason) |
| `--gpu vulkan: <why>` | `main.c` `make_vulkan` | the missing-Vulkan message and its detail |
| `the game's main.npdm cannot be read ...` | `boot/boot.c` | the game-not-prepared message (exit 2) |

Only the last four lines and 600 bytes of each are kept: a run can write for hours. A run the game restarted writes to
its own log, which the launcher does not read: the message then names the folder and the run's process id (the log is
`...-<pid>.log`) instead of a path it does not know.

## Messages

The message box is the system's (`MessageBoxW`, error icon, in front), in the system's UI language: the first language
of the user's list that the launcher has, as `assets/strings/languages.tsv` says (`settings.md#languages`: every
Portuguese tag, `pt-PT` too, takes `pt-BR`; `es-MX` takes `es-419`, `es` and `es-ES` take `es-ES`; `zh-TW`, `zh-HK`
and `zh-Hant` take `zh-Hant`, `zh`, `zh-CN` and `zh-SG` `zh-Hans`; Polish is chosen too, though the console has
none), else English. A text missing in a language is the English one. The texts are the `launcher.*` keys of every
`assets/strings/<code>.json`, the files the menu and the player's pages come from, embedded in the program when it is
built (an installation has no strings folder to lose): `launcher/core/src/languages.rs`, written by
`tools/settings/gen.py` from the list, names them. A test keeps every key in every language, every placeholder, and
one text per exit code of the runtime's table; another the tags a system gives against a made-up list. The message
box draws with the system's font, which Windows links to its Japanese, Chinese and Korean fonts; on Linux the text
goes to the terminal, whose font decides (not tested there with CJK).

A message is, in order: what happened (its own text for the cause), what the game reported, `Exit code: N` (a Windows
crash code also in hexadecimal), and where the log is. The causes:

| Outcome | Detected from | Launcher exit |
|---|---|---|
| no game program | the layout's program does not exist | 100 |
| processor below x86-64-v3 | the processor's level against the game's | 101 |
| the system refused to start the program | `CreateProcess`'s reason | 102 |
| Vulkan missing | exit 2 and the game's `--gpu vulkan:` line | the game's |
| game not prepared (no data folder) | exit 2 and the `main.npdm` line | the game's |
| any other code | the runtime's table (`build.md#running`): 1, 2, 3, 4, 5, 70 to 84 | the game's |
| a code not in the table (a crash) | the generic text | the game's |
| 0 | nothing is said | 0 |

## The window

One window, 1100 by 700 at its start and 960 by 600 at the least, with the pages in a rail at the left: Play, and the
settings menu's own tabs. `Home` (`core/src/home.rs`) holds the state and has no system; `app/src/home/` draws it and
does what the player asks.

| State | Shown | The player can |
|---|---|---|
| Ready | Play, focused so Enter plays; the quick settings | play, change settings, open the save, log and game folders |
| Blocked | why no game can start here (the texts of [the messages](#messages)) | open the setup program when it is beside |
| Running | the settings, locked | show the game, close it, use the window as before |
| Closing | the same; after 10 s, a button that ends the game | wait, or end it |

- **The game is a separate process.** Each start waits on a thread of its own with its own `Platform`, so the window
  stays live. It draws only when something changes: 0.000 s of processor time in 5 s beside a running game (measured
  2026-12-22 on the owner's PC, i9-11900K, commit 45822aa with this work).
- **Close the game** posts `WM_CLOSE` to the game's window, what its own X does, so it saves. Ending it by force is
  only offered after 10 s without an answer, and is no failure to tell.
- **Closing the launcher's window while the game runs** hides it: the game lives in the launcher's job object
  ([watching the game](#watching-the-game)) and would end with it. The launcher then ends with the game, or shows
  itself again if the game failed. The same while a save or a mod is being copied.
- **A failure** is a card on the first page with the message box's text, the whole of it for the clipboard, until it is
  dismissed or a new game starts.
- **Import a save** picks a folder with the system's dialog (`rfd`, as setup does) and imports it on a thread of its
  own ([what it does](saves.md#a-save-from-elsewhere)). Play waits until it is done.
- **Mods** lists the folders of the mods folder with a switch each, and adds a `.zip` on a thread of its own
  ([mods](mods.md#the-launchers-page)).
- **One window**: a second one brings the running game forward, or else the open window. Play does nothing but bring the
  game forward when `--play` has started it meanwhile.

The window opens in 0.11 s and the game's window 0.6 s after Play (same measurement). It draws with the CPU
(decision 0018), so it opens on a PC whose graphics driver does not work, and says why the game does not. No gamepad
moves in it: the game's own menu is the one for the couch.

## The settings

The rows are the settings menu's, written by `tools/settings/launcher_rows.py` from the settings table into
`core/src/rows.rs`: a setting added to the table is in the launcher after `gen.py`. Left out are the rows only the
running game can offer (players, keys, amiibo), which their page says.

- The launcher reads and writes the same `settings.toml` ([where it is](settings.md#where-the-file-is)). It changes
  one line and keeps every other as it was, comments included (`toml_lines.rs`), through a new file renamed over the
  old one. A value at its default is removed, as the game does. A file it cannot read is never replaced: the page says
  why the change was not saved.
- An option in the environment or on the command line still wins in the game; the window does not show it.
- What depends on the PC (the graphics cards, DLSS, FSR) comes from [the facts file](settings.md#the-facts-file) the
  game writes. Before its first run, what every PC has is offered, and each upscaler whose library is in `vendor-libs/`
  beside the game (`facts.rs`): the game checks the choice against the graphics card and draws its own picture where
  the card cannot. The Graphics page says more will appear.
- Everything is locked while the game runs, because the game holds the settings then and would write over them.
- The quick settings of the first page are `home::QUICK`: full screen, resolution, upscaling, frame rate cap.
- A choice is a field with a list (`mtf_ui::controls::select`, the setup program's language too): as wide as its field,
  words starting at the same place, a tick on the value in use, one line lit by the pointer or the arrow keys. Enter
  picks, Esc closes, and the keys go on from the field. It opens at once: nothing in the window is animated by egui.
- The language is the menu's (`menu-language`), else the system's; changing it changes the window at once.

## The shared look

`launcher/ui` (`mtf-ui`) is what the launcher's and the setup's windows share: the palette and fonts
(`appearance.rs`), the controls (`controls.rs`), the CPU painter (`raster.rs`), the native window and its event loop
behind the `Client` trait (`desktop.rs`), pictures without a window (`picture.rs`) and the layout check of both
programs' tests (`check.rs`). `controls::wrapped` lays out every text: it keeps a Chinese or Japanese opening bracket
with the words it opens, which egui leaves at the end of a line.

It needs `fonts/` and `brand/logo-96.png` beside the program (`MTF_FONT_DIR` and `MTF_BRAND_DIR` point elsewhere).

## Building

`uv run python tools/build/build.py` builds both desktop executables (`--launcher-only` builds them without the game);
`tools/build/launcher_exe.py` is the one place that finds the toolchain and calls cargo.

- Toolchain: `launcher/rust-toolchain.toml` pins Rust 1.97.1 (`x86_64-pc-windows-gnu` on Windows: the llvm-mingw world
  of the runtime, with `clippy` and `rustfmt`). The toolchain is found by path, never through whichever `cargo` is on
  `PATH`: `$MTF_CARGO` (a toolchain's `cargo`), else `$RUSTUP_HOME` (default `~/.rustup`)`/toolchains/<channel>-<host>/bin`.
  Missing, the build and the gate fail saying how to install it (`rustup toolchain install 1.97.1-x86_64-pc-windows-gnu
  --profile minimal --component clippy --component rustfmt`).
- Dependencies (`THIRD_PARTY_NOTICES.md`): `serde_json` (the strings files) and `windows-sys` (Win32 calls), with their
  few dependencies; all MIT or Apache-2.0 class. `launcher/Cargo.lock` is committed and every call is `--locked
  --offline`: fetch the crates once with network (`cargo fetch --locked` in `launcher/`, the command the error
  prints), and every build after works offline.
- Output goes to `build/launcher/` (`launcher/.cargo/config.toml`), then the program is copied to
  `build/MTF Recomp.exe`. The build compares the contents when the sizes match. If the executable differs,
  the build copies it to a temporary directory beside the destination and replaces the installed file only after
  the copy finishes. An interrupted copy leaves the previous launcher available.
- No path of the PC that built them is in the programs: `remap_flags`, with the reason and the check in
  [the build page](build.md#no-paths-of-the-builder). `RUSTFLAGS` of your own replaces the project's flags whole.
- Release profile for size (`opt-level = "z"`, LTO, one codegen unit, `strip`, `panic = "abort"`).
- Icon, manifest and version: `launcher/app/build.rs` compiles `launcher/app/launcher.rc` with the `llvm-windres` beside
  `MTF_CLANG`'s clang (the same lookup as the game's icon, `build.py` `icon_resource`), which includes the brand's
  own `build/brand/mtf-recomp.rc` (icon, manifest: `tools/brand/make_icon.py`, the game's too; there is no second icon
  path) and adds the version information (`MTF Recomp`, the project's version). Without `MTF_WINDRES` and
  `MTF_BRAND_DIR` (`cargo test`, `cargo clippy`) there are no resources and the program works the same.

## How it is tested

`tools/gate.py` step 15, in `launcher/`: `cargo fmt --all --check`, `cargo clippy --workspace --all-targets --locked
--offline -- -D warnings`, `cargo test --workspace --locked --offline`.

- Core (`core/src/*.rs`, `#[cfg(test)]` beside the code): layouts and the processor's level on a made-up file system, the command
  line, the report's lines against the runtime's sources, each message, each exit code against the table in
  `build.md`, the languages, every text in every language, the flow on a scripted platform.
- The program (`app/tests/run.rs`): each test lays out an installation or a checkout in a folder of its own under
  `build/launcher/tmp`, with the launcher and, as `mtf-recomp.exe`, a stand-in built for the test
  (`app/tests/child/main.rs`) that records how it was started and exits with a code, sleeps, writes the runtime's lines,
  opens a window, or restarts itself. Never the game. `MTF_LAUNCHER_QUIET=1` sends the messages to standard error and
  only names the window a second launcher would bring forward, so a test never takes the keyboard from whoever is at
  the PC.

Not covered without the real game (owed by hand): a double-click from Explorer opens the game without a console;
a second double-click brings its window to the front; ending the launcher in the Task Manager ends the game;
the message boxes for a renamed game program and for a missing data folder.

The window: `every_state_fits_in_every_language_and_size` lays out the 18 states of `app/src/home/demo.rs` in the
14 languages at three sizes and fails on a text cut, over another or badly broken; `the_documents_pictures_match`
compares [the pictures](../../images/launcher) of English and Brazilian Portuguese with what the window draws now. After
a change of its look, write them again (from the checkout's root, per language and state):

```powershell
$env:MTF_LAUNCHER_DEMO = 'pt-BR/ready'
$env:MTF_LAUNCHER_CAPTURE = Join-Path (Get-Location) 'docs/images/launcher/pt-BR-ready.png'
& './build/MTF Recomp.exe'
```

Without `MTF_LAUNCHER_DEMO` the picture is of this PC's own state.

## Add to Steam

The button writes the launcher into `userdata/<user>/config/shortcuts.vdf` of every Steam user of this PC, as Steam's own
"Add a Non-Steam Game" does, for Big Picture and the Steam Deck. A new entry starts with `--play`: the game opens at once,
with no window that needs a mouse. The approach is mkw-recomp's (`tools/prepare/steam.py`), written anew in Rust
(`core/src/steam.rs`).

- **Steam open**: nothing is written, since Steam writes its own list over the file; the player is asked to close it.
- **An entry with the same program** keeps all the player gave it (name, options, categories). One named MTF Recomp whose
  program is gone is an installation that was moved: it is pointed at the new place.
- **The pictures** (portrait, wide, hero) are drawn by `app/src/home/cover.rs` into `config/grid`; one that is there stays.
- **Safety**: other entries are written back byte for byte, the list before goes to `shortcuts.vdf.bak`, the new one
  replaces the file whole, and a list this does not understand is left alone and told.

Tested with made-up Steam folders; a real list of 1,900 bytes read and written back equal (2026-12-22). Not tested: the
entry seen in Steam, and Linux.

## Known problems

- The window on Linux compiles and draws; it was not run on a desktop there, and cannot close the game or bring it
  forward yet. The portable platform has no job, so a launcher that ends there leaves the game running.
- The clipboard keeps the copied details only while the launcher is open on Linux.
- With `--play` a message is the system's box and cannot be copied as text; the log's path is written in it for that.

## Code files

`launcher/Cargo.toml` (workspace, lints, release profile), `launcher/rust-toolchain.toml`, `launcher/.cargo/config.toml`,
`launcher/rustfmt.toml`, `launcher/clippy.toml`, `launcher/core/src/` (`install.rs`, `cpu.rs`, `command.rs`,
`output.rs`, `report.rs`, `texts.rs`, `platform.rs`, `flow.rs`), `launcher/app/src/` (`main.rs`, `portable.rs`,
`windows/`), `launcher/app/build.rs`, `launcher/app/launcher.rc`, `launcher/app/tests/`, `tools/build/launcher_exe.py`.

## The Windows platform

`app/src/windows/`: `mod.rs` (the platform), `job.rs` (the job object), `process.rs` (a process by id: its image path,
waiting, its exit code), `window.rs` (finding and raising the game's window), `system.rs` (languages, the mutex, the
message box), `handle.rs` (an owned handle). Every `unsafe` block is around one Win32 call and carries a `SAFETY:`
comment saying why it is sound (AGENTS.md, "Rust"). With `MTF_LAUNCHER_QUIET=1` messages go to standard error.
