"""Build mtf-recomp: the runtime and the game's generated C, compiled in parallel with cached objects, linked into one
executable.

Why: one command that turns a prepared game copy (tools/prepare) into build/bin/avx2/mtf-recomp.exe, and that the gate
can run without the game (--no-game: the runtime and its self-tests only). Objects are cached (build/obj/<target>-avx2/)
and rebuilt when their source, a header they include (clang's dependency files) or their flags change
(tools/build/objects.py); the game's C is regenerated first when its inputs are newer than it. Every build archives
the runtime's objects into the runtime kit (build/lib/<target>-avx2[-nogame]/, tools/build/runtime_kit.py) and links
the program from that library, the game glue and the generated objects with tools/build/link_game.py, the link an
installation runs alone (docs/dev/reference/build.md#the-runtime-kit).
doc: docs/dev/reference/build.md

One CPU level, x86-64-v3 (AVX2, FMA, BMI1/2; 64-bit only; docs/dev/reference/build.md#the-cpu-level, decision 0016):
tools/cpu/toolchain.py MARCH, and BUILD, the name `avx2` its folders keep.

A game build follows the setup order of docs/dev/reference/nro-module.md#setup-order: when no NRO was captured for
the version yet, it builds without one, boots that build once until ldr:ro captures the NRO (tools/build/nro_setup.py),
lifts the NRO into its slot and builds again with it (--no-capture stops after the first build). Before the capture
(whose boot reads them) it writes the NVN driver tables with the program's own probe (`--nvn-probe`,
docs/dev/reference/nvn-objects.md#the-probe) when they are missing or older than sdk or the probe's code. Every build
makes the project's font set (tools/fonts/build_fonts.py, into build/fonts; kept while unchanged): the game reads it,
and so do the settings menu and its golden-image self-test (docs/dev/reference/ui.md#text). The shipped pipeline list
(assets/pipeline-states/pipeline-states.txt) is copied beside each executable as pipeline-states.txt, where an
installation's runtime finds it (docs/dev/reference/vk-pipelines.md#the-shipped-list).

A game build for Windows ends with the launcher, build/MTF Recomp.exe, the program the player double-clicks
(tools/build/launcher_exe.py: Rust, the toolchain launcher/rust-toolchain.toml pins; docs/dev/reference/launcher.md);
--launcher-only builds the launcher and the separate setup program without building the game.

The runtime (never the generated C) is compiled with its stored execution profile, tools/build/runtime.proftext, when
there is one (tools/build/pgo.py, docs/dev/reference/build.md#the-profile). --pgo-train builds the program that
measures one (mtf-recomp-pgotrain.exe), --pgo-merge stores what its runs wrote, --no-pgo builds the same code without
the profile for a comparison (mtf-recomp-nopgo.exe). Both programs have their own runtime objects and kit and leave the
normal build's program, kit and launcher alone.

Usage: uv run python tools/build/build.py [--no-game] [--version 1.1.1] [--target windows|linux] [--jobs N] [--clean]
                                          [--no-capture] [--code-opts NAME=0|1,...] [--pgo-train | --no-pgo]
       uv run python tools/build/build.py --pgo-merge [FILE.profraw ...]
       uv run python tools/build/build.py --launcher-only
--target linux builds in WSL (Ubuntu's clang): the runtime and the self-tests (--no-game) only.
"""

from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
import time
import tomllib
from dataclasses import dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools" / "cpu"))
sys.path.insert(0, str(ROOT / "tools" / "build"))
import deps  # noqa: E402
import launcher_exe  # noqa: E402
import link_game  # noqa: E402
import nro_setup  # noqa: E402
import pgo  # noqa: E402
import runtime_kit  # noqa: E402
from objects import WSL_DISTRO, Builder, win_to_wsl  # noqa: E402,F401  (Builder, win_to_wsl: also the tests')
from toolchain import BUILD, MARCH, NO_CLANG, code_opts, find_clang, opt_defines, opt_flags, opt_suffix  # noqa: E402

sys.path.insert(0, str(ROOT / "tools" / "fonts"))
from build_fonts import main as fonts_main  # noqa: E402

sys.path.insert(0, str(ROOT / "tools" / "settings"))
import strings_c  # noqa: E402

sys.path.remove(str(ROOT / "tools" / "settings"))   # its gen.py would shadow recomp/gen.py in what loads this module

