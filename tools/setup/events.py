"""The runner's event stream: one JSON object per event, schema version 1, handed to the chosen front end.

Why: the setup window, the RecompLauncher's lines and the command line show the same run; they read the same events
(docs/dev/reference/setup-events.md). The emitter keeps the two promises of the stream: the overall progress never
goes backwards, and a long step is never silent (a heartbeat progress event when nothing else was said for
HEARTBEAT seconds; 25 by default, MTF_SETUP_HEARTBEAT changes it for tests).
doc: docs/dev/reference/setup-events.md#the-events

Usage: em = Emitter(front); em.emit("plan", steps=[...]); em.progress(step, fraction, overall, text)
"""

from __future__ import annotations

import os
import threading
import time

from tools.setup.codes import BY_CODE

VERSION = 1
HEARTBEAT = float(os.environ.get("MTF_SETUP_HEARTBEAT", "25"))


# doc: docs/dev/reference/setup-events.md#the-events
class Emitter:
    def __init__(self, front):
        self.front = front
        self.overall = 0.0
        self.last_at = time.monotonic()
        self.last_progress: dict | None = None
        self.log = ""
        self._lock = threading.Lock()

    def emit(self, kind: str, **fields: object) -> dict:
        ev = {"v": VERSION, "type": kind, **fields}
        with self._lock:
            self.front.event(ev)
            self.last_at = time.monotonic()
        return ev

    def progress(self, step: str, fraction: float, overall: float, text: str, heartbeat: bool = False,
                 **counts: object) -> None:  # fmt: skip
        self.overall = max(self.overall, min(1.0, max(0.0, overall)))
        fields: dict = {"step": step, "fraction": round(max(0.0, min(1.0, fraction)), 4),
                        "overall": round(self.overall, 4), "text": text, **counts}  # fmt: skip
        if heartbeat:
            fields["heartbeat"] = True
        self.last_progress = fields
        self.emit("progress", **fields)

    def heartbeat(self) -> None:
        """The last progress again (marked heartbeat) when nothing was said for HEARTBEAT seconds."""
        if self.last_progress and time.monotonic() - self.last_at >= HEARTBEAT:
            p = {k: v for k, v in self.last_progress.items() if k not in ("heartbeat", "overall")}
            self.progress(p.pop("step"), p.pop("fraction"), self.overall, p.pop("text"), heartbeat=True, **p)

    def warning(self, code: str, step: str, text: str, fields: dict | None = None) -> None:
        self.emit("warning", code=code, step=step, text=text, action=BY_CODE[code].action, fields=fields or {})

    def error(self, code: str, step: str, text: str, fields: dict | None = None) -> None:
        self.emit("error", code=code, step=step, text=text, action=BY_CODE[code].action, fields=fields or {},
                  log=self.log)  # fmt: skip
