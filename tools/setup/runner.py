"""The step runner: prepares the game in an installation from the player's copy, step by step, each step skipped
when its key and outputs are current, resumable after any interruption, reporting through one event stream.

Why: a player's PC has no checkout; the installer (the setup program of installer stage I5, and the RecompLauncher's
`prepare` step) runs this with the Python the installation brings. It plans (tools/setup/plan.py), runs each step in
a process of its own (tools/setup/child.py) whose whole tree it can stop, keeps the state file current after every
step, and turns everything into events (tools/setup/events.py) that a front end words.
doc: docs/dev/reference/setup-steps.md

Usage: python tools/setup/run.py --install FOLDER [--data FOLDER] [--game COPY] [--output text|json|recomplauncher]
         [--force STEP]... [--from STEP] [--status] [--cancel-file PATH] [--jobs N] [--clang PATH] [--kit FOLDER]
         [--vendor fsr,dlss,xess|none] [--accept-licenses amd,nvidia,intel] [--remove-vendor] [--echo] [--steps FILE]
  --install      the installation (its mtf-recomp-install.txt marks it; tools/setup/dev_install.py makes one)
  --data         where everything is written (default: RECOMPLAUNCHER_DATA, else the installation: install-folders.md)
  --game         the player's copy: a .nup or a dump folder (default: the copy the last preparation used)
  --output       text (default), json (one event per line: setup-events.md), recomplauncher (its `prepare` lines)
  --force STEP   run STEP again whatever its key, and what reads its outputs; --from STEP: it and every later step
  --status       plan only: exit 0 when everything is current, 120 when a step would run
  --cancel-file  stop (exit 124) as soon as this file exists; the next run resumes
  --echo         also copy the tools' output (the log) to standard error
  --steps FILE   the steps of another file (the tests' made-up steps) instead of tools/setup/registry.py
Exit codes: 0 prepared or current, 120 not prepared (--status), 121 failed, 122 the copy refused, 123 in use,
124 cancelled, 125 bad options (docs/dev/reference/setup-events.md#exit-codes).
"""

from __future__ import annotations

import argparse
import json
import os
import queue
import shutil
import signal
import subprocess
import sys
import threading
import time
import traceback
from collections import deque
from datetime import datetime, timezone
from pathlib import Path

from tools.setup import frontends, host, plan, registry, state, toolbox, workers
from tools.setup.codes import (
    EXIT_CANCELLED,
    EXIT_FAILED,
    EXIT_NEEDED,
    EXIT_OK,
    EXIT_USAGE,
    EXIT_WRONG_INPUT,
    SetupError,
)
from tools.setup.events import Emitter
from tools.setup.layout import MARKER, Layout, default_data, this_target
from tools.setup.step import Context, Step
from tools.setup.steps.check import folder_files
from tools.setup.toolbox import CODE_ROOT

PROGRESS_EVERY = 0.2   # seconds between two progress events of a step (the last one always goes)
POLL = 0.2


class Cancelled(Exception):
    def __init__(self, by: str):
        super().__init__(by)
        self.by = by


class _Parser(argparse.ArgumentParser):
    def error(self, message: str):   # argparse would exit 2, a code of the runtime's table
        raise SetupError("bad-option", f"{self.prog}: {message}", option=message)


def _positive(text: str) -> int:
    n = int(text)
    if n < 1:
        raise ValueError(text)
    return n


