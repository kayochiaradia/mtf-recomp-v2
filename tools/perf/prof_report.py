"""What the sampling profiler saw, named: reads <log>-prof.bin (`--prof 1`), resolves its addresses after the run and
prints, per thread, the functions with the most samples (self and inclusive), and per slow frame what every thread
was doing.

doc: docs/dev/reference/profiler.md#reading-a-profile

Why: the runtime writes raw return addresses and the modules' load addresses only (runtime/core/base/prof.c): naming
them inside the game would cost the game. Here a host function gets the executable's own symbol (llvm-nm) or a
system library's export; a lifted function, named f_<guest address> in the executable, gets its guest module and
offset (main / sdk / nro0, from build/generated/<version>/layout.json) and, when the game's copy is in build/game,
the module's exported name (sdk+0x149c70 is then nn::...).

The file: the 8 bytes "MTFPROF1", then records of a kind byte, a u32 payload length and the payload, little endian:
  I info     u32 version, interval_us, pid; u64 slow_ns, frame_lo, frame_hi, unix_ns
  M module   u64 base, size; then its path (UTF-8)
  T thread   u32 tid; then the system's name, NUL, the runtime's label (guest threads: name and priority), NUL
  N node     u32 id, parent; u64 pc. A chain is its innermost node; parent 0 is the outermost frame's.
  S sample   u64 t, cpu_ns; u32 tid, node, frame; u8 flags
  R run      u64 t0, t1, cpu_ns; u32 tid, node, frame, n; u8 flags: n samples of a waiting thread, same chain,
             spread evenly over [t0, t1]
  F frame    u64 frame, t: the game presented `frame` at t
  K kept     u64 t0, t1, frame: (--prof-slow) a slow frame's window, whose samples were kept
  E end      u64 rounds, samples, idle, dropped, nodes, sampler_cpu_ns, round_ns_sum, round_ns_max, wall_ns, threads
Times are ns from the profiler's start; cpu_ns is the thread's CPU time at the sample; a sample's frame is the one
being made (the last presented + 1). flags: 1 waiting (the thread used no CPU since its previous sample, it was not
stopped), 2 cut (the unwind stopped early).

Run: uv run python tools/perf/prof_report.py build/logs/<run>-prof.bin [--top 20] [--threads 8] [--thread TEXT]
     [--frames LO-HI] [--slow MS] [--hitches N] [--folded FILE] [--exe FILE] [--layout FILE] [--json FILE]
"""

from __future__ import annotations

import argparse
import bisect
import json
import os
import re
import shutil
import struct
import subprocess
import sys
from collections import Counter, defaultdict
from dataclasses import dataclass, field
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
MAGIC = b"MTFPROF1"
WAIT, CUT = 1, 2
LIFTED = re.compile(r"^f_([0-9a-f]{9,16})$")
SYSTEM_DIRS = ("/windows/", "/lib/", "/usr/lib", "/lib64/")  # in a path in lower case with forward slashes

FORMATS = {
    "I": struct.Struct("<IIIQQQQ"),
    "M": struct.Struct("<QQ"),
    "T": struct.Struct("<I"),
    "N": struct.Struct("<IIQ"),
    "S": struct.Struct("<QQIIIB"),
    "R": struct.Struct("<QQQIIIIB"),
    "F": struct.Struct("<QQ"),
    "K": struct.Struct("<QQQ"),
    "E": struct.Struct("<10Q"),
}
END_FIELDS = ("rounds", "samples", "idle", "dropped", "nodes", "sampler_cpu_ns", "round_ns_sum", "round_ns_max",
              "wall_ns", "threads")


class ProfError(ValueError):
    pass