COMMON = ["-std=gnu11", "-fno-strict-aliasing", "-g1"]
RUNTIME_FLAGS = ["-O2", "-Wall", "-Wextra", "-Wno-unused-parameter"]
# Generated game code: -O1, as tools/cpu/toolchain.py GEN_FLAGS (mkw-recomp's GEN_BASE_FLAGS), warnings left to the
# compile check.
GEN_FLAGS = ["-O1", "-w"]
INCLUDES = ["runtime", "runtime/core", "runtime/cpu", "runtime/sdk", "runtime/gfx"]
GLUES = ("game_glue.c", "game_none.c")   # linked beside the runtime library, never in it
STATES = ROOT / "assets" / "pipeline-states" / "pipeline-states.txt"   # the shipped pipeline list
CAPTURE_TIMEOUT = 300   # seconds; the measured capture boot takes under 10 (docs/dev/reference/nro-capture.md)
LAUNCHER = launcher_exe.OUT_NAME


def runtime_sources(target: str, game: bool) -> list[Path]:
    rt = ROOT / "runtime"
    out = []
    for sub in ("cpu", "core", "sdk", "audio", "input", "nfc", "video", "gfx", "ui", "app", "tests"):
        out += sorted((rt / sub).rglob("*.c"))
    plat = "win32" if target == "windows" else "linux"
    out += sorted((rt / "platform").glob("*.c"))
    out += sorted((rt / "platform" / plat).glob("*.c"))
    skip = "game_none.c" if game else "game_glue.c"
    return [p for p in out if p.name != skip]


def regenerate(version: str) -> bool:
    """Runs recomp/gen.py when the game's C is older than its inputs (the ExeFS, the generator, the patches), then
    lifts the captured NRO the same way (tools/build/nro_setup.py)."""
    exefs = ROOT / "build" / "game" / version / "exefs"
    gen = ROOT / "build" / "generated" / version
    marks = [gen / "main" / "manifest.json", gen / "sdk" / "manifest.json", gen / "layout.json"]
    inputs = [exefs / "main", exefs / "sdk", *(ROOT / "recomp").glob("*.py"), *(ROOT / "recomp").glob("patches/*")]
    newest = max((p.stat().st_mtime for p in inputs if p.is_file()), default=0)
    if not all(m.is_file() for m in marks) or min(m.stat().st_mtime for m in marks) < newest:
        print(f"build: the generated C of {version} is older than its inputs: running recomp/gen.py", flush=True)
        r = subprocess.run([sys.executable, "recomp/gen.py", "--exefs", str(exefs), "--out", str(gen)], cwd=ROOT,
                           check=False)  # fmt: skip
        if r.returncode:
            return False
    return nro_setup.regenerate(version)


# The probe's code (tools/survey/nvn_probe_check.py lists the same files): tables older than one are made again
PROBE_SOURCES = ("runtime/gfx/nvn/nvn_probe.c", "runtime/gfx/nvn/nvn_probe_run.c", "runtime/gfx/nvn/nvn_probe_table.c")
PROBE_TIMEOUT = 120   # seconds; the probe takes 0.2 s (docs/dev/reference/nvn-objects.md#the-probe)


def nvn_tables(exe: Path, version: str) -> bool:
    """Runs the program's NVN probe (`exe --nvn-probe`) when its tables (build/game/<version>/nvn/procs.tsv,
    devinfo.tsv) are missing or older than sdk or the probe's code: the runtime reads them at boot and refuses to
    start without them (docs/dev/reference/nvn-objects.md#the-probe). tools/survey/nvn_driver.py, the Unicorn survey,
    writes the same files byte for byte and stays the developer's cross-check (tools/survey/nvn_probe_check.py)."""
    game = ROOT / "build" / "game" / version
    tables = [game / "nvn" / "procs.tsv", game / "nvn" / "devinfo.tsv"]
    inputs = [game / "exefs" / "sdk", *(ROOT / p for p in PROBE_SOURCES)]
    newest = max((p.stat().st_mtime for p in inputs if p.is_file()), default=0)
    if all(t.is_file() for t in tables) and min(t.stat().st_mtime for t in tables) >= newest:
        return True
    print(f"build: the NVN driver tables of {version} are stale: running {exe.name} --nvn-probe", flush=True)
    try:
        r = subprocess.run([str(exe), "--nvn-probe", "--game-dir", str(game), "--window-focus", "0", "--timeout",
                            str(PROBE_TIMEOUT)], cwd=ROOT, check=False, timeout=PROBE_TIMEOUT + 60)  # fmt: skip
    except subprocess.TimeoutExpired:
        print(f"error: {exe.name} --nvn-probe did not end within {PROBE_TIMEOUT + 60} s (killed)")
        return False
    if r.returncode:
        print(f"error: {exe.name} --nvn-probe failed (exit {r.returncode}; its log, under build/logs, says why)")
    return r.returncode == 0