def parse(argv: list[str] | None) -> argparse.Namespace:
    ap = _Parser(prog="tools/setup/run.py", description=__doc__.split("\n\n")[0])
    ap.add_argument("--install", required=True)
    ap.add_argument("--data")
    ap.add_argument("--game")
    ap.add_argument("--output", choices=("text", "json", "recomplauncher"), default="text")
    ap.add_argument("--force", action="append", default=[], metavar="STEP")
    ap.add_argument("--from", dest="start", metavar="STEP")
    ap.add_argument("--preview", choices=("welcome", "copy", "location"))
    ap.add_argument("--status", action="store_true")
    ap.add_argument("--cancel-file")
    ap.add_argument("--jobs", type=_positive)
    ap.add_argument("--clang")
    ap.add_argument("--kit")
    ap.add_argument("--echo", action="store_true")
    ap.add_argument("--steps")
    ap.add_argument("--vendor", action="append", metavar="fsr,dlss,xess|none", default=[],
                    help="engines to install after preparation (default: none)")
    ap.add_argument("--accept-licenses", action="append", metavar="amd,nvidia,intel", default=[],
                    help="vendor licences explicitly accepted for this pin")
    ap.add_argument("--remove-vendor", action="store_true", help="remove verified setup-owned vendor files")
    args = ap.parse_args(argv)
    engines = {item for group in args.vendor for item in group.split(",")}
    licenses = {item for group in args.accept_licenses for item in group.split(",")}
    from tools.setup.vendor_manifest import ENGINES

    if engines - {*ENGINES, "none"} or ("none" in engines and len(engines) > 1):
        ap.error("--vendor takes fsr, dlss, xess (comma-separated) or none")
    if licenses - set(ENGINES.values()):
        ap.error("--accept-licenses takes amd, nvidia, intel (comma-separated)")
    args.vendor = sorted(engines - {"none"})
    args.accept_licenses = sorted(licenses)
    if args.vendor and args.remove_vendor:
        ap.error("--remove-vendor requires --vendor none")
    return args


def output_of(argv: list[str]) -> str:
    """The --output asked for, read leniently (the options may be wrong: the error still goes to that front end)."""
    for i, a in enumerate(argv):
        if a.startswith("--output="):
            value = a.split("=", 1)[1]
        else:
            value = argv[i + 1] if a == "--output" and i + 1 < len(argv) else ""
        if value in ("text", "json", "recomplauncher"):
            return value
    return "text"


def absolute(p: str | Path) -> Path:
    return Path(os.path.abspath(p))


def free_space(folder: Path) -> int:
    p = folder
    while not p.exists() and p.parent != p:
        p = p.parent
    return shutil.disk_usage(p).free


def process_cpus() -> int:
    return (getattr(os, "process_cpu_count", None) or os.cpu_count)() or 4


