# The step runner's events, codes and front ends

(installer I3) What the step runner (`tools/setup/`, `setup-steps.md`) says while it prepares the game: one stream of
JSON events, one table of codes for everything that can go wrong, three front ends that word the same stream, and the
exit codes. The steps themselves, their keys and the resume are `setup-steps.md`.

## What it is

The runner is run by a program, not read by a person: the setup program (a later installer stage), the
RecompLauncher's `prepare` step, or a developer's terminal. All three need the same facts (which steps will run, how
far the run is, what failed and what the player should do) worded their own way. So the runner emits events, and a
front end turns them into its output; the codes and the structured fields are the interface, never the English text.

## How it works

### The events

With `--output json`, standard output carries the events and nothing else: one JSON object per line, UTF-8, `\n` line
ends. The tools' own output goes to the log file `<data>/logs/setup-<date>-<time>.log` (and to standard error too with
`--echo`). Every event has `"v": 1` (the schema's version; a field is only ever added within a version) and `"type"`:

| `type` | When | Fields |
|---|---|---|
| `start` | first | `install`, `data`, `log` (the log file), `target` (`windows`, `linux`), `python`, `code` (where the runner's code is), `pid` (the runner's process: the one a front end stops) |
| `plan` | after the state is read | `steps`: every step in order, each `{id, title, weight, run, why}` (`run` false: current; `why`: `not run yet`, `its inputs, options or code changed`, `asked for (--force or --from)`, `it reads the outputs of <step>, which runs again`, `its outputs are missing`, `<step> reads its outputs, which were removed`, `runs whenever another step runs`, `check after game preparation`, `not requested`, `current`); `weight`: the sum of the weights of the steps that run |
| `space` | before the first step runs | `needed`, `free` (bytes), `folder` (the data folder) |
| `step` | a step starts, is skipped or ends | `step`, `state` (`start`, `skip`, `done`); `why` (start, skip); `seconds` (done) |
| `progress` | while a step runs, at most every 0.2 s, and a heartbeat | `step`, `fraction` (of the step, 0 to 1), `overall` (of the run, 0 to 1), `text`; `done`, `total`, `unit` where a real count exists (`files` compiled or read, `shaders` translated, `MiB` indexed, `bytes` for the current vendor); `heartbeat: true` when it repeats the last progress |
| `warning` | something the player may want to know; the run goes on | `code`, `step`, `text`, `action`, `fields` |
| `error` | the run ends; at most one, just before `done` | `code`, `step`, `text`, `action` (what the player should do, from the table), `fields` (structured: paths, counts, the tools that are missing with where they were looked for), `log` |
| `done` | last, always | `result` (`prepared`, `current`, `needed` (`--status`), `failed`, `refused`, `in-use`, `cancelled`), `exit` (the exit code), `seconds` |

Two promises hold for every run, and the tests check them:

- **`overall` never goes backwards.** It is the weights of the finished steps plus the running step's weight times its
  fraction, over the weights of the steps that run (`setup-steps.md#the-measured-table`); the emitter never lets it
  fall, even if a step's own fraction would.
- **No silence.** When nothing was emitted for 25 seconds, the last `progress` event is sent again with
  `heartbeat: true` (the RecompLauncher stops a step silent for an hour; a front end can show the run is alive). The
  runner checks every 0.2 s, between a step's messages.

A step's progress comes from its own process (`tools/setup/step.py`'s channel) and goes through the runner, which
throttles it; a step's warnings come the same way. `text` is English for the log and the command line; a front end
words its own from `step` and the counts.

A missing consent is a `warning` from step `vendor`, code `vendor-license`. Its `fields` carry
`vendor`, `engine`, `license` (display name), `license_url`, `commit`, `license_sha256`, `files`
(an array of `{name, bytes}`) and `total_bytes`. The Rust setup window should show each requested vendor's
pinned URL, names and byte counts and offer an unchecked acceptance control. Leave the game ready on refusal.
Run the same selection again with `--accept-licenses` for the vendors the player accepted. Bind cached UI
choices to the full pin and clear them on a change. The runner never prompts. Text output includes a rerun
command. All vendor warnings in RecompLauncher output use only its `progress` line format.

