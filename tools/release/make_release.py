"""Assembles the release package: the folder (and zip) a player extracts, opens MTF-Setup.exe from and needs nothing
else for: the programs, the runtime kit, the steps with their own Python, compiler and shader tools, fonts, brand, and
the licence texts of all of it (tools/release/licences.py).

Why: the steps ran only from a checkout with uv, the project's clang and the Vulkan SDK installed. The package carries
those tools in the places tools/setup/toolbox.py and launcher/setup/src/package.rs look, trimmed to what the steps
start. Nothing of the game can enter: the sources are files git lists (tracked, or new and not ignored; build/ is
ignored) and the build outputs named below one by one. Nor can a path of the PC that built it: private_paths.
doc: docs/dev/reference/release-package.md

Usage: uv run python tools/release/make_release.py [--out FOLDER] [--zip] [--clang PATH]
  --out    the package's folder, new or empty (default build/release/MTF Recomp Setup)
  --zip    also FOLDER.zip beside it
  --clang  llvm-mingw's clang (default: the one tools/build/build.py uses)
Before it: uv run python tools/build/build.py (the kit, the DLLs, the launcher and the setup program).
Exit 0 when done, 1 when a tool of the finished package does not run, 2 when something it needs is missing (every
missing item is named) or a file holds a path of this PC. Windows only for now.
"""

from __future__ import annotations

import argparse
import importlib.util
import json
import os
import shutil
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path[0] = str(ROOT)

from sm86.spirv import sdk  # noqa: E402
from tools.release import licences  # noqa: E402
from tools.setup.dev_install import sources  # noqa: E402

# The code of the steps: folders git lists, without what only a developer runs.
CODE = ("recomp", "sm86", "tools/setup", "tools/prepare", "tools/build", "tools/shaders",
        "tools/survey", "tools/gfx", "assets/vendor-runtimes.json")  # fmt: skip
# Checks and builds only a developer runs, some with packages a player's Python lacks (tests/test_release.py).
DEVELOPER = {f"tools/build/{n}.py" for n in ("build", "deps", "link_check", "launcher_exe", "pgo")} | {
    f"tools/survey/{n}.py" for n in ("imports", "nvn_driver", "nvn_probe_check", "sf_proxies", "surface")}  # fmt: skip
CODE_SUFFIXES = {".py", ".json", ".toml", ".tsv", ".txt", ".bin", ".xz", ".gz", ".csv", ".glsl", ".def", ".ver"}
# The launcher waits in files/ (launcher/setup/src/payload.rs `FILES`): at the top the package would look installed.
SETUP, LAUNCHER = "MTF-Setup.exe", "MTF Recomp.exe"
DOCUMENTS = ("LICENSE", "THIRD_PARTY_NOTICES.md", "recomplauncher.json")
# CPython: the standard library without what no step imports.
PYTHON_SKIP = {"test", "idlelib", "tkinter", "turtledemo", "ensurepip", "site-packages", "__pycache__", "venv",
               "lib2to3", "pydoc_data"}  # fmt: skip
PYTHON_DLL_SKIP = ("_test", "_tkinter", "tcl", "tk8", "tk9", "libtommath", "_ctypes_test")   # Tk and its libraries
NUMPY_SKIP = {"tests", "__pycache__", "f2py", "_pyinstaller"}
# llvm-mingw: what `clang` needs to compile C for x86-64 Windows and link it with lld.
# The .cfg files tell clang to use compiler-rt and lld: without them the link asks for libgcc.
LLVM_BIN = ("clang.exe", "ld.lld.exe", "libclang-cpp.dll", "libc++.dll", "libunwind.dll", "libwinpthread-1.dll",
            "x86_64-w64-windows-gnu.cfg", "mingw32-common.cfg")  # fmt: skip
LLVM_BIN_GLOBS = ("clang-[0-9]*.exe", "libLLVM-*.dll")
LLVM_TARGET = "x86_64-w64-mingw32"
# What a package must never hold, whatever went wrong before (AGENTS.md, "Nothing of the game in git").
FORBIDDEN = {".nup", ".nso", ".nro", ".npdm", ".romfs", ".pack", ".spv", ".nsp", ".xci", ".keys"}

Items = list[tuple[Path, str]]


class Missing(Exception):
    """What the package needs and is not there, each with how to make it."""


def tree(src: Path, to: str, skip=lambda p: False) -> Items:
    """Every file under `src` as (file, place in the package); `skip` sees each path relative to `src`."""
    files = (p for p in sorted(src.rglob("*")) if p.is_file())
    return [(p, f"{to}/{p.relative_to(src).as_posix()}") for p in files if not skip(p.relative_to(src))]


