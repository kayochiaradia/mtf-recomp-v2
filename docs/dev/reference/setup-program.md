# The setup program

## What it is

MTF-Setup prepares one x86-64-v3 installation. The launcher starts the installed game.

## Package layout

The setup executable finds `tools/setup/run.py` and `tools/python/python.exe` (Linux
`tools/python/bin/python3`) beside itself. For a checkout, point `MTF_SETUP_PYTHON` at the interpreter and
`MTF_SETUP_RUNNER` at the script. The working directory does not select tools.

## Runner lifetime

Windows starts the interpreter suspended and assigns it to a kill-on-close job before it runs.
Linux uses util-linux setpriv to request SIGTERM on parent death and setsid to start a session. Each runner step has its own process group in that session.
After requesting cancellation through a unique file, the supervisor can end the job or session.

## Options

`--prepare` streams the RecompLauncher protocol. `--status` queries installed readiness. The default opens the
window. Supply paths with `--install`, `--data` and `--game`. Step overrides use `--force` and `--from`.
For a headless vendor download pass both the engine ID and its explicitly accepted vendor ID.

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

`--status` prints a JSON object with a `status` field. A ready installation is checked by the runner's planner. With no explicit data path or managed environment, status looks for the install's ready marker first and then the marker under recompdata.
`--prepare` relays bytes directly to stdout and flushes each read, including partial lines. Scratch files go under the data folder.
An explicit engine selection needs its matching licence tick even if an earlier run recorded consent.

`--prepare` defaults its data folder to `<install>/recompdata`. A separately chosen destination receives the launcher, kit, fonts and runtime files under a per-install lock. The compiler and Vulkan tools come from the package beside setup. Identical destination files keep their timestamps. Window cancellation also interrupts payload comparison and copying between blocks.

## Approval pictures

`--demo <state> --language en|pt-BR` opens a synthetic snapshot without starting preparation.
The demo uses the embedded interpreter or `MTF_SETUP_PYTHON`. On Windows a developer with Pillow
can set `MTF_SETUP_CAPTURE` to a PNG path to paint a fully transparent 1280 by 800 client and exit.
The committed pictures use Windows, Tk 8.6.15, fixed Tk scaling (4/3), Pillow 13, and the project's
`fonts/standard.ttf` and `brand/logo-48.png` beside the developer binary. Capture reads just the
window's client image. The [gallery](../../user/installing.md#screens) lists every state. For example:

```powershell
$env:MTF_SETUP_PYTHON = (Get-Command python).Source
$env:MTF_SETUP_CAPTURE = 'build/progress-pt-BR.png'
& './build/MTF-Setup.exe' --demo progress --language pt-BR
```

## State machine

Setup locks the selected folder for the lifetime of the window. Choosing a different destination moves the lock. An unwritable default is reported on Welcome and can be changed on Location.

Welcome loads the fresh plan. Continue opens Copy. Selecting a file or folder runs its check immediately.
A successful check enables Location. Changing the destination checks it again. Refusals stay on the page
where the player can correct the path. Location advances to Engines when the runner supplies offers, or
directly to Progress. Each offer starts unchecked. Progress accepts updates during the cancel confirmation.
Keeping the run returns to Progress. A successful run opens Done, an error opens Failed and Retry restarts
from the failed step when the runner names one. A completed run wins a race with the cancel dialog.

The elapsed clock starts on each install attempt. Three consecutive samples at least three seconds apart
with positive rates within 25 percent of each other enable the remaining-time estimate. A stall hides it.
The bar retains the highest reported overall fraction and the current step shows counts only when supplied.

## Console behaviour and PC differences

The console runs its installed title directly. On PC the setup steps build the runtime's game
program and shaders before the launcher can start it. The plan weights are the runner's
[measured step durations](setup-steps.md#the-measured-table). The window shares the menu's
colour tokens and the Noto-derived MTFR fonts in the package.

## How to test it

From `launcher/` with the pinned toolchain, run `cargo fmt --all --check`,
`cargo clippy --workspace --all-targets --locked --offline -- -D warnings`, and
`cargo test --workspace --locked --offline`. Run `cargo test --no-default-features -p mtf-setup --locked --offline`
to check the headless build. Process tests use a stand-in runner. Point `MTF_SETUP_TEST_PYTHON`
at a Python interpreter if it is outside PATH. The catalogue sync test loads `tools/setup/codes.py`
with Python runpy at test time and compares the identifiers of every row in TABLE against the Rust message mapping.
The repository's catalogue check requires identical keys in all fourteen files.

## Catalogue keys

The 75 new keys share the prefix `launcher.setup.`. These are their suffixes in the fourteen language catalogues.

```text
accept back busy cancel cancelled check-log clipboard confirm copy copy-damaged copy-encrypted
copy-incomplete copy-moved copy-not-found copy-wrong-game copy-wrong-version cpu-level details disk-space
done drop elapsed engines estimate failed file folder folder-not-writable in-use install intro io
language location memory-low next nonempty open path-too-long play progress protocol remaining repair
retry shaders-untranslated space stalled state-reset step.capture step.check step.environment
step.extract step.finish step.lift step.link step.nvn step.romfs step.shader-extract step.shader-pack
step.shader-translate step.vendor tool-missing usage vendor-foreign vendor-hash vendor-http
vendor-license vendor-network vendor-unavailable verified version vulkan-missing warnings welcome
```

## Known problems

Tk 8.6 on Wayland needs XWayland. Check device scaling, screen reader output, CJK fallback,
file drops with the packaged TkDND extension, and a full release installation on hardware.
The desktop release must include Tk with its interpreter. A developer Python without TkDND
uses the file and folder pickers. The launcher has no custom widgets to share.

## Code files

[Setup sources](../../../launcher/setup/src/README.md), [process tests](../../../launcher/setup/tests/README.md),
[runner](../../../tools/setup/README.md), and [launcher build helper](../../../tools/build/launcher_exe.py).