def synth_guest(out: Path) -> Path:
    """The self-tests' synthetic guest program, lifted by recomp/gen.py's emitter (tools/build/synth_guest.py)."""
    src = out / "synth_guest.c"
    tool = ROOT / "tools" / "build" / "synth_guest.py"
    newest = max(tool.stat().st_mtime, (ROOT / "recomp" / "gen.py").stat().st_mtime)
    if not src.is_file() or src.stat().st_mtime < newest:
        r = subprocess.run([sys.executable, str(tool), "--out", str(src)], cwd=ROOT, check=False)
        if r.returncode:
            raise SystemExit("build: tools/build/synth_guest.py failed")
    return src


def brand() -> Path | None:
    """build/brand: the icon, the logo and the manifest (tools/brand/make_icon.py), made again when older than the
    script or the versioned manifest. None, said once, when Pillow or NumPy is missing (the program then has no icon,
    no manifest and the menu no logo)."""
    out = ROOT / "build" / "brand"
    tool = ROOT / "tools" / "brand" / "make_icon.py"
    newest = max(tool.stat().st_mtime, (ROOT / "tools" / "brand" / "mtf-recomp.manifest").stat().st_mtime)
    marks = [out / "mtf-recomp.ico", out / "mtf-recomp.rc", out / "logo_rgba.h", out / "mtf-recomp.manifest"]
    if all(m.is_file() and m.stat().st_mtime >= newest for m in marks):
        return out
    r = subprocess.run([sys.executable, str(tool), "--out", str(out)], cwd=ROOT, capture_output=True, text=True,
                       check=False)  # fmt: skip
    if r.returncode:
        print(f"build: no icon or logo (tools/brand/make_icon.py: {r.stderr.strip().splitlines()[-1:]})", flush=True)
        return None
    return out


def icon_resource(clang: str, brand_dir: Path, obj: Path) -> Path | None:
    """The Windows resources (the icon, the manifest) compiled with the toolchain's llvm-windres (beside its clang)
    into an object."""
    o = obj / "brand" / "mtf-recomp-res.o"
    rc = brand_dir / "mtf-recomp.rc"
    inputs = [rc, brand_dir / "mtf-recomp.ico", brand_dir / "mtf-recomp.manifest"]
    if o.is_file() and o.stat().st_mtime >= max(p.stat().st_mtime for p in inputs):
        return o
    windres = launcher_exe.windres_beside(clang)
    if not windres:
        print("build: no llvm-windres beside clang: the executable has no icon", flush=True)
        return None
    o.parent.mkdir(parents=True, exist_ok=True)
    r = subprocess.run([str(windres), "--target=x86_64-w64-mingw32", "-i", str(rc), "-o", str(o)], cwd=brand_dir,
                       capture_output=True, text=True, check=False)  # fmt: skip
    if r.returncode:
        print(f"build: the icon resource did not compile: {r.stderr.strip()[-400:]}", flush=True)
        return None
    return o


# doc: docs/dev/reference/build.md#no-paths-of-the-builder
def path_maps(b: Builder) -> list[str]:
    """The flags that keep this PC's folders (the user's name in them) out of the runtime's objects, which the kit
    ships: the paths of the debug information and of __FILE__. Only the runtime's: the game's code is compiled where
    it is played, and kit.json, which carries its flags, would itself name the folder. The last match wins."""
    places = [(Path.home(), "~"), (ROOT, ".")]
    if b.target == "windows":   # llvm-mingw's own headers; on Linux they are the system's
        places.insert(1, (Path(b.clang).resolve().parents[1], "llvm-mingw"))
    return [f"-ffile-prefix-map={b.path(place)}={name}" for place, name in places]