@dataclass
class Profile:
    info: dict[str, int] = field(default_factory=dict)
    modules: list[tuple[int, int, str]] = field(default_factory=list)
    threads: dict[int, tuple[str, str]] = field(default_factory=dict)
    nodes: dict[int, tuple[int, int]] = field(default_factory=dict)
    # busy samples: (t, cpu_ns, tid, node, frame, flags); waiting runs: (t0, t1, cpu_ns, tid, node, frame, n, flags)
    samples: list[tuple[int, int, int, int, int, int]] = field(default_factory=list)
    runs: list[tuple[int, int, int, int, int, int, int, int]] = field(default_factory=list)
    frames: list[tuple[int, int]] = field(default_factory=list)
    kept: list[tuple[int, int, int]] = field(default_factory=list)
    end: dict[str, int] = field(default_factory=dict)
    cut_short: bool = False


def read_profile(data: bytes) -> Profile:
    """Parses a whole file. A file cut short (the run died) is read up to its last whole record."""
    if data[:8] != MAGIC:
        raise ProfError("not a profiler file (no MTFPROF1 at the start)")
    p = Profile()
    o, n = 8, len(data)
    while o + 5 <= n:
        kind = chr(data[o])
        size = struct.unpack_from("<I", data, o + 1)[0]
        a = o + 5
        if a + size > n:
            p.cut_short = True
            break
        f = FORMATS.get(kind)
        if f is None or size < f.size:
            raise ProfError(f"record {kind!r} at {o:#x}: unknown kind or {size} bytes")
        v = f.unpack_from(data, a)
        rest = data[a + f.size : a + size]
        if kind == "S":
            p.samples.append(v)
        elif kind == "R":
            p.runs.append(v)
        elif kind == "N":
            p.nodes[v[0]] = (v[1], v[2])
        elif kind == "F":
            p.frames.append(v)
        elif kind == "M":
            p.modules.append((v[0], v[1], rest.decode("utf-8", "replace")))
        elif kind == "T":
            parts = rest.split(b"\0")
            name = parts[0].decode("utf-8", "replace") if parts else ""
            label = parts[1].decode("utf-8", "replace") if len(parts) > 1 else ""
            p.threads[v[0]] = (name, label)
        elif kind == "K":
            p.kept.append(v)
        elif kind == "I":
            p.info = dict(zip(("version", "interval_us", "pid", "slow_ns", "frame_lo", "frame_hi", "unix_ns"), v,
                              strict=True))
        elif kind == "E":
            p.end = dict(zip(END_FIELDS, v, strict=True))
        o = a + size
    if not p.end:
        p.cut_short = True
    p.frames.sort(key=lambda r: r[1])
    return p


# ---- names
def _tool(name: str) -> str | None:
    """llvm-nm / llvm-cxxfilt: $MTF_NM's folder, then beside the clang tools/cpu/toolchain.py finds, then PATH."""
    exe = name + (".exe" if sys.platform == "win32" else "")
    dirs = []
    if os.environ.get("MTF_NM"):
        dirs.append(Path(os.environ["MTF_NM"]).parent)
    sys.path.insert(0, str(ROOT / "tools" / "cpu"))
    try:
        from toolchain import find_clang

        clang = find_clang()
        if clang:
            dirs.append(Path(clang).parent)
    except ImportError:
        pass
    finally:
        sys.path.pop(0)
    for d in dirs:
        if (d / exe).is_file():
            return str(d / exe)
    return shutil.which(name)