### The codes

One table, `tools/setup/codes.py`: every code the runner raises, its kind, the exit code it ends the run with, what it
means and what the player should do (the `action` field of its events). The test
`tests/test_setup_units.py` holds the table to the sources (every code raised has a row, every row is raised
somewhere) and to this page's table (the same codes, kinds and exit codes).

| Code | Kind | Exit | Meaning | What the player should do |
|---|---|---|---|---|
| `bad-option` | error | 125 | an option or a folder given to the runner is not usable (the text says which) | correct the command line; a player's setup program passes it, so report it as a bug |
| `in-use` | error | 123 | the game is running from this installation, or another preparation of it is | close the game (or wait for the other preparation) and start again |
| `cpu-level` | error | 121 | the processor lacks a feature of x86-64-v3 (`build.md#the-cpu-level`); `fields.lacks` names them | play on a PC whose processor has AVX2 |
| `folder-not-writable` | error | 121 | the installation or data folder cannot be written (`fields.folder`) | install in a folder the user may write to |
| `path-too-long` | error | 121 | (Windows) the data folder's path plus the longest file the preparation writes passes 259 characters | install closer to the drive's root |
| `disk-space` | error | 121 | the data folder's drive has less free space than the steps still to run need (`fields.needed`, `fields.free`) | free that space, or install on another drive |
| `tool-missing` | error | 121 | a tool a step needs is not there (`fields.tools`: each with `tool`, `looked` (every place tried), `action`, `steps`) | install again from the release package; a developer sets the override named |
| `copy-not-found` | error | 122 | no copy given, or the path holds no `.nup` or dump folder | give the decrypted copy |
| `copy-encrypted` | error | 122 | the copy is an encrypted package | make a decrypted copy; the project never takes keys |
| `copy-wrong-game` | error | 122 | the copy is another game | give a copy of Mario Tennis Fever |
| `copy-wrong-version` | error | 122 | the copy is a version this release does not prepare | update the copy, or use the release made for it |
| `copy-incomplete` | error | 122 | the copy lacks files the game needs | make the copy again |
| `copy-damaged` | error | 122 | a file of the copy does not read back as its package says | make the copy again |
| `copy-moved` | error | 122 | the copy the last preparation used is no longer at its path (`fields.path`; the game reads it in place) | put it back, or give its new place |
| `extract-failed` | error | 121 | the game's programs could not be written from the copy | see the log; try again |
| `romfs-failed` | error | 121 | the index of the game's data could not be made | see the log; try again |
| `lift-failed` | error | 121 | the game's code could not be translated to C | report it with the log |
| `compile-failed` | error | 121 | the game's C did not compile (`fields.failed`, `fields.first`) | report it with the log |
| `link-failed` | error | 121 | the game's program could not be linked | report it with the log |
| `probe-failed` | error | 121 | the NVN probe could not write the driver's tables | report it with the log |
| `capture-failed` | error | 121 | the boot that captures the NRO did not capture it | report it with the log |
| `shaders-extract-failed` | error | 121 | the game's shaders could not be read from its data | see the log; try again |
| `translate-failed` | error | 121 | the shader translator could not run | see the log; try again |
| `pack-failed` | error | 121 | the shader pack could not be written | see the log; try again |
| `graphics-failed` | error | 121 | the Vulkan preparation failed or its cache was not saved | check free space and the graphics log, then retry |
| `graphics-incomplete` | warning | - | the device could not prepare every entry | check the graphics log and update the driver, then retry |
| `finish-failed` | error | 121 | the prepared game could not be put in place | see the log; try again |
| `step-crashed` | error | 121 | a step's process ended without a result (`fields.exit`, `fields.last`: its last lines), or the runner itself failed (`fields.bug`) | report it with the log; starting again resumes |
| `cancelled` | error | 124 | stopped before the end (`fields.by`: the signal or the cancel file) | start again: it resumes |
| `vendor-http` | warning | - | The server refused the request, range or redirect | retry later or update setup |
| `vendor-network` | warning | - | The connection could not be made or was interrupted | check the connection and retry |
| `vendor-size` | warning | - | The received byte count differs from the pin | retry with a fresh download |
| `vendor-hash` | warning | - | The received bytes differ from the pinned SHA-256 | retry or report the pin to the project |
| `vendor-license` | warning | - | The requested engine needs licence acceptance for this pin | review the pinned licence and opt in to download |
| `vendor-space` | warning | - | The install drive has too little space | free space on the install drive and retry |
| `vendor-destination` | warning | - | Setup could not write or safely access a vendor path | check install permissions and retry |
| `vendor-foreign` | warning | - | Setup kept a file placed or changed by the player | move it aside to install the pinned version |
| `vendor-unavailable` | warning | - | The vendor publishes no runtime for this platform at this pin | choose another upscaler |
| `vendor-metadata` | warning | - | The vendor manifest or setup receipt is invalid | repair setup, or back up and reset the damaged setup state |
| `vendor-step` | warning | - | Optional setup stopped before it could finish | retry setup or report the failure with the log |
| `vulkan-missing` | warning | - | no Vulkan 1.3 device was found; the preparation goes on, the game will not start | update the graphics driver |
| `memory-low` | warning | - | free memory allows fewer shader translators than processors (`fields.workers`, `cpus`, `free`) | close other programs to make it faster |
| `copy-changed` | warning | - | the copy at the recorded path changed since the last preparation; it is prepared again | nothing |
| `state-reset` | warning | - | the state file could not be read; every step is checked again | nothing |
| `shaders-untranslated` | warning | - | some shaders have no translation; their draws are skipped (`fields.count`, `keys`, `causes`) | nothing; the count is reported to the project |