@dataclass
class Flags:
    """The compile and link inputs, worked out once per build."""
    defs: list[str]          # the runtime's macros (the build's name, the version, the target, the code options)
    inc: list[str]           # the runtime's -I folders
    rt: list[str]            # a runtime source's flags
    prof: list[str]          # and those of the profile, for the sources that have one (pgo.profiled)
    gen: list[str]           # the generated C's flags without -I (the synthetic guest adds inc)
    glue: list[str]          # the game glue's flags without -I and GAME_VERSION (link_game.py adds them)
    vpx_cflags: list[str]
    vpx_libs: list[str]      # files or -l flags
    hd: tuple[Path, list[Path]] | None   # RenHDrum's bridge (Windows)
    hd_flags: list[str]
    runtime_files: list[tuple[Path, str]]
    brand_dir: Path | None


def build_flags(args, b: Builder, obj: Path) -> Flags:
    """The build's flags; deps.DepsError when a pinned library cannot be had, pgo.PgoError when the
    stored profile cannot be read."""
    gen = ROOT / "build" / "generated" / args.version
    inc = [f"-I{b.path(ROOT / i)}" for i in INCLUDES] + [f"-I{b.path(obj / 'glue')}"]
    if not args.no_game:
        inc.append(f"-I{b.path(gen)}")
    defs = [f'-DMTF_BUILD="{BUILD}"', f'-DGAME_VERSION="{args.version}"']
    if args.target == "windows":
        defs.append("-D_WIN32_WINNT=0x0A00")
    else:
        # -Wno-bitwise-instead-of-logical: clang 18 (Ubuntu 24.04's) flags runtime/cpu/simd_fp.h's FOK, whose `|` of
        # two comparisons is branch-free on purpose; clang 23 does not warn there
        defs += ["-D_GNU_SOURCE", "-fPIC", "-Wno-bitwise-instead-of-logical"]
    # the code options (tools/cpu/toolchain.py CODE_OPTS): macros for the runtime and the generated C alike, LLVM flags
    # for the generated C only
    opts = args.opts
    defs += opt_defines(opts)
    gen_flags = [*COMMON, *GEN_FLAGS, *opt_flags(opts, b.cmd([])), *opt_defines(opts), MARCH]
    glue = [*COMMON, *RUNTIME_FLAGS, MARCH, *(d for d in defs if not d.startswith("-DGAME_VERSION="))]
    # the comparison and training builds name themselves in the log (the glue, shared with the normal build, does not)
    defs[0] = f'-DMTF_BUILD="{BUILD}{args.variant}"'
    rt = [*COMMON, *RUNTIME_FLAGS, MARCH, *defs, *inc]
    # libvpx, for the VP9 decoder behind nn::codec (decision 0009): built from its pinned release when needed
    vpx_cflags, vpx_libs = deps.link_flags(args.target, b.clang, args.jobs, b.via_wsl)
    vpx_cflags = [f"-I{b.path(f[2:])}" if f.startswith("-I") else f for f in vpx_cflags]
    # the Khronos Vulkan headers (header-only; the loader is opened at run time: runtime/gfx/vk/vk_load.c), SDL3's
    # headers (the library is opened at run time: runtime/input/pad_sdl.c), stb_truetype (the settings menu's text; its
    # implementation is runtime/ui/ui_stb.c, built with -w)
    for d in (deps.vulkan_include(), deps.sdl3_include(), deps.stb_include()):
        rt = [*rt, "-isystem", b.path(d)]
    # on Windows, RenHDrum's bridge, built from its pinned source with its own flags (third-party code: its warnings
    # are not ours)
    hd = deps.renhdrum_bridge(args.target)
    hd_flags = ["-DMTF_RENHDRUM=1", *(f for d in (hd[1] if hd else []) for f in ("-isystem", b.path(d)))]
    runtime_files = deps.runtime_files(args.target, b.clang, args.jobs)
    brand_dir = brand()   # the logo's pixels for runtime/ui/ui_image.c, the icon for the Windows executable
    if brand_dir:
        rt = [*rt, f"-I{b.path(brand_dir)}"]
    # the menu's texts, from assets/strings (runtime/ui/ui_strings.c)
    rt = [*rt, f"-I{b.path(strings_c.write(ROOT / 'build' / 'gen-ui').parent)}"]
    prof = pgo.train_flags(b) if args.pgo_train else [] if args.no_pgo else pgo.use_flags(b)
    return Flags(defs, inc, rt, prof, gen_flags, glue, vpx_cflags, vpx_libs, hd, hd_flags, runtime_files, brand_dir)