def pe_image(path: Path) -> tuple[int, list[tuple[int, str]]]:
    """A PE file's preferred image base and its exports as (rva, name), forwarders left out."""
    b = path.read_bytes()
    pe = struct.unpack_from("<I", b, 0x3C)[0]
    if b[pe : pe + 4] != b"PE\0\0":
        raise ProfError(f"{path}: not a PE file")
    nsec = struct.unpack_from("<H", b, pe + 6)[0]
    opt_size = struct.unpack_from("<H", b, pe + 20)[0]
    opt = pe + 24
    magic = struct.unpack_from("<H", b, opt)[0]
    base = struct.unpack_from("<Q", b, opt + 24)[0] if magic == 0x20B else struct.unpack_from("<I", b, opt + 28)[0]
    dirs = opt + (112 if magic == 0x20B else 96)
    exp_rva, exp_size = struct.unpack_from("<II", b, dirs)
    secs = [struct.unpack_from("<IIII", b, opt + opt_size + 40 * i + 8) for i in range(nsec)]  # vsize, va, rawsize, raw

    def off(rva: int) -> int:
        for vsize, va, rsize, raw in secs:
            if va <= rva < va + max(vsize, rsize):
                return raw + rva - va
        raise ProfError(f"{path}: rva {rva:#x} in no section")

    out: list[tuple[int, str]] = []
    if exp_rva:
        e = off(exp_rva)
        nfun, nnames, afun, anames, aords = struct.unpack_from("<IIIII", b, e + 20)
        funcs = struct.unpack_from(f"<{nfun}I", b, off(afun)) if nfun else ()
        names = struct.unpack_from(f"<{nnames}I", b, off(anames)) if nnames else ()
        ords = struct.unpack_from(f"<{nnames}H", b, off(aords)) if nnames else ()
        for nm, od in zip(names, ords, strict=True):
            rva = funcs[od]
            if exp_rva <= rva < exp_rva + exp_size:
                continue  # a forwarder: the code is another library's
            s = off(nm)
            out.append((rva, b[s : b.index(b"\0", s)].decode("ascii", "replace")))
    return base, out


def elf_lowest_load(path: Path) -> int:
    b = path.read_bytes()[:65536]
    if b[:4] != b"\x7fELF":
        raise ProfError(f"{path}: not an ELF file")
    phoff = struct.unpack_from("<Q", b, 0x20)[0]
    phsz, phn = struct.unpack_from("<HH", b, 0x36)
    loads = [struct.unpack_from("<Q", b, phoff + i * phsz + 16)[0] for i in range(phn)
             if struct.unpack_from("<I", b, phoff + i * phsz)[0] == 1]
    return min(loads, default=0)


def nm_symbols(path: Path) -> list[tuple[int, str]]:
    """The file's own symbol table (code symbols, addresses as in the file)."""
    nm = _tool("llvm-nm") or _tool("nm")
    if not nm:
        return []
    r = subprocess.run([nm, "--defined-only", str(path)], capture_output=True, text=True, errors="replace")
    out = []
    for line in r.stdout.splitlines():
        parts = line.split(None, 2)
        if len(parts) == 3 and parts[1] in "TtWw":
            out.append((int(parts[0], 16), parts[2]))
    return out


def demangle(names: list[str]) -> dict[str, str]:
    tool = _tool("llvm-cxxfilt")
    mangled = [n for n in names if n.startswith("_Z")]
    if not tool or not mangled:
        return {}
    r = subprocess.run([tool], input="\n".join(mangled), capture_output=True, text=True, errors="replace")
    return dict(zip(mangled, r.stdout.splitlines(), strict=False))


@dataclass
class GuestModule:
    name: str
    base: int
    size: int
    names: list[tuple[int, int, str]] = field(default_factory=list)  # (offset, size, name), sorted


def guest_modules(layout: Path | None, game_dir: Path | None) -> list[GuestModule]:
    """The guest modules of layout.json, with the names each exports when the game's copy is there."""
    if not layout or not layout.is_file():
        return []
    mods = [GuestModule(m["name"], int(m["base"], 16), int(m["size"], 16))
            for m in json.loads(layout.read_text(encoding="utf-8"))["modules"]]
    if not game_dir or not game_dir.is_dir():
        return mods
    sys.path.insert(0, str(ROOT / "recomp"))
    try:
        from nro import Nro
        from nso import Nso, NsoError
    finally:
        sys.path.pop(0)
    files = {"main": game_dir / "exefs" / "main", "sdk": game_dir / "exefs" / "sdk"}
    nros = sorted((game_dir / "nro").glob("*.nro")) if (game_dir / "nro").is_dir() else []
    if nros:
        files["nro0"] = nros[0]
    for m in mods:
        f = files.get(m.name)
        if not f or not f.is_file():
            continue
        try:
            mod = (Nro if f.suffix == ".nro" else Nso).from_file(f, verify=False)
        except (NsoError, OSError):
            continue
        ex = sorted((s[3], s[4], s[0]) for s in mod.exports() if (s[1] & 0xF) == 2)  # STT_FUNC
        nice = demangle([e[2] for e in ex])
        m.names = [(o, sz, nice.get(n, n)) for o, sz, n in ex]
    return mods