A step's process that raises anything but a `SetupError` is `step-crashed` with its traceback in the log; a full disk
(`ENOSPC`) in any step is `disk-space`. A copy refused by `tools/prepare/gamesource.py` keeps its reason: its stable
codes (`nogame`, `encrypted`, `wronggame`, `wrongversion`, `incomplete`, `damaged`) map one to one onto the `copy-*`
codes (`codes.COPY_CODES`), with the original in `fields.reason`.

### The front ends

`--output` picks one (`tools/setup/frontends.py`); all write UTF-8 to standard output only.

- **`json`**: the events as above. For the setup program.
- **`text`** (the default): a line per step as it starts and ends, progress every 5 seconds, the error with what to do
  and the log's path. For a person at a terminal.
- **`recomplauncher`**: the RecompLauncher's protocol for a `prepare` step:
  - `progress <overall> <text>`: `overall` with three decimals (`0.000` to `1.000`), never going back, the step's
    title and its count (`progress 0.512 Translating the game's shaders (17,940 of 35,045 shaders)`); a heartbeat
    repeats the last line.
  - Nothing had to run: the single line `progress 1 Already built`, exit 0.
  - Prepared: `progress 1 Ready`, exit 0.
  - The copy refused (every `copy-*` code): `wrong-input game <text> (<what to do>)` as the last line, exit 122.
  - Any other failure: the reason as the last four lines (the launcher shows the last ten that are not progress):
    `Log: <path>`, `Step: <title> (<code>)`, `What to do: <action>`, `Error: <text>`, then the exit code.

### Exit codes