def project_version() -> str:
    """The project's version (pyproject.toml): what the runtime tells the other PC of a room
    (docs/dev/reference/network.md#the-build-check)."""
    return tomllib.loads((ROOT / "pyproject.toml").read_text(encoding="utf-8"))["project"]["version"]


def runtime_units(args, b: Builder, f: Flags, obj: Path) -> tuple[list[link_game.Unit], link_game.Unit]:
    """The runtime library's members (every runtime source but the glues, RenHDrum's bridge, the self-tests'
    synthetic guest), and game_none.c, the no-game build's glue."""
    lib, none = [], None
    for src in runtime_sources(args.target, not args.no_game):
        o = obj / "runtime" / src.relative_to(ROOT / "runtime").with_suffix(".o")
        flags = f.rt
        if src.name == "cpucheck.c":   # runs before the CPU is checked: baseline x86-64 only
            flags = [*COMMON, *RUNTIME_FLAGS, "-march=x86-64", *f.defs, *f.inc]
        elif src.name == "vdec_vpx.c":
            flags = [*f.rt, *f.vpx_cflags]
        elif src.name == "pad_sdl.c" and f.hd:
            flags = [*f.rt, *f.hd_flags]
        elif src.name == "ui_stb.c":   # third-party code: its warnings are not ours
            flags = [*f.rt, "-w"]
        elif src.name == "version.c":   # the only object a new version changes
            flags = [*f.rt, f'-DMTF_VERSION="{project_version()}"']
        if pgo.profiled(src.relative_to(ROOT / "runtime").as_posix()):
            flags = [*flags, *f.prof]
        if src.name == "game_none.c":
            none = (src, o, flags)
        elif src.name not in GLUES:   # game_glue.c is link_game.py's (game_units)
            lib.append((src, o, flags))
    if f.hd:
        lib.append((f.hd[0], obj / "third_party" / "renhdrum_recomp_bridge.o",
                    [*COMMON, "-O2", "-w", MARCH, *f.defs, *f.hd_flags]))  # fmt: skip
    synth = synth_guest(obj / "synth")
    lib.append((synth, obj / "synth" / "synth_guest.o", [*f.gen, *f.inc]))
    maps = path_maps(b)
    return [(src, o, [*flags, *maps]) for src, o, flags in lib], none


def build_kit(args, b: Builder, f: Flags, res: Path | None, root: Path) -> tuple[runtime_kit.Kit, dict[str, Path]]:
    """The kit's description and the files it copies ({name in the kit: file}): libvpx when it is a file of the
    build, the icon and manifest's object."""
    files = {Path(x).name: Path(x) for x in f.vpx_libs if not x.startswith("-")}
    libs = [x if x.startswith("-") else Path(x).name for x in f.vpx_libs]
    # user32: the window of the Vulkan back end (runtime/platform/win32/plat_win32_window.c); on Linux the X11 client
    # library is opened at run time (plat_linux_window.c), so a build needs only its headers
    # ws2_32 and iphlpapi: the game's sockets (runtime/platform/win32/plat_win32_socket.c)
    # runtimeobject: Bluetooth LE through WinRT (runtime/platform/win32/plat_win32_ble.c)
    win_libs = ["-lbcrypt", "-lole32", "-luser32", "-lws2_32", "-liphlpapi", "-lruntimeobject"]
    libs += win_libs if args.target == "windows" else ["-lpthread", "-lm", "-ldl"]
    link = [MARCH, "-g1"]
    if args.target == "windows":
        # The guest regions sit at fixed addresses below 1 TiB (docs/decisions/0001-guest-address-equals-host-
        # address.md); with high-entropy ASLR Windows spreads heaps and thread stacks over that same terabyte.
        link[0:0] = ["-fuse-ld=lld", "-Wl,--disable-high-entropy-va"]
    if args.pgo_train:   # compiler-rt's profile runtime
        link.append(pgo.link_flag(b))
    objects = []
    if res:
        files[runtime_kit.RESOURCES] = res
        objects.append(runtime_kit.RESOURCES)
    program = "mtf-recomp" + (".exe" if args.target == "windows" else "")
    kit = runtime_kit.Kit(args.target, MARCH.removeprefix("-march="), program, INCLUDES, f.glue, f.gen, link, libs,
                          objects)
    kit.root = root
    return kit, files


