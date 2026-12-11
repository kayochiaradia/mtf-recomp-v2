"""Build mtf-recomp: the runtime and the game's generated C, compiled in parallel with cached objects, linked into one
executable per CPU variant.

Why: one command that turns a prepared game copy (tools/prepare) into build/bin/<variant>/mtf-recomp.exe, and that
the gate can run without the game (--no-game: the runtime and its self-tests only). Objects are cached per variant
(build/obj/<target>-<variant>/) and rebuilt when their source, a header they include (clang's dependency files) or
their flags change; the game's C is regenerated first when its inputs are newer than it.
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
import hashlib
import json
import os
import shutil
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools" / "cpu"))
sys.path.insert(0, str(ROOT / "tools" / "build"))
import deps  # noqa: E402
import launcher_exe  # noqa: E402
import nro_setup  # noqa: E402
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
WSL_DISTRO = "Ubuntu-24.04"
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


def win_to_wsl(p: Path | str) -> str:
    s = str(Path(p).resolve()).replace("\\", "/")
    return f"/mnt/{s[0].lower()}{s[2:]}" if len(s) > 1 and s[1] == ":" else s


class Builder:
    def __init__(self, clang: str, target: str, variant: str, obj: Path, jobs: int):
        self.clang, self.target, self.variant, self.obj, self.jobs = clang, target, variant, obj, jobs
        self.via_wsl = target == "linux" and os.name == "nt"   # a Linux build from Windows runs clang in WSL
        self.compiled = 0
        self.cached = 0
        self.errors: list[str] = []

    def cmd(self, args: list[str]) -> list[str]:
        if self.via_wsl:
            return ["wsl.exe", "-d", WSL_DISTRO, "--exec", "clang", *args]
        return [self.clang, *args]

    def path(self, p: Path | str) -> str:
        return win_to_wsl(p) if self.via_wsl else str(p)

    def stale(self, src: Path, o: Path, flags_key: str) -> bool:
        stamp = o.with_suffix(".key")
        if not o.is_file() or not stamp.is_file() or stamp.read_text(encoding="utf-8") != flags_key:
            return True
        t = o.stat().st_mtime
        d = o.with_suffix(".d")
        if not d.is_file():
            return True
        # "target: deps", continued with backslash-newline; a space inside a path is written "\ "; a Windows target
        # has a drive colon of its own, so the separator is ": "
        text = d.read_text(encoding="utf-8", errors="replace").replace("\\\n", " ").replace("\\ ", "\0")
        dep_files = [p.replace("\0", " ") for p in text.split(": ", 1)[-1].split()]
        for dep in dep_files:
            if self.via_wsl and dep.startswith("/mnt/"):
                dep = f"{dep[5]}:{dep[6:]}"
            dp = Path(dep)
            if not dp.is_file() or dp.stat().st_mtime > t:
                return True
        return src.stat().st_mtime > t

    def compile(self, src: Path, o: Path, flags: list[str]) -> None:
        key = hashlib.sha256(" ".join([self.clang, *flags]).encode()).hexdigest()
        if not self.stale(src, o, key):
            self.cached += 1
            return
        o.parent.mkdir(parents=True, exist_ok=True)
        args = [*flags, "-MMD", "-MF", self.path(o.with_suffix(".d")), "-c", self.path(src), "-o", self.path(o)]
        r = subprocess.run(self.cmd(args), capture_output=True, text=True, check=False, cwd=ROOT)
        if r.returncode:
            self.errors.append(f"{src.relative_to(ROOT)}:\n{r.stderr[-3000:]}")
            return
        if r.stderr.strip():
            print(r.stderr.rstrip(), flush=True)
        o.with_suffix(".key").write_text(key, encoding="utf-8")
        self.compiled += 1

    def run(self, units: list[tuple[Path, Path, list[str]]]) -> None:
        # the biggest sources first, so the longest compiles start early
        units = sorted(units, key=lambda u: -u[0].stat().st_size)
        with ThreadPoolExecutor(self.jobs) as pool:
            list(pool.map(lambda u: self.compile(*u), units))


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


def lifted_modules(version: str) -> list[str]:
    """The layout's modules that have generated C (main, sdk, and the NRO slot once its NRO is lifted)."""
    layout = json.loads((ROOT / "build" / "generated" / version / "layout.json").read_text(encoding="utf-8"))
    mods = layout["modules"] if isinstance(layout, dict) else layout
    gen = ROOT / "build" / "generated" / version
    return [m["name"] for m in mods if (gen / m["name"] / "manifest.json").is_file()]


