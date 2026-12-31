"""The licence texts a release carries, in its licences/ folder: one folder per third-party component whose code is in
a shipped program or library, plus rust-crates.txt for the crates inside the launcher and the setup program.

Why: the permissive licences ask that their notice goes with every binary copy, and THIRD_PARTY_NOTICES.md only names
them. No text is written here: each is copied from the source the build fetched (tools/build/deps.py, found by its pin,
so a new version brings its own text), from the toolchain, from the crates cargo fetched, or from texts/, copies of the
upstream files of what comes to us only as a binary or without its licence (texts/README.md names each source).
doc: docs/dev/reference/release-package.md#the-licence-texts

Usage: from tools/release/make_release.py: collect(llvm_root, work) -> ([(file, place in the package)], [what is
missing]). Standard library only; no network.
"""

from __future__ import annotations

import json
import subprocess
from pathlib import Path

from tools.build import deps, launcher_exe

ROOT = Path(__file__).resolve().parents[2]
TEXTS = Path(__file__).with_name("texts")
FOLDER = "licences"
RUST_TARGET = launcher_exe.HOST["nt"]
RUST_PROGRAMS = {"mtf-launcher", "mtf-setup"}
# Crates published without a licence file: the folder of texts/ with their repository's
CRATE_TEXTS = {"accesskit": "accesskit", "accesskit_consumer": "accesskit", "accesskit_windows": "accesskit",
               "accesskit_winit": "accesskit", "ecolor": "egui", "egui": "egui", "egui-winit": "egui", "emath": "egui",
               "epaint": "egui", "clipboard-win": "clipboard-win", "profiling": "profiling"}  # fmt: skip
CRATE_FILES = ("licen", "copying", "copyright", "notice", "unlicense")
STB_MARK = "This software is available under 2 licenses"

Items = list[tuple[Path, str]]


class NoLicence(Exception):
    """A text that cannot be had; the message says what to do."""


def fetched() -> Items:
    """The texts inside the pinned sources tools/build/deps.py fetched, by component."""
    src = deps.DEPS / "src"
    hd, sdl, vpx = (src / p.folder for p in (deps.RENHDRUM_SRC, deps.SDL3, deps.LIBVPX))
    usb, vulkan = src / deps.LIBUSB_SRC.folder, src / deps.VULKAN_HEADERS.folder
    out = [(hd / n, f"renhdrum/{n}") for n in ("LICENSE-MIT", "LICENSE-APACHE", "NOTICE")]
    out.append((hd / "vendor/opus/COPYING", "renhdrum/opus-COPYING"))   # compiled into renhdrum.dll
    # SDL3.dll: SDL, the parts of its source with their own licence (HIDAPI under its BSD option), RenHDrum's patches
    out += [(sdl / "LICENSE.txt", "sdl3/LICENSE.txt"),
            (sdl / "src/hidapi/LICENSE.txt", "sdl3/hidapi-LICENSE.txt"),
            (sdl / "src/hidapi/LICENSE-bsd.txt", "sdl3/hidapi-LICENSE-bsd.txt"),
            (sdl / "src/video/yuv2rgb/LICENSE", "sdl3/yuv2rgb-LICENSE"),
            (hd / "integrations/sdl3/sdl3-patches/LICENSE", "sdl3/hdrumble-patches-LICENSE")]  # fmt: skip
    out += [(vpx / n, f"libvpx/{n}") for n in ("LICENSE", "PATENTS", "AUTHORS")]
    out.append((vpx / "third_party/x86inc/LICENSE", "libvpx/x86inc-LICENSE"))
    # LGPL-2.1 section 4: the library's source goes with the library
    archive = deps.LIBUSB_SRC.url.rsplit("/", 1)[-1]
    out += [(usb / "COPYING", "libusb/COPYING"), (usb / "AUTHORS", "libusb/AUTHORS"),
            (deps.DEPS / "dl" / archive, f"libusb/{archive}")]  # fmt: skip
    out += [(vulkan / n, f"vulkan-headers/{Path(n).name}")
            for n in ("LICENSE.md", "LICENSES/Apache-2.0.txt", "LICENSES/MIT.txt")]  # fmt: skip
    return out


def toolchain(llvm_root: Path) -> Items:
    """mingw-w64's runtime and winpthreads (in tools/llvm and linked into every program), and Rust's standard library
    with what its Windows target links."""
    mingw = llvm_root / "x86_64-w64-mingw32" / "share" / "mingw32"
    out = [(mingw / n, f"mingw-w64/{n}") for n in ("COPYING", "COPYING.MinGW-w64.txt",
                                                   "COPYING.MinGW-w64-runtime.txt", "COPYING.winpthreads.txt")]
    cargo = launcher_exe.find_cargo()
    if not cargo:
        raise NoLicence(launcher_exe.no_toolchain())
    doc = cargo.parents[1] / "share" / "doc"
    out += [(doc / n, f"rust/{n}") for n in ("README.txt", "COPYING3", "COPYING.RUNTIME")]
    out.append((doc / "rust" / "COPYRIGHT-library.html", "rust/COPYRIGHT-library.html"))
    return out + [(p, f"rust/licenses/{p.name}") for p in sorted((doc / "rust" / "licenses").glob("*.txt"))]