def build_one(args, clang: str) -> tuple[bool, float, str]:
    t0 = time.perf_counter()
    tag = f"{args.target}-{BUILD}" + ("-nogame" if args.no_game else "")
    # the generated C and the glue have the same flags with the runtime's profile, without it and while it is measured:
    # compiled once, in the folder of their own options (the normal build's, with none)
    game_obj = ROOT / "build" / "obj" / (tag + args.gen_variant)
    obj, kit_dir = ROOT / "build" / "obj" / (tag + args.variant), ROOT / "build" / "lib" / (tag + args.variant)
    for d in (obj, kit_dir) if args.clean else ():
        if d.is_dir():
            shutil.rmtree(d)
    b = Builder(clang, args.target, obj, args.jobs)

    def failed(what: str) -> tuple[bool, float, str]:
        print(f"error: {what}")
        return False, time.perf_counter() - t0, ""

    try:
        f = build_flags(args, b, obj)
    except (deps.DepsError, pgo.PgoError) as e:
        return failed(str(e))
    lib, none = runtime_units(args, b, f, obj)
    res = icon_resource(clang, f.brand_dir, obj) if f.brand_dir and args.target == "windows" else None
    kit, files = build_kit(args, b, f, res, kit_dir)
    gen = ROOT / "build" / "generated" / args.version
    glue = [none] if args.no_game else link_game.game_units(b, kit, ROOT, gen, args.version, game_obj)
    b.run([*lib, *glue])
    if b.errors:
        return failed("\nerror: ".join(b.errors))
    try:
        runtime_kit.make(b, kit_dir, [u[1] for u in lib], kit, files, obj / "lib.rsp")
    except runtime_kit.KitError as e:
        return failed(str(e))
    # the headers of the glue, of the generated C and of the synthetic guest (generated C too) are all in the kit (a
    # no-game build compiles game_none.c instead of the glue: the gate's link check covers the glue there)
    checked = [lib[-1], *([] if args.no_game else glue[:2])]
    lack = runtime_kit.check_sources([u[1].with_suffix(".d") for u in checked], b.via_wsl)
    if lack:
        return failed(f"the runtime kit lacks {', '.join(lack)}, which the game glue or the generated C includes: add "
                      "it to SOURCES in tools/build/runtime_kit.py (docs/dev/reference/build.md#the-runtime-kit)")
    name = ("mtf-recomp" if not args.no_game else "mtf-recomp-selftest") + args.variant
    name += ".exe" if args.target == "windows" else ""
    out_dir = ROOT / "build" / "bin" / (BUILD if args.target == "windows" else f"linux-{BUILD}")
    exe = out_dir / name
    err = link_game.link(b, kit, [u[1] for u in glue], exe, obj / "link.rsp")
    if err:
        return failed(err)
    runtime_files = f.runtime_files
    if STATES.is_file():   # the shipped pipeline list, read from beside the executable in an installation
        runtime_files = [*runtime_files, (STATES, "pipeline-states.txt")]
    for src, name in runtime_files:   # SDL3.dll, libusb's files and renhdrum.dll go beside the executable
        to = out_dir / name
        if not to.is_file() or to.stat().st_size != src.stat().st_size or to.stat().st_mtime < src.stat().st_mtime:
            shutil.copy2(src, to)
    dt = time.perf_counter() - t0
    print(f"build: {b.compiled} compiled, {b.cached} cached, linked {exe.relative_to(ROOT).as_posix()} "
          f"in {dt:.1f} s", flush=True)  # fmt: skip
    return True, dt, str(exe)