class Namer:
    """pc -> a function's name. Tables are (start, name) sorted by start, in run-time addresses."""

    def __init__(self, profile: Profile, exe: Path | None = None, guests: list[GuestModule] | None = None,
                 tables: dict[str, list[tuple[int, str]]] | None = None):
        self.mods = sorted(profile.modules)
        self.starts = [m[0] for m in self.mods]
        self.guests = guests or []
        self.exe_override = exe
        self.tables: dict[str, tuple[list[int], list[str]]] = {}
        self.preloaded = tables or {}
        self.cache: dict[int, str] = {}

    def module_of(self, pc: int) -> tuple[int, int, str] | None:
        i = bisect.bisect_right(self.starts, pc) - 1
        if i >= 0 and pc < self.mods[i][0] + self.mods[i][1]:
            return self.mods[i]
        return None

    def _table(self, mod: tuple[int, int, str]) -> tuple[list[int], list[str]]:
        base, _, path = mod
        if path in self.tables:
            return self.tables[path]
        syms: list[tuple[int, str]] = []
        if path in self.preloaded:
            syms = [(base + a, n) for a, n in self.preloaded[path]]
        else:
            f = Path(path)
            if self.exe_override and is_exe(path):
                f = self.exe_override
            try:
                if f.is_file():
                    head = f.read_bytes()[:4]
                    if head[:2] == b"MZ":
                        image_base, exports = pe_image(f)
                        syms = [(base + rva, n) for rva, n in exports]
                        if is_exe(path):
                            syms += [(base + a - image_base, n) for a, n in nm_symbols(f)]
                    elif head == b"\x7fELF":
                        low = elf_lowest_load(f)
                        syms = [(base + a - low, n) for a, n in nm_symbols(f)]
            except (OSError, ProfError, struct.error):
                syms = []
        syms.sort()
        t = ([s[0] for s in syms], [s[1] for s in syms])
        self.tables[path] = t
        return t

    def guest(self, addr: int) -> str:
        for g in self.guests:
            if g.base <= addr < g.base + g.size:
                off = addr - g.base
                name = ""
                if g.names:
                    i = bisect.bisect_right(g.names, (off, 1 << 62, "")) - 1
                    if i >= 0:
                        o, sz, n = g.names[i]
                        if off == o or off < o + max(sz, 1):
                            name = " " + n
                return f"{g.name}+{off:#x}{name}"
        return f"guest {addr:#x}"

    def name(self, pc: int, caller: bool = False) -> str:
        """The function holding pc; a caller's pc is a return address, looked up one byte before."""
        key = pc - 1 if caller else pc
        if key in self.cache:
            return self.cache[key]
        mod = self.module_of(key)
        if mod is None:
            out = f"?{pc:#x}"
        else:
            starts, names = self._table(mod)
            i = bisect.bisect_right(starts, key) - 1
            short = Path(mod[2].replace("\\", "/")).name
            if i < 0:
                out = f"{short}+{key - mod[0]:#x}"
            else:
                n = names[i]
                m = LIFTED.match(n)
                if m:
                    out = self.guest(int(m.group(1), 16))
                elif is_exe(mod[2]):
                    out = n
                else:
                    out = f"{short}!{n}"
        self.cache[key] = out
        return out

    def is_system(self, pc: int) -> bool:
        mod = self.module_of(pc)
        low = mod[2].lower().replace("\\", "/") if mod else ""
        return any(d in low for d in SYSTEM_DIRS)