| Code | Meaning |
|---|---|
| 0 | prepared, or everything was already current |
| 120 | `--status` only: a step would run (nothing was done) |
| 121 | failed: a step failed, or this machine cannot prepare the game |
| 122 | the player's copy was refused (`copy-*`) |
| 123 | in use: the game or another preparation is running in this installation |
| 124 | cancelled (Ctrl+C, Ctrl+Break, SIGTERM, the cancel file); the next run resumes |
| 125 | bad options, or the installation folder is not one |

They are distinct from the runtime's (0 to 5, 70 to 84: `build.md#running`) and the launcher's (100 to 102:
`launcher.md`), and under 128 (on Linux a run ended by a signal reports 128 plus its number). argparse's own exit 2
(the runtime's "game not found") is never used: a bad option is code 125. The test
`tests/test_setup_units.py` reads both tables and checks the runner's codes collide with neither.

### The RecompLauncher's manifest

The `recomplauncher` front end is made for this `prepare` entry of `recomplauncher.json`. The program is the setup
program a later installer stage builds and names (it starts this runner with the embedded Python and passes the
arguments on); `recomplauncher.json` is not changed until then:

```json
"prepare": {
  "program": [
    "<the setup program for Windows>",
    "<the setup program for Linux>"
  ],
  "args": [
    "--install",
    "{install}",
    "--data",
    "{data}",
    "--game={input:game}",
    "--output",
    "recomplauncher"
  ],
  "options": [
    {
      "id": "fsr_7539ae8b6568_32357259b965",
      "label": "Download FSR",
      "os": [
        "windows"
      ],
      "default": false,
      "args": [
        "--vendor",
        "fsr",
        "--accept-licenses",
        "amd"
      ],
      "license": {
        "name": "AMD FSR SDK license",
        "url": "https://raw.githubusercontent.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/7539ae8b6568ad29ed78a753404351daf3b5cca7/Kits/FidelityFX/docs/license.md"
      }
    },
    {
      "id": "dlss_9981c6350dc5_d4216e39ebef",
      "label": "Download DLSS",
      "os": [
        "windows"
      ],
      "default": false,
      "args": [
        "--vendor",
        "dlss",
        "--accept-licenses",
        "nvidia"
      ],
      "license": {
        "name": "NVIDIA RTX SDKs license",
        "url": "https://raw.githubusercontent.com/NVIDIA/DLSS/9981c6350dc58c0ce21f024fd65e31e851c31689/LICENSE.txt"
      }
    },
    {
      "id": "xess_8fe81bdbbaf0_784be42c39a4",
      "label": "Download XeSS",
      "os": [
        "windows"
      ],
      "default": false,
      "args": [
        "--vendor",
        "xess",
        "--accept-licenses",
        "intel"
      ],
      "license": {
        "name": "Intel Simplified Software License (October 2022)",
        "url": "https://raw.githubusercontent.com/intel/xess/8fe81bdbbaf00b3c1b733fd0d830c333dc84e6f0/LICENSE.txt"
      }
    },
    {
      "id": "dlss_374959484e79_d4216e39ebef",
      "label": "Download DLSS",
      "os": [
        "linux"
      ],
      "default": false,
      "args": [
        "--vendor",
        "dlss",
        "--accept-licenses",
        "nvidia"
      ],
      "license": {
        "name": "NVIDIA RTX SDKs license",
        "url": "https://raw.githubusercontent.com/NVIDIA/DLSS/374959484e79a640feaba44c93ac8cfb0a03f5b5/LICENSE.txt"
      }
    }
  ],
  "label": "Preparing the game from your copy",
  "done": [
    "{data}/game/ready.json"
  ]
}
```

- Generate the option IDs and licence links from each platform row at packaging time. Each licence tick is off by
  default and contributes both argument pairs only after explicit acceptance. A pin change gets a new option ID.
  Rerun preparation explicitly to add an engine when the game is already ready.
- `--game={input:game}` is one argument, so that a launcher that left out the copy (`keeps_copy`) would leave out
  only it. `keeps_copy` stays off: the game reads the copy's data in place (`fs.md#the-romfs-image`), so the copy
  must stay where it is; without `--game` the runner uses the recorded copy, and a copy that moved is `copy-moved`
  (exit 122, a `wrong-input game` line) so the launcher asks for it again.
- `done` names the ready file that `finish` writes before optional downloads (`setup-steps.md#the-steps`); a step that rewrites files the game
  reads removes it first (`setup-steps.md#what-an-interrupted-run-leaves`). So it is there only while the game in
  the installation is whole: after a whole preparation, or after one stopped before it changed anything the game
  reads.
- The launcher's facts this relies on: it reads standard output as UTF-8 text; it stops a step that printed nothing
  for an hour (the heartbeat line every 25 s); only `{install}` and `{data}` = `{install}/recompdata`
  (`RECOMPLAUNCHER_DATA`) may be written (the data folder holds game data and state, while the installation holds programs, vendor files
  and vendor download parts, `setup-steps.md#where-things-go`); `TMP`, `TEMP` and `TMPDIR` point inside the installation (the
  runner and its tools, clang included, use them, so nothing is written elsewhere); cancelling ends everything the
  step started (the runner's job object or process group also ends its children when the runner is killed).

## What the console does

Nothing like it: the console installs the game already built. The events exist because the PC builds the game's
program and shaders from the player's copy.

## What we do the same and where we differ

The same as the RecompLauncher's protocol in every line it defines. Our own additions: the JSON stream for the setup
program, the heartbeat, the `What to do` line, the distinct exit codes.

## Options

`--output text|json|recomplauncher`, `--echo` (the log to standard error too), `MTF_SETUP_HEARTBEAT` (seconds; 25
by default; the tests set it low). The rest are the runner's (`setup-steps.md#options`).

## How to test it

`uv run python -m unittest tests.test_setup_units tests.test_setup_runner` (both in the gate's unit tests; no game
needed): the code table against the sources and this page, the exit codes against the runtime's and the launcher's,
each front end's lines, the emitter's promises, and whole runs of made-up steps (`tests/_setup_fake.py`) through the
real runner: the stream's order, overall progress never going back, heartbeats, the `recomplauncher` lines on
success, refusal and failure. `uv run python -m unittest tests.test_setup_vendor tests.test_vendor_runtimes` checks
the consent fields, frontend wording, documented options and vendor-only warning outcomes.

## Known problems

- The `text` of events is English. A front end that shows another language words it from `code`, `step` and
  `fields`.
- Vendor warnings explain optional availability to the player. The JSON code and fields are stable across front ends.

## Code files

| File | What |
|---|---|
| `tools/setup/codes.py` | The code table, `SetupError`, the exit codes, the copy codes' mapping |
| `tools/setup/events.py` | The emitter: the schema version, overall progress that never goes back, the heartbeat |
| `tools/setup/frontends.py` | The three front ends |
| `tests/test_setup_units.py` | The table's, the exit codes' and the front ends' tests |
| `tests/test_setup_runner.py` | Whole runs of made-up steps |
| `tests/test_setup_vendor.py` | Loopback transfers, consent, cancellation and recovery through the runner |

## Window previews

The setup window calls the same runner with `--preview welcome|copy|location --output json`. Welcome emits the
fresh plan (weights in measured seconds), space and a vendor-license warning for each available engine. Copy runs
the check step's input check immediately. A successful check emits `copy.path`, the selected or recorded source, so changing the destination keeps that copy. Location checks writable folders, the path limit and available space
against the pending plan. These calls accept an unmarked destination before installation. Success ends with
`done.result = "preview"`, exit 0. Previews never execute preparation steps or record consent.

The Rust consumer decodes the version before the event type, ignores additional fields and unknown event types, and checks that the final process status matches
`done.exit`. Runner diagnostics and the supervisor's noise log are available in Details.
See [the setup program](setup-program.md#runner-contract).
