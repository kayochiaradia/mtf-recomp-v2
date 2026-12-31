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
| `licences/` | the fetched sources, the toolchains, `tools/release/texts/` | [the licence texts](#the-licence-texts) |
| `recomplauncher.json`, `LICENSE`, `THIRD_PARTY_NOTICES.md` | the checkout | |

`MTF-Setup.exe` is the one program at the top. The launcher waits in `files/` and appears at the top of an installation,
which in turn has no setup program: a package with both looked like an installed game with a leftover installer.

## What it never holds

Nothing of the game. The code comes from git's list, where `build/` is ignored and the content check guards the rest;
the build outputs are named one by one; and a last check refuses any file whose type is the game's (`.nup`, `.nso`,
`.pack`, `.spv` and the like). The game's program is made on the player's PC from their copy.

Nor the path of the PC that built it, which holds the builder's user name: the build maps its paths
([how](build.md#no-paths-of-the-builder)), and the tool reads every file of the package before writing it and stops with
exit 2, naming the files, when one holds the path of the user's folder, or its first 18 characters, all an object file
keeps of a path (either slash, any case, UTF-8 or UTF-16). It takes about 13 s for the 4,400 files. A library or
program built before 2026-12-30 is refused this way: build again.

## The licence texts

The permissive licences of what a release carries ask that their notice goes with each copy.
`THIRD_PARTY_NOTICES.md` names every component; the texts are in `licences/`, put there by `tools/release/licences.py`,
and setup copies them to the installation too, since the package may be deleted afterwards.

| In `licences/` | Of | From |
|---|---|---|
| `renhdrum/` | `renhdrum.dll` and the bridge in the kit; Opus, inside the DLL | the source `deps.py` fetched, by its pin |
| `sdl3/` | `SDL3.dll`: SDL, its HIDAPI (BSD option) and yuv2rgb, RenHDrum's patches | the same |
| `libvpx/` | `kit/libvpx.a`: `LICENSE`, `PATENTS`, `AUTHORS`, x86inc | the same |
| `libusb/` | `libusb-1.0.dll`: its licence and authors, and its source release, which the LGPL-2.1 asks for (section 4) | the same |
| `vulkan-headers/`, `stb/` | compiled into the kit (stb's is the closing comment of its header) | the same |
| `smaa/` | the SMAA shaders and tables in the kit | `runtime/gfx/vk/smaa/LICENSE.txt` |
| `mingw-w64/` | the headers and libraries of `tools/llvm`; start-up code in what is built with it | llvm-mingw's `share/mingw32` |
| `rust/`, `rust-crates.txt` | the launcher and the setup program: Rust's library, and the crates linked into them (`cargo metadata`, normal dependencies for Windows), each text once | the Rust toolchain; the crates as published |
| `shaderc/`, `glslang/`, `spirv-tools/`, `spirv-headers/`, `python/` | `tools/vulkan`, `tools/python` | `tools/release/texts/` |

LLVM's, CPython's and NumPy's own texts stay inside `tools/llvm` and `tools/python`; the fonts' in `fonts/`; those of
the code the steps were ported from beside it (`recomp/LICENSE.*`, `sm86/decode/LICENSE.*`).

No text is written by hand or from memory. `tools/release/texts/` holds upstream's files for what comes only as a binary
or as a crate published without its licence; its README gives the revision of each. A component with no text stops the
packager. What is not covered: the libraries inside NumPy's and the SDK's binaries are as their makers list them, not
checked one by one; `vcruntime140*.dll`, in the CPython folder, is Microsoft's redistributable and comes with no text.

## What the console does

Nothing alike: a console installs a finished program.

## Options

`--out FOLDER` (new or empty), `--zip`, `--clang PATH`. Exit 2 names every missing item at once
(a licence text is one), or the files with a path of this PC.

## How to test it

`tests/test_release.py` checks the lists, the licence texts and the search for paths without assembling anything.
After assembling, the tool starts the package's own Python and compiler with only `System32` on the path, and exits 1
when one does not work. The whole test is an installation from the package, in a folder with a space and an accent in
its name, with only `System32` on `PATH`:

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
- The game was not installed from a package since the licence texts were added to it (2026-12-30); one was assembled.

## Code files

`tools/release/make_release.py`, `tools/release/licences.py`, `tools/release/texts/`,
`tools/setup/dev_install.py` (the shared list of build outputs),
`launcher/setup/src/package.rs` and `tools/setup/toolbox.py` (who looks for each tool), `tests/test_release.py`.