def code_items() -> Items:
    out = subprocess.run(["git", "ls-files", "-z", "--cached", "--others", "--exclude-standard", "--", *CODE],
                         cwd=ROOT, capture_output=True, check=True)  # fmt: skip
    names = sorted({n for n in out.stdout.decode("utf-8").split("\0") if n})
    return [(ROOT / n, n) for n in names if n not in DEVELOPER
            and (Path(n).suffix in CODE_SUFFIXES or Path(n).name.startswith("LICENSE")) and (ROOT / n).is_file()]


def program_items() -> Items:
    items, missing = sources("windows")
    items += [(ROOT / "build" / n, n) for n in (SETUP, "brand")]
    items.append((ROOT / "build" / LAUNCHER, f"files/{LAUNCHER}"))
    items += [(ROOT / n, n) for n in DOCUMENTS]
    missing += [f"{p} (tools/build/build.py makes it)" for p, _ in items if not p.exists() and str(p) not in
                " ".join(missing)]  # fmt: skip
    if missing:
        raise Missing(missing)
    return [x for src, name in items for x in (tree(src, name) if src.is_dir() else [(src, name)])]


def python_items() -> Items:
    """The interpreter this script runs under, with numpy from the project's environment."""
    base = Path(sys.base_prefix)
    spec = importlib.util.find_spec("numpy")
    if not (base / "python.exe").is_file() or not spec or not spec.origin:
        raise Missing([f"a whole CPython with numpy ({base}): run this script with uv"])
    numpy = Path(spec.origin).parent
    site = "tools/python/Lib/site-packages"
    out = [(p, f"tools/python/{p.name}") for p in sorted(base.iterdir())
           if p.is_file() and (p.suffix == ".dll" or p.name in ("python.exe", "LICENSE.txt"))]  # fmt: skip
    out += tree(base / "DLLs", "tools/python/DLLs", lambda p: p.name.startswith(PYTHON_DLL_SKIP) or p.suffix == ".pdb")
    out += tree(base / "Lib", "tools/python/Lib", lambda p: not PYTHON_SKIP.isdisjoint(p.parts))
    out += tree(numpy, f"{site}/numpy", lambda p: not NUMPY_SKIP.isdisjoint(p.parts) or p.suffix in (".lib", ".pyi"))
    for folder in (numpy.with_name("numpy.libs"), *numpy.parent.glob("numpy-*.dist-info")):
        out += tree(folder, f"{site}/{folder.name}")
    return out


def llvm_root(clang: str | None) -> Path:
    """llvm-mingw's folder: of the clang given, else of the one tools/build/build.py uses."""
    if not clang:
        from tools.build import build

        clang = build.find_clang()
        if not clang:
            raise Missing([build.NO_CLANG])
    return Path(clang).resolve().parents[1]


def clang_items(root: Path) -> Items:
    bins = [root / "bin" / n for n in LLVM_BIN] + [p for g in LLVM_BIN_GLOBS for p in (root / "bin").glob(g)]
    if gone := [f"{p} (llvm-mingw's bin folder)" for p in bins if not p.is_file()]:
        raise Missing(gone)
    versions = sorted((root / "lib" / "clang").iterdir())
    to = "tools/llvm"
    out = [(p, f"{to}/bin/{p.name}") for p in bins] + [(root / "LICENSE.TXT", f"{to}/LICENSE.TXT")]
    out += tree(root / "include", f"{to}/include", lambda p: p.parts[0] == "c++")
    out += tree(root / LLVM_TARGET / "lib", f"{to}/{LLVM_TARGET}/lib")
    for v in versions:
        out += tree(v / "include", f"{to}/lib/clang/{v.name}/include")
        builtins = "libclang_rt.builtins-x86_64.a"
        out.append((v / "lib" / "windows" / builtins, f"{to}/lib/clang/{v.name}/lib/windows/{builtins}"))
    return out


def shader_items() -> Items:
    libraries = [Path(sdk.library(n)) for n in ("shaderc", "spirv-tools")]
    out = [(p, f"tools/vulkan/Bin/{p.name}") for p in libraries]
    licence = libraries[0].parents[1] / "LICENSE.txt"
    return [*out, (licence, "tools/vulkan/LICENSE.txt")] if licence.is_file() else out


def licence_items(root: Path) -> Items:
    items, missing = licences.collect(root, ROOT / "build" / "licences")
    if missing:
        raise Missing(missing)
    return items


