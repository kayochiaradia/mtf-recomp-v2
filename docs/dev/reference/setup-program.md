# The setup program

## What it is

MTF-Setup prepares one x86-64-v3 installation. The launcher starts the installed game.

## Package layout

The launcher is in `files/` ([why](release-package.md#what-it-holds)); a checkout has it beside setup in `build/`.

Linux setup recognises both LunarG's `libshaderc_shared.so.1` and Ubuntu's `libshaderc.so.1`.
The preflight accepts the same two validators as the translator, the shared SPIRV-Tools
library or the `spirv-val` program. The compiler remains required. Test with
`tests/test_setup_units.py` and a real compiler and validator on Linux.

The setup executable finds `tools/setup/run.py` and `tools/python/python.exe` (Linux
`tools/python/bin/python3`) beside itself. For a checkout, point `MTF_SETUP_PYTHON` at the interpreter and
`MTF_SETUP_RUNNER` at the script. The working directory does not select tools. The interpreter runs without the PC's own `PYTHONHOME`, `PYTHONPATH` and
user packages. [The release package](release-package.md) puts all of it in place.

## Runner lifetime

Windows starts the interpreter suspended and assigns it to a kill-on-close job before it runs.
Linux uses util-linux setpriv to request SIGTERM on parent death and setsid to start a session. Each runner step has its own process group in that session.
After requesting cancellation through a unique file, the supervisor can end the job or session.

## Options

`--prepare` streams the RecompLauncher protocol. `--status` queries installed readiness. The default opens the
window. Supply paths with `--install`, `--data` and `--game`. Step overrides use `--force` and `--from`.
For a headless vendor download pass both the engine ID and its explicitly accepted vendor ID.

The portable package includes the root `recomplauncher.json`. Its `prepare` entry selects
`MTF-Setup.exe` on Windows or `mtf-setup` on Linux and passes `--prepare` and a single
`--game={input:game}` argument. The original two-argument spelling also works. Setup honours
`RECOMPLAUNCHER_DATA` even outside the installation. The launcher checks both
`{data}/game/ready.json` and `{data}/game/shaders/shaders.pack`. Play runs `MTF Recomp.exe`
or `mtf-launcher` in the installation with `--play`, which opens the game without the launcher's window. The data root also contains `config/settings.toml`,
`save` and `logs`. On Linux, installing a matching file again restores the owner's execute
permission if it was lost and the source has it. Run the headless integration tests and
`tests/test_setup_units.py` to verify the arguments and completion paths.

## Runner contract

The setup crate reads [version 1 events](setup-events.md). A line with an unknown event type counts as activity.
Non-event output goes to the supervisor log. A stream with a different schema version, malformed known event,
missing final event or conflicting process exit fails visibly. A quiet runner is marked stalled after 30 seconds
(the default heartbeat is 25 seconds). Cancellation creates a per-run file, gives the runner five seconds to
checkpoint, then terminates its tree.

## Exit codes

| Exit | Meaning |
|---|---|
| 0 | Success or current |
| 110 | Invalid setup arguments |
| 111 | Setup package, window, filesystem or process failure |
| 112 | Incompatible, malformed or incomplete runner protocol |
| 113 | Status found no ready marker (`not-prepared`) |
| 114 | Status found stale preparation (`needs-update`) |
| 115 | No prepare output for one hour. The supervisor stopped the tree. |
| 120–125 | Runner outcome, forwarded by prepare. Operational errors such as in-use also propagate from status. See setup-events. |

`--status` prints a JSON object with a `status` field. A ready installation is checked by the runner's planner. With no explicit data path or managed environment, the data folder is the one an earlier preparation used ([the rule](install-folders.md#which-data-folder)).
`--prepare` relays bytes directly to stdout and flushes each read, including partial lines. Scratch files go under the data folder.
An explicit engine selection needs its matching licence tick even if an earlier run recorded consent.

`--prepare` defaults its data folder to `<install>/recompdata`, unless an earlier preparation used `<install>`. A separately chosen destination receives the launcher, kit, fonts, brand pictures, runtime files and licence texts (`LICENSE`, `THIRD_PARTY_NOTICES.md`, `licences/`) under a per-install lock. The destination must be empty (but for that lock) or carry the install marker, and must not lie inside one of the package's own folders; otherwise exit 111 (`nonempty`) before anything is written to it, the marker included. The setup program itself is not
copied: repairing or updating is done from the package. Only `--prepare` without `--install` may use the package's own
folder, as RecompLauncher does; the window refuses it on the first page like any folder with other files. The lock file
(`.mtf-setup.lock`) stays in an installation, hidden; in a folder that was only looked at, the lock and the folders made for it go when the choice moves on or the program ends. The previews' logs are in `%TEMP%\mtf-setup-previews-<process>`. The compiler and Vulkan tools come from the package beside setup. Identical destination files keep their timestamps. Window cancellation also interrupts payload comparison and copying between blocks.

## The window

The interactive executable uses egui, winit and softbuffer. Its controller thread owns the runner jobs,
log tail and destination lock. Native input sends actions to that thread. A typed snapshot wakes the
event loop when the runner has news. The live elapsed clock updates once per second during work.
Idle windows wait for OS input or an egui animation deadline. File dialogs run on a separate thread.
Copy details keeps clipboard ownership for the lifetime of the window.

Both drawing paths rasterize the same premultiplied triangles. The software painter uses the top-left
coverage rule at pixel centres, egui's feathered edges and the atlas texture's filter. Presentation
uses GDI on Windows or a shared-memory bitmap on Linux. The 960×600 logical minimum scales with monitor
DPI. Tab and Shift-Tab move focus, Enter or Space activate the outlined control, and Escape closes or
returns from the confirmation. The optional engines start unchecked. Windows can present three equal-height cards,
one per optional runtime. Each shows its files on separate lines and has an independent licence action.
The child receives only the requested engines with matching accepted vendor IDs. File drops and native pickers accept
a decrypted file or a folder on the first page.

Setup reads `fonts/` and `brand/logo-96.png` beside the executable. Checkout overrides are
`MTF_FONT_DIR` and `MTF_BRAND_DIR`. The primary MTFR face comes from the selected row of
`assets/strings/languages.tsv`, followed by standard and the other packaged CJK faces so every
language's native name appears in the picker. Japanese and Russian use standard. Korean and the two
Chinese variants have regional primaries. The catalogues use Latin, Cyrillic, kana, Han and Hangul.
epaint 0.38 shapes with HarfRust and allows breaks between CJK characters with closing-punctuation
restrictions. The font test resolves the complete catalogues through egui. The layout test checks
wrapped punctuation and visible text bounds in the real screen.

## Approval pictures

`--demo <state> --language <code>` opens a synthetic state. Setting `MTF_SETUP_CAPTURE` writes the
same layout to a 1280×800 RGB PNG and exits before opening a native window. The renderer uses fixed
time and 1 pixel per point. Demo and capture run without a Python interpreter. From the checkout root
after building the package assets and the release executable:

```powershell
$env:MTF_SETUP_CAPTURE = Join-Path (Get-Location) 'docs/images/setup/pt-BR-progress.png'
& './build/MTF-Setup.exe' --demo progress --language pt-BR
Remove-Item Env:MTF_SETUP_CAPTURE
```

The [gallery](../../user/installing.md#screens) has every fixture from `demo::STATES` in English and
Brazilian Portuguese. Japanese, Russian and Simplified Chinese each show the first page, Progress and Failed.
The reference test decodes every PNG and compares every channel against a fresh render.

## State machine

Setup locks the selected folder for the lifetime of the window. Choosing a different destination moves the lock. An unwritable default is reported on the first page and can be changed there.

The first page has everything to decide: the copy, the folder, the shortcuts. Its checks run by themselves in this
order: the fresh plan (`welcome`), then the copy, then the folder. The copy is the one given with `--game` or recorded
by an earlier run, else [the ones a search finds](#finding-the-copy) until one passes. Choosing another copy checks it
and the folder again, and need not wait for the search. A refusal is told beside the path it is about, where the player
can correct it. The button enables when both checks pass. It opens Engines when the runner supplies offers, or starts
the installation. Each offer starts unchecked. Progress accepts updates during the cancel confirmation. Keeping the run
returns to Progress. A successful run opens Done, an error opens Failed and Retry restarts from the failed step when
the runner names one. A completed run wins a race with the cancel dialog.

The elapsed clock starts on each install attempt. Three consecutive samples at least three seconds apart
with positive rates within 25 percent of each other enable the remaining-time estimate. A stall hides it.
The bar retains the highest reported overall fraction and the current step shows counts only when supplied.

## Finding the copy

`search.rs` looks for the game in the user's Downloads, Desktop, Documents and Games folders and beside setup (two
folders deep), and at the top of each drive (one folder deep). It takes a `.nup` file, or a folder with `exefs` and
`romfs`, whose name or whose folder's name has the game's title or its title id. Links are not followed. A name only
decides what is tried: the runner checks the copy as if the player had chosen it, and one that fails gives way to the
next. A name with `1.1.1` comes first, then files before folders.

Each place is read on its own thread and the search ends after 4 s with what it has, so a sleeping disk or a network
drive that is gone does not hold the page. Nothing is opened, copied or sent.

## Shortcuts

`shortcuts.rs` makes them after a successful installation, to the installed launcher: on the desktop and in the Start
menu, each with its own box, both ticked for a first installation and neither for a repair. On Windows the system's
shell object writes them through PowerShell, with the paths in environment variables so none is read as a command; on
Linux they are desktop entries. A failure is a warning on Done: the game is installed either way.

## The firewall rule

A third box, Windows only and never ticked by itself, lets other PCs of a private network reach the game. After a
successful installation `firewall.rs` adds one rule with netsh: incoming UDP, private networks, this installation's
`mtf-recomp.exe` and nothing else. UDP is all the game's rooms and matches use. That one command runs with the
administrator's consent (Windows asks for it then); setup itself never does, and without the box nothing asks. The
command line goes to PowerShell in an environment variable, so no character of a path is read as a command. A refusal
is a warning on Done.

The rule is named `MTF Recomp (<folder>)`. A repair that finds it asks for nothing. `MTF-Setup.exe --firewall-remove`
takes it away (`--install` names another folder); there is no uninstaller to do it. A headless preparation never
touches the firewall. The tests build both commands and check them; none runs one, so the rule being made was not
seen on a PC.

## Console behaviour and PC differences

The console runs its installed title directly. On PC the setup steps build the runtime's game
program and shaders before the launcher can start it. The plan weights are the runner's
[measured step durations](setup-steps.md#the-measured-table). The window shares the menu's
colour tokens and the Noto-derived MTFR fonts in the package.

## How to test it

The layout and pixel tests need the usual generated `build/fonts` and `build/brand` assets. On Windows the build helper passes the pinned Rust GNU toolchain its bundled LLD and the llvm-dlltool beside clang. For direct Cargo calls, use the environment below in PowerShell, with `MTF_CLANG` pointing to the project compiler. Encoded flags preserve spaces in the tool path.

```powershell
$dlltool = Join-Path (Split-Path $env:MTF_CLANG) llvm-dlltool.exe
$env:CARGO_ENCODED_RUSTFLAGS = ("-Clinker=rust-lld","-Clinker-flavor=ld.lld","-Cdlltool=$dlltool") -join [char]31
```

From `launcher/` with the pinned toolchain, run `cargo fmt --all --check`,
`cargo clippy --workspace --all-targets --locked --offline -- -D warnings`, and
`cargo test --workspace --locked --offline`. Run `cargo test --no-default-features -p mtf-setup --locked --offline`
to check the headless build. Process tests use a stand-in runner (`tests/headless.rs`: a stranger's folder and a folder inside the package refused
with 111 and left untouched, an empty folder accepted, a marked one repaired). Point `MTF_SETUP_TEST_PYTHON`
at a Python interpreter if it is outside PATH. The catalogue sync test loads `tools/setup/codes.py`
with Python runpy at test time and compares the identifiers of every row in TABLE against the Rust message mapping.
The repository's catalogue check requires identical keys in all fourteen files.

## Catalogue keys

The keys share the prefix `launcher.setup.`. These are their suffixes in the fourteen language catalogues.

```text
accept back busy cancel cancelled check-log clipboard confirm copy copy-damaged copy-encrypted
copy-incomplete copy-moved copy-not-found copy-wrong-game copy-wrong-version cpu-level details disk-space
done drop elapsed engines estimate failed file firewall firewall-failed folder found folder-not-writable in-use install intro io
language location memory-low next nonempty open path-too-long play progress protocol remaining repair
retry search shaders-untranslated shortcut-desktop shortcut-failed shortcut-menu space stalled state-reset step.capture step.check step.environment
step.extract step.finish step.lift step.link step.nvn step.romfs step.shader-extract step.shader-pack
step.shader-translate step.vendor tool-missing usage vendor-foreign vendor-hash vendor-http
vendor-license vendor-network vendor-unavailable verified version vulkan-missing warnings welcome
```

## Known problems

The Windows desktop has been exercised on a machine with a working graphics driver. Windows 10,
a driverless machine, Linux X11 and Wayland, Steam Deck/gamescope, physical file drops and screen-reader
output still need native acceptance tests. The window supplies AccessKit roles, labels, selection,
focus and actions. WSL enumeration on the review host returned `E_ACCESSDENIED`.

## Code files

[Setup sources](../../../launcher/setup/src/README.md), [process tests](../../../launcher/setup/tests/README.md),
[runner](../../../tools/setup/README.md), and [launcher build helper](../../../tools/build/launcher_exe.py).
