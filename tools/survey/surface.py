"""The game's system surface, found without running it: every service it can ask `sm` for, every command the SDK's
client code can send on each interface, which of them the game's own imports lead to, every SVC, and for each the
state of this host (answered and tested, answered, missing).

Why: a service the host lacks stops a run the first time the game opens it (exit 79). Found one crash at a time,
each costs a play session; the game's code holds the whole list. The game (`main` and its NRO) reaches the console
only through the SDK functions it imports; the SDK's own code, lifted, turns them into SVCs and IPC messages. So the
list is read from `sdk`: tools/survey/sf_proxies.py gives every (interface, command, request shape), sf_code.py walks
the code from the game's imports, sf_runtime.py reads what the host answers and what runs have asked. This file joins
them. docs/dev/reference/system-surface.md explains the method, its blind spots and the columns.

Writes (facts about the game's linkage, under build/, never in git):
  build/survey/surface/services.tsv   one row per service name the SDK can ask for
  build/survey/surface/commands.tsv   one row per (interface, command), with the request shape and the runs' evidence
  build/survey/surface/svc.tsv        one row per SVC wrapper of the SDK
  build/survey/surface/imports.tsv    one row per imported name: who defines it, what its code can reach
  build/survey/surface/senders.tsv    the requests no proxy sends (TIPC and hand-written clients)
and, with --write, docs/system-surface.tsv: the commands of every service the game is allowed to open, each with
whether the game's imports lead to it and what the host does (interface names and command ids are linkage facts of
the SDK, as the names of docs/coverage.tsv are). --check fails when that file is not what this run would write.
--prove-lifted rewrites the `todo` import rows of docs/coverage.tsv that this run proves to be lifted code.

Run: uv run python tools/survey/surface.py [--game build/game/1.1.1] [--logs build/logs ...] [--write | --check]
     [--prove-lifted]
"""

from __future__ import annotations

import argparse
import bisect
import csv
import re
import struct
import sys
from collections import defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
for _sub in ("recomp", "tools/survey", "tools", "tools/coverage"):
    if str(ROOT / _sub) not in sys.path:
        sys.path.insert(0, str(ROOT / _sub))

import sf_proxies  # noqa: E402
import sf_runtime  # noqa: E402
from executable import load  # noqa: E402
from sf_code import Code  # noqa: E402

TABLE_COLUMNS = ["service", "interface", "command", "name", "request", "game", "host"]
GAME_STATES = ("yes", "indirect", "open", "no")
SERVICE_NAME = re.compile(r"[a-z][A-Za-z0-9\-]*(:[a-z0-9:\-]+)?")
GET_SERVICE_HANDLE = "_ZN2nn2sm16GetServiceHandleEPNS_3svc6HandleEPKcm"
NN_SYMBOL = re.compile(r"_ZNK?2nn(\d+)")
# Which libraries of the SDK call the proxies of an interface namespace, beyond the library of the same name. The
# virtual slot a function calls says which command it sends only together with the interface it holds, and that is
# not in the code; the library is the nearest fact that is (docs/dev/reference/system-surface.md#blind-spots).
CLIENTS = {
    "am": ("oe", "applet", "la", "ae", "am"),
    "aocsrv": ("aoc",),
    "fssrv": ("fs",),
    "timesrv": ("time",),
    "ntc": ("time",),
    "spl": ("crypto",),
    "nim": ("ec",),
    "tma": ("htcs", "htc"),
    "nvdrv": ("nv",),
    "nns": ("vi",),
    "lm": ("diag",),
    "grcsrv": ("grc", "album", "oe"),
    "settings": ("settings", "oe"),
    "notification": ("notification",),
}


# ---- inputs

# doc: docs/dev/reference/system-surface.md#how-the-surface-is-recovered
def npdm_services(path: Path) -> list[str]:
    """The names the NPDM lets the process ask sm for (ACI0's service access list; a trailing `*` is a prefix)."""
    d = path.read_bytes()
    if d[:4] != b"META" or len(d) < 0x78:
        raise SystemExit(f"{path}: not an NPDM")
    aci, aci_size = struct.unpack_from("<II", d, 0x70)
    if d[aci:aci + 4] != b"ACI0":
        raise SystemExit(f"{path}: no ACI0")
    off, size = struct.unpack_from("<II", d, aci + 0x28)
    if off + size > aci_size:
        raise SystemExit(f"{path}: the service access list runs past ACI0")
    out, i = [], 0
    while i < size:
        ctl = d[aci + off + i]
        n = (ctl & 7) + 1
        if not ctl & 0x80:
            out.append(d[aci + off + i + 1:aci + off + i + 1 + n].decode("ascii", "replace"))
        i += 1 + n
    return out


