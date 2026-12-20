# tools/setup

(installer I3) The step runner: prepares the game in an installation from the player's copy, step by step, each step
skipped when current, resumable after any interruption, reporting one JSON event stream that three front ends word.
Run by the setup program (installer I5) and the RecompLauncher's `prepare` step with the installation's own Python;
a developer runs it from a checkout. Standard library only on the player's side (numpy and the Vulkan SDK's
libraries are the steps' tools, found by `toolbox.py`). Pages: `docs/dev/reference/setup-steps.md` (steps, keys,
resume, the memory rule, the measured table) and `setup-events.md` (events, codes, front ends, exit codes).

```
uv run python tools/setup/dev_install.py "D:/test install é"
uv run python tools/setup/run.py --install FOLDER --preview welcome --output json
uv run python tools/setup/run.py --install "D:/test install é" --game COPY [--output text|json|recomplauncher]
```

| File | What it does |
|---|---|
| `run.py` | The script entry (puts the code's root on `sys.path`, as an embedded Python would not) |
| `__main__.py` | `python -m tools.setup` |
| `__init__.py` | Marks the package |
| `runner.py` | Options, the installation and data folders, the copy, the lock, the plan, the space check, each step in its own process, the state after each step, cleanups, cancel (signals and the cancel file), exit codes |
| `registry.py` | `STEPS`: the steps in the order they run; `load(path)` takes another file's `STEPS` (the tests) |
| `step.py` | `Step` (what a step declares), `Context` (what a step gets: folders, tools, options, the copy, earlier records; progress, warnings, `run_tool`), the channel to the runner |
| `plan.py` | Each step's key (its sources, its extra inputs, its inputs' keys), what runs and why, transient steps brought back, the space a plan needs |
| `state.py` | `setup-state.json`: read (a damaged one is a reset), atomic writes |
| `child.py` | A step's process: loads the steps, runs one step's `run` or `cleanup`, writes its result atomically |
| `host.py` | What differs by system: starting a step's process in a job object or session and stopping its tree, dying with the runner, the cancel signals, the lock, free memory, a program that is running |
| `layout.py` | The folders of an installation and its data folder (ARCHITECTURE section 11) and the programs' names |
| `toolbox.py` | Finds python, clang, the kit, shaderc, fonts, the pipeline list, SDL3; reports each missing one with where it looked and what to do |
| `cpu_level.py` | x86-64-v3 from clang's `-march=native` macros, else `/proc/cpuinfo` |
| `vulkan.py` | Whether a Vulkan 1.3 device exists (run as its own process: a broken driver cannot take the runner down) |
| `workers.py` | The memory rule: how many shader workers free memory allows |
| `codes.py` | The one code table (code, kind, exit code, meaning, what to do), `SetupError`, the exit codes |
| `events.py` | The emitter: schema version, overall progress that never goes back, heartbeats |
| `frontends.py` | The front ends: JSON Lines, text, the RecompLauncher's lines |
| `dev_install.py` | Assembles an installation folder from a checkout's build (marker, kit, fonts, pipeline list, libraries): a developer aid, not the release package |
| `steps/README.md` | Index of the preparation steps. |
| `steps/environment.py` | Folders writable, path length, tools present, the processor level, a Vulkan device (warning) |
| `steps/check.py` | The copy is the game in this release's version |
| `steps/extract.py` | The ExeFS (`tools/prepare/extract.py`) |
| `steps/romfs.py` | The RomFS index, read in place from the copy (`tools/prepare/romfs.py`) |
| `steps/lift.py` | main and sdk to C (`recomp/gen.py`) |
| `steps/link.py` | The program without the NRO, from the kit |
| `steps/nvn.py` | The NVN tables by the program's probe |
| `steps/capture.py` | The capture boot (`tools/build/nro_setup.py`) |
| `steps/lift_nro.py` | The NRO to C |
| `steps/link_nro.py` | The program with the NRO, under its new name; removes the generated C and objects |
| `steps/shader_extract.py` | Every shader by key (`tools/shaders/extract.py`) |
| `steps/shader_translate.py` | Every shader to SPIR-V (`tools/shaders/translate_all.py`), workers by the memory rule |
| `steps/shader_pack.py` | The pack, renamed into place; removes the loose files and the work folder |
| `steps/graphics.py` | Builds Vulkan pipelines for the local driver and verifies the saved cache before publishing the game |
| `steps/finish.py` | The new program over the old, the leftovers removed, `ready.json` last |
| `steps/vendor.py` | Checks consent, retains ownership receipts and publishes verified vendor files after the game is ready. |
| `steps/_link.py` | What the two link steps share: compile the units with counts, link |
| `steps/_tools.py` | What steps share: importing a tool script, the version, the kit's and clang's identity, file identity, removing a folder |
| `steps/__init__.py` | Marks the package |
| `vendor_manifest.py` | Validates source paths, per-platform pins and licence identity. |
| `vendor_transfer.py` | Downloads and verifies a resumable file in the installation. |