def is_exe(path: str) -> bool:
    n = Path(path.replace("\\", "/")).name.lower()
    return n.startswith("mtf-recomp")


# ---- the report
class Chains:
    def __init__(self, p: Profile, namer: Namer):
        self.p, self.namer = p, namer
        self.memo: dict[int, list[int]] = {}

    def pcs(self, node: int) -> list[int]:
        """Innermost first."""
        if node in self.memo:
            return self.memo[node]
        out, n, guard = [], node, 0
        while n and guard < 4096:
            parent, pc = self.p.nodes.get(n, (0, 0))
            out.append(pc)
            n, guard = parent, guard + 1
        self.memo[node] = out
        return out

    def names(self, node: int) -> list[str]:
        return [self.namer.name(pc, i > 0) for i, pc in enumerate(self.pcs(node))]


def thread_name(p: Profile, tid: int) -> str:
    name, label = p.threads.get(tid, ("", ""))
    if label and name and not label.startswith(name):
        return f"{label} [{name}]"
    return label or name or f"thread {tid}"


def frame_of(p: Profile, t: int, presents: list[int] | None = None) -> int:
    ts = presents if presents is not None else [f[1] for f in p.frames]
    i = bisect.bisect_left(ts, t)
    return (p.frames[i - 1][0] + 1) if i > 0 else (p.frames[0][0] if p.frames else 0)


def slow_frames(p: Profile, slow_ms: float) -> list[tuple[int, int, int]]:
    """(t0, t1, frame) of every frame whose gap from the previous present is at least slow_ms; the slow-frame
    windows the runtime kept (K) when it ran with --prof-slow and slow_ms is 0."""
    if not slow_ms and p.kept:
        return [(t0, t1, f) for t0, t1, f in p.kept]
    out = []
    lim = slow_ms * 1e6 if slow_ms else 100e6
    for (_, a), (f, b) in zip(p.frames, p.frames[1:], strict=False):
        if b - a >= lim:
            out.append((a, b, f))
    return out


def run_weight(r: tuple, t0: int, t1: int) -> float:
    """The part of a waiting run's n samples inside [t0, t1)."""
    a, b, n = r[0], r[1], r[6]
    if b <= a:
        return float(n) if t0 <= a < t1 else 0.0
    lo, hi = max(a, t0), min(b, t1)
    return n * max(0, hi - lo) / (b - a) if hi > lo else 0.0


def top_tables(ch: Chains, sel: list[tuple]) -> tuple[Counter, Counter, int]:
    self_c: Counter = Counter()
    incl: Counter = Counter()
    for s in sel:
        names = ch.names(s[3])
        if not names:
            continue
        self_c[names[0]] += 1
        for nm in set(names):
            incl[nm] += 1
    return self_c, incl, len(sel)


def module_shares(ch: Chains, namer: Namer, sel: list[tuple]) -> Counter:
    c: Counter = Counter()
    for s in sel:
        pcs = ch.pcs(s[3])
        if not pcs:
            continue
        nm = namer.name(pcs[0])
        mod = namer.module_of(pcs[0])
        if nm.startswith(("main+", "sdk+", "nro0+")):
            c["lifted " + nm.split("+")[0]] += 1
        elif mod and is_exe(mod[2]):
            c["runtime"] += 1
        elif mod:
            c[Path(mod[2].replace("\\", "/")).name] += 1
        else:
            c["?"] += 1
    return c


def describe_wait(ch: Chains, namer: Namer, node: int, depth: int = 4) -> str:
    """A waiting chain: its first frames outside the system's libraries (where in the runtime or game it waits)."""
    pcs = ch.pcs(node)
    names = ch.names(node)
    i = 0
    while i < len(pcs) - 1 and namer.is_system(pcs[i]):
        i += 1
    lead = names[0] if i else ""
    picked = names[i : i + depth]
    return (f"{lead} <- " if lead else "") + " <- ".join(picked)


