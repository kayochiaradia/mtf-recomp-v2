"""Where a preparation reads and writes: the installed layout of ARCHITECTURE.md section 11, as paths.

Why: every step and the runner name the same folders; one class owns them, so the layout changes in one place and
docs/dev/reference/install-folders.md and setup-steps.md describe what this file says. The data folder follows the
runtime's rule (runtime/core/base/folders.c). An explicit data directory wins over discovery of a ready installation.
doc: docs/dev/reference/setup-steps.md#where-things-go

Usage: lay = Layout(install, data, target); lay.game, lay.pack, lay.program ...
"""

from __future__ import annotations

import os
from dataclasses import dataclass
from pathlib import Path

MARKER = "mtf-recomp-install.txt"   # runtime/core/base/folders.h FOLDERS_MARKER (tests/test_setup_units.py checks)
DATA_ENV = "RECOMPLAUNCHER_DATA"
STEM = "mtf-recomp"


def default_data(install: Path, env: dict[str, str] | None = None) -> Path:
    """Match folders_decide and Setup --status, including a double-click after headless preparation."""
    value = (env if env is not None else os.environ).get(DATA_ENV, "")
    if value:
        return Path(value)
    # A finished preparation first, then one that was started: a repair removes ready.json before it rewrites the game,
    # and its saves and settings must not seem lost while the repair is not finished.
    for made in ("game/ready.json", "game/setup-state.json"):
        for folder in (install, install / "recompdata"):
            if (folder / made).is_file():
                return folder
    return install


def this_target() -> str:
    return "windows" if os.name == "nt" else "linux"


# doc: docs/dev/reference/setup-steps.md#where-things-go
@dataclass(frozen=True)
class Layout:
    install: Path
    data: Path
    target: str = this_target()

    # --- beside the program (read-only for the game; the runner writes the program itself) -------------------------
    def program_named(self, suffix: str = "") -> Path:
        return self.install / (STEM + suffix + (".exe" if self.target == "windows" else ""))

    @property
    def program(self) -> Path:
        """The game's program, put in place by the last step."""
        return self.program_named()

    @property
    def capture_program(self) -> Path:
        """The program without the NRO: it boots once to capture the NRO and runs the NVN probe; removed at the end."""
        return self.program_named("-capture")

    @property
    def new_program(self) -> Path:
        """The program with the NRO, linked under this name and renamed over `program` by the last step."""
        return self.program_named("-new")

    @property
    def marker(self) -> Path:
        return self.install / MARKER

    # --- the data folder ---------------------------------------------------------------------------------------------
    @property
    def game(self) -> Path:
        return self.data / "game"

    @property
    def logs(self) -> Path:
        return self.data / "logs"

    @property
    def state(self) -> Path:
        return self.game / "setup-state.json"

    @property
    def ready(self) -> Path:
        """Written last, atomically, when the game is prepared: the `done` file of the RecompLauncher's manifest."""
        return self.game / "ready.json"

    @property
    def lock(self) -> Path:
        return self.game / "setup.lock"

    @property
    def run_dir(self) -> Path:
        """The runner's hand-over files to its children (contexts, results); removed at the end of a run."""
        return self.game / "setup-run"

    @property
    def exefs(self) -> Path:
        return self.game / "exefs"

    @property
    def romfs(self) -> Path:
        return self.game / "romfs"

    @property
    def nro(self) -> Path:
        return self.game / "nro"

    @property
    def nvn(self) -> Path:
        return self.game / "nvn"

    @property
    def code(self) -> Path:
        """The generated C and its objects: kept while the run needs them, removed once the program is linked."""
        return self.game / "code"

    @property
    def generated(self) -> Path:
        return self.code / "generated"

    @property
    def objects(self) -> Path:
        return self.code / "objects"

    @property
    def shaders(self) -> Path:
        """The runtime's shader folder in an installation (vk-shaders): shaders.pack and cache/, dump/."""
        return self.game / "shaders"

    @property
    def pack(self) -> Path:
        return self.shaders / "shaders.pack"

    @property
    def graphics_cache(self) -> Path:
        """The installed vk-cache-dir, also when the installation and data folders differ."""
        return self.shaders / "cache"

    @property
    def shader_work(self) -> Path:
        """The extracted shaders and their loose translations: removed once the pack is in place."""
        return self.shaders / "work"

    @property
    def static_shaders(self) -> Path:
        return self.shader_work / "static"

    @property
    def translations(self) -> Path:
        return self.shader_work / "out"

    def child_env(self, base: dict[str, str] | None = None) -> dict[str, str]:
        """Make the child use this layout even during a repair with a second ready copy under recompdata."""
        env = dict(base if base is not None else os.environ)
        if self.data.resolve() == self.install.resolve() and default_data(self.install, {}) == self.install:
            env.pop(DATA_ENV, None)
        else:
            env[DATA_ENV] = str(self.data)
        return env


# The longest path a preparation writes, relative to the data folder (a translation's temporary file): the path
# check of the environment step adds it to the data folder's length.
LONGEST = "game/shaders/work/out/" + "0" * 64 + ".json.tmp"
WINDOWS_PATH_LIMIT = 259   # MAX_PATH less its end: clang and lld use the classic limit
