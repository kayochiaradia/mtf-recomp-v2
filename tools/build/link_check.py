"""The link-only mode and the installation's folders, checked without the game: a stand-in game linked from a copy
of a variant's runtime kit alone, in a temporary folder whose path holds a space and a non-ASCII character, then
started in each situation of docs/dev/reference/install-folders.md.

Why: an installation links the game on the player's PC from the kit and nothing else (no runtime source or object),
and its program must find its folders by its marker, with the RecompLauncher's data folder or without. The gate runs
this for each variant (step 7) so a header the kit lacks, a flag the link-only mode drops or a folder rule that
breaks fails there, not on a player's PC.
doc: docs/dev/reference/build.md#the-link-only-mode

Usage: uv run python tools/build/link_check.py [--variant avx2|noavx2] [--kit DIR] [--keep]
  --kit   the kit to copy (default build/lib/<this system>-<variant>-nogame, which the gate's build makes)
  --keep  leave the temporary folder (its path is printed)
Exit 0 when every check holds, 1 when one fails (each says which), 2 when the kit or clang is missing.
"""

from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools" / "build"))
sys.path.insert(0, str(ROOT / "tools" / "cpu"))
import link_game  # noqa: E402
import runtime_kit  # noqa: E402
from toolchain import NO_CLANG, find_clang  # noqa: E402

MARKER = "mtf-recomp-install.txt"   # runtime/core/base/folders.h FOLDERS_MARKER (tests/test_build.py holds them equal)
DATA_ENV = "RECOMPLAUNCHER_DATA"
EXIT_DATA = 5                       # docs/dev/reference/build.md#running: the data folder cannot be written

# A stand-in for the generated C of one game version: one module whose table names one function. Its shape is
# recomp/gen.py's (layout.json, layout.h, patches.h, <module>/manifest.json, <module>/<module>_<n>.c).
STANDIN = {
    "layout.json": json.dumps({"marker": "STANDIN", "modules": [
        {"name": "main", "kind": "nso", "base": "0x7000000000", "size": "0x10000"}]}, indent=1),
    "layout.h": "#pragma once\n#define MOD_MAIN_BASE 0x7000000000ull\n#define MOD_MAIN_SIZE 0x10000ull\n"
                "#define MOD_MAIN_IS_NRO 0\n#define MOD_COUNT 1\n#define MOD_LIST(X) X(main, MAIN)\n",
    "patches.h": "#pragma once\n#define RT_PATCH_COUNT 0\n#define RT_PATCH_SETS(X)\n",
    "main/manifest.json": json.dumps({"module": "main", "kind": "nso"}),
    "main/main_0000.c": '#include "cpu.h"\n#include "simd.h"\n\n'
                        "void f_7000000000(Cpu *c) { c->x[0] = c->x[1] + 1; }\n",
    "main/main_table.c": '#include "cpu.h"\n\nvoid f_7000000000(Cpu *c);\n'
                         "const uint64_t main_fn_addrs[] = {0x7000000000ull};\n"
                         "const GuestFn main_fn_ptrs[] = {f_7000000000};\nconst uint64_t main_fn_count = 1;\n",
}


class Check:
    def __init__(self) -> None:
        self.failed = 0

    def that(self, ok: bool, what: str, detail: str = "") -> None:
        print(f"{'ok' if ok else 'FAILED'}: {what}{'' if ok or not detail else f' ({detail})'}", flush=True)
        self.failed += not ok


def folders(exe: Path, env: dict[str, str], *args: str) -> tuple[int, dict[str, str], str]:
    """Runs exe --folders: (exit code, {name: value}, stderr)."""
    r = subprocess.run([str(exe), "--folders", *args], capture_output=True, text=True, encoding="utf-8",
                       errors="replace", env=env, timeout=60, check=False, cwd=exe.parent)  # fmt: skip
    lines = dict(line.split(" ", 1) for line in r.stdout.splitlines() if " " in line)
    return r.returncode, lines, r.stderr.strip()


def at(f: dict[str, str], **want: Path) -> bool:
    """Every named folder of --folders' output is the wanted one (keys with _ for -)."""
    got = {k.replace("_", "-"): p for k, p in want.items()}
    return all(k in f and Path(f[k]).resolve() == p.resolve() for k, p in got.items())