def report(p: Profile, namer: Namer, args: argparse.Namespace, out=sys.stdout) -> dict:
    ch = Chains(p, namer)
    res: dict = {"threads": {}, "hitches": []}
    end, info = p.end, p.info
    wall = end.get("wall_ns", 0) / 1e9
    rounds = end.get("rounds", 0)
    print(f"prof: interval {info.get('interval_us', 0)} us; {wall:.1f} s; {end.get('samples', 0)} samples "
          f"({end.get('idle', 0)} of waiting threads) of {end.get('threads', len(p.threads))} threads; "
          f"{len(p.samples)} busy samples and {sum(r[6] for r in p.runs)} waiting in the file; {len(p.frames)} presents"
          + (" ; FILE CUT SHORT (the run ended before the profiler)" if p.cut_short else ""), file=out)
    if rounds:
        print(f"prof: overhead: {rounds} rounds, mean {end['round_ns_sum'] / rounds / 1e3:.0f} us, longest "
              f"{end['round_ns_max'] / 1e6:.2f} ms; the sampler thread used {end['sampler_cpu_ns'] / 1e9:.2f} s of CPU "
              f"({100 * end['sampler_cpu_ns'] / max(1, end['wall_ns']):.1f} % of one core)", file=out)
    res["overhead"] = end
    lo, hi = parse_range(args.frames)
    busy = [s for s in p.samples if lo <= s[4] < hi]
    want = (args.thread or "").lower()
    by_thread: dict[int, list] = defaultdict(list)
    for s in busy:
        by_thread[s[2]].append(s)
    waits: Counter = Counter()
    for r in p.runs:
        if lo <= r[5] < hi:
            waits[r[3]] += r[6]
    tids = sorted(by_thread, key=lambda t: -len(by_thread[t]))
    if want:
        tids = [t for t in tids if want in thread_name(p, t).lower()]
    total = len(busy)
    print(f"\nbusy samples by thread ({total} in frames {lo}..{hi - 1 if hi < 1 << 62 else 'end'}):", file=out)
    print(f"  {'busy':>7} {'share':>6} {'waiting':>8}  thread", file=out)
    for t in tids[: max(args.threads * 3, 20)]:
        print(f"  {len(by_thread[t]):>7} {100 * len(by_thread[t]) / max(1, total):>5.1f}% {waits[t]:>8}  "
              f"{thread_name(p, t)}", file=out)
    shares = module_shares(ch, namer, busy)
    print("\nbusy samples by where the innermost frame is:", file=out)
    for k, v in shares.most_common(12):
        print(f"  {v:>7} {100 * v / max(1, total):>5.1f}%  {k}", file=out)
    for t in tids[: args.threads]:
        sel = by_thread[t]
        self_c, incl, n = top_tables(ch, sel)
        print(f"\n== {thread_name(p, t)}: {n} busy samples", file=out)
        print(f"  {'self':>6} {'self%':>6} {'incl%':>6}  function", file=out)
        for nm, c in self_c.most_common(args.top):
            print(f"  {c:>6} {100 * c / n:>5.1f}% {100 * incl[nm] / n:>5.1f}%  {nm}", file=out)
        res["threads"][thread_name(p, t)] = {"busy": n, "self": self_c.most_common(args.top)}
        heavy = [(c, nm) for nm, c in incl.most_common(args.top * 3) if nm not in dict(self_c.most_common(args.top))]
        if heavy:
            print("  inclusive (callers not listed above):", file=out)
            for c, nm in heavy[: args.top // 2 or 5]:
                print(f"         {100 * c / n:>5.1f}%  {nm}", file=out)
    if args.focus:
        focus(ch, [s for s in busy if not want or want in thread_name(p, s[2]).lower()], args, out)
    hitches = slow_frames(p, args.slow)
    if args.frames:
        hitches = [h for h in hitches if lo <= h[2] < hi]
    hitches = sorted(hitches, key=lambda h: h[1] - h[0], reverse=True)[: args.hitches]
    for t0, t1, f in sorted(hitches, key=lambda h: h[2]):
        res["hitches"].append(hitch(p, ch, namer, t0, t1, f, args, out))
    if args.folded:
        write_folded(p, ch, busy, Path(args.folded))
        print(f"\nfolded stacks: {args.folded} (flamegraph.pl / speedscope)", file=out)
    return res


def focus(ch: Chains, sel: list[tuple], args, out) -> None:
    """The chains of the busy samples that pass through a function whose name holds args.focus: where it is called
    from, and what it calls (its callees' share)."""
    want = args.focus.lower()
    chains: Counter = Counter()
    callees: Counter = Counter()
    n = 0
    for s in sel:
        names = ch.names(s[3])
        hit = next((i for i, nm in enumerate(names) if want in nm.lower()), None)
        if hit is None:
            continue
        n += 1
        chains[tuple(names[hit : hit + args.chain_depth])] += 1
        callees[names[hit - 1] if hit else "(itself)"] += 1
    print(f"\nbusy samples through '{args.focus}': {n} of {len(sel)}", file=out)
    print("  what it runs (the frame inside it):", file=out)
    for nm, c in callees.most_common(args.top):
        print(f"    {c:>6} {100 * c / max(1, n):>5.1f}%  {nm}", file=out)
    print("  where it is called from (it first, then its callers):", file=out)
    for names, c in chains.most_common(5):
        print(f"    {c:>6} {100 * c / max(1, n):>5.1f}%  " + " <- ".join(names), file=out)


def present_gap(p: Profile, frame: int) -> float:
    """ms between the presents of frame-1 and frame; 0 when either is missing."""
    ts = {f: t for f, t in p.frames}
    return (ts[frame] - ts[frame - 1]) / 1e6 if frame in ts and frame - 1 in ts else 0.0


def hitch(p: Profile, ch: Chains, namer: Namer, t0: int, t1: int, frame: int, args, out) -> dict:
    sel = [s for s in p.samples if t0 <= s[0] < t1]
    by: dict[int, list] = defaultdict(list)
    for s in sel:
        by[s[2]].append(s)
    wait_by: dict[int, list] = defaultdict(list)
    for r in p.runs:
        if r[1] >= t0 and r[0] < t1:
            wait_by[r[3]].append(r)
    gap = present_gap(p, frame) or (t1 - t0) / 1e6
    print(f"\n#### frame {frame}: {gap:.1f} ms between presents; samples of t {t0 / 1e9:.3f}-{t1 / 1e9:.3f} s "
          f"({(t1 - t0) / 1e6:.0f} ms); {len(sel)} busy samples", file=out)
    rec = {"frame": frame, "ms": gap, "threads": []}
    for tid in sorted(by, key=lambda k: -len(by[k])):
        ss = by[tid]
        cpu = (max(s[1] for s in ss) - min(s[1] for s in ss)) / 1e6 if len(ss) > 1 else 0.0
        self_c = Counter(ch.names(s[3])[0] for s in ss if ch.pcs(s[3]))
        incl: Counter = Counter()
        for s in ss:
            for nm in set(ch.names(s[3])):
                incl[nm] += 1
        wt = sum(run_weight(r, t0, t1) for r in wait_by.get(tid, []))
        print(f"  {thread_name(p, tid)}: {len(ss)} busy samples ({cpu:.0f} ms of CPU between the first and last), "
              f"{wt:.0f} waiting", file=out)
        for nm, c in self_c.most_common(args.hitch_top):
            print(f"      {c:>5} {100 * c / len(ss):>5.1f}%  {nm}", file=out)
        chain = Counter(s[3] for s in ss).most_common(1)
        if chain and len(ss) >= 3:
            names = ch.names(chain[0][0])
            print(f"      hottest chain ({chain[0][1]} samples), innermost first:", file=out)
            for nm in names[: args.chain_depth]:
                print(f"         {nm}", file=out)
            if len(names) > args.chain_depth:
                print(f"         ... {len(names) - args.chain_depth} more", file=out)
        callers = [(c, nm) for nm, c in incl.most_common(40) if c >= len(ss) * 0.5 and nm not in dict(self_c)]
        if callers:
            print("      under (in at least half of the samples): " + "; ".join(
                f"{nm} {100 * c / len(ss):.0f}%" for c, nm in callers[:8]), file=out)
        rec["threads"].append({"thread": thread_name(p, tid), "busy": len(ss), "cpu_ms": cpu,
                               "self": self_c.most_common(args.hitch_top)})
    if args.waiting:
        print("  waiting threads (where each waits):", file=out)
        for tid in sorted(wait_by, key=lambda k: thread_name(p, k)):
            if tid in by:
                continue
            node = max(wait_by[tid], key=lambda r: run_weight(r, t0, t1))[4]
            print(f"      {thread_name(p, tid)}: {describe_wait(ch, namer, node)}", file=out)
    return rec


def write_folded(p: Profile, ch: Chains, sel: list[tuple], path: Path) -> None:
    c: Counter = Counter()
    for s in sel:
        names = ch.names(s[3])
        c[(thread_name(p, s[2]), tuple(reversed(names)))] += 1
    with path.open("w", encoding="utf-8") as f:
        for (t, names), n in c.most_common():
            f.write(";".join([t.replace(";", ","), *[x.replace(";", ",") for x in names]]) + f" {n}\n")


def parse_range(text: str | None) -> tuple[int, int]:
    if not text:
        return 0, 1 << 62
    m = re.fullmatch(r"(\d+)-(\d+)", text)
    if not m or int(m.group(1)) >= int(m.group(2)):
        raise SystemExit(f"prof_report: --frames {text!r} is not LO-HI with LO < HI")
    return int(m.group(1)), int(m.group(2))


def default_layout() -> tuple[Path | None, Path | None]:
    gens = sorted((ROOT / "build" / "generated").glob("*/layout.json"))
    if not gens:
        return None, None
    lay = gens[-1]
    return lay, ROOT / "build" / "game" / lay.parent.name


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("file", type=Path)
    ap.add_argument("--top", type=int, default=20, help="functions per thread table")
    ap.add_argument("--threads", type=int, default=8, help="threads with a table of their own (the busiest)")
    ap.add_argument("--thread", help="only threads whose name holds this text")
    ap.add_argument("--frames", help="only samples of frames LO to HI-1")
    ap.add_argument("--slow", type=float, default=0.0,
                    help="a slow frame is this many ms between presents (default: the run's kept windows, else 100)")
    ap.add_argument("--hitches", type=int, default=12, help="slow frames shown (the longest)")
    ap.add_argument("--hitch-top", type=int, default=6, help="functions per thread in a slow frame")
    ap.add_argument("--chain-depth", type=int, default=14, help="frames of a slow frame's hottest chain")
    ap.add_argument("--waiting", action="store_true", help="in each slow frame, also where every waiting thread waits")
    ap.add_argument("--focus", help="also the chains through the function whose name holds this text: its callers "
                    "and what runs inside it")
    ap.add_argument("--folded", help="write folded stacks of the busy samples here")
    ap.add_argument("--exe", type=Path, help="the executable that ran, when it has moved or been rebuilt since")
    ap.add_argument("--layout", type=Path, help="the guest layout (default: build/generated/<version>/layout.json)")
    ap.add_argument("--game", type=Path, help="the game's copy for guest names (default: build/game/<version>)")
    ap.add_argument("--json", type=Path, help="also write the tables as JSON")
    args = ap.parse_args(argv)
    try:
        p = read_profile(args.file.read_bytes())
    except (OSError, ProfError) as e:
        print(f"prof_report: {e}", file=sys.stderr)
        return 1
    lay, game = default_layout()
    namer = Namer(p, args.exe, guest_modules(args.layout or lay, args.game or game))
    res = report(p, namer, args)
    if args.json:
        args.json.write_text(json.dumps(res, indent=1), encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
