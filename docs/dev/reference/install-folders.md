# The installed layout: where a run reads and writes

Owner page of the folders on a player's PC (ARCHITECTURE.md section 11). `layout.md` is another subject: the guest
modules' addresses.

## What it is

One rule, decided once at the start of every run (`runtime/core/base/folders.c`, called by `runtime/app/main.c`
before the options are read), of where the runtime finds what it reads and puts what it writes. It tells three
situations apart, and a fourth that is neither:

| Situation | Recognised by | Written under | Read beside the program |
|---|---|---|---|
| a checkout | `ARCHITECTURE.md` in the program's folder or up to 5 folders above it (`build/bin/avx2/` sits 3 below) | the checkout's `build/` (the table's `@build/...` defaults), as before installations existed | the checkout's own files (`assets/`, `build/fonts/`) |
| an installation | `mtf-recomp-install.txt` beside the program | the installation's folder | `fonts/`, `pipeline-states.txt`, the DLLs |
| an installation started by the RecompLauncher | the marker, and `RECOMPLAUNCHER_DATA` set (not empty) | the folder `RECOMPLAUNCHER_DATA` names | the same |
| neither | no marker, no `ARCHITECTURE.md` | the current folder's `build/` (the old fallback, now said in the log) | |

The marker wins: a folder that has it is an installation even inside a checkout. A checkout with `RECOMPLAUNCHER_DATA`
set stays a checkout (only its settings file moves, as before: `settings.md#where-the-file-is`).

The marker is our own file, not `ARCHITECTURE.md`: an installer writes it (stage I2 of the installer plan), a checkout
never has it, and its text tells a person who finds it what it is. Its name lives in one place,
`runtime/core/base/folders.h` `FOLDERS_MARKER`; the launcher (`launcher/core/src/install.rs` `INSTALL_MARKER`) and the
gate's link check (`tools/build/link_check.py` `MARKER`) carry copies that tests keep equal.

## How it works

### The folders

An installation (`<install>`; `<data>` is `<install>` itself, or `RECOMPLAUNCHER_DATA`):

```
<install>/
  mtf-recomp(.exe)            the program; the marker mtf-recomp-install.txt beside it
  vendor-libs/                optional graphics libraries and their vendor licences
  fonts/  pipeline-states.txt the runtime's read-only files (and SDL3.dll, renhdrum.dll, libusb on Windows)
  licences/                   the licence texts, with LICENSE and THIRD_PARTY_NOTICES.md beside the program
<data>/
  game/                       everything made from the player's copy: exefs/, romfs/, nro/ ...
    shaders/                  the shader folder (its shaders.pack) the runtime reads
      cache/                  the Vulkan pipeline cache (per GPU and driver)
      dump/                   shaders the game handed over that were not in the pack (--shader-dump)
    captures/                 graphics captures (--capture), which hold the game's data
  save/  config/  logs/       the player's data: never touched by an update or a rebuild
  screenshots/  amiibo/       the player's own files
```

Removing `<data>/game/` and the program (linked on the player's PC, it holds the game's compiled code) leaves
nothing made from the game (ARCHITECTURE.md section 11). Nothing is written beside
the program but in `<data>` (when `<data>` is the installation, that is the same folder). The one exception is the
program itself: the setup steps (installer I3) link it beside the marker and the kit, and write the rest of what
they make under `<data>/game/` (`setup-steps.md#where-things-go`).

On Linux the rule is the same: no XDG folder (the project's docs give a checkout none either; `window.md` reads
`XDG_CURRENT_DESKTOP` only to name the desktop). Paths with spaces and any Unicode character work: the platform's
UTF-8 helpers make and open them (`runtime/platform/`), and on Windows the program's manifest makes its command line
and environment UTF-8 (`window.md#the-manifest`).

### Which data folder

An installation prepared by the window has its data in `<install>`, one prepared for a RecompLauncher in
`<install>/recompdata`. Without `RECOMPLAUNCHER_DATA` or an explicit option, the first of these that is there says which:

1. `game/ready.json` in `<install>`, then in `<install>/recompdata` (a finished preparation);
2. `game/setup-state.json` in the same order (one that was started);
3. none: `<install>`.

The second line matters after a repair that failed: a step that rewrites the game removes `ready.json` first, and
without it the saves, settings and logs were looked for in the other folder. Four programs follow the rule, each with
its test: the runtime (`runtime/core/base/folders.c`), the launcher (`launcher/core/src/folders.rs` `prepared_data`), the
setup program (`launcher/setup/src/options.rs`) and the step runner (`tools/setup/layout.py`).

### The defaults

Each option of the settings table (`runtime/core/base/cfg_table.toml`) whose default is a folder of the checkout (a
`@` path) also says where it is in an installation: its `installed` value, with `{data}` and `{program}` for the two
folders above. The generator refuses a `@` default without one, an `installed` value that names another folder, and
one on a player setting (`settings.md#the-table`). In an installation the store takes the `installed` value as the
default (`cfg_store_new`); the command line, the environment and `settings.toml` stay over it as everywhere
(`settings.md#precedence`).

| Option | A checkout's default | An installation's |
|---|---|---|
| `game-dir` | `build/game/1.1.1` | `{data}/game` |
| `save-dir` | `build/save` | `{data}/save` |
| `config-dir` | `build/config` | `{data}/config` |
| `log-dir` | `build/logs` | `{data}/logs` |
| `vk-shaders` | `build/sm86/out/shaders;build/sm86/out/shaders-static` | `{data}/game/shaders` |
| `vk-cache-dir` | `build/cache` | `{data}/game/shaders/cache` |
| `shader-dir` | `build/shaders` | `{data}/game/shaders/dump` |
| `capture-dir` | `build/captures` | `{data}/game/captures` |
| `shot-dir` | `build/screens` | `{data}/screenshots` |
| `amiibo-dir` | `build/amiibo` | `{data}/amiibo` |
| `font-dir` | `build/fonts` | `{program}/fonts` |
| `vk-pipeline-states` | `assets/pipeline-states/pipeline-states.txt` | `{program}/pipeline-states.txt` |
| `gpu` | `null` | `vulkan` |
| `vk-translate` | `1` | `0` |

Two are not folders: an installation plays on Vulkan, and it never starts the shader translator (it runs
`uv run python tools/shaders/translate_all.py` from a checkout, which a player's PC does not have): a shader the
installed pack lacks has its draws skipped and logged (`vk-shaders.md`). The table is the one owner of both choices
in an installation; the launcher passes `--gpu vulkan` only where the game would not take it itself, a checkout or a
folder without the marker (`launcher.md#what-it-passes`). A checkout's defaults are unchanged.

### A folder that cannot be written

In an installation the runtime makes `<data>` (and every missing folder above it) and writes and deletes a small file
there (`folders_writable`) before anything else. When that fails the run ends at once with **exit code 5**
(`build.md#running`) and one line on standard error that names the folder and what to do: install in a folder the
user may write to (on Windows not under Program Files), give the user write access, or set `RECOMPLAUNCHER_DATA` to
such a folder. A checkout is not checked (its log folder failing is exit 2, as before).

### Seeing what a run would use

`mtf-recomp --folders` prints the situation and the folders, one `name value` line each, and exits 0 without a boot
or a log (after the check above: an unwritable `<data>` is exit 5 there too). Every run's log also has them:
`folders: installed (mtf-recomp-install.txt beside the program ...): written under ...` and the resolved game, save,
settings, log, shader and cache folders, after the `cfg:` lines.

## What the console does

The console keeps a game's program, its data and its saves in places the system chooses; nothing to compare.

## What we do the same and where we differ

- Like the RecompLauncher's contract: only `{install}` and `{data}` are written, and
  `recomplauncher.json`'s settings file is `{data}/config/settings.toml`.
- Ours: the marker, `--folders`, and exit code 5.

## Options

`--folders` (above); the folder options of the table (`build.md#options`); `RECOMPLAUNCHER_DATA`.

## How to test it

- Self-tests (`--selftest`, Windows and Linux): `folders-situations` (the three situations and neither
  in made-up folders whose names hold a space and `é`; the marker over `ARCHITECTURE.md`; a folder named as the
  marker is no marker; trailing separators), `folders-defaults` (each situation's defaults over the real table, every
  `@` default with its installed value, everything written under `<data>`), `folders-option-wins` (the command line
  and the environment over an installation's defaults), `folders-settings-file` (where `settings.toml` is in each),
  `folders-writable` (a new folder is made and probed; a folder under a file is refused with a reason).
- The gate's link check (`tools/build/link_check.py`, `build.md#the-link-only-mode`): a program linked from a copy of
  the runtime kit alone, in a temporary folder outside any checkout whose path holds a space and `é`, run with
  `--folders` without the marker (neither), with it, with `RECOMPLAUNCHER_DATA`, with options over them, and with a
  data folder that cannot be made (exit 5).
- By hand on Linux: a read-only installation folder (`chmod 555`) exits 5 with the message (2026-12-11, WSL Ubuntu
  24.04).

## Known problems

- An installation is only as described when the setup steps have written the marker and filled `game/`; a folder with
  the program and no marker runs as neither.
- On Windows a read-only installation folder was not tried (the self-tests and the link check use a folder under a
  file, which fails on both systems).

## Code files

`runtime/core/base/folders.c`, `folders.h`; `runtime/app/main.c` (`data_writable`, `print_folders`);
`runtime/core/base/cfg_store.c` (`installed_value`), `cfg_table.toml` (`installed`); `runtime/tests/test_folders.c`;
`tools/build/link_check.py`; `launcher/core/src/install.rs`, `command.rs`.

### Optional vendor libraries

`assets/vendor-runtimes.json` gives source paths relative to each immutable repository commit. The installer records licence acceptance for that pin before fetching any file. A changed pin requires fresh acceptance. Verify size and SHA-256 before installing, keep the licence beside the libraries and preserve any existing file with different contents. The runtime only opens local files. The installation owns `vendor-libs/` beside the executable in all three layouts.
The runner stages verified objects in `<install>/tmp/vendor/`, even when RecompLauncher sets `<data>` to
`<install>/recompdata`. Each vendor's acceptance and per-file ownership receipts live in the existing
`<data>/game/setup-state.json`. The package places the pin manifest under the Python code root at
`assets/vendor-runtimes.json`. Optional downloads and removal are described in
[setup steps](setup-steps.md#optional-vendor-downloads).

Each active file has an `option` key and a `value`. The planned `framegen` row identifies the DLSS-G provider so the setup runner can leave it dormant: DLSS frame generation is not built (the built-in one needs no file).