def package(clang: str | None) -> Items:
    """Everything the package holds; `Missing` names all that is absent, not the first."""
    items, missing = [], []
    for part in (code_items, program_items, python_items, lambda: clang_items(llvm_root(clang)), shader_items,
                 lambda: licence_items(llvm_root(clang))):  # fmt: skip
        try:
            items += part()
        except Missing as e:
            missing += e.args[0]
        except sdk.SdkMissing as e:
            missing.append(str(e))
    if missing:
        raise Missing(list(dict.fromkeys(missing)))
    return items


def refuse_game_files(items: Items) -> None:
    bad = [name for _, name in items if Path(name).suffix.lower() in FORBIDDEN or name.startswith(("game/", "build/"))]
    if bad:
        raise SystemExit(f"make_release: refused, these look like the game's own: {bad[:5]}")


# A COFF object's .file record holds 18 characters of its source's path: nasm writes that much and drops the rest.
COFF_NAME = 18


# doc: docs/dev/reference/build.md#no-paths-of-the-builder
def private_paths(items: Items, home: Path | None = None) -> list[str]:
    """The files of the package that hold the path of this PC's user folder, which names the person who built it: a
    library or a program built before the build mapped its paths, or with flags of its own. The path cut to a COFF name
    counts too; it is the start of the whole one, so it alone is searched."""
    folder = str(home or Path.home()).lower()[:COFF_NAME]
    forms = {folder, folder.replace("\\", "/"), folder.replace("\\", "\\\\")}
    marks = [f.encode(code) for f in forms for code in ("utf-8", "utf-16-le")]
    bad = []
    for src, name in items:
        data = src.read_bytes().lower()
        if any(m in data for m in marks):
            bad.append(name)
    return bad


def write(items: Items, dest: Path) -> int:
    size = 0
    for src, name in items:
        to = dest / name
        to.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(src, to)
        size += to.stat().st_size
    return size


def try_tools(dest: Path) -> str:
    """Starts the package's own Python and compiler with nothing of this PC on the path: what is wrong, or ''."""
    system = os.environ["SystemRoot"]
    env = {k: os.environ[k] for k in ("SystemRoot", "TEMP") if k in os.environ} | {"PATH": f"{system}\\System32"}
    with tempfile.TemporaryDirectory() as tmp:
        source = Path(tmp) / "a.c"
        source.write_text("#include <windows.h>\n#include <math.h>\nint main(int n, char **v) {\n"
                          "(void)v; return GetTickCount64() && sqrt((double)n) == 1.0 ? 0 : 1; }\n", "utf-8")
        program = str(Path(tmp) / "a.exe")
        for cmd in ([dest / "tools/python/python.exe", "-B", "-c", "import numpy, compression.zstd, ctypes, ssl"],
                    [dest / "tools/llvm/bin/clang.exe", "-O2", str(source), "-o", program], [program]):  # fmt: skip
            r = subprocess.run([str(c) for c in cmd], env=env, capture_output=True, text=True, errors="replace")
            if r.returncode:
                return f"{Path(cmd[0]).name} ended with {r.returncode}: {r.stderr.strip()[-600:]}"
    return ""


def zip_folder(dest: Path) -> Path:
    out = dest.with_name(dest.name + ".zip")
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED, compresslevel=6) as z:
        for p in sorted(dest.rglob("*")):
            if p.is_file():
                z.write(p, f"{dest.name}/{p.relative_to(dest).as_posix()}")
    return out


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--out", type=Path, default=ROOT / "build" / "release" / "MTF Recomp Setup")
    ap.add_argument("--zip", action="store_true")
    ap.add_argument("--clang")
    a = ap.parse_args(argv)
    if sys.platform != "win32":
        print("make_release: the Linux package is not made yet (docs/dev/reference/release-package.md)",
              file=sys.stderr)  # fmt: skip
        return 2
    dest = a.out.absolute()
    if dest.exists() and any(dest.iterdir()):
        print(f"make_release: {dest} is not empty", file=sys.stderr)
        return 2
    try:
        items = package(a.clang)
    except Missing as e:
        print("make_release: missing:\n  " + "\n  ".join(e.args[0]), file=sys.stderr)
        return 2
    refuse_game_files(items)
    if private := private_paths(items):
        print(f"make_release: these hold the path of your user folder: {', '.join(private[:10])}. Build again with "
              "tools/build/build.py, without RUSTFLAGS of your own (docs/dev/reference/build.md)", file=sys.stderr)
        return 2
    size = write(items, dest)
    print(json.dumps({"folder": str(dest), "files": len(items), "MiB": round(size / 2**20)}))
    if wrong := try_tools(dest):
        print(f"make_release: the package's own tools do not work: {wrong}", file=sys.stderr)
        return 1
    if a.zip:
        z = zip_folder(dest)
        print(json.dumps({"zip": str(z), "MiB": round(z.stat().st_size / 2**20)}))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