def kept() -> Items:
    """The texts of the repository: the upstream copies of texts/, and SMAA's beside its shaders."""
    out = [(p, p.relative_to(TEXTS).as_posix()) for p in sorted(TEXTS.rglob("*"))
           if p.is_file() and p.parent != TEXTS and p.parent.name not in CRATE_TEXTS.values()]  # fmt: skip
    return [*out, (ROOT / "runtime/gfx/vk/smaa/LICENSE.txt", "smaa/LICENSE.txt")]


def stb(work: Path) -> Items:
    """stb's licence is the closing comment of its headers: copied out of stb_truetype.h, the one a program has."""
    header = deps.DEPS / "src" / "stb-f58f558c" / deps.STB_TRUETYPE.name
    if not header.is_file():
        raise NoLicence(f"{header} (tools/build/build.py fetches it)")
    text = header.read_text(encoding="utf-8")
    at = text.rfind(STB_MARK)
    if at < 0:
        raise NoLicence(f"{header} has no licence at its end: see where stb keeps it now")
    out = work / "stb-LICENSE.txt"
    out.write_text(text[at:text.index("*/", at)].rstrip() + "\n", encoding="utf-8", newline="\n")
    return [(out, "stb/LICENSE.txt")]


def linked_crates(metadata: dict) -> list[dict]:
    """The crates.io packages the shipped programs are built from, out of `cargo metadata`: normal dependencies only
    (build scripts and tests are in no program)."""
    packages = {p["id"]: p for p in metadata["packages"]}
    nodes = {n["id"]: n for n in metadata["resolve"]["nodes"]}
    todo = [i for i, p in packages.items() if p["name"] in RUST_PROGRAMS and not p["source"]]
    seen = set()
    while todo:
        i = todo.pop()
        if i not in seen:
            seen.add(i)
            todo += [d["pkg"] for d in nodes[i]["deps"] if any(k["kind"] is None for k in d["dep_kinds"])]
    return sorted((packages[i] for i in seen if packages[i]["source"]), key=lambda p: (p["name"], p["version"]))


def crate_texts(package: dict) -> list[Path]:
    """A crate's licence files, or its repository's kept in texts/; [] when there is neither. Files of a GPL option are
    left out: of a choice of licences the project takes the permissive one (AGENTS.md)."""
    folder = Path(package["manifest_path"]).parent
    found = [p for p in sorted(folder.iterdir()) if p.is_file() and p.name.lower().startswith(CRATE_FILES)
             and "gpl" not in p.name.lower()]  # fmt: skip
    if not found and package["name"] in CRATE_TEXTS:
        found = sorted((TEXTS / CRATE_TEXTS[package["name"]]).iterdir())
    return found


def crates_file(packages: list[dict]) -> str:
    """rust-crates.txt: every text once, under the crates that have it."""
    owners: dict[str, list[str]] = {}
    lacking = []
    for p in packages:
        name = f"{p['name']} {p['version']}"
        files = crate_texts(p)
        if not files:
            lacking.append(name)
        for f in files:
            text = f.read_text(encoding="utf-8", errors="replace").replace("\r\n", "\n").strip("\n")
            owners.setdefault(text, []).append(f"{name} ({p['license']}), {f.name}")
    if lacking:
        raise NoLicence(f"the licence of {', '.join(lacking)}: the crate has no licence file; copy its repository's "
                        "into tools/release/texts/ and name it in CRATE_TEXTS (tools/release/licences.py)")  # fmt: skip
    line = "=" * 100
    parts = ["The Rust crates inside MTF Recomp.exe and MTF-Setup.exe, with the licence files each one is published\n"
             "with. Where a crate offers a choice of licences, MTF Recomp uses it under the permissive one.\n"]
    parts += [f"{line}\n" + "\n".join(who) + f"\n{line}\n\n{text}\n" for text, who in owners.items()]
    return "\n".join(parts)


def crates(work: Path) -> Items:
    cargo = launcher_exe.find_cargo()
    if not cargo:
        raise NoLicence(launcher_exe.no_toolchain())
    r = subprocess.run([str(cargo), "metadata", "--format-version", "1", "--locked", "--offline", "--filter-platform",
                        RUST_TARGET], cwd=launcher_exe.WORKSPACE, env=launcher_exe.cargo_env(cargo),
                       capture_output=True, text=True, encoding="utf-8", check=False)  # fmt: skip
    if r.returncode:
        raise NoLicence(f"the crates' licences: cargo metadata failed: {r.stderr.strip()[-600:]}")
    out = work / "rust-crates.txt"
    out.write_text(crates_file(linked_crates(json.loads(r.stdout))), encoding="utf-8", newline="\n")
    return [(out, "rust-crates.txt")]


def collect(llvm_root: Path, work: Path) -> tuple[Items, list[str]]:
    """Every text with its place in the package, and what is missing. `work` takes the texts put together here."""
    work.mkdir(parents=True, exist_ok=True)
    items, missing = [], []
    for part in (fetched, lambda: toolchain(llvm_root), kept, lambda: stb(work), lambda: crates(work)):
        try:
            items += part()
        except NoLicence as e:
            missing.append(str(e))
    missing += [f"{p} (a licence text; tools/build/build.py fetches the sources)" for p, _ in items if not p.is_file()]
    return [(p, f"{FOLDER}/{name}") for p, name in items], missing
