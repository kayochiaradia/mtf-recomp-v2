"""The step runner (tools/setup/run.py) end to end, without the game: made-up steps (tests/_setup_fake.py) run as a
real preparation is run (a process per step), in folders whose paths hold spaces and non-ASCII characters.

What is held: the event stream (schema, order, overall progress that never goes back, heartbeats), skipping what
is current, a failure then a resume, a cancel (cancel file and signal) then a resume with the step's whole process
tree stopped, the wrong-input mapping, the RecompLauncher's line format, the state file, --force/--from/--status,
the lock and bad options. docs/dev/reference/setup-steps.md#how-to-test-it
"""

from __future__ import annotations

import json
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RUN = ROOT / "tools" / "setup" / "run.py"
FAKE = ROOT / "tests" / "_setup_fake.py"
sys.path.insert(0, str(ROOT))

from tools.setup import host  # noqa: E402
from tools.setup.layout import MARKER  # noqa: E402

LINE = re.compile(r"progress (0\.\d{3}|1\.000|1) \S.*")


def alive(pid: int) -> bool:
    if os.name == "nt":
        import ctypes

        k32 = ctypes.WinDLL("kernel32")
        k32.OpenProcess.restype = ctypes.c_void_p
        h = k32.OpenProcess(0x1000, False, pid)   # PROCESS_QUERY_LIMITED_INFORMATION
        if not h:
            return False
        code = ctypes.c_ulong()
        k32.GetExitCodeProcess(ctypes.c_void_p(h), ctypes.byref(code))
        k32.CloseHandle(ctypes.c_void_p(h))
        return code.value == 259   # STILL_ACTIVE
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    # a zombie (ended, not yet reaped by its parent) counts as gone
    try:
        return Path(f"/proc/{pid}/stat").read_text().split(") ")[1][0] != "Z"
    except OSError:
        return True


class Fixture:
    """An installation, a data folder elsewhere and a copy, all under names with spaces and accents."""

    def __init__(self):
        self.root = Path(tempfile.mkdtemp(prefix="mtf setup é ü "))
        self.install = self.root / "instalação com espaço"
        self.data = self.root / "dados ü ñ"
        self.install.mkdir()
        (self.install / MARKER).write_text("test installation\n", encoding="utf-8")
        self.copy = self.root / "cópia do jogo é.nup"
        self.copy.write_bytes(b"not a real copy")
        self.ctl = self.data / "control"
        self.ctl.mkdir(parents=True)

    def args(self, *extra: str, output: str = "json") -> list[str]:
        return [sys.executable, str(RUN), "--install", str(self.install), "--data", str(self.data), "--steps",
                str(FAKE), "--output", output, *extra]  # fmt: skip

    def env(self, **extra: str) -> dict[str, str]:
        e = {**os.environ, "PYTHONIOENCODING": "utf-8", **extra}
        e.pop("RECOMPLAUNCHER_DATA", None)
        return e

    def run(self, *extra: str, output: str = "json", env: dict | None = None) -> tuple[int, list, str]:
        r = subprocess.run(self.args(*extra, output=output), capture_output=True, timeout=180, env=env or self.env())
        out = r.stdout.decode("utf-8")
        lines = out.splitlines()
        return r.returncode, ([json.loads(x) for x in lines] if output == "json" else lines), r.stderr.decode()

    def control(self, name: str, text: str = "") -> Path:
        p = self.ctl / name
        p.write_text(text, encoding="utf-8")
        return p

    def runs(self) -> list[str]:
        p = self.ctl / "runs.txt"
        return p.read_text(encoding="utf-8").split() if p.is_file() else []

    def close(self) -> None:
        shutil.rmtree(self.root, ignore_errors=True)


def of(events: list[dict], kind: str, **match) -> list[dict]:
    return [e for e in events if e["type"] == kind and all(e.get(k) == v for k, v in match.items())]


class TreeTest(unittest.TestCase):
    SPAWN = ("import os, subprocess, sys, time\n"
             "c = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(300)'])\n"
             "print(os.getpid(), c.pid, flush=True)\n"
             "time.sleep(300)\n")  # fmt: skip

    def test_stopping_a_tree_stops_every_process_started_in_it(self):
        """The child starts its own child at once (as a venv's python.exe launcher does): both end with the tree."""
        proc = host.start([sys.executable, "-c", self.SPAWN], stdout=subprocess.PIPE)
        try:
            pids = [int(x) for x in proc.popen.stdout.readline().split()]
            self.assertTrue(all(alive(p) for p in pids))
            proc.kill_tree()
            deadline = time.monotonic() + 15
            while any(alive(p) for p in pids) and time.monotonic() < deadline:
                time.sleep(0.2)
            self.assertFalse([p for p in pids if alive(p)], "a process of the tree outlived kill_tree")
        finally:
            proc.close()
            proc.popen.stdout.close()
            proc.popen.wait(timeout=15)