class Runner:
    def __init__(self, args: argparse.Namespace, em: Emitter):
        self.args = args
        self.em = em
        self.cancel_by = ""
        self.log = None
        self.echo = args.echo
        self.total_weight = 1.0
        self.done_weight = 0.0

    # --- cancellation ------------------------------------------------------------------------------------------------
    def on_signal(self, signum, frame) -> None:
        self.cancel_by = f"signal {signal.Signals(signum).name}"

    def check_cancel(self) -> None:
        if not self.cancel_by and self.args.cancel_file and Path(self.args.cancel_file).exists():
            self.cancel_by = "the cancel file"
        if self.cancel_by:
            raise Cancelled(self.cancel_by)

    # --- the log -----------------------------------------------------------------------------------------------------
    def write_log(self, text: str) -> None:
        if self.log:
            self.log.write(text)
            self.log.flush()
        if self.echo:
            sys.stderr.write(text)
            sys.stderr.flush()

    # --- the run -----------------------------------------------------------------------------------------------------
    def layout(self) -> Layout:
        a = self.args
        install = absolute(a.install)
        if not install.is_dir():
            raise SetupError("bad-option", f"{install} is not a folder", folder=str(install))
        if not (install / MARKER).is_file():
            raise SetupError("bad-option", f"{install} is not an installation: it has no {MARKER} (a checkout's "
                             "tools/setup/dev_install.py assembles one)", folder=str(install))  # fmt: skip
        return Layout(install, absolute(a.data) if a.data else absolute(default_data(install)), this_target())

    def copy(self, lay: Layout, recorded: dict) -> dict:
        """The player's copy: the one given, else the one the last preparation used (the game reads it in place)."""
        if self.args.game:
            p = absolute(self.args.game)
            if not p.exists():
                raise SetupError("copy-not-found", f"{p} does not exist", path=str(p), reason="missing")
        elif recorded.get("path"):
            p = Path(recorded["path"])
            if not p.exists():
                raise SetupError("copy-moved", f"the copy the game was prepared from is no longer at {p}",
                                 path=str(p), reason="missing")  # fmt: skip
        else:
            raise SetupError("copy-not-found", "no copy of the game was given (--game) and none was prepared before",
                             reason="not-given")  # fmt: skip
        st = p.stat()
        found = {"path": str(p), "kind": "folder" if p.is_dir() else "file", "size": st.st_size,
                 "mtime_ns": st.st_mtime_ns}  # fmt: skip
        if found["kind"] == "folder" and (files := folder_files(p)):
            found["files"] = files
        # a preparation from before the files' digest was kept has none to compare
        if recorded.get("path") == found["path"] and any(
                k in recorded and recorded[k] != found.get(k) for k in ("size", "mtime_ns", "files")):  # fmt: skip
            self.em.warning("copy-changed", "runner", f"{p} changed since the game was prepared from it: preparing "
                            "again from it", {"path": str(p)})  # fmt: skip
        return found

    def run(self) -> int:
        t0 = time.monotonic()
        if self.args.preview:
            return self.preview(t0)
        lay = self.layout()
        stamp = datetime.now().strftime("%Y%m%d-%H%M%S")
        log_path = lay.logs / f"setup-{stamp}.log"
        try:
            lay.logs.mkdir(parents=True, exist_ok=True)
            self.log = open(log_path, "a", encoding="utf-8", newline="\n")  # noqa: SIM115 - open for the whole run
        except OSError as e:
            raise SetupError("folder-not-writable", f"the data folder {lay.data} cannot be written: {e}",
                             folder=str(lay.data)) from None  # fmt: skip
        self.em.log = str(log_path)
        self.em.emit("start", install=str(lay.install), data=str(lay.data), log=str(log_path), target=lay.target,
                     python=sys.version.split()[0], code=str(CODE_ROOT), pid=os.getpid())  # fmt: skip
        self.write_log(f"setup: {datetime.now(timezone.utc).isoformat()} install {lay.install} data {lay.data}\n")
        lock = host.Lock(lay.lock)
        if not lock.held:
            raise SetupError("in-use", "another preparation of this installation is running", what="preparation",
                             path=str(lay.lock))  # fmt: skip
        try:
            return self.run_locked(lay, t0)
        finally:
            lock.release()

    # doc: docs/dev/reference/setup-events.md#window-previews
    def preview(self, t0: float) -> int:
        from tools.setup import vendor_manifest
        from tools.setup.steps import check, environment, vendor

        a = self.args
        install = absolute(a.install)
        lay = Layout(install, absolute(a.data or default_data(install)), this_target())
        if a.preview == "location":
            environment.check_folders(lay)
            return self.run_locked(lay, t0)
        if a.preview == "copy":
            saved, _ = state.load(lay.state)
            path = self.copy(lay, saved.get("copy", {}))["path"]
            check.check_path(path)
            self.em.emit("copy", path=path)
        else:
            fresh = [plan.Planned(s, "", True, "") for s in registry.load(a.steps) if not s.optional]
            rows = [{"id": p.step.id, "title": p.step.title, "weight": p.step.weight, "run": True} for p in fresh]
            self.em.emit("plan", steps=rows, weight=sum(p.step.weight for p in fresh))
            self.em.emit("space", needed=plan.needed_space(fresh), free=free_space(lay.data), folder=str(lay.data))
            _, engines = vendor_manifest.read(lay.target)
            for row in engines.values():
                self.em.warning("vendor-license", "vendor", row["license"], vendor.question(row))
        self.em.emit("done", result="preview", exit=0, seconds=round(time.monotonic() - t0, 1))
        return 0

    def run_locked(self, lay: Layout, t0: float) -> int:
        a = self.args
        st, reset = state.load(lay.state)
        if reset:
            self.em.warning("state-reset", "runner", reset, {"path": str(lay.state)})
        steps = registry.load(a.steps)
        ids = [s.id for s in steps]
        for s in (*a.force, *([a.start] if a.start else [])):
            if s not in ids:
                raise SetupError("bad-option", f"no step {s!r}: the steps are {', '.join(ids)}", option=s)
        found = toolbox.find(lay, a.clang, a.kit)
        env: dict[str, str] = {}
        for t in found.values():
            env |= t.env
        cpus = process_cpus()
        jobs = workers.cpu_budget(cpus, a.jobs, host.WINDOWS)
        options = {"cpus": cpus, "jobs": jobs, "steps_module": str(absolute(a.steps)) if a.steps else "",
                   "missing": {n: t.describe() for n, t in found.items() if not t.ok}}  # fmt: skip
        options.update(vendor=a.vendor, accept_licenses=a.accept_licenses, remove_vendor=a.remove_vendor)
        records = {k: v for k, v in st["steps"].items() if k in ids}
        ctx = Context(lay, {n: t.path for n, t in found.items()}, options, {}, records, [], env)
        ctx.copy = self.copy(lay, st.get("copy", {}))
        planned = plan.make(steps, ctx, records, set(a.force), a.start)
        ctx.plan = [p.step.id for p in planned if p.run]
        needed: dict[str, list[str]] = {}
        for p in planned:
            if p.run:
                for t in p.step.tools(ctx):
                    needed.setdefault(t, []).append(p.step.id)
        options["tools_needed"] = needed
        self.total_weight = sum(p.step.weight for p in planned if p.run) or 1.0
        self.em.emit("plan", steps=[{"id": p.step.id, "title": p.step.title, "weight": p.step.weight, "run": p.run,
                                     "why": p.why} for p in planned], weight=round(self.total_weight, 1))  # fmt: skip
        if a.preview == "location":
            required, free = plan.needed_space(planned), free_space(lay.data)
            self.em.emit("space", needed=required, free=free, folder=str(lay.data))
            if free < required:
                raise SetupError("disk-space", "insufficient space", needed=required, free=free, folder=str(lay.data))
            self.em.emit("done", result="preview", exit=0, seconds=round(time.monotonic() - t0, 1))
            return 0
        if a.status:
            needed = bool(ctx.plan)
            self.em.emit("done", result="needed" if needed else "current", exit=EXIT_NEEDED if needed else EXIT_OK,
                         seconds=round(time.monotonic() - t0, 1))  # fmt: skip
            return EXIT_NEEDED if needed else EXIT_OK
        if not ctx.plan:
            self.em.emit("done", result="current", exit=EXIT_OK, seconds=round(time.monotonic() - t0, 1))
            return EXIT_OK
        for prog in (lay.program, lay.capture_program, lay.new_program):
            if host.program_in_use(prog):
                raise SetupError("in-use", f"{prog} is running (the game is open): close it first", what="game",
                                 path=str(prog))  # fmt: skip
        needed, free = plan.needed_space(planned), free_space(lay.data)
        self.em.emit("space", needed=needed, free=free, folder=str(lay.data))
        if free < needed:
            raise SetupError("disk-space", f"the drive of {lay.data} has {free / 2**30:.1f} GiB free, the steps to "
                             f"run need {needed / 2**30:.1f} GiB", needed=needed, free=free,
                             folder=str(lay.data))  # fmt: skip
        for p in planned:
            self.check_cancel()
            if not p.run:
                self.em.emit("step", step=p.step.id, state="skip", why=p.why)
                continue
            started = time.monotonic()
            try:
                self.run_step(p, ctx, st, lay)
            except (SetupError, OSError) as exc:
                if not p.step.optional:
                    raise
                self.em.warning("vendor-step", p.step.id, f"optional setup stopped: {exc}")
                self.done_weight += p.step.weight
                self.em.progress(p.step.id, 1.0, self.overall(0, 0), p.step.title)
                self.em.emit("step", step=p.step.id, state="done", seconds=round(time.monotonic() - started, 2))
        shutil.rmtree(lay.run_dir, ignore_errors=True)
        self.em.emit("done", result="prepared", exit=EXIT_OK, seconds=round(time.monotonic() - t0, 1))
        return EXIT_OK

    def overall(self, weight: float, fraction: float) -> float:
        return (self.done_weight + weight * fraction) / self.total_weight

    # doc: docs/dev/reference/setup-steps.md#how-a-step-runs
    def run_step(self, p: plan.Planned, ctx: Context, st: dict, lay: Layout) -> None:
        """Runs a step in its own process, saves its record, then runs its cleanup (if it has one) the same way."""
        s: Step = p.step
        t0 = time.monotonic()
        self.em.emit("step", step=s.id, state="start", why=p.why)
        self.em.progress(s.id, 0.0, self.overall(s.weight, 0.0), s.title)
        self.write_log(f"\n=== step {s.id}: {s.title} ({p.why}) at {datetime.now().isoformat(timespec='seconds')}\n")
        if s.live and lay.ready.is_file():   # the game is no longer known whole until the last step writes it again
            lay.ready.unlink()
            self.write_log(f"setup: {lay.ready} removed: {s.id} rewrites files the game reads\n")
        # Optional downloads keep ownership and consent through an interrupted run.
        if not s.optional and st["steps"].pop(s.id, None) is not None:
            ctx.records.pop(s.id, None)
            state.save(lay.state, st)
        result, peak = self.child(s, ctx, lay, "run")
        seconds = round(time.monotonic() - t0, 2)
        rec = {"key": p.key, "record": result["record"], "seconds": seconds,
               "at": datetime.now(timezone.utc).isoformat(timespec="seconds")}  # fmt: skip
        if peak:
            rec["peak_memory"] = peak   # bytes: the largest process of the step's tree, the whole tree
        ctx.records[s.id] = rec
        st["steps"][s.id] = rec
        if not s.optional and result["record"].get("copy"):
            st["copy"] = result["record"]["copy"]
        state.save(lay.state, st)
        if type(s).cleanup is not Step.cleanup:
            self.write_log(f"=== step {s.id}: cleanup\n")
            self.child(s, ctx, lay, "cleanup")
        self.done_weight += s.weight
        self.em.progress(s.id, 1.0, self.overall(0, 0), s.title)
        self.em.emit("step", step=s.id, state="done", seconds=round(time.monotonic() - t0, 2))
        self.write_log(f"=== step {s.id} done in {time.monotonic() - t0:.1f} s\n")

    def child(self, s: Step, ctx: Context, lay: Layout, mode: str) -> tuple[dict, dict[str, int]]:
        """tools/setup/child.py for one step (mode run or cleanup): its messages become events, its output goes to
        the log, a cancel stops its whole tree. (its result, the largest commit of its tree when the system says)."""
        ctx.step, ctx.mode = s.id, mode
        lay.run_dir.mkdir(parents=True, exist_ok=True)
        ctx_file, result_file = lay.run_dir / f"{s.id}.json", lay.run_dir / f"{s.id}.result.json"
        result_file.unlink(missing_ok=True)
        state.write_atomic(ctx_file, ctx.to_json())
        cmd = [sys.executable, "-X", "utf8", str(CODE_ROOT / "tools" / "setup" / "child.py"), str(ctx_file),
               str(result_file)]  # fmt: skip
        # Each process already has its own CPU slot. NumPy's BLAS pool would multiply it by the core count.
        env = {**os.environ, **ctx.env, "PYTHONIOENCODING": "utf-8", "PYTHONUNBUFFERED": "1",
               "OPENBLAS_NUM_THREADS": "1", "MKL_NUM_THREADS": "1", "OMP_NUM_THREADS": "1"}  # fmt: skip
        proc = host.start(cmd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          cwd=str(CODE_ROOT), env=env)  # fmt: skip
        tail: deque[str] = deque(maxlen=12)
        msgs: queue.Queue = queue.Queue()

        def read_out() -> None:
            for raw in proc.popen.stdout:
                try:
                    msgs.put(json.loads(raw.decode("utf-8", "replace")))
                except ValueError:
                    self.write_log(raw.decode("utf-8", "replace"))
            msgs.put(None)

        def read_err() -> None:
            for raw in proc.popen.stderr:
                line = raw.decode("utf-8", "replace")
                tail.append(line.rstrip())
                self.write_log(line)

        readers = [threading.Thread(target=read_out, daemon=True), threading.Thread(target=read_err, daemon=True)]
        for r in readers:
            r.start()
        shown_at, pending = 0.0, None
        try:
            while True:
                try:
                    m = msgs.get(timeout=POLL)
                except queue.Empty:
                    m = False
                if m is None:
                    break
                if m and m.get("kind") == "warning":
                    self.em.warning(m["code"], s.id, m["text"], m.get("fields"))
                elif m and m.get("kind") == "progress":
                    pending = m
                if pending and (time.monotonic() - shown_at >= PROGRESS_EVERY or pending["fraction"] >= 1):
                    counts = {k: pending[k] for k in ("done", "total", "unit") if k in pending}
                    self.em.progress(s.id, pending["fraction"], self.overall(s.weight, pending["fraction"]),
                                     pending.get("text") or s.title, **counts)  # fmt: skip
                    shown_at, pending = time.monotonic(), None
                self.check_cancel()
                self.em.heartbeat()
            proc.popen.wait()
        except Cancelled:
            proc.kill_tree()
            raise
        finally:
            for r in readers:
                r.join(10)
            peak = proc.peak_memory()
            proc.close()
        try:
            result = json.loads(result_file.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            raise SetupError("step-crashed", f"step {s.id} ({mode}) ended with exit {proc.popen.returncode} and no "
                             "result", exit=proc.popen.returncode, last=list(tail)) from None  # fmt: skip
        if not result["ok"]:
            raise SetupError(result["code"], result["text"], **result.get("fields", {}))
        return result, peak


def main(argv: list[str] | None = None) -> int:
    argv = sys.argv[1:] if argv is None else argv
    for stream in (sys.stdout, sys.stderr):
        stream.reconfigure(encoding="utf-8", errors="replace", newline="\n")
    front = frontends.make(output_of(argv), sys.stdout)
    em = Emitter(front)
    t0 = time.monotonic()
    runner: Runner | None = None
    step = "runner"
    try:
        args = parse(argv)
        runner = Runner(args, em)
        for sig in host.cancel_signals():
            signal.signal(sig, runner.on_signal)
        return runner.run()
    except SetupError as e:
        step = e.fields.pop("step", None) or (em.last_progress or {}).get("step", step)
        em.error(e.code, str(step), e.text, e.fields)
        result = {"in-use": "in-use", "cancelled": "cancelled"}.get(
            e.code, "refused" if e.exit == EXIT_WRONG_INPUT else "failed")
        code = e.exit
    except Cancelled as c:
        step = (em.last_progress or {}).get("step", step)
        em.error("cancelled", str(step), f"stopped by {c.by}", {"by": c.by})
        result, code = "cancelled", EXIT_CANCELLED
    except Exception as e:  # noqa: BLE001 - a bug of the runner itself: reported as an event, never as a traceback
        if runner:
            runner.write_log(traceback.format_exc())
        em.error("step-crashed", "runner", f"the runner failed: {type(e).__name__}: {e}", {"bug": True})
        result, code = "failed", EXIT_FAILED
    em.emit("done", result=result, exit=code, seconds=round(time.monotonic() - t0, 1))
    if code == EXIT_USAGE and output_of(argv) == "text":
        sys.stderr.write("usage: python tools/setup/run.py --install FOLDER [--game COPY] ... (--help)\n")
    return code


if __name__ == "__main__":
    raise SystemExit(main())