def allowed(name: str, npdm: list[str]) -> bool:
    return any(name == n or (n.endswith("*") and name.startswith(n[:-1])) for n in npdm)


def library_of(symbol: str) -> str:
    """`fs` for `_ZN2nn2fs...`; empty for a name outside nn::."""
    m = NN_SYMBOL.match(symbol)
    if not m:
        return ""
    n, at = int(m.group(1)), m.end()
    return symbol[at:at + n]


class Libraries:
    """The SDK library a function belongs to: its own exported name's first namespace, else that of the nearest
    exported nn:: function before it (the libraries are contiguous in the image)."""

    def __init__(self, code: Code):
        named = sorted((a, library_of(n)) for a, n in code.export_at.items() if library_of(n))
        self.addrs = [a for a, _ in named]
        self.libs = [lib for _, lib in named]

    def of(self, fn: int) -> str:
        i = bisect.bisect_right(self.addrs, fn) - 1
        return self.libs[i] if i >= 0 else ""


# ---- the survey

class Surface:
    def __init__(self, game: Path, root: Path, emulate: bool = True):
        self.sdk = Code.load(game / "exefs" / "sdk", "sdk")
        self.main = Code.load(game / "exefs" / "main", "main")
        self.modules = {"main": self.main.exe}
        nros = sorted((game / "nro").glob("*.nro")) if (game / "nro").is_dir() else []
        for name, path in [("rtld", game / "exefs" / "rtld")] + [("nro", p) for p in nros]:
            if path.exists():
                self.modules[name] = load(path)
        self.npdm = npdm_services(game / "exefs" / "main.npdm")
        self.host = sf_runtime.Host.read(root)
        self.overrides = self._overrides(root)
        self.proxies, self.shapes = sf_proxies.survey(self.sdk, emulate=emulate)
        self.builders = set(sf_proxies.find_builders(self.sdk))
        self.wrappers = sf_proxies.svc_wrappers(self.sdk)
        self.libs = Libraries(self.sdk)
        self._imported: dict[str, set[str]] | None = None
        self._root_cache: dict[str, set[int]] = {}
        self._reach()
        self._interfaces()
        self._services()
        self._game_commands()

    @staticmethod
    def _overrides(root: Path) -> set[str]:
        import gate  # noqa: PLC0415  (its reader of the runtime's OvrEntry tables: one copy of that rule)
        found, _bad = gate.override_rows(root)
        return set(found)

    def imported(self) -> dict[str, set[str]]:
        """name -> the game modules that import it."""
        if self._imported is None:
            out: dict[str, set[str]] = defaultdict(set)
            for mod, exe in self.modules.items():
                for n, _info, shndx, _v, _s in exe.syms:
                    if n and not shndx:
                        out[n].add(mod)
            self._imported = dict(out)
        return self._imported

    # doc: docs/dev/reference/system-surface.md#how-the-surface-is-recovered
    def roots_of(self, name: str) -> set[int]:
        """The functions of `sdk` an imported name stands for: itself, the functions of an imported table (a vtable
        the game instantiates), or, for a name `main` defines (the allocator family `sdk` imports back), the SDK
        functions main's code calls from there."""
        if name in self._root_cache:
            return self._root_cache[name]
        sdk = self.sdk
        at = sdk.exports.get(name)
        if at is not None:
            out = {at} if sdk.in_text(at) else set(sdk.table(at)[0])
        else:
            out = set()
            at = self.main.exports.get(name)
            if at is not None and self.main.in_text(at):
                fns, _data = self.main.reach([at])
                for f in fns:
                    out |= {sdk.exports[n] for n in self.main.import_calls.get(f, ())
                            if n in sdk.exports and sdk.in_text(sdk.exports[n])}
        self._root_cache[name] = out
        return out

    def _reach(self) -> None:
        sdk = self.sdk
        self.stops = {sdk.exports[s] for s in self.overrides if s in sdk.exports}
        roots: set[int] = set()
        for name in self.imported():
            if name not in self.overrides:
                roots |= self.roots_of(name)
        # the module's own start: DT_INIT and its init array run before the game's code
        if getattr(sdk.exe, "init", 0):
            roots.add(sdk.func_of(sdk.exe.init))
        dyn = getattr(sdk.exe, "dyn", {})
        for i in range(dyn.get(27, 0) // 8):                      # DT_INIT_ARRAYSZ; DT_INIT_ARRAY is tag 25
            t = sdk.slot_value(dyn.get(25, 0) + 8 * i)
            if t is not None and sdk.in_text(t):
                roots.add(t)
        self.reached, self.reached_data = sdk.reach(roots - self.stops, stop=lambda f: f in self.stops)
        self.reached -= self.stops
        # who can reach what: the reverse of the same edges, over the reached functions
        self.rev: dict[int, set[int]] = defaultdict(set)
        for f in self.reached:
            for g in sdk.successors(f)[0]:
                self.rev[g].add(f)

    def reaching(self, targets) -> set[int]:
        """The reached functions from which one of targets can be reached."""
        seen, todo = set(), [t for t in targets if t in self.reached]
        while todo:
            f = todo.pop()
            if f in seen:
                continue
            seen.add(f)
            todo.extend(self.rev.get(f, ()))
        return seen

    def _interfaces(self) -> None:
        """One entry per interface name: its commands by id (several proxy classes of one interface, differing in
        their allocator or session kind, send the same commands), the slots of each, its children."""
        self.commands: dict[str, dict[int, sf_proxies.Command]] = defaultdict(dict)
        self.slots: dict[str, dict[int, set[int]]] = defaultdict(lambda: defaultdict(set))
        self.unresolved: dict[str, int] = defaultdict(int)
        self.vtables: dict[int, str] = {}
        for p in self.proxies:
            self.vtables[p.vtable] = p.interface
            self.commands.setdefault(p.interface, {})
            for c in p.commands:
                if c.cmd is None:
                    self.unresolved[p.interface] += 1
                    continue
                self.commands[p.interface].setdefault(c.cmd, c)
                self.slots[p.interface][c.cmd].add(c.slot * 8)
        self.children = {i: sorted({k for c in cmds.values() for k in c.children}) for i, cmds in self.commands.items()}

    # doc: docs/dev/reference/system-surface.md#how-the-surface-is-recovered
    def _services(self) -> None:
        """services[name] = the functions that take the name, the interfaces their code makes a proxy of, and whether
        the game's imports reach one of them."""
        sdk = self.sdk
        get = sdk.exports.get(GET_SERVICE_HANDLE)
        connect = {f for f, callees in sdk.calls.items() if get in callees} if get is not None else set()
        near_connect = set(connect)                    # the functions within three calls of a connect
        for _ in range(3):
            near_connect |= {f for f, callees in sdk.calls.items() if callees & near_connect}
        self.services: dict[str, dict] = {}
        for f in sorted(sdk.takes):
            names = set()
            for a in sdk.takes[f]:
                if sdk.in_text(a):
                    continue
                for d in {a, *sdk.table(a)[1]}:
                    s = sdk.cstr(d, 16)
                    if s and 2 <= len(s) <= 8:
                        t = s.decode("ascii", "replace")
                        if not SERVICE_NAME.fullmatch(t):
                            continue
                        # a name the NPDM allows is a service name wherever it is taken; any other needs the
                        # function to be on the way to a connect, and the look of a service name (`xxx:y`)
                        if allowed(t, self.npdm) or (":" in t and f in near_connect):
                            names.add(t)
            if not names:
                continue
            _fns, data = sf_proxies._near(sdk, f, self.builders, 2)
            roots = sorted({self.vtables[a] for a in data if a in self.vtables})
            for n in names:
                e = self.services.setdefault(n, {"openers": [], "roots": set(), "game": False})
                e["openers"].append(f)
                e["roots"] |= set(roots)
                e["game"] = e["game"] or f in self.reached
        # the interfaces each service leads to, through the commands that return objects
        self.service_of: dict[str, set[str]] = defaultdict(set)
        for n, e in self.services.items():
            todo, seen = list(e["roots"]), set()
            while todo:
                i = todo.pop()
                if i in seen:
                    continue
                seen.add(i)
                todo.extend(self.children.get(i, ()))
            e["interfaces"] = seen
            for i in seen:
                self.service_of[i].add(n)

    # doc: docs/dev/reference/system-surface.md#which-commands-the-game-can-send
    def _game_commands(self) -> None:
        """game[(interface, id)], for the interfaces behind a service that reached code opens:
        "yes"       a name the game imports leads, through the code of its own library, to a call of the virtual slot
                    of that command (via[...] names those imports);
        "indirect"  no import does, but some reached function of a client library of the interface calls that slot
                    (another library's start-up, a callback);
        "open"      neither: the interface is within reach and no caller of the command was found.
        Absent (written "no"): no reached code opens a service that leads to the interface."""
        sdk = self.sdk
        called: dict[str, set[int]] = defaultdict(set)
        for f in self.reached:
            if f in sdk.vslots:
                called[self.libs.of(f)] |= sdk.vslots[f]
        # per imported name: the slots called by the code of its own library that it leads to
        direct: dict[str, dict[int, set[str]]] = defaultdict(lambda: defaultdict(set))
        for name in sorted(self.imported()):
            lib = library_of(name)
            if not lib or name in self.overrides:
                continue
            todo, seen = [f for f in self.roots_of(name) if f in self.reached], set()
            while todo:
                f = todo.pop()
                if f in seen:
                    continue
                seen.add(f)
                for off in sdk.vslots.get(f, ()):
                    direct[lib][off].add(name)
                todo.extend(g for g in sdk.successors(f)[0] if g in self.reached and self.libs.of(g) == lib)
        self.game: dict[tuple[str, int], str] = {}
        self.via: dict[tuple[str, int], set[str]] = {}
        for iface, cmds in self.commands.items():
            names = [n for n in self.service_of.get(iface, ()) if self.services[n]["game"] and allowed(n, self.npdm)]
            if not names:
                continue
            ns = iface.split("::")[1] if iface.count("::") else ""
            libs = {ns, *CLIENTS.get(ns, ())}
            offsets = set()
            for lib in libs:
                offsets |= called.get(lib, set())
            for cmd in cmds:
                slots = self.slots[iface][cmd]
                via = {n for lib in libs for off in slots for n in direct[lib].get(off, ())}
                self.game[(iface, cmd)] = "yes" if via else "indirect" if slots & offsets else "open"
                if via:
                    self.via[(iface, cmd)] = via
        # An interface is only held once a command that returns it was sent: a slot call counts for the interfaces
        # that a service's root leads to through commands that are themselves called. The rest fall back to "open".
        held = {i for n, e in self.services.items() if e["game"] and allowed(n, self.npdm) for i in e["roots"]}
        todo = list(held)
        while todo:
            i = todo.pop()
            for cmd, c in self.commands.get(i, {}).items():
                if self.game.get((i, cmd)) in ("yes", "indirect"):
                    for k in c.children:
                        if k not in held:
                            held.add(k)
                            todo.append(k)
        self.held = held
        for (iface, cmd), state in list(self.game.items()):
            if state != "open" and iface not in held:
                self.game[(iface, cmd)] = "open"
                self.via.pop((iface, cmd), None)

    # ---- rows

    def client_libraries(self) -> set[str]:
        """The SDK libraries whose code holds service proxies or writes requests itself."""
        libs = {i.split("::")[1] for i in self.commands if i.count("::")} | {x for v in CLIENTS.values() for x in v}
        return libs | {self.libs.of(f) for f in self.other_senders()}

    def other_senders(self) -> list[int]:
        """The functions that send a request and that no proxy method is or calls: the TIPC clients (`sm:`, the
        graphics and codec ports), control requests, hand-written messages."""
        used: set[int] = set()
        for p in self.proxies:
            for c in p.commands:
                used.add(c.fn)
                used |= self.sdk.calls.get(c.fn, set())
        return sorted(self.builders - used)

    def sdk_name(self, label: str) -> str:
        """The SDK's interface for a name the runtime uses (its labels shorten some namespaces): the one interface
        with the same last component, else the label itself."""
        if label in self.commands:
            return label
        last = label.rsplit("::", 1)[-1]
        same = [n for n in self.commands if n.rsplit("::", 1)[-1] == last]
        return same[0] if len(same) == 1 else label

    def table_rows(self) -> list[dict[str, str]]:
        """The versioned table: every command of every interface behind a service the NPDM allows and the SDK has a
        client for."""
        rows = []
        for iface in sorted(self.commands):
            names = sorted(n for n in self.service_of.get(iface, ()) if allowed(n, self.npdm))
            if not names:
                continue
            for cmd, c in sorted(self.commands[iface].items()):
                rows.append({"service": ", ".join(names), "interface": iface, "command": str(cmd), "name": "",
                             "request": c.shape.text() if c.shape else "",
                             "game": self.game.get((iface, cmd), "no"), "host": ""})
        apply_host(self.host, rows)
        return rows

    def import_facts(self) -> list[dict[str, str]]:
        sdk = self.sdk
        senders = self.reaching(self.builders)
        # a call through a proxy's vtable is not an edge of the walk: any virtual call made by the code of a
        # library that holds proxies may be a command
        libs = self.client_libraries()
        may_send = self.reaching([f for f in self.reached if f in sdk.vslots and self.libs.of(f) in libs])
        by_svc = {num: self.reaching([fn]) for num, fn in self.wrappers.items()}
        rows = []
        for name, mods in sorted(self.imported().items()):
            where = "sdk" if name in sdk.exports else "main" if name in self.main.exports else ""
            roots = self.roots_of(name) if name not in self.overrides else set()
            svcs = sorted(num for num, fns in by_svc.items() if roots & fns)
            if where == "sdk":
                kind = "code" if sdk.in_text(sdk.exports[name]) else "table" if roots else "data"
            elif where == "main":
                kind = "code" if self.main.in_text(self.main.exports[name]) else "data"
            else:
                kind = ""
            rows.append({"symbol": name, "modules": ",".join(sorted(mods)), "defined": where,
                         "library": library_of(name), "override": "yes" if name in self.overrides else "",
                         "kind": kind, "ipc": "yes" if roots & senders else "maybe" if roots & may_send else "",
                         "svcs": " ".join(f"{n:#04x}" for n in svcs)})
        return rows


# ---- the host's columns

HOST_STATES = ("tested", "answered", "missing: no service", "missing: no command")


# doc: docs/dev/reference/system-surface.md#what-the-runtime-answers
def apply_host(host: sf_runtime.Host, rows: list[dict[str, str]]) -> None:
    """Fill `name` and `host` of the table's rows from the runtime's tables and the coverage rows. It needs no game
    copy: the gate uses it to keep the versioned table true as services are written.
      tested               the command is answered and its coverage row names a test
      answered             it is in a command table of the runtime with no tested coverage row
      missing: no command  the service is registered, the command is not: the run stops there (exit 79)
      missing: no service  no service of the row is registered: the run stops when the game opens it (exit 79)"""
    ifaces = {r["interface"] for r in rows}
    for r in rows:
        a = host.answer(r["interface"], int(r["command"]), ifaces)
        if a is not None:
            r["name"], r["host"] = a.name, "tested" if a.tested else "answered"
        else:
            registered = any(n in host.services for n in r["service"].split(", "))
            r["name"], r["host"] = "", "missing: no command" if registered else "missing: no service"


def read_table(path: Path) -> list[dict[str, str]]:
    with path.open(encoding="utf-8", newline="") as f:
        reader = csv.DictReader(f, delimiter="\t", quoting=csv.QUOTE_NONE)
        if reader.fieldnames != TABLE_COLUMNS:
            raise SystemExit(f"{path}: expected the columns {' '.join(TABLE_COLUMNS)}")
        return list(reader)


def check_table(root: Path, path: Path) -> list[str]:
    """What is wrong with the versioned table as it stands, without the game: its shape, and its host columns against
    the runtime of this tree."""
    if not path.exists():
        return [f"{path.name}: missing (tools/survey/surface.py --write, with a game copy)"]
    rows = read_table(path)
    errors, seen = [], set()
    for n, r in enumerate(rows, 2):
        key = (r["interface"], r["command"])
        if key in seen:
            errors.append(f"{path.name}:{n}: {key[0]} {key[1]} twice")
        seen.add(key)
        if not r["command"].isdigit() or r["game"] not in GAME_STATES or r["host"] not in HOST_STATES:
            errors.append(f"{path.name}:{n}: a command, game or host value outside the table's vocabulary")
    if errors:
        return errors
    fresh = [dict(r) for r in rows]
    apply_host(sf_runtime.Host.read(root), fresh)
    stale = [(old, new) for old, new in zip(rows, fresh, strict=True) if old != new]
    for old, new in stale[:10]:
        errors.append(f"{path.name}: {old['interface']} {old['command']} says host `{old['host']}` name "
                      f"`{old['name']}`, the runtime gives `{new['host']}` `{new['name']}`")
    if stale:
        errors.append(f"{path.name}: {len(stale)} rows are not what the runtime answers now: run "
                      f"tools/survey/surface.py --refresh-host")
    return errors


# ---- output

def write_tsv(path: Path, columns: list[str], rows: list[dict[str, str]]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("w", encoding="utf-8", newline="") as f:
        w = csv.DictWriter(f, fieldnames=columns, delimiter="\t", lineterminator="\n")
        w.writeheader()
        w.writerows(rows)


def table_text(rows: list[dict[str, str]]) -> str:
    lines = ["\t".join(TABLE_COLUMNS)]
    lines += ["\t".join(r[c] for c in TABLE_COLUMNS) for r in rows]
    return "\n".join(lines) + "\n"


def write_build(s: Surface, out: Path, reports: sf_runtime.Reports) -> dict[str, int]:
    sdk = s.sdk

    def name_of(f: int) -> str:
        return sdk.export_at.get(f, f"sdk+{f:#x}")

    rows = []
    roots_of = {n: s.roots_of(n) for n in s.imported() if n not in s.overrides}
    for n, e in sorted(s.services.items()):
        state = ("not allowed by the NPDM" if not allowed(n, s.npdm) else "open only" if s.host.services.get(n)
                 else "answered" if n in s.host.services else "missing")
        # the imports the walk leads from to a function that takes the name: who makes the SDK open the service
        fns = s.reaching(e["openers"]) if e["game"] and allowed(n, s.npdm) else set()
        by = sorted(name for name, r in roots_of.items() if r & fns)
        rows.append({"service": n, "npdm": "yes" if allowed(n, s.npdm) else "no", "game": "yes" if e["game"] else "no",
                     "host": state, "roots": ", ".join(sorted(e["roots"])),
                     "interfaces": str(len(e["interfaces"])), "openers": ", ".join(name_of(f) for f in e["openers"]),
                     "imports": f"{len(by)}: " + " ".join(by[:12]) if by else ""})
    for n in s.npdm:
        if n not in s.services and not n.endswith("*"):
            rows.append({"service": n, "npdm": "yes", "game": "no",
                         "host": "answered" if n in s.host.services else "missing", "roots": "", "interfaces": "0",
                         "openers": "(the SDK holds no client for this name)", "imports": ""})
    write_tsv(out / "services.tsv", list(rows[0]) if rows else ["service"], rows)

    cmd_rows = []
    for r in s.table_rows():
        key = (r["interface"], int(r["command"]))
        seen = reports.ipc.get(key)
        cmd_rows.append({**r, "name": r["name"] or (seen[1] if seen else ""), "reached": str(seen[0]) if seen else "",
                         "log": seen[2] if seen else "", "via": " ".join(sorted(s.via.get(key, ()))[:6])})
    write_tsv(out / "commands.tsv", TABLE_COLUMNS + ["reached", "log", "via"], cmd_rows)

    svc_rows = []
    for num, fn in sorted(s.wrappers.items()):
        name, state = s.host.svcs.get(num, ("", "no row"))
        seen = reports.svc.get(num)
        svc_rows.append({"svc": f"{num:#04x}", "name": name, "game": "yes" if fn in s.reached else "no",
                         "host": state, "reached": str(seen[0]) if seen else "", "log": seen[1] if seen else ""})
    write_tsv(out / "svc.tsv", ["svc", "name", "game", "host", "reached", "log"], svc_rows)

    imports = s.import_facts()
    write_tsv(out / "imports.tsv", list(imports[0]) if imports else ["symbol"], imports)

    send_rows = []
    for f in s.other_senders():
        sh = s.shapes.get(f)
        send_rows.append({"function": name_of(f), "library": s.libs.of(f),
                          "protocol": "not recovered" if sh is None else "TIPC" if sh.tipc else "CMIF",
                          "command": "" if sh is None else str(sh.id_const) if sh.id_const is not None
                          else f"argument {sh.id_arg}",
                          "request": sh.text() if sh else "", "game": "yes" if f in s.reached else "no"})
    write_tsv(out / "senders.tsv", ["function", "library", "protocol", "command", "request", "game"], send_rows)
    return {"services": len(rows), "commands": len(cmd_rows), "svcs": len(svc_rows), "imports": len(imports),
            "tipc": len(send_rows)}


def summary(s: Surface, reports: sf_runtime.Reports) -> list[str]:
    rows = s.table_rows()
    total = sum(len(c) for c in s.commands.values())
    lines = [
        f"sdk: {len(s.proxies)} proxy classes, {len(s.commands)} interfaces, {total} commands "
        f"({sum(s.unresolved.values())} more slots reach no request), {len(s.builders)} request builders "
        f"({len(s.shapes)} with a recovered shape)",
        f"services: {len(s.npdm)} names in the NPDM, {sum(1 for n in s.services if allowed(n, s.npdm))} of them with "
        f"a client in the SDK, {sum(1 for n, e in s.services.items() if e['game'] and allowed(n, s.npdm))} opened by "
        f"code the game's imports reach, {sum(1 for n in s.npdm if n in s.host.services)} registered by the host",
        f"commands behind the allowed services: {len(rows)} on {len({r['interface'] for r in rows})} interfaces",
    ]
    for want in GAME_STATES:
        part = [r for r in rows if r["game"] == want]
        lines.append(f"  game={want}: {len(part)} commands, {sum(1 for r in part if r['host'] == 'tested')} tested, "
                     f"{sum(1 for r in part if r['host'] == 'answered')} answered without a test, "
                     f"{sum(1 for r in part if r['host'].startswith('missing'))} missing")
    keys = {(r["interface"], int(r["command"])): r for r in rows}
    seen = [k for k in reports.ipc if k[0].startswith("nn")]
    how = {w: sum(1 for k in seen if k in keys and keys[k]["game"] == w) for w in GAME_STATES}
    lost = sorted(k for k in seen if k in keys and keys[k]["game"] in ("open", "no"))
    unknown = sorted(k for k in seen if k not in keys)
    lines.append(f"runs: {reports.runs} logs, {len(seen)} interface commands reached ({how}); {len(lost)} of them "
                 f"the static walk found no caller for, {len(unknown)} not in the table")
    lines += [f"  no caller found: {i} {c}" for i, c in lost[:20]]
    lines += [f"  not in the table: {i} {c}" for i, c in unknown[:20]]
    used = sorted(num for num, fn in s.wrappers.items() if fn in s.reached)
    todo = [num for num in used if s.host.svcs.get(num, ("", "todo"))[1] != "kernel"]
    other = s.other_senders()
    blind = [f for f in other if f in s.reached and f not in s.shapes]
    by_lib: dict[str, int] = defaultdict(int)
    for f in blind:
        by_lib[s.libs.of(f)] += 1
    lines.append(f"senders outside the proxies: {len(other)}, {sum(1 for f in other if f in s.reached)} within reach, "
                 f"{len(blind)} of those with no request recovered: "
                 + ", ".join(f"{lib} {n}" for lib, n in sorted(by_lib.items(), key=lambda kv: -kv[1])))
    lines.append(f"svc: {len(s.wrappers)} wrappers, {len(used)} within reach of the game's imports, "
                 f"{len(todo)} of those without a handler: {' '.join(f'{n:#04x}' for n in todo)}; "
                 f"{len(reports.svc)} reached by runs")
    return lines


# doc: docs/dev/reference/system-surface.md#coverage-rows-proved-lifted
def prove_lifted(s: Surface, table: Path) -> int:
    """Turn `todo` import rows into `lifted` where the code proves the function needs nothing more of the host:
      - the name is a function a game module defines (so the loader binds it to that module's lifted code);
      - no override replaces it, and its row is not a trap;
      - nothing its code can reach (direct calls, taken addresses, pointer tables) writes a request, and every SVC
        it can reach has a `kernel` row;
      - nothing it can reach is a virtual call made by a library that holds service proxies (a call through a
        proxy's vtable is not an edge the walk sees, so such a call could be a command: those rows stay `todo`
        for a person), and the name itself is not of such a library;
      - it is not an `nvn*` name: the host is the NVN2 driver, so sdk's own code for one is not what runs.
    Returns the number of rows changed."""
    import make as coverage_make  # noqa: PLC0415

    client_libs = s.client_libraries()
    facts = {r["symbol"]: r for r in s.import_facts()}
    rows = coverage_make.read_coverage(table)
    changed = 0
    for (kind, symbol), row in rows.items():
        f = facts.get(symbol)
        if kind != "import" or row["state"] != "todo" or f is None or f["override"] or f["kind"] != "code":
            continue
        if "trap" in row["note"] or f["library"] in client_libs:
            continue
        if re.match(r"(_Z\d+)?nvn", symbol):       # the graphics boundary is the host's (decision 0007), not sdk's
            continue
        svcs = [int(x, 16) for x in f["svcs"].split()]
        if f["ipc"] or any(s.host.svcs.get(n, ("", "todo"))[1] != "kernel" for n in svcs):
            continue
        row["state"] = "lifted"
        row["where"] = "recomp/gen.py;runtime/core/loader/link.c"
        row["test"] = "tests/test_lift_diff.py"
        reach = "no SVC" if not svcs else "SVCs " + " ".join(f"{n:#04x}" for n in svcs) + " (kernel rows)"
        row["note"] = (f"{f['defined']}'s own code, lifted; bound by name at load; its code reaches no IPC request "
                       f"and {reach} (tools/survey/surface.py --prove-lifted)")
        changed += 1
    ordered = sorted(rows.values(), key=lambda r: (coverage_make.KINDS.index(r["kind"]), r["namespace"], r["symbol"]))
    coverage_make.write_coverage(table, ordered)
    return changed


def gather_reports(s: Surface, folders: list[Path]) -> sf_runtime.Reports:
    """The reports of every folder as one, with the runtime's interface labels turned into the SDK's names."""
    reports = sf_runtime.Reports()
    for logs in folders:
        r = sf_runtime.read_reports(logs)
        reports.runs += r.runs
        for (label, cmd), v in r.ipc.items():
            k = (s.sdk_name(label), cmd)
            if k not in reports.ipc or v[0] > reports.ipc[k][0]:
                reports.ipc[k] = v
        for k, v in r.svc.items():
            if k not in reports.svc or v[0] > reports.svc[k][0]:
                reports.svc[k] = v
    return reports


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--game", type=Path, default=ROOT / "build" / "game" / "1.1.1")
    ap.add_argument("--out", type=Path, default=ROOT / "build" / "survey" / "surface")
    ap.add_argument("--logs", type=Path, action="append", help="folders of run logs (default build/logs)")
    ap.add_argument("--table", type=Path, default=ROOT / "docs" / "system-surface.tsv")
    ap.add_argument("--write", action="store_true", help="write --table")
    ap.add_argument("--check", action="store_true", help="fail when --table is not what this run would write")
    ap.add_argument("--prove-lifted", action="store_true", help="update docs/coverage.tsv (see prove_lifted)")
    ap.add_argument("--check-host", action="store_true",
                    help="no game needed: fail when --table's shape or host columns are not this tree's (the gate)")
    ap.add_argument("--refresh-host", action="store_true",
                    help="no game needed: rewrite the name and host columns of --table from this tree's runtime")
    args = ap.parse_args(argv)
    if args.refresh_host:
        rows = read_table(args.table)
        apply_host(sf_runtime.Host.read(ROOT), rows)
        args.table.write_text(table_text(rows), encoding="utf-8", newline="\n")
        print(f"surface: refreshed the host columns of {args.table.name} ({len(rows)} rows)")
        return 0
    if args.check_host:
        errors = check_table(ROOT, args.table)
        for e in errors:
            print(f"error: {e}")
        if not errors:
            rows = read_table(args.table)
            missing = sum(1 for r in rows if r["host"].startswith("missing") and r["game"] in ("yes", "indirect"))
            print(f"surface: {args.table.name}: {len(rows)} commands, "
                  f"{sum(1 for r in rows if not r['host'].startswith('missing'))} answered, "
                  f"{missing} that the game's imports lead to still missing")
        return 1 if errors else 0
    if not (args.game / "exefs" / "sdk").exists():
        print(f"surface: no game copy at {args.game} (exefs/sdk): nothing to survey", file=sys.stderr)
        return 1
    s = Surface(args.game, ROOT)
    reports = gather_reports(s, args.logs or [ROOT / "build" / "logs"])
    counts = write_build(s, args.out, reports)
    print(f"surface: wrote {args.out} ({', '.join(f'{v} {k}' for k, v in counts.items())})")
    for line in summary(s, reports):
        print(line)
    text = table_text(s.table_rows())
    if args.write:
        args.table.write_text(text, encoding="utf-8", newline="\n")
        print(f"surface: wrote {args.table}")
    if args.check and (not args.table.exists() or args.table.read_text(encoding="utf-8") != text):
        print(f"error: {args.table} is not what the survey gives: run tools/survey/surface.py --write")
        return 1
    if args.prove_lifted:
        n = prove_lifted(s, ROOT / "docs" / "coverage.tsv")
        print(f"surface: {n} rows of docs/coverage.tsv proved lifted")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
