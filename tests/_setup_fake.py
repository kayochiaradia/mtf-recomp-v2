"""Made-up steps for the step runner's tests (tests/test_setup_runner.py), run through the runner's --steps option.

Each writes <data>/game/<id>.out and appends its id to <data>/control/runs.txt. The test steers them with files in
<data>/control: fail-<id> (the code to raise, the first line; a warning code on a second line makes it warn first),
sleep-<id> (seconds to take), spawn-<id> (start a grandchild that sleeps and write its pid to pid-<id>),
crash-<id> (end the process without a result).
"""

from __future__ import annotations

import os
import subprocess
import sys
import time

from tools.setup.codes import SetupError
from tools.setup.step import Context, Step


class Fake(Step):
    def __init__(self, id: str, inputs: tuple[str, ...] = (), transient: bool = False, weight: float = 1.0,
                 cleans: str = "", needs: tuple[str, ...] = (), live: bool = False):  # fmt: skip
        self.id = id
        self.live = live
        self.title = f"Fake step {id}"
        self.inputs = inputs
        self.needs = needs
        self.transient = transient
        self.weight = weight
        self.cleans = cleans   # the id of a transient step whose output this one's cleanup removes
        self.peak = 1 << 20
        self.space = 1 << 20

    def present(self, ctx: Context, record: dict) -> bool:
        return (ctx.layout.game / f"{self.id}.out").is_file()

    def run(self, ctx: Context) -> dict:
        ctl = ctx.layout.data / "control"
        game = ctx.layout.game
        game.mkdir(parents=True, exist_ok=True)
        ctl.mkdir(parents=True, exist_ok=True)
        if (ctl / f"crash-{self.id}").exists():
            os._exit(9)
        if (ctl / f"spawn-{self.id}").exists():
            child = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(300)"])
            (ctl / f"pid-{self.id}").write_text(str(child.pid), encoding="utf-8")
        fail = ctl / f"fail-{self.id}"
        if fail.exists():
            lines = fail.read_text(encoding="utf-8").split()
            if len(lines) > 1:
                ctx.warn(lines[1], f"fake warning of {self.id}")
            raise SetupError(lines[0], f"fake failure of step {self.id} in {ctx.layout.data}", step_detail=self.id)
        seconds = float((ctl / f"sleep-{self.id}").read_text()) if (ctl / f"sleep-{self.id}").exists() else 0.0
        n = 5
        for i in range(n):
            time.sleep(seconds / n)
            ctx.progress(done=i + 1, total=n, unit="files", text=f"Fake work of {self.id}")
        (game / f"{self.id}.out").write_text(f"{self.id} in {ctx.layout.data}\n", encoding="utf-8")
        with open(ctl / "runs.txt", "a", encoding="utf-8") as f:
            f.write(self.id + "\n")
        return {"copy": ctx.copy} if self.id == "a" else {"n": n}


class Cleaner(Fake):
    def cleanup(self, ctx: Context) -> None:
        (ctx.layout.game / f"{self.cleans}.out").unlink(missing_ok=True)


STEPS = [
    Fake("a"),
    Fake("b", inputs=("a",), weight=3.0, live=True),
    Fake("t", inputs=("b",), transient=True, weight=2.0),
    Cleaner("c", inputs=("t",), weight=4.0, cleans="t"),
    Fake("d", inputs=("c",)),
]