def check_situations(c: Check, exe: Path, tmp: Path) -> None:
    inst = exe.parent
    env = {k: v for k, v in os.environ.items() if k != DATA_ENV and not k.startswith("MTF_")}
    code, f, err = folders(exe, env)
    c.that(code == 0 and f.get("situation") == "none", "no marker and no checkout: situation none", f"{code} {f} {err}")
    c.that(f.get("gpu") == "null" and f.get("vk-translate") == "1",
           "  and the checkout's defaults (gpu null, vk-translate 1)", str(f))  # fmt: skip
    (inst / MARKER).write_text("an installation of mtf-recomp\n", encoding="utf-8")
    code, f, err = folders(exe, env)
    c.that(code == 0 and f.get("situation") == "installed" and at(f, data=inst),
           "the marker: situation installed, written under the installation", f"{code} {f} {err}")  # fmt: skip
    c.that(at(f, save_dir=inst / "save", log_dir=inst / "logs", game_dir=inst / "game",
              settings=inst / "config" / "settings.toml", vk_shaders=inst / "game" / "shaders"),
           "  save, logs, game, shaders and settings under it", str(f))  # fmt: skip
    c.that(at(f, font_dir=inst / "fonts", vk_pipeline_states=inst / "pipeline-states.txt"),
           "  fonts and the pipeline list beside the program", str(f))  # fmt: skip
    c.that(f.get("gpu") == "vulkan" and f.get("vk-translate") == "0", "  Vulkan, and no shader translator", str(f))
    data = tmp / "recompdata é"
    code, f, err = folders(exe, {**env, DATA_ENV: str(data)})
    c.that(code == 0 and f.get("situation") == "installed, RecompLauncher's data" and at(f, data=data),
           f"{DATA_ENV}: written under it", f"{code} {f} {err}")  # fmt: skip
    c.that(at(f, save_dir=data / "save", settings=data / "config" / "settings.toml", font_dir=inst / "fonts"),
           "  save and settings there, fonts beside the program", str(f))  # fmt: skip
    mine, logs = tmp / "my saves", tmp / "my logs"
    code, f, err = folders(exe, {**env, "MTF_LOG_DIR": str(logs)}, "--save-dir", str(mine), "--gpu", "null")
    c.that(code == 0 and at(f, save_dir=mine, log_dir=logs, config_dir=inst / "config") and f.get("gpu") == "null",
           "the command line and the environment win over the installation's defaults", str(f))  # fmt: skip
    blocker = tmp / "a file"
    blocker.write_text("not a folder\n", encoding="utf-8")
    code, f, err = folders(exe, {**env, DATA_ENV: str(blocker / "data")})
    c.that(code == EXIT_DATA and str(blocker / "data") in err and DATA_ENV in err,
           f"a data folder that cannot be made: exit {EXIT_DATA}, naming the folder and what to do",
           f"exit {code}: {err}")  # fmt: skip


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--variant", choices=("avx2", "noavx2"), default="avx2")
    ap.add_argument("--kit", type=Path)
    ap.add_argument("--keep", action="store_true")
    args = ap.parse_args(argv)
    target = "windows" if os.name == "nt" else "linux"
    kit_dir = args.kit or ROOT / "build" / "lib" / f"{target}-{args.variant}-nogame"
    if not (kit_dir / runtime_kit.KIT_FILE).is_file():
        print(f"error: no runtime kit in {kit_dir}: build it with uv run python tools/build/build.py --variant "
              f"{args.variant} --no-game")  # fmt: skip
        return 2
    clang = find_clang()
    if not clang:
        print(f"error: {NO_CLANG}")
        return 2
    tmp = Path(tempfile.mkdtemp(prefix="mtf link check "))
    try:
        kit = tmp / "kit é"
        shutil.copytree(kit_dir, kit)   # the kit alone: the link below sees no file of the checkout's runtime
        gen = tmp / "generated" / "standin"
        for rel, text in STANDIN.items():
            (gen / rel).parent.mkdir(parents=True, exist_ok=True)
            (gen / rel).write_text(text, encoding="utf-8")
        exe = tmp / "install é b" / runtime_kit.load(kit).program
        print(f"link check: {kit_dir} copied to {kit}", flush=True)
        r = link_game.main(["--kit", str(kit), "--generated", str(gen), "--out", str(exe), "--work",
                            str(tmp / "work"), "--clang", clang])  # fmt: skip
        if r:
            print(f"link check: FAILED (the link-only mode exited {r})")
            return 1
        c = Check()
        deps = [d.read_text(encoding="utf-8", errors="replace") for d in (tmp / "work").rglob("*.d")]
        c.that(not any(str(ROOT / "runtime") in d or (ROOT / "runtime").as_posix() in d for d in deps),
               "the link read no file of the checkout's runtime")  # fmt: skip
        check_situations(c, exe, tmp)
        print(f"link check {args.variant}: {'every check ok' if not c.failed else f'{c.failed} FAILED'}", flush=True)
        return 1 if c.failed else 0
    except runtime_kit.KitError as e:
        print(f"error: {e}")
        return 2
    finally:
        if args.keep:
            print(f"link check: kept {tmp}")
        else:
            shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
