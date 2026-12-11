"""The runner's three front ends over one event stream: JSON Lines (for programs: the setup window), plain text
(for a person at a terminal) and the RecompLauncher's lines (`--output recomplauncher`).

Why: the stream is the one interface (docs/dev/reference/setup-events.md); each front end only words it. Every front
end writes UTF-8 to standard output and nothing else goes there (the tools' own output goes to the log).
doc: docs/dev/reference/setup-events.md#the-front-ends

Usage: front = make("json" | "text" | "recomplauncher", sys.stdout); front.event(ev)
"""

from __future__ import annotations

import json
import time
from typing import TextIO

from tools.setup.codes import is_wrong_input

LAUNCHER_INPUT = "game"   # the id of the copy in recomplauncher.json's inputs (the line `wrong-input game <why>`)


def _counts(ev: dict) -> str:
    if ev.get("total"):
        return f" ({ev['done']:,} of {ev['total']:,} {ev.get('unit', '')})".replace(" )", ")")
    return ""


class Json:
    """One JSON object per line, as the runner emits it."""

    def __init__(self, out: TextIO):
        self.out = out

    def event(self, ev: dict) -> None:
        self.out.write(json.dumps(ev, ensure_ascii=False) + "\n")
        self.out.flush()


class Text:
    """Lines for a person: each step as it starts and ends, progress every few seconds, errors with what to do."""

    EVERY = 5.0

    def __init__(self, out: TextIO):
        self.out = out
        self.titles: dict[str, str] = {}
        self.order: list[str] = []
        self.shown_at = 0.0

    def line(self, text: str) -> None:
        self.out.write(text + "\n")
        self.out.flush()

    def event(self, ev: dict) -> None:
        t = ev["type"]
        if t == "start":
            self.line(f"setup: installation {ev['install']}, data {ev['data']}\nsetup: log {ev['log']}")
        elif t == "plan":
            self.titles = {s["id"]: s["title"] for s in ev["steps"]}
            self.order = [s["id"] for s in ev["steps"] if s["run"]]
            if self.order:
                self.line(f"setup: {len(self.order)} of {len(ev['steps'])} steps to run: {', '.join(self.order)}")
        elif t == "space":
            self.line(f"setup: needs {ev['needed'] / 2**30:.1f} GiB free on the data folder's drive, "
                      f"{ev['free'] / 2**30:.1f} GiB free")  # fmt: skip
        elif t == "step":
            title = self.titles.get(ev["step"], ev["step"])
            if ev["state"] == "start":
                n = self.order.index(ev["step"]) + 1 if ev["step"] in self.order else 0
                self.line(f"[{n}/{len(self.order)}] {title}")
                self.shown_at = time.monotonic()
            elif ev["state"] == "done":
                self.line(f"      done in {ev['seconds']:.1f} s")
            elif ev["state"] == "skip" and self.order:
                self.line(f"      {title}: {ev['why']}, skipped")
        elif t == "progress":
            if time.monotonic() - self.shown_at >= self.EVERY:
                self.shown_at = time.monotonic()
                self.line(f"      {ev['fraction']:6.1%} {ev['text']}{_counts(ev)}")
        elif t == "warning":
            self.line(f"warning: {ev['text']} ({ev['code']})")
            if ev["code"] == "vendor-license":
                fields = ev["fields"]
                self.line(f"  Do you accept {fields['license']}? {fields['license_url']}")
                for file in fields["files"]:
                    self.line(f"    {file['name']} ({file['bytes']:,} bytes)")
                self.line(f"  Total: {fields['total_bytes']:,} bytes. If you accept, rerun the same command "
                          f"with --vendor {fields['engine']} --accept-licenses {fields['vendor']}.")
            elif ev["code"].startswith("vendor-"):
                self.line(f"  What to do: {ev['action']}")
        elif t == "error":
            self.line(f"error: {ev['text']} ({ev['code']}, step {ev['step']})\n  what to do: {ev['action']}"
                      + (f"\n  log: {ev['log']}" if ev.get("log") else ""))
        elif t == "done":
            self.line({"prepared": f"setup: the game is prepared ({ev['seconds']:.0f} s)",
                       "current": "setup: everything is current: nothing to do",
                       "needed": "setup: steps must run (--status: nothing was done)"}.get(
                           ev["result"], f"setup: ended: {ev['result']} (exit {ev['exit']})"))  # fmt: skip


# doc: docs/dev/reference/setup-events.md#the-front-ends
class RecompLauncher:
    """The RecompLauncher's protocol for a `prepare` step: `progress <0-1> <text>` lines with three decimals,
    `wrong-input game <why>` when the copy is refused, `progress 1 Already built` when nothing had to run, and on a
    failure its reason as the last lines (the launcher shows the last 10 lines that are not progress)."""

    def __init__(self, out: TextIO):
        self.out = out
        self.titles: dict[str, str] = {}
        self.last = ("", "")
        self.error: dict | None = None

    def line(self, text: str) -> None:
        self.out.write(text.replace("\n", " ") + "\n")
        self.out.flush()

    def show(self, overall: float, text: str, again: bool = False) -> None:
        value = f"{overall:.3f}"
        if again or (value, text) != self.last:
            self.last = (value, text)
            self.line(f"progress {value} {text}")

    def event(self, ev: dict) -> None:
        t = ev["type"]
        if t == "plan":
            self.titles = {s["id"]: s["title"] for s in ev["steps"]}
        elif t == "step" and ev["state"] == "start":
            self.show(float(self.last[0] or 0), self.titles.get(ev["step"], ev["step"]))
        elif t == "progress":
            self.show(ev["overall"], self.titles.get(ev["step"], ev["step"]) + _counts(ev), ev.get("heartbeat", False))
        elif t == "warning" and ev["code"].startswith("vendor-"):
            self.show(float(self.last[0] or 0), f"{ev['text']} ({ev['action']})")
        elif t == "error":
            self.error = ev
        elif t == "done":
            if ev["result"] == "current":
                self.line("progress 1 Already built")
            elif ev["result"] == "prepared":
                self.line("progress 1 Ready")
            elif self.error and is_wrong_input(self.error["code"]):
                self.line(f"wrong-input {LAUNCHER_INPUT} {self.error['text']} ({self.error['action']})")
            elif self.error:
                e = self.error
                self.line(f"Log: {e['log']}" if e.get("log") else "Log: none")
                self.line(f"Step: {self.titles.get(e['step'], e['step'])} ({e['code']})")
                self.line(f"What to do: {e['action']}")
                self.line(f"Error: {e['text']}")


def make(kind: str, out: TextIO):
    return {"json": Json, "text": Text, "recomplauncher": RecompLauncher}[kind](out)