def glue_header(version: str, out: Path) -> None:
    """game_lifted.h: the modules with a function table, and for a lifted NRO the SHA-256 of the file it was lifted
    from, which ldr:ro compares with the NRO the game hands it (runtime/core/boot/game_glue.c)."""
    lifted = lifted_modules(version)
    nros = " ".join(f'X({n}, {n.upper()}, "{h}")' for n, h in sorted(nro_setup.lifted(version).items()))
    text = ("// Written by tools/build/build.py from layout.json: the modules with a lifted function table, and the\n"
            "// SHA-256 of each lifted NRO.\n#pragma once\n"
            f"#define MOD_LIFTED(X) {' '.join(f'X({n}, {n.upper()})' for n in lifted)}\n"
            f"#define NRO_LIFTED(X) {nros}\n")
    out.mkdir(parents=True, exist_ok=True)
    p = out / "game_lifted.h"
    if not p.is_file() or p.read_text(encoding="utf-8") != text:
        p.write_text(text, encoding="utf-8")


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


def build_variant(args, clang: str, variant: str) -> tuple[bool, float, str]:
    t0 = time.perf_counter()
    march, level = VARIANTS[variant]
    tag = f"{args.target}-{variant}" + ("-nogame" if args.no_game else "")
    obj = ROOT / "build" / "obj" / tag
    if args.clean and obj.is_dir():
        shutil.rmtree(obj)
    b = Builder(clang, args.target, variant, obj, args.jobs)
    gen = ROOT / "build" / "generated" / args.version
    inc = [f"-I{b.path(ROOT / i)}" for i in INCLUDES] + [f"-I{b.path(obj / 'glue')}"]
    if not args.no_game:
        inc.append(f"-I{b.path(gen)}")
        glue_header(args.version, obj / "glue")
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
    gen_flags = [*COMMON, *GEN_FLAGS, *opt_flags(opts, b.cmd([])), *opt_defines(opts), march, *inc]
    rt = [*COMMON, *RUNTIME_FLAGS, march, *defs, *inc]
    try:   # libvpx, for the VP9 decoder behind nn::codec (decision 0009): built from its pinned release when needed
        vpx_cflags, vpx_libs = deps.link_flags(args.target, variant, clang, args.jobs, b.via_wsl)
    except deps.DepsError as e:
        print(f"error: {e}")
        return False, time.perf_counter() - t0, ""
    vpx_cflags = [f"-I{b.path(f[2:])}" if f.startswith("-I") else f for f in vpx_cflags]
    try:   # the Khronos Vulkan headers (header-only; the loader is opened at run time: runtime/gfx/vk/vk_load.c)
        rt = [*rt, "-isystem", b.path(deps.vulkan_include())]
        # SDL3's headers (the library is opened at run time: runtime/input/pad_sdl.c) and, on Windows, RenHDrum's
        # bridge, built from its pinned source with its own flags (third-party code: its warnings are not ours)
        rt = [*rt, "-isystem", b.path(deps.sdl3_include())]
        # stb_truetype (the settings menu's text; its implementation is runtime/ui/ui_stb.c, built with -w)
        rt = [*rt, "-isystem", b.path(deps.stb_include())]
        hd = deps.renhdrum_bridge(args.target)
        runtime_files = deps.runtime_files(args.target, clang, args.jobs)
    except deps.DepsError as e:
        print(f"error: {e}")
        return False, time.perf_counter() - t0, ""
    hd_flags = ["-DMTF_RENHDRUM=1", *(f for d in (hd[1] if hd else []) for f in ("-isystem", b.path(d)))]
    brand_dir = brand()   # the logo's pixels for runtime/ui/ui_image.c, the icon for the Windows executable
    if brand_dir:
        rt = [*rt, f"-I{b.path(brand_dir)}"]
    # the menu's texts, from assets/strings (runtime/ui/ui_strings.c)
    rt = [*rt, f"-I{b.path(strings_c.write(ROOT / 'build' / 'gen-ui').parent)}"]
    units = []
    for src in runtime_sources(args.target, not args.no_game):
        rel = src.relative_to(ROOT / "runtime").with_suffix(".o")
        flags = rt
        if src.name == "cpucheck.c":   # runs before the CPU is checked: baseline x86-64 only
            flags = [*COMMON, *RUNTIME_FLAGS, "-march=x86-64", *defs, *inc]
        elif src.name == "vdec_vpx.c":
            flags = [*rt, *vpx_cflags]
        elif src.name == "pad_sdl.c" and hd:
            flags = [*rt, *hd_flags]
        elif src.name == "ui_stb.c":   # third-party code: its warnings are not ours
            flags = [*rt, "-w"]
        units.append((src, obj / "runtime" / rel, flags))
    if hd:
        units.append((hd[0], obj / "third_party" / "renhdrum_recomp_bridge.o", [*COMMON, "-O2", "-w", march, *defs,
                                                                                *hd_flags]))
    synth = synth_guest(obj / "synth")
    units.append((synth, obj / "synth" / "synth_guest.o", gen_flags))
    if not args.no_game:
        for mod in lifted_modules(args.version):
            for src in sorted((gen / mod).glob(f"{mod}_*.c")):
                units.append((src, obj / "gen" / mod / (src.stem + ".o"), gen_flags))
    b.run(units)
    if b.errors:
        for e in b.errors:
            print(f"error: {e}")
        return False, time.perf_counter() - t0, ""
    name = "mtf-recomp" if not args.no_game else "mtf-recomp-selftest"
    if args.target == "windows":
        name += ".exe"
    out_dir = ROOT / "build" / "bin" / (variant if args.target == "windows" else f"linux-{variant}")
    out_dir.mkdir(parents=True, exist_ok=True)
    exe = out_dir / name
    objs = [u[1] for u in units]
    res = icon_resource(clang, brand_dir, obj) if brand_dir and args.target == "windows" else None
    if res:
        objs.append(res)
    libs = [b.path(x) if not x.startswith("-") else x for x in vpx_libs]
    # user32: the window of the Vulkan back end (runtime/platform/win32/plat_win32_window.c); on Linux the X11 client
    # library is opened at run time (plat_linux_window.c), so a build needs only its headers
    libs += ["-lbcrypt", "-lole32", "-luser32"] if args.target == "windows" else ["-lpthread", "-lm", "-ldl"]
    newest = max(o.stat().st_mtime for o in objs)
    if b.compiled or not exe.is_file() or exe.stat().st_mtime < newest:
        rsp = obj / "link.rsp"
        rsp.write_text("\n".join(b.path(o).replace("\\", "/") for o in objs), encoding="utf-8")
        link = [march, "-g1", f"@{b.path(rsp)}", "-o", b.path(exe), *libs]
        if args.target == "windows":
            # The guest regions sit at fixed addresses below 1 TiB (docs/decisions/0001-guest-address-equals-host-
            # address.md); with high-entropy ASLR Windows spreads heaps and thread stacks over that same terabyte.
            link[0:0] = ["-fuse-ld=lld", "-Wl,--disable-high-entropy-va"]
        r = subprocess.run(b.cmd(link), capture_output=True, text=True, check=False, cwd=ROOT)
        if r.returncode:
            print(f"error: link failed:\n{r.stderr[-4000:]}")
            return False, time.perf_counter() - t0, ""
    if STATES.is_file():   # the shipped pipeline list, read from beside the executable in an installation
        runtime_files = [*runtime_files, (STATES, "pipeline-states.txt")]
    for f, name in runtime_files:   # SDL3.dll, libusb's files and renhdrum.dll go beside the executable
        to = out_dir / name
        if not to.is_file() or to.stat().st_size != f.stat().st_size or to.stat().st_mtime < f.stat().st_mtime:
            shutil.copy2(f, to)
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