class RunnerTest(unittest.TestCase):
    def test_window_previews_run_no_steps_or_downloads(self):
        (self.f.install / MARKER).unlink()
        code, events, _ = self.f.run("--preview", "welcome")
        self.assertEqual(code, 0)
        self.assertGreater(of(events, "plan")[0]["weight"], 0)
        questions = of(events, "warning", code="vendor-license")
        self.assertTrue(questions)
        for event in questions:
            fields = event["fields"]
            self.assertEqual(fields["total_bytes"], sum(f["bytes"] for f in fields["files"]))
        code, events, _ = self.f.run("--preview", "location", "--game", str(self.f.copy))
        self.assertEqual((code, events[-1]["result"]), (0, "preview"))
        self.assertTrue(of(events, "space"))
        encrypted = self.f.root / "copy.xci"
        encrypted.touch()
        code, events, _ = self.f.run("--preview", "copy", "--game", str(encrypted))
        self.assertEqual((code, of(events, "error")[0]["code"]), (122, "copy-encrypted"))
        self.assertFalse(self.f.runs())

    def setUp(self):
        self.f = Fixture()
        self.addCleanup(self.f.close)

    def assertStream(self, events: list[dict]) -> None:
        """Every event versioned; start first, done last; overall progress never goes back."""
        self.assertTrue(all(e["v"] == 1 for e in events))
        self.assertEqual(events[-1]["type"], "done")
        overall = [e["overall"] for e in events if e["type"] == "progress"]
        self.assertEqual(overall, sorted(overall), "overall progress went backwards")

    def test_a_first_run_prepares_and_a_second_skips(self):
        rc, ev, err = self.f.run("--game", str(self.f.copy))
        self.assertEqual(rc, 0, err)
        self.assertStream(ev)
        self.assertEqual([e["type"] for e in ev[:2]], ["start", "plan"])
        self.assertEqual([s["id"] for s in ev[1]["steps"] if s["run"]], ["a", "b", "t", "c", "d"])
        self.assertEqual([e["step"] for e in of(ev, "step", state="done")], ["a", "b", "t", "c", "d"])
        self.assertEqual(of(ev, "done")[0]["result"], "prepared")
        self.assertEqual(of(ev, "progress")[-1]["overall"], 1.0)
        self.assertTrue(any(e.get("total") == 5 and e.get("unit") == "files" for e in of(ev, "progress")))
        self.assertTrue((self.f.data / "game" / "d.out").is_file())
        self.assertFalse((self.f.data / "game" / "t.out").exists(), "c's cleanup removes t's output")
        st = json.loads((self.f.data / "game" / "setup-state.json").read_text(encoding="utf-8"))
        self.assertEqual(sorted(st["steps"]), ["a", "b", "c", "d", "t"])
        self.assertEqual(st["copy"]["path"], str(self.f.copy))
        self.assertTrue(Path(ev[0]["log"]).is_file() and Path(ev[0]["log"]).is_relative_to(self.f.data / "logs"))
        # the second run: every step current (the transient t is not needed), no --game (the recorded copy)
        rc, ev, err = self.f.run()
        self.assertEqual(rc, 0, err)
        self.assertEqual(of(ev, "done")[0]["result"], "current")
        self.assertFalse(of(ev, "step"))
        rc, lines, _ = self.f.run(output="recomplauncher")
        self.assertEqual((rc, lines), (0, ["progress 1 Already built"]))
        self.assertEqual(self.f.runs(), ["a", "b", "t", "c", "d"])
        self.assertEqual(self.f.run("--status")[0], 0)

    def test_a_failure_then_a_resume(self):
        self.f.control("fail-c", "compile-failed memory-low")
        rc, ev, _ = self.f.run("--game", str(self.f.copy))
        self.assertEqual(rc, 121)
        self.assertStream(ev)
        e = of(ev, "error")[0]
        self.assertEqual((e["code"], e["step"]), ("compile-failed", "c"))
        self.assertIn("report it", e["action"])
        self.assertEqual(e["fields"]["step_detail"], "c")
        self.assertEqual(of(ev, "warning")[0]["code"], "memory-low")
        self.assertEqual(of(ev, "done")[0]["result"], "failed")
        self.assertEqual(self.f.run("--status")[0], 120)
        (self.f.ctl / "fail-c").unlink()
        rc, ev, err = self.f.run()
        self.assertEqual(rc, 0, err)
        self.assertEqual([e["step"] for e in of(ev, "step", state="start")], ["c", "d"])
        self.assertEqual(self.f.runs(), ["a", "b", "t", "c", "d"])

    def test_a_crash_is_reported(self):
        self.f.control("crash-b")
        rc, ev, _ = self.f.run("--game", str(self.f.copy))
        self.assertEqual(rc, 121)
        e = of(ev, "error")[0]
        self.assertEqual((e["code"], e["step"], e["fields"]["exit"]), ("step-crashed", "b", 9))

    def cancel_then_resume(self, how: str):
        self.f.control("sleep-c", "60")
        self.f.control("spawn-c")
        extra = {"creationflags": subprocess.CREATE_NEW_PROCESS_GROUP} if os.name == "nt" else {}
        cancel = self.f.root / "parar agora é"
        p = subprocess.Popen(self.f.args("--game", str(self.f.copy), "--cancel-file", str(cancel)),
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=self.f.env(), **extra)  # fmt: skip
        pid_file = self.f.ctl / "pid-c"
        deadline = time.monotonic() + 60
        while not pid_file.is_file() and time.monotonic() < deadline:
            time.sleep(0.1)
        self.assertTrue(pid_file.is_file(), "step c never started its grandchild")
        time.sleep(0.5)
        grandchild = int(pid_file.read_text())
        self.assertTrue(alive(grandchild))
        if how == "file":
            cancel.write_text("stop", encoding="utf-8")
        else:
            p.send_signal(signal.CTRL_BREAK_EVENT if os.name == "nt" else signal.SIGINT)
        out, err = p.communicate(timeout=60)
        self.assertEqual(p.returncode, 124, err.decode())
        ev = [json.loads(x) for x in out.decode("utf-8").splitlines()]
        self.assertStream(ev)
        self.assertEqual(of(ev, "error")[0]["code"], "cancelled")
        self.assertEqual(of(ev, "done")[0]["result"], "cancelled")
        deadline = time.monotonic() + 15
        while alive(grandchild) and time.monotonic() < deadline:
            time.sleep(0.2)
        self.assertFalse(alive(grandchild), "the step's grandchild outlived the cancel")
        st = json.loads((self.f.data / "game" / "setup-state.json").read_text(encoding="utf-8"))
        self.assertNotIn("c", st["steps"])
        cancel.unlink(missing_ok=True)
        (self.f.ctl / "sleep-c").unlink()
        (self.f.ctl / "spawn-c").unlink()
        rc, ev, err = self.f.run()
        self.assertEqual(rc, 0, err)
        self.assertEqual([e["step"] for e in of(ev, "step", state="start")], ["c", "d"])

    def test_the_cancel_file_stops_the_tree_and_the_next_run_resumes(self):
        self.cancel_then_resume("file")

    def test_a_signal_stops_the_tree_and_the_next_run_resumes(self):
        self.cancel_then_resume("signal")

    def test_a_refused_copy_is_wrong_input(self):
        self.f.control("fail-a", "copy-wrong-version")
        rc, ev, _ = self.f.run("--game", str(self.f.copy))
        self.assertEqual(rc, 122)
        self.assertEqual(of(ev, "done")[0]["result"], "refused")
        rc, lines, _ = self.f.run("--game", str(self.f.copy), output="recomplauncher")
        self.assertEqual(rc, 122)
        self.assertTrue(lines[-1].startswith("wrong-input game fake failure of step a"), lines[-1])

    def test_the_recomplauncher_lines(self):
        rc, lines, err = self.f.run("--game", str(self.f.copy), output="recomplauncher")
        self.assertEqual(rc, 0, err)
        self.assertTrue(all(LINE.fullmatch(x) for x in lines), lines)
        values = [float(x.split()[1]) for x in lines]
        self.assertEqual(values, sorted(values))
        self.assertEqual(lines[-1], "progress 1 Ready")
        self.f.control("fail-b", "romfs-failed")
        rc, lines, _ = self.f.run("--force", "b", output="recomplauncher")
        self.assertEqual(rc, 121)
        tail = [x for x in lines if not x.startswith("progress ")]
        self.assertEqual([x.split(":")[0] for x in tail], ["Log", "Step", "What to do", "Error"])
        self.assertTrue(lines[-1].startswith("Error: fake failure of step b"), lines[-1])

    def test_heartbeats_while_a_step_is_quiet(self):
        self.f.control("sleep-b", "3")
        rc, ev, err = self.f.run("--game", str(self.f.copy), env=self.f.env(MTF_SETUP_HEARTBEAT="0.3"))
        self.assertEqual(rc, 0, err)
        beats = [e for e in of(ev, "progress", step="b") if e.get("heartbeat")]
        self.assertTrue(beats, "no heartbeat while step b was quiet")
        self.assertStream(ev)

    def test_force_from_and_needed_transient_steps(self):
        self.assertEqual(self.f.run("--game", str(self.f.copy))[0], 0)
        rc, ev, _ = self.f.run("--from", "c")
        self.assertEqual(rc, 0)
        plan = {s["id"]: s for s in ev[1]["steps"]}
        self.assertEqual([i for i, s in plan.items() if s["run"]], ["t", "c", "d"])
        self.assertIn("removed", plan["t"]["why"])
        rc, ev, _ = self.f.run("--force", "d")
        self.assertEqual([e["step"] for e in of(ev, "step", state="start")], ["d"])
        rc, ev, _ = self.f.run("--force", "b")   # what reads b's outputs runs again too
        self.assertEqual([e["step"] for e in of(ev, "step", state="start")], ["b", "t", "c", "d"])
        # a step that was current, run again and stopped: the next run (no --force) runs it and its readers again
        self.f.control("fail-c", "link-failed")
        self.assertEqual(self.f.run("--force", "c")[0], 121)
        (self.f.ctl / "fail-c").unlink()
        rc, ev, _ = self.f.run()
        self.assertEqual((rc, [e["step"] for e in of(ev, "step", state="start")]), (0, ["c", "d"]))

    def test_a_step_that_rewrites_what_the_game_reads_removes_the_ready_file_first(self):
        self.assertEqual(self.f.run("--game", str(self.f.copy))[0], 0)
        ready = self.f.data / "game" / "ready.json"
        ready.write_text("{}", encoding="utf-8")   # the made-up steps have no last step that writes it
        self.f.control("fail-d", "link-failed")
        self.assertEqual(self.f.run("--force", "d")[0], 121)
        self.assertTrue(ready.is_file(), "d does not touch what the game reads: the earlier game stays prepared")
        self.f.control("fail-b", "romfs-failed")
        self.assertEqual(self.f.run("--force", "b")[0], 121)
        self.assertFalse(ready.exists(), "b rewrites what the game reads: stopped after it, the game is not prepared")

    def test_a_moved_or_changed_copy(self):
        self.assertEqual(self.f.run("--game", str(self.f.copy))[0], 0)
        self.f.copy.write_bytes(b"another copy, longer than the first")
        rc, ev, _ = self.f.run()
        self.assertEqual(rc, 0)
        self.assertEqual(of(ev, "warning")[0]["code"], "copy-changed")
        # a folder: a file changed inside it, which leaves the folder's own date
        folder = self.f.root / "dump"
        for name in ("exefs/main", "romfs/42/a.bin"):
            (folder / name).parent.mkdir(parents=True, exist_ok=True)
            (folder / name).write_bytes(b"one")
        self.assertEqual(self.f.run("--game", str(folder), "--force", "a")[0], 0)
        rc, ev, _ = self.f.run()
        self.assertEqual((rc, of(ev, "warning")), (0, []))
        (folder / "romfs/42/a.bin").write_bytes(b"three")
        rc, ev, _ = self.f.run()
        self.assertEqual((rc, of(ev, "warning")[0]["code"]), (0, "copy-changed"))
        self.assertEqual(self.f.run("--game", str(self.f.copy), "--force", "a")[0], 0)
        self.f.copy.rename(self.f.root / "moved.nup")
        rc, ev, _ = self.f.run()
        self.assertEqual(rc, 122)
        e = of(ev, "error")[0]
        self.assertEqual((e["code"], e["fields"]["reason"]), ("copy-moved", "missing"))
        rc, ev, _ = self.f.run("--game", str(self.f.root / "nowhere.nup"))
        self.assertEqual((rc, of(ev, "error")[0]["code"]), (122, "copy-not-found"))

    def test_bad_options_and_a_folder_that_is_no_installation(self):
        rc, ev, _ = self.f.run("--game", str(self.f.copy), "--force", "nothing")
        self.assertEqual((rc, of(ev, "error")[0]["code"]), (125, "bad-option"))
        rc, ev, _ = self.f.run("--jobs", "many")
        self.assertEqual((rc, of(ev, "error")[0]["code"]), (125, "bad-option"))
        (self.f.install / MARKER).unlink()
        rc, ev, _ = self.f.run("--game", str(self.f.copy))
        self.assertEqual((rc, of(ev, "error")[0]["code"]), (125, "bad-option"))
        rc, ev, _ = self.f.run("--game", str(self.f.copy))
        self.assertEqual(ev[-1]["exit"], 125)

    def test_another_preparation_holds_the_lock(self):
        lock = host.Lock(self.f.data / "game" / "setup.lock")
        self.assertTrue(lock.held)
        try:
            rc, ev, _ = self.f.run("--game", str(self.f.copy))
        finally:
            lock.release()
        self.assertEqual((rc, of(ev, "error")[0]["code"], of(ev, "done")[0]["result"]), (123, "in-use", "in-use"))
        self.assertEqual(self.f.run("--game", str(self.f.copy))[0], 0)


if __name__ == "__main__":
    unittest.main()
