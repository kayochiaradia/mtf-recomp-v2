"""Build mtf-recomp: the runtime and the game's generated C, compiled in parallel with cached objects, linked into one
executable per CPU variant.

Why: one command that turns a prepared game copy (tools/prepare) into build/bin/<variant>/mtf-recomp.exe, and that
the gate can run without the game (--no-game: the runtime and its self-tests only). Objects are cached per variant
(build/obj/<target>-<variant>/) and rebuilt when their source, a header they include (clang's dependency files) or
their flags change (tools/build/objects.py); the game's C is regenerated first when its inputs are newer than it.
Every build archives the variant's runtime objects into its runtime kit (build/lib/<target>-<variant>[-nogame]/,
tools/build/runtime_kit.py) and links the program from that library, the game glue and the generated objects with
tools/build/link_game.py, the link an installation runs alone (docs/dev/reference/build.md#the-runtime-kit).
doc: docs/dev/reference/build.md

Variants (64-bit only; docs/dev/reference/build.md#cpu-variants), as mkw-recomp's tools/build/build.py (v2 / v3):
  avx2     -march=x86-64-v3 (AVX2, FMA, BMI1/2)        build/bin/avx2/mtf-recomp.exe
  noavx2   -march=x86-64-v2 (SSE4.2; fma from runtime/cpu/fma.c)   build/bin/noavx2/mtf-recomp.exe
The default is this PC's level (CPUID, through a small probe built once); `--variant both` builds the two.

A game build follows the setup order of docs/dev/reference/nro-module.md#setup-order: when no NRO was captured for
the version yet, it builds without one, boots that build once until ldr:ro captures the NRO (tools/build/nro_setup.py),
lifts the NRO into its slot and builds again with it (--no-capture stops after the first build). It also runs the NVN
driver survey (tools/survey/nvn_driver.py) when its tables are missing or older than sdk. Every build makes the
project's font set (tools/fonts/build_fonts.py, into build/fonts; kept while unchanged): the game reads it, and so do
the settings menu and its golden-image self-test (docs/dev/reference/ui.md#text). The shipped pipeline list
(assets/pipeline-states/pipeline-states.txt) is copied beside each executable as pipeline-states.txt, where an
installation's runtime finds it (docs/dev/reference/vk-pipelines.md#the-shipped-list).

A game build for Windows ends with the launcher, build/MTF Recomp.exe, the program the player double-clicks
(tools/build/launcher_exe.py: Rust, the toolchain launcher/rust-toolchain.toml pins; docs/dev/reference/launcher.md);
--launcher-only builds just that.

Usage: uv run python tools/build/build.py [--variant auto|avx2|noavx2|both] [--no-game] [--version 1.1.1]
                                          [--target windows|linux] [--jobs N] [--clean] [--no-capture]
                                          [--code-opts NAME=0|1,...]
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
from dataclasses import dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools" / "cpu"))
sys.path.insert(0, str(ROOT / "tools" / "build"))
import deps  # noqa: E402
import launcher_exe  # noqa: E402
import link_game  # noqa: E402
import nro_setup  # noqa: E402
import runtime_kit  # noqa: E402
from objects import WSL_DISTRO, Builder, win_to_wsl  # noqa: E402,F401  (Builder, win_to_wsl: also the tests')
from toolchain import NO_CLANG, code_opts, find_clang, opt_defines, opt_flags  # noqa: E402

sys.path.insert(0, str(ROOT / "tools" / "fonts"))
from build_fonts import main as fonts_main  # noqa: E402

sys.path.insert(0, str(ROOT / "tools" / "settings"))
import strings_c  # noqa: E402

VARIANTS = {"avx2": ("-march=x86-64-v3", 3), "noavx2": ("-march=x86-64-v2", 2)}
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
    out += sorted((rt / "platform" / plat).glob("*.c"))
    skip = "game_none.c" if game else "game_glue.c"
    return [p for p in out if p.name != skip]


def cpu_probe(clang: str) -> int:
    """The x86-64 level of this PC (runtime/app/cpucheck.c's CPUID test, built once as a small probe)."""
    exe = ROOT / "build" / "obj" / ("cpuprobe.exe" if os.name == "nt" else "cpuprobe")
    src = ROOT / "runtime" / "app" / "cpucheck.c"
    if not exe.is_file() or exe.stat().st_mtime < src.stat().st_mtime:
        exe.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run([clang, "-O1", "-DMTF_CPU_PROBE", f"-I{ROOT / 'runtime' / 'app'}", str(src), "-o", str(exe)],
                       check=True, capture_output=True)  # fmt: skip
    return int(subprocess.run([str(exe)], capture_output=True, text=True, check=True).stdout.strip())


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


def driver_survey(version: str) -> bool:
    """Runs tools/survey/nvn_driver.py when its tables (build/game/<version>/nvn/procs.tsv, devinfo.tsv) are missing or
    older than sdk or the survey: the runtime reads them at boot and refuses to start without them
    (docs/dev/reference/nvn-objects.md#the-drivers-procedure-table)."""
    game = ROOT / "build" / "game" / version
    tables = [game / "nvn" / "procs.tsv", game / "nvn" / "devinfo.tsv"]
    inputs = [game / "exefs" / "sdk", ROOT / "tools" / "survey" / "nvn_driver.py"]
    newest = max((p.stat().st_mtime for p in inputs if p.is_file()), default=0)
    if all(t.is_file() for t in tables) and min(t.stat().st_mtime for t in tables) >= newest:
        return True
    print(f"build: the NVN driver tables of {version} are stale: running tools/survey/nvn_driver.py", flush=True)
    r = subprocess.run([sys.executable, "tools/survey/nvn_driver.py", "--game", str(game)], cwd=ROOT, check=False)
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


@dataclass
class Flags:
    """A variant's compile and link inputs, worked out once per build."""
    defs: list[str]          # the runtime's macros (the variant, the version, the target, the code options)
    inc: list[str]           # the runtime's -I folders
    rt: list[str]            # a runtime source's flags
    gen: list[str]           # the generated C's flags without -I (the synthetic guest adds inc)
    glue: list[str]          # the game glue's flags without -I and GAME_VERSION (link_game.py adds them)
    vpx_cflags: list[str]
    vpx_libs: list[str]      # files or -l flags
    hd: tuple[Path, list[Path]] | None   # RenHDrum's bridge (Windows)
    hd_flags: list[str]
    runtime_files: list[tuple[Path, str]]
    brand_dir: Path | None


def variant_flags(args, b: Builder, variant: str, obj: Path) -> Flags:
    """The flags of one variant; deps.DepsError when a pinned library cannot be had."""
    march, level = VARIANTS[variant]
    gen = ROOT / "build" / "generated" / args.version
    inc = [f"-I{b.path(ROOT / i)}" for i in INCLUDES] + [f"-I{b.path(obj / 'glue')}"]
    if not args.no_game:
        inc.append(f"-I{b.path(gen)}")
    defs = [f"-DMTF_CPU_LEVEL={level}", f'-DMTF_VARIANT="{variant}"', f'-DGAME_VERSION="{args.version}"']
    if args.target == "windows":
        defs.append("-D_WIN32_WINNT=0x0A00")
    else:
        # -Wno-bitwise-instead-of-logical: clang 18 (Ubuntu 24.04's) flags runtime/cpu/simd_fp.h's FOK, whose `|` of
        # two comparisons is branch-free on purpose; clang 23 does not warn there
        defs += ["-D_GNU_SOURCE", "-fPIC", "-Wno-bitwise-instead-of-logical"]
    # the code options (tools/cpu/toolchain.py CODE_OPTS): macros for the runtime and the generated C alike, LLVM flags
    # for the generated C only
    opts = code_opts(args.code_opts)
    defs += opt_defines(opts)
    gen_flags = [*COMMON, *GEN_FLAGS, *opt_flags(opts, b.cmd([])), *opt_defines(opts), march]
    glue = [*COMMON, *RUNTIME_FLAGS, march, *(d for d in defs if not d.startswith("-DGAME_VERSION="))]
    rt = [*COMMON, *RUNTIME_FLAGS, march, *defs, *inc]
    # libvpx, for the VP9 decoder behind nn::codec (decision 0009): built from its pinned release when needed
    vpx_cflags, vpx_libs = deps.link_flags(args.target, variant, b.clang, args.jobs, b.via_wsl)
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
    return Flags(defs, inc, rt, gen_flags, glue, vpx_cflags, vpx_libs, hd, hd_flags, runtime_files, brand_dir)


def runtime_units(args, b: Builder, f: Flags, variant: str, obj: Path) -> tuple[list[link_game.Unit], link_game.Unit]:
    """The runtime library's members (every runtime source but the glues, RenHDrum's bridge, the self-tests'
    synthetic guest), and game_none.c, the no-game build's glue."""
    march = VARIANTS[variant][0]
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
        if src.name == "game_none.c":
            none = (src, o, flags)
        elif src.name not in GLUES:   # game_glue.c is link_game.py's (game_units)
            lib.append((src, o, flags))
    if f.hd:
        lib.append((f.hd[0], obj / "third_party" / "renhdrum_recomp_bridge.o",
                    [*COMMON, "-O2", "-w", march, *f.defs, *f.hd_flags]))  # fmt: skip
    synth = synth_guest(obj / "synth")
    lib.append((synth, obj / "synth" / "synth_guest.o", [*f.gen, *f.inc]))
    return lib, none


def variant_kit(args, variant: str, f: Flags, res: Path | None, root: Path) -> tuple[runtime_kit.Kit, dict[str, Path]]:
    """The kit's description and the files it copies ({name in the kit: file}): libvpx when it is a file of the
    build, the icon and manifest's object."""
    march = VARIANTS[variant][0]
    files = {Path(x).name: Path(x) for x in f.vpx_libs if not x.startswith("-")}
    libs = [x if x.startswith("-") else Path(x).name for x in f.vpx_libs]
    # user32: the window of the Vulkan back end (runtime/platform/win32/plat_win32_window.c); on Linux the X11 client
    # library is opened at run time (plat_linux_window.c), so a build needs only its headers
    libs += ["-lbcrypt", "-lole32", "-luser32"] if args.target == "windows" else ["-lpthread", "-lm", "-ldl"]
    link = [march, "-g1"]
    if args.target == "windows":
        # The guest regions sit at fixed addresses below 1 TiB (docs/decisions/0001-guest-address-equals-host-
        # address.md); with high-entropy ASLR Windows spreads heaps and thread stacks over that same terabyte.
        link[0:0] = ["-fuse-ld=lld", "-Wl,--disable-high-entropy-va"]
    objects = []
    if res:
        files[runtime_kit.RESOURCES] = res
        objects.append(runtime_kit.RESOURCES)
    program = "mtf-recomp" + (".exe" if args.target == "windows" else "")
    kit = runtime_kit.Kit(args.target, variant, program, INCLUDES, f.glue, f.gen, link, libs, objects)
    kit.root = root
    return kit, files


def build_variant(args, clang: str, variant: str) -> tuple[bool, float, str]:
    t0 = time.perf_counter()
    tag = f"{args.target}-{variant}" + ("-nogame" if args.no_game else "")
    obj, kit_dir = ROOT / "build" / "obj" / tag, ROOT / "build" / "lib" / tag
    for d in (obj, kit_dir) if args.clean else ():
        if d.is_dir():
            shutil.rmtree(d)
    b = Builder(clang, args.target, variant, obj, args.jobs)

    def failed(what: str) -> tuple[bool, float, str]:
        print(f"error: {what}")
        return False, time.perf_counter() - t0, ""

    try:
        f = variant_flags(args, b, variant, obj)
    except deps.DepsError as e:
        return failed(str(e))
    lib, none = runtime_units(args, b, f, variant, obj)
    res = icon_resource(clang, f.brand_dir, obj) if f.brand_dir and args.target == "windows" else None
    kit, files = variant_kit(args, variant, f, res, kit_dir)
    gen = ROOT / "build" / "generated" / args.version
    glue = [none] if args.no_game else link_game.game_units(b, kit, ROOT, gen, args.version, obj)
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
    name = ("mtf-recomp" if not args.no_game else "mtf-recomp-selftest") + (".exe" if args.target == "windows" else "")
    out_dir = ROOT / "build" / "bin" / (variant if args.target == "windows" else f"linux-{variant}")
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
    print(f"build: {variant}: {b.compiled} compiled, {b.cached} cached, linked {exe.relative_to(ROOT).as_posix()} "
          f"in {dt:.1f} s", flush=True)  # fmt: skip
    return True, dt, str(exe)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--variant", default="auto", choices=["auto", "avx2", "noavx2", "both"])
    ap.add_argument("--no-game", action="store_true", help="the runtime and its self-tests only (no generated C)")
    ap.add_argument("--version", default="1.1.1")
    ap.add_argument("--target", default="windows" if os.name == "nt" else "linux", choices=["windows", "linux"])
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    ap.add_argument("--clean", action="store_true", help="drop the variant's cached objects first")
    ap.add_argument("--code-opts", default="", metavar="NAME=0|1,...",
                    help="code options of the generated code, changed from their defaults (docs/dev/reference/build.md"
                         "#code-options)")
    ap.add_argument("--no-capture", action="store_true",
                    help="do not boot the game to capture a missing NRO (build without it)")
    ap.add_argument("--launcher-only", action="store_true", help=f"build only the launcher, build/{LAUNCHER}")
    args = ap.parse_args(argv)
    if args.launcher_only:
        return 0 if launcher(find_clang()) else 1
    clang = find_clang() if args.target == "windows" or os.name != "nt" else "clang"
    if not clang:
        print(f"build: {NO_CLANG}", file=sys.stderr)
        return 2
    if args.target == "linux" and os.name == "nt" and not shutil.which("wsl.exe"):
        print("build: --target linux on Windows needs WSL with clang (Ubuntu: apt install clang)", file=sys.stderr)
        return 2
    if args.variant == "both":
        variants = ["avx2", "noavx2"]
    elif args.variant == "auto":
        level = cpu_probe(clang) if args.target == "windows" or os.name != "nt" else 3
        variants = ["avx2" if level >= 3 else "noavx2"]
        print(f"build: this PC is x86-64-v{level}: variant {variants[0]}", flush=True)
    else:
        variants = [args.variant]
    via_wsl = args.target == "linux" and os.name == "nt"
    print(f"build: clang {'clang (WSL ' + WSL_DISTRO + ')' if via_wsl else clang}", flush=True)
    if not args.no_game and not (regenerate(args.version) and driver_survey(args.version)):
        return 1
    if fonts_main(["--jobs", str(min(4, args.jobs))]) != 0:   # the game's (pl:u) and the menu's
        return 1
    ok, exes = True, {}
    for v in variants:
        good, _, exe = build_variant(args, clang, v)
        ok &= good
        exes[v] = exe
    windows_game = ok and not args.no_game and args.target == "windows"
    if windows_game and not args.no_capture and not nro_setup.captured(args.version):
        # setup order: the NRO-less build boots once to capture the NRO, which is then lifted and built in
        first = Path(exes[variants[0]])
        if not nro_setup.capture(first, args.version, CAPTURE_TIMEOUT) or not regenerate(args.version):
            return 1
        for v in variants:
            ok &= build_variant(args, clang, v)[0]
    # a game build ends with the program the player starts it with (the self-test build has no use for it)
    if ok and windows_game:
        ok = launcher(clang)
    return 0 if ok else 1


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