def name_variant(args) -> None:
    """What this build's options add to its names, so no variant replaces another: gen_variant to the folder of the
    generated code's objects, variant to the runtime's objects, the kit and the program. Also the code options
    themselves, opts."""
    args.opts = code_opts(args.code_opts)
    args.gen_variant = opt_suffix(args.opts)
    args.variant = args.gen_variant + pgo.suffix(args.pgo_train, args.no_pgo)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--no-game", action="store_true", help="the runtime and its self-tests only (no generated C)")
    ap.add_argument("--version", default="1.1.1")
    ap.add_argument("--target", default="windows" if os.name == "nt" else "linux", choices=["windows", "linux"])
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    ap.add_argument("--clean", action="store_true", help="drop the cached objects and the runtime kit first")
    ap.add_argument("--code-opts", default="", metavar="NAME=0|1,...",
                    help="code options of the generated code, changed from their defaults: a program of its own, named "
                         "after them (docs/dev/reference/build.md#code-options)")
    ap.add_argument("--no-capture", action="store_true",
                    help="do not boot the game to capture a missing NRO (build without it)")
    ap.add_argument("--launcher-only", action="store_true",
                    help=f"build {LAUNCHER} and {launcher_exe.SETUP_NAME} for the host")
    how = ap.add_mutually_exclusive_group()
    how.add_argument("--pgo-train", action="store_true",
                     help="the program that measures the runtime's profile, mtf-recomp-pgotrain (docs/dev/reference/"
                          "build.md#the-profile)")
    how.add_argument("--pgo-merge", nargs="*", type=Path, metavar="FILE",
                     help="store the profile the training program's runs wrote (default: every run of build/pgo/raw); "
                          "builds nothing")
    how.add_argument("--no-pgo", action="store_true", help="without the stored profile, as mtf-recomp-nopgo")
    args = ap.parse_args(argv)
    name_variant(args)
    if args.pgo_merge is not None:
        return pgo_merge(args.pgo_merge)
    if args.launcher_only:
        return 0 if launcher(find_clang()) else 1
    clang = find_clang() if args.target == "windows" or os.name != "nt" else "clang"
    if not clang:
        print(f"build: {NO_CLANG}", file=sys.stderr)
        return 2
    if args.target == "linux" and os.name == "nt" and not shutil.which("wsl.exe"):
        print("build: --target linux on Windows needs WSL with clang (Ubuntu: apt install clang)", file=sys.stderr)
        return 2
    via_wsl = args.target == "linux" and os.name == "nt"
    print(f"build: clang {'clang (WSL ' + WSL_DISTRO + ')' if via_wsl else clang}", flush=True)
    if not args.no_game and not regenerate(args.version):
        return 1
    if fonts_main(["--jobs", str(min(4, args.jobs))]) != 0:   # the game's (pl:u) and the menu's
        return 1
    if args.pgo_train:   # the build's own boots (the NVN probe, the NRO capture) are not play: not in build/pgo/raw
        os.environ["LLVM_PROFILE_FILE"] = str(pgo.WORK / "setup-%p.profraw")
    ok, _, exe = build_one(args, clang)
    windows_game = ok and not args.no_game and args.target == "windows"
    if windows_game and not nvn_tables(Path(exe), args.version):   # the capture's boot reads them
        return 1
    if windows_game and not args.no_capture and not nro_setup.captured(args.version):
        # setup order: the NRO-less build boots once to capture the NRO, which is then lifted and built in
        if not nro_setup.capture(Path(exe), args.version, CAPTURE_TIMEOUT) or not regenerate(args.version):
            return 1
        ok = build_one(args, clang)[0]
    # a game build ends with the program the player starts it with (the self-test build has no use for it, and the
    # launcher starts the normal program, not a variant)
    if ok and not args.no_game and not via_wsl and not args.variant:
        ok = launcher(clang)
    return 0 if ok else 1


def pgo_merge(files: list[Path]) -> int:
    """The stored profile from the training runs' files (tools/build/pgo.py), with this system's clang."""
    clang = find_clang()
    if not clang:
        print(f"build: {NO_CLANG}", file=sys.stderr)
        return 2
    target = "windows" if os.name == "nt" else "linux"
    program = ROOT / "build" / "bin" / (BUILD if os.name == "nt" else f"linux-{BUILD}") / (
        f"mtf-recomp{pgo.TRAIN}" + (".exe" if os.name == "nt" else ""))  # fmt: skip
    try:
        pgo.merge(Builder(clang, target, pgo.WORK, 1), files or pgo.raw_files(program))
    except pgo.PgoError as e:
        print(f"error: {e}", file=sys.stderr)
        return 1
    return 0


def launcher(clang: str | None) -> bool:
    """build/MTF Recomp.exe (tools/build/launcher_exe.py), with the brand's icon and manifest when they can be made."""
    try:
        launcher_exe.build(clang, brand() if clang else None)
    except launcher_exe.LauncherError as e:
        print(f"error: launcher: {e}", flush=True)
        return False
    return True


if __name__ == "__main__":
    raise SystemExit(main())
