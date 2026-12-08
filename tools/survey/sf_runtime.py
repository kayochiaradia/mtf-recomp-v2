"""What this project answers today and what runs of the game have asked so far, for the system-surface survey.

Why: the survey's list of what the SDK can ask is only a work list once it is set against the host: the services
`sm` hands out (runtime/sdk/services/services.c), the commands each interface answers (the `ipc` rows of
docs/coverage.tsv, which the gate keeps honest, checked here against the IpcCommand tables in the C sources), the SVCs
(the `svc` rows), and the evidence of real runs (the `ipc report:` and `svc report:` lines every run prints at its
end, docs/dev/reference/kernel.md#boot-report). This file only reads; it knows nothing of the game's code.

Usage: from sf_runtime import Host; host = Host.read(repo_root); from sf_runtime import read_reports
"""

from __future__ import annotations

import csv
import re
from dataclasses import dataclass, field
from pathlib import Path

REGISTER = re.compile(r'ipc_service_register(_iface)?\(\s*"([^"]+)"')
IFACE = re.compile(r'IpcInterface\s+\w+\s*=\s*\{\s*"([^"]+)"\s*,\s*(\w+)\s*,')
TABLE = re.compile(r"IpcCommand\s+(\w+)\[\]\s*=\s*\{(.*?)\};", re.S)
ROW = re.compile(r'\{\s*(\d+)\s*,\s*"([^"]*)"')
CXX_NAME = re.compile(r"nns?::[\w:]+")
IPC_LINE = re.compile(r"ipc report: (.*?)\s+(\d+) (\S.*?)\s+(\d+)\s*$")
SVC_LINE = re.compile(r"svc report: 0x([0-9a-fA-F]+) (\S+)\s+(\d+)\s*$")
FIRST_LINE = re.compile(r"ipc: first (.*?) cmd (\d+)(?: (\S.*?))?\s*$")


def interface_of_label(label: str) -> str:
    """The C++ interface in a runtime label: `acc:u0 (nn::account::IAccountServiceForApplication)`,
    `nn::fssrv::sf::IFile (save)`; a label without one (`sm:`, `(control)`) is returned whole."""
    m = CXX_NAME.search(label)
    return m.group(0) if m else label.strip()


@dataclass
class Answer:
    """One command the host answers."""
    name: str = ""
    tested: bool = False       # its coverage row names a test
    row: bool = False          # it has an `ipc` row in docs/coverage.tsv
    table: bool = False        # it is in an IpcCommand table of the C sources


@dataclass
class Host:
    services: dict[str, bool] = field(default_factory=dict)                 # name -> True when open-only (no commands)
    commands: dict[tuple[str, int], Answer] = field(default_factory=dict)   # (interface, id) -> answer
    interfaces: set[str] = field(default_factory=set)                       # interfaces with a table (even empty)
    svcs: dict[int, tuple[str, str]] = field(default_factory=dict)          # number -> (name, state)
    import_rows: dict[str, dict[str, str]] = field(default_factory=dict)    # symbol -> its coverage row

    # doc: docs/dev/reference/system-surface.md#what-the-runtime-answers
    @classmethod
    def read(cls, root: Path) -> Host:
        host = cls()
        for src in sorted((root / "runtime").glob("**/*.c")):
            if "tests" in src.relative_to(root).parts:
                continue
            text = src.read_text(encoding="utf-8", errors="replace")
            for m in REGISTER.finditer(text):
                host.services[m.group(2)] = bool(m.group(1))
            tables = {name: ROW.findall(body) for name, body in TABLE.findall(text)}
            for label, cmds in IFACE.findall(text):
                iface = interface_of_label(label)
                host.interfaces.add(iface)
                for num, name in tables.get(cmds, ()):
                    a = host.commands.setdefault((iface, int(num)), Answer())
                    a.name, a.table = a.name or name, True
        table = root / "docs" / "coverage.tsv"
        if table.exists():
            with table.open(encoding="utf-8", newline="") as f:
                for r in csv.DictReader(f, delimiter="\t"):
                    host._row(r)
        return host

    def _row(self, r: dict[str, str]) -> None:
        if r["kind"] == "import":
            self.import_rows[r["symbol"]] = r
        elif r["kind"] == "svc":
            m = re.fullmatch(r"svc 0x([0-9A-Fa-f]+)", r["namespace"])
            if m:
                self.svcs[int(m.group(1), 16)] = (r["symbol"], r["state"])
        elif r["kind"] == "ipc" and "#" in r["symbol"] and r["state"] == "service":
            iface, _, num = r["symbol"].rpartition("#")
            if num.isdigit():
                a = self.commands.setdefault((interface_of_label(iface), int(num)), Answer())
                a.row, a.tested = True, bool(r["test"].strip())
                a.name = a.name or re.split(r"[;:,(]", r["note"])[0].strip()

    def answer(self, iface: str, cmd: int, sdk_names: set[str]) -> Answer | None:
        """The host's answer for a command of an SDK interface. The runtime's label can differ from the SDK's type
        name in its namespaces (`nn::aoc::IAddOnContentManager` for `nn::aocsrv::detail::...`): a label whose last
        component names exactly one SDK interface is that interface."""
        if (iface, cmd) in self.commands:
            return self.commands[(iface, cmd)]
        last = iface.rsplit("::", 1)[-1]
        if sum(1 for n in sdk_names if n.rsplit("::", 1)[-1] == last) != 1:
            return None
        for (other, num), a in self.commands.items():
            if num == cmd and other not in sdk_names and other.rsplit("::", 1)[-1] == last:
                return a
        return None


@dataclass
class Reports:
    runs: int = 0
    ipc: dict[tuple[str, int], tuple[int, str, str]] = field(default_factory=dict)   # -> (times, name, a log)
    svc: dict[int, tuple[int, str]] = field(default_factory=dict)                    # number -> (times, a log)


# doc: docs/dev/reference/system-surface.md#dynamic-evidence
def read_reports(logs: Path) -> Reports:
    """Every command and SVC the runs under logs reached, from each log's end report (and its `ipc: first` lines, so
    a run that was killed before its report still counts). Times are the largest of any one run."""
    out = Reports()
    if not logs.is_dir():
        return out
    for log in sorted(logs.glob("*.log")):
        if log.name.startswith("selftest"):
            continue
        try:
            text = log.read_text(encoding="utf-8", errors="replace")
        except OSError:
            continue
        if "ipc" not in text:
            continue
        out.runs += 1
        for line in text.splitlines():
            if "ipc report: " in line:
                m = IPC_LINE.search(line)
                if m and "close)" not in m.group(3):          # a close is a message type, not a command
                    key = (interface_of_label(m.group(1)), int(m.group(2)))
                    old = out.ipc.get(key)
                    if old is None or int(m.group(4)) > old[0]:
                        out.ipc[key] = (int(m.group(4)), m.group(3), log.name)
            elif "ipc: first " in line:
                m = FIRST_LINE.search(line)
                if m and "close)" not in (m.group(3) or ""):
                    key = (interface_of_label(m.group(1)), int(m.group(2)))
                    out.ipc.setdefault(key, (1, m.group(3) or "", log.name))
            elif "svc report: 0x" in line:
                m = SVC_LINE.search(line)
                if m:
                    num = int(m.group(1), 16)
                    old = out.svc.get(num)
                    if old is None or int(m.group(3)) > old[0]:
                        out.svc[num] = (int(m.group(3)), log.name)
    return out
