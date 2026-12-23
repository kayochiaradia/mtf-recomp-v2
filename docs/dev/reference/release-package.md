# The release package

## What it is

The folder a player extracts: `MTF-Setup.exe` and everything the preparation needs, so a PC without Python, a compiler
or the Vulkan SDK can install the game. `tools/release/make_release.py` assembles it from a built checkout.

```
uv run python tools/build/build.py
uv run python tools/release/make_release.py --zip      # build/release/MTF Recomp Setup and its .zip
```

## What it holds

| In the package | From | Trimmed to |
|---|---|---|
| `MTF-Setup.exe`, `files/MTF Recomp.exe`, `SDL3.dll` and the optional DLLs, `kit/`, `fonts/`, `brand/`, `pipeline-states.txt` | `build/` | what [setup installs](setup-program.md#package-layout) |
| `recomp/`, `sm86/`, `tools/setup`, `prepare`, `build`, `shaders`, `survey`, `gfx`, `assets/vendor-runtimes.json` | the files git lists | code, tables and licences |
| `tools/python/` | the CPython `uv` runs, with numpy | no tests, Tk, IDLE, pip |
| `tools/llvm/` | llvm-mingw | clang and lld for x86-64 Windows C: no C++ headers, no other target |
| `tools/vulkan/` | the Vulkan SDK | shaderc and SPIRV-Tools |
| `recomplauncher.json`, `LICENSE`, `THIRD_PARTY_NOTICES.md` | the checkout | |

Each third-party tool goes with its own licence file.

`MTF-Setup.exe` is the one program at the top. The launcher waits in `files/` and appears at the top of an installation,
which in turn has no setup program: a package with both looked like an installed game with a leftover installer.

## What it never holds

Nothing of the game. The code comes from git's list, where `build/` is ignored and the content check guards the rest;
the build outputs are named one by one; and a last check refuses any file whose type is the game's (`.nup`, `.nso`,
`.pack`, `.spv` and the like). The game's program is made on the player's PC from their copy.

## What the console does

Nothing alike: a console installs a finished program.

## Options

`--out FOLDER` (new or empty), `--zip`, `--clang PATH`. Exit 2 names every missing item at once.

## How to test it

`tests/test_release.py` checks the lists without assembling anything. After assembling, the tool starts the package's own
Python and compiler with only `System32` on the path, and exits 1 when one does not work. The whole test is an installation from the
package, in a folder with a space and an accent in its name, with only `System32` on `PATH`:

```
"<package>/MTF-Setup.exe" --prepare --install "<folder>" --game <copy>
```

Measured 2026-12-22 (i9-11900K, 64 GB, RTX 5080, NVIDIA 621.47, Windows 11, the uncommitted tree on 45822aa): the steps
took 927 s in all (compiling 59 s, reading and translating the shaders 455 s, packing 56 s, the graphics pipelines
304 s) and the installation holds 1,418 MiB. The sum is of the finished steps of three starts: two faults of the package
found on the way (the compiler's `.cfg` files, `tools/survey`) stopped it twice, and it resumed where it was. Both are
now caught without an installation, by the tool's own check of its compiler and by `test_release.py`.

## Known problems

- Windows only: the Linux package waits for the game's C to be built there (`setup-steps.md#known-problems`).
- The programs are not signed, so Windows SmartScreen may ask before the first start.

## Code files

`tools/release/make_release.py`, `tools/setup/dev_install.py` (the shared list of build outputs),
`launcher/setup/src/package.rs` and `tools/setup/toolbox.py` (who looks for each tool), `tests/test_release.py`.
