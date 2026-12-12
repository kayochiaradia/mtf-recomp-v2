# The setup program

## What it is

MTF-Setup prepares one x86-64-v3 installation. The launcher starts the installed game.

## Package layout

The setup executable finds `tools/setup/run.py` and `tools/python/python.exe` (Linux
`tools/python/bin/python3`) beside itself. For a checkout, point `MTF_SETUP_PYTHON` at the interpreter and
`MTF_SETUP_RUNNER` at the script. The working directory does not select tools.

## Runner lifetime

Windows starts the interpreter suspended and assigns it to a kill-on-close job before it runs.
Linux starts a session with util-linux setsid. Each runner step has its own process group in that session.
After requesting cancellation through a unique file, the supervisor can end the job or session.

## Options

`--prepare` streams the RecompLauncher protocol. `--status` queries installed readiness. The default opens the
window. Supply paths with `--install`, `--data` and `--game`. Step overrides use `--force` and `--from`.
For a headless vendor download pass both the engine ID and its explicitly accepted vendor ID.
