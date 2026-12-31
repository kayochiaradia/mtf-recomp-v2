"""Build the launcher, build/MTF Recomp.exe, with the Rust toolchain the launcher pins, and run its checks.

Why: the player double-clicks MTF Recomp.exe and the game opens (decision 0014). The launcher is a Cargo workspace in
launcher/ (Rust, the owner's choice); this module is the one place that finds its toolchain and calls cargo, for
tools/build/build.py (the program, after a game build or with --launcher-only) and tools/gate.py (fmt, clippy, test).

The toolchain is found by path, never through whatever `cargo` is on PATH: $MTF_CARGO when set, else rustup's folder
for the channel launcher/rust-toolchain.toml pins (RUSTUP_HOME, else ~/.rustup). Its bin folder goes first on PATH for
the calls, so cargo's subcommands (rustfmt, clippy) and rustc are the same toolchain's. Every call is --locked and
--offline: the crates of launcher/Cargo.lock are fetched once with network (`cargo fetch --locked` in launcher/, the
command not_fetched prints) into cargo's own cache, and every build after that works offline.

The icon, the manifest and the version come from build/brand (tools/brand/make_icon.py, as the game's) through
launcher/app/build.rs, compiled by the llvm-windres beside the toolchain's clang (the same lookup as the game's
icon: windres_beside).

Usage: uv run python tools/build/build.py --launcher-only     (this module has no command of its own)
doc: docs/dev/reference/launcher.md#building
"""

from __future__ import annotations

import os
import shutil
import subprocess
import sys
import tempfile
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WORKSPACE = ROOT / "launcher"
TARGET_DIR = ROOT / "build" / "launcher"      # launcher/.cargo/config.toml's target-dir
PROGRAM = "mtf-launcher"                      # the binary of launcher/app/Cargo.toml
SETUP_PROGRAM = "mtf-setup"
SETUP_NAME = "MTF-Setup.exe" if os.name == "nt" else SETUP_PROGRAM
OUT_NAME = "MTF Recomp.exe" if os.name == "nt" else PROGRAM
CARGO_ENV = "MTF_CARGO"
HOST = {"nt": "x86_64-pc-windows-gnu", "posix": "x86_64-unknown-linux-gnu"}
WINDRES_NAMES = ("llvm-windres.exe", "llvm-windres", "x86_64-w64-mingw32-windres")
# what cargo says when a crate of the lock is not in its cache and --offline forbids the download
OFFLINE_MARKS = ("--offline", "failed to download", "attempting to make an HTTP request")
# tools/gate.py's Rust step, in order: formatting, lints (warnings are errors), tests
CHECKS = (
    ("fmt", ["fmt", "--all", "--check"]),
    ("clippy", ["clippy", "--workspace", "--all-targets", "--locked", "--offline", "--", "-D", "warnings"]),
    ("test", ["test", "--workspace", "--locked", "--offline"]),
)


class LauncherError(Exception):
    """The launcher cannot be built or checked; the text says what to do."""


def channel(workspace: Path = WORKSPACE) -> str:
    """The Rust version launcher/rust-toolchain.toml pins."""
    return tomllib.loads((workspace / "rust-toolchain.toml").read_text(encoding="utf-8"))["toolchain"]["channel"]


def toolchain_name(workspace: Path = WORKSPACE) -> str:
    return f"{channel(workspace)}-{HOST.get(os.name, HOST['posix'])}"


def no_toolchain(workspace: Path = WORKSPACE) -> str:
    name = toolchain_name(workspace)
    return (f"no Rust toolchain {name} found (the launcher, launcher/rust-toolchain.toml): install rustup "
            f"(https://rustup.rs), then `rustup toolchain install {name} --profile minimal --component clippy "
            f"--component rustfmt`, or set {CARGO_ENV} to that toolchain's cargo")


def not_fetched(cargo: Path) -> str:
    return (f"the launcher's crates (launcher/Cargo.lock) are not on this PC yet: run once with network, in launcher/: "
            f"\"{cargo}\" fetch --locked")


def find_cargo(env: dict[str, str] | None = None, workspace: Path = WORKSPACE) -> Path | None:
    """The pinned toolchain's cargo: $MTF_CARGO when set (None when it is not a file), else rustup's toolchain folder
    for the channel (RUSTUP_HOME, else ~/.rustup)."""
    env = os.environ if env is None else env
    if env.get(CARGO_ENV):
        p = Path(env[CARGO_ENV])
        return p if p.is_file() else None
    home = Path(env["RUSTUP_HOME"]) if env.get("RUSTUP_HOME") else Path.home() / ".rustup"
    exe = "cargo.exe" if os.name == "nt" else "cargo"
    p = home / "toolchains" / toolchain_name(workspace) / "bin" / exe
    return p if p.is_file() else None


# doc: docs/dev/reference/build.md#no-paths-of-the-builder
def remap_flags(env: dict[str, str]) -> list[str]:
    """rustc's flags that keep this PC's folders (the user's name in them) out of the programs: panics carry the source
    path of each crate, under cargo's home. The last prefix that matches wins."""
    crates = Path(env.get("CARGO_HOME") or Path.home() / ".cargo")
    return [f"--remap-path-prefix={place}={name}" for place, name in ((Path.home(), "~"), (crates, "cargo"),
                                                                      (ROOT, "."))]


def cargo_env(cargo: Path, extra: dict[str, str] | None = None, clang: str | None = None) -> dict[str, str]:
    """The environment of a cargo call: the toolchain's bin folder first on PATH (its rustc, rustfmt, clippy and, on
    windows-gnu, its own linker), plus extra and rustc's flags. Flags already in the environment replace ours whole (as
    cargo's own rule has it); the release packager then refuses a program with this PC's paths in it."""
    env = {**os.environ, **(extra or {})}
    env["PATH"] = str(cargo.parent) + os.pathsep + env.get("PATH", "")
    if any(k in ("CARGO_ENCODED_RUSTFLAGS", "RUSTFLAGS") or k.startswith("CARGO_TARGET_") and k.endswith("_RUSTFLAGS")
           for k in env):  # fmt: skip
        return env
    flags = remap_flags(env)
    # windows-link uses raw DLL imports. Rust's GNU host needs the import tool's absolute path
    # even with the LLVM bin directory on PATH. Encoded flags preserve spaces in that path.
    if os.name == "nt" and clang:
        dlltool = Path(clang).with_name("llvm-dlltool.exe")
        if dlltool.is_file():
            flags += ["-Clinker=rust-lld", "-Clinker-flavor=ld.lld", f"-Cdlltool={dlltool}"]
    env["CARGO_ENCODED_RUSTFLAGS"] = "\x1f".join(flags)
    return env


def windres_beside(clang: str | None) -> Path | None:
    """The resource compiler beside clang (llvm-mingw's), as the game's icon uses it (build.py icon_resource)."""
    if not clang:
        return None
    tools = Path(clang).parent
    return next((tools / n for n in WINDRES_NAMES if (tools / n).is_file()), None)


def build_command() -> list[str]:
    return ["build", "--release", "--locked", "--offline", "--bin", PROGRAM, "--bin", SETUP_PROGRAM]


def built_program(name: str = PROGRAM) -> Path:
    return TARGET_DIR / "release" / (name + (".exe" if os.name == "nt" else ""))


def install(built: Path, to: Path) -> bool:
    """Replace the installed launcher atomically when its contents change."""
    if (to.is_file() and to.stat().st_size == built.stat().st_size
            and (os.name != "posix" or not (built.stat().st_mode & ~to.stat().st_mode & 0o100))
            and to.read_bytes() == built.read_bytes()):
        return False
    to.parent.mkdir(parents=True, exist_ok=True)
    # Stage on the same volume for atomic replacement. A private temporary directory can deny
    # the restricted Windows build token access to its own contents.
    with tempfile.NamedTemporaryFile(dir=to.parent, prefix=f".{to.name}-", delete=False) as f:
        staged = Path(f.name)
    try:
        shutil.copy2(built, staged)
        staged.replace(to)
    finally:
        staged.unlink(missing_ok=True)
    return True


def build(clang: str | None, brand_dir: Path | None, out: Path | None = None) -> Path:
    """Builds the launcher (release: small, see launcher/Cargo.toml) and copies it to build/MTF Recomp.exe. Without a
    windres or a brand folder it is built without icon, manifest and version, and says so. Raises LauncherError."""
    cargo = find_cargo()
    if not cargo:
        raise LauncherError(no_toolchain())
    windres = windres_beside(clang)
    extra = {}
    if windres and brand_dir:
        extra = {"MTF_WINDRES": str(windres), "MTF_BRAND_DIR": str(brand_dir)}
    else:
        print("build: launcher: no llvm-windres beside clang or no build/brand: MTF Recomp.exe has no icon, manifest "
              "or version", flush=True)  # fmt: skip
    r = subprocess.run([str(cargo), *build_command()], cwd=WORKSPACE, env=cargo_env(cargo, extra, clang),
                       capture_output=True, text=True, encoding="utf-8", errors="replace", check=False)  # fmt: skip
    if r.returncode:
        if any(m in r.stderr for m in OFFLINE_MARKS):
            raise LauncherError(not_fetched(cargo))
        raise LauncherError(f"cargo build failed:\n{r.stderr[-4000:]}")
    to = out or ROOT / "build" / OUT_NAME
    try:
        install(built_program(), to)
        setup = to.with_name(SETUP_NAME)
        install(built_program(SETUP_PROGRAM), setup)
    except OSError as e:
        raise LauncherError(
            f"could not install the programs in {to.parent}: {e}. Close them and check disk space and permissions."
        ) from e
    print(f"build: launcher: {to.relative_to(ROOT).as_posix() if to.is_relative_to(ROOT) else to} "
          f"({to.stat().st_size // 1024} KiB)", flush=True)  # fmt: skip
    print(f"build: setup: {setup.name} ({setup.stat().st_size // 1024} KiB)", flush=True)
    return to


def checks(clang: str | None = None) -> list[tuple[str, list[str], dict[str, str]]]:
    """tools/gate.py's Rust step: (label, command, environment) per check. Raises LauncherError
    without the toolchain."""
    cargo = find_cargo()
    if not cargo:
        raise LauncherError(no_toolchain())
    env = cargo_env(cargo, clang=clang)
    env.setdefault("MTF_SETUP_TEST_PYTHON", sys.executable)
    return [(f"launcher {name}", [str(cargo), *args], env) for name, args in CHECKS]
