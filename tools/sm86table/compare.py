"""The project's own SM86 table (sm86/table/) checked against a developer's encoding specification on the game's
shaders: every instruction decoded with both, compared field by field, and (--glsl) every program translated to GLSL
with both in this one process and compared byte for byte.

Why: decision 0010's licence line. The own table's rows are written from published sources; the specification is used
here only as a checker that says whether a row decodes the same and where it does not. This tool prints and writes
counts, the own table's class names and the names of the fields that differ: never a row of the specification, and
its output stays under build/ (never committed). Both sides run in the same invocation, so a translator that changes
between runs (sm86/glsl is edited by others) cannot make the comparison unfair.

What is compared (docs/dev/reference/sm86-table.md#how-to-test):
- decoding: whether each side decodes the word to one class, the mnemonic, and every field the own class has or the
  translator reads (enum fields by name, others by value per slot; a ConstBankAddress item by its operand letter);
  the translator's class-name tokens (Ra32, sImmOffset...) must agree too. A field only the specification has and
  the translator never reads is counted, not compared.
- GLSL (--glsl): the decode as the translator's front end sees it (stopping at the first undecodable word), then
  sm86.glsl.translate; the text, or the failure's step and message.
- SPIR-V (--spirv): the whole pipeline (sm86/pipeline.py: decode, GLSL, libshaderc, validation, needs) with each model
  in the same worker; the SPIR-V bytes and the interface description, or the failing step and message. Needs the
  Vulkan SDK.

Usage: uv run python tools/sm86table/compare.py [--shaders build/shaders] [--spec PATH] [--glsl] [--spirv] [--jobs 12]
Writes build/sm86-table/compare-<folder>[-glsl][-spirv].json and .tsv.
"""

from __future__ import annotations

import argparse
import json
import os
import platform
import re
import sys
import time
from collections import Counter, defaultdict
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from sm86.decode import locate  # noqa: E402
from sm86.decode.decoder import Decoded, decode  # noqa: E402
from sm86.decode.spec import EncodingSpec  # noqa: E402
from sm86.decode.table import OwnTable  # noqa: E402
from sm86.front.container import SPH_BYTES  # noqa: E402
from sm86.front.program import ProgramDecoder  # noqa: E402
from sm86.front.store import ShaderStore  # noqa: E402
from sm86.glsl import Options, Unsupported, translate  # noqa: E402

OUT = ROOT / "build" / "sm86-table"
JOBS = 12  # the round-2 brief's limit: at most 12 worker processes

# The class-name tests the translator makes, and the instructions it makes them for: (token, test, mnemonics). "sImm"
# changes LDL/STL's offset only when its top bit (63) is set, so it is compared only then.
TOKENS = (
    ("exact-name", lambda n: n in ("mov__RI", "mov__RR", "r2p__RIR", "tex_scr_urc_"), {"MOV", "R2P", "TEX"}),
    ("bmov_dst64", lambda n: n.startswith("bmov_dst64"), {"BMOV"}),
    ("32i", lambda n: "32i" in n, {"HADD2", "HMUL2", "HFMA2"}),
    ("Ra32", lambda n: n.endswith("Ra32"), {"LDG", "STG"}),
    ("sImmOffset", lambda n: "sImmOffset" in n, {"LDG", "STG"}),
    ("RaNonRZ", lambda n: "RaNonRZ" in n, {"LDG", "STG"}),
    ("sImm", lambda n: "sImm" in n, {"LDL", "STL"}),
    ("hi", lambda n: "hi" in n.split("__")[0].split("_"), {"IMAD", "UIMAD"}),
    ("wide", lambda n: "wide" in n.split("__")[0].split("_"), {"IMAD", "UIMAD"}),
)


def token_differences(own: str, spec: str, mnemonic: str, word: int) -> list[str]:
    out = []
    for token, test, ops in TOKENS:
        if mnemonic in ops and test(own) != test(spec) and (token != "sImm" or word >> 63 & 1):
            out.append(f"class-token-{token}:{'own' if test(own) else 'spec'}")
    return out


# Differences the translator cannot see, each from the translator's own code (which names it reads for the
# instruction) and in its own names; each is still counted ("explained" in the output), never hidden.
# (1) A field of the own table that one translator method does not read: (field:kind, mnemonic) -> why.
EXPLAINED = {
    ("ftz:symbol", "FFMA"): "alu.py reads ftz only in compares (src_cmp: FSETP, FSET, FMNMX), not in ffma",
    ("ftz:symbol", "FMUL"): "alu.py reads ftz only in compares (src_cmp: FSETP, FSET, FMNMX), not in fmul",
    ("dstfmt:symbol", "FRND"): "alu.py frnd reads fmt and rnd, not dstfmt",
    ("Rc:only-own", "LEA"): "alu.py lea reads c only with hilo HI (nak: c is ignored without it and set to RZ)",
    ("URc:only-own", "ULEA"): "alu.py lea reads c only with hilo HI (nak: c is ignored without it and set to RZ)",
}
# (2) Instructions whose translation reads only the names listed (and the guard, Pg / UPg, as every instruction's): a
# difference in any other field of them, whatever it is called, cannot change the translation.
READS_ONLY = {
    "BSSY": (frozenset(), "builder.py NO_OPS; translate.py and subroutines.py name BSSY but read none of its fields"),
    "BAR": (frozenset({"barmode", "Sb"}), "builder.bar reads sym('barmode') and v('Sb') only"),
}
GUARD = frozenset({"Pg", "Pg@not", "UPg", "UPg@not"})


def explained(diff: str, mnemonic: str) -> bool:
    rule = READS_ONLY.get(mnemonic)
    return (diff, mnemonic) in EXPLAINED or (rule is not None and diff.split(":")[0] not in rule[0] | GUARD)


def canonical(name: str) -> str:
    """A ConstBankAddress item by its operand letter: the translator finds it by prefix and `S<x>_bank`."""
    if name.startswith("ConstBankAddress"):
        m = re.search(r"S([abc])_bank", name)
        return f"ConstBankAddress[{m.group(1) if m else '?'}]"
    return name


def _fields(d: Decoded) -> dict[str, tuple]:
    out = {}
    for n, iv in d.fields.items():
        if n == "Opcode":
            continue
        out[canonical(n)] = (tuple(iv.symbols or ()), tuple(v for _, v in iv.slot_values))
    return out


# doc: docs/dev/reference/sm86-table.md#how-to-test-it
# What the translator reads, from its own source (sm86/glsl, sm86/front): the names in its .v/.sv/.sym/.has calls
# and the defaults it gives .v, the names it builds from operand letters and prefixes (R{slot}, UR{slot}, S{slot},
# {name}@negate, {u}Pp...), and every string literal it holds (the enum names it can tell apart).
_CALL = re.compile(r"""\.(v|sv|sym|has)\(["']([A-Za-z0-9_@.]+)["']""")
_DEFAULT = re.compile(r"""\.v\(["']([A-Za-z0-9_@.]+)["'],\s*(PT|RZ|URZ|0x[0-9A-Fa-f]+|\d+)\)""")
_STRING = re.compile(r"""["']([A-Za-z0-9_.]*)["']""")
_DYNAMIC = re.compile(r"^(?:U?R[abcd]2?|S[abc]1?|U?P[gpqruv])(?:@(?:not|negate|absolute|invert))?$")
_FLAG = re.compile(r"@(?:not|negate|absolute|invert)$")
_PRED = re.compile(r"^U?P[gpqruv]$")
_CONST = {"PT": 7, "RZ": 255, "URZ": 63}
# names the translator gives the same meaning, per field: alu.py ROUND (ROUND/RN, FLOOR/RM, CEIL/RP, TRUNC/RZ),
# thread.py SR and alu.py cs2r (SRZ and SR255 both zero), mem.py shared_mem (stride X1 and "" both 1), tex.py
# image access (clamp IGN and "" both accepted)
_SAME = {
    "rnd": {"ROUND": "RN", "FLOOR": "RM", "CEIL": "RP", "TRUNC": "RZ"},
    "SRa": {"SR255": "SRZ"},
    "stride": {"X1": ""},
    "clamp": {"IGN": ""},
}


class Interface:
    """The translator's reading of a decode: which names it reads by symbol, which by value (and with what default),
    which literals it knows."""

    def __init__(self) -> None:
        self.sym: set[str] = set()
        self.read: set[str] = set()
        self.defaults: dict[str, int] = {}
        self.literals: set[str] = set()
        for folder in ("sm86/glsl", "sm86/front"):
            for p in sorted((ROOT / folder).glob("*.py")):
                text = p.read_text(encoding="utf-8")
                for how, name in _CALL.findall(text):
                    (self.sym if how == "sym" else self.read).add(name)
                for name, d in _DEFAULT.findall(text):
                    self.defaults[name] = _CONST[d] if d in _CONST else int(d, 0)
                self.literals.update(_STRING.findall(text))

    def reads(self, name: str) -> bool:
        return name in self.sym or name in self.read or bool(_DYNAMIC.match(name)) or name.startswith("ConstBank")

    def symbol(self, name: str, symbols: tuple[str, ...]) -> object:
        """A field's symbol as the translator can tell it: sym() gives the first name or "" when the field is absent;
        a name it never mentions reads as "" ("no<field>" too: tex.py / attrs.py treat it as ""); SRa by any name."""
        same = _SAME.get(name, {})

        def norm(x: str) -> str:
            x = same.get(x, x)
            return "" if x.lower() == f"no{name.lower()}" or x not in self.literals else x

        if name == "SRa":
            return frozenset(norm(x) for x in symbols) - {""}
        return norm(symbols[0]) if symbols else ""

    def view(self, name: str, f: tuple | None) -> tuple:
        """(how, what) the translator gets for `name` from a decode's field `f` (None when the field is absent)."""
        if name in self.sym:
            return "sym", self.symbol(name, f[0] if f else ())
        if f is None:
            if name in self.defaults:
                return "v", (self.defaults[name],)
            if _FLAG.search(name):
                return "v", (0,)
            if _PRED.match(name):
                return "v", (7,)  # v(name, PT)
            return "absent", None
        return "v", f[1]


# HADD2 / HSETP2 take C's swizzle from iswzB_as_C, else iswzB (alu.py hadd2, hsetp2)
C_SWIZZLE_OPS = {"HADD2", "HSETP2"}


def c_swizzle(iface: Interface, f: dict) -> str:
    """C's swizzle as alu.py hadd2 / hsetp2 read it: sym("iswzB_as_C") or sym("iswzB")."""
    return str(iface.view("iswzB_as_C", f.get("iswzB_as_C"))[1] or iface.view("iswzB", f.get("iswzB"))[1])


def select(iface: Interface, f: dict) -> int:
    """I2F's source part as alu.py i2f reads it: int((bsel or hsel or "B0")[1:])."""
    b = iface.symbol("bsel", f["bsel"][0]) if "bsel" in f else ""
    h = iface.symbol("hsel", f["hsel"][0]) if "hsel" in f else ""
    return int((b or h or "B0")[1:])


_IFACE = None


def compare_word(own, spec, word: int) -> tuple[str, str, str, str, tuple[str, ...]]:
    """(status, own class, spec class, spec mnemonic, differences as 'field:kind'); the caller keeps only the own
    class and, for a word the own table cannot decode, the mnemonic. A difference counts when the translator would see
    it (Interface.view); a field the translator does not read is not compared."""
    assert _IFACE is not None
    do, ds = decode(own, word), decode(spec, word)
    oc, sc = do.cls.name if do.cls else "-", ds.cls.name if ds.cls else "-"
    smn = ds.mnemonic or "-"
    if do.cls is None and ds.cls is None:
        return "both-undecoded", oc, sc, smn, ()
    if do.cls is None:
        return "own-undecoded", oc, sc, smn, ()
    if ds.cls is None:
        return "spec-undecoded", oc, sc, smn, ()
    diffs = []
    if do.mnemonic != ds.mnemonic:
        diffs.append("mnemonic:differs")
    fo, fs = _fields(do), _fields(ds)
    for n in sorted(set(fo) | set(fs)):
        if not _IFACE.reads(n) or n in ("bsel", "hsel"):
            continue
        if ds.mnemonic in C_SWIZZLE_OPS and n in ("iswzB", "iswzB_as_C"):
            continue
        vo, vs = _IFACE.view(n, fo.get(n)), _IFACE.view(n, fs.get(n))
        if vo != vs:
            kind = (
                ("only-own" if vs[0] == "absent" else "only-spec")
                if "absent" in (vo[0], vs[0])
                else ("symbol" if vo[0] == "sym" else "value")
            )
            diffs.append(f"{n}:{kind}")
    if ds.mnemonic in C_SWIZZLE_OPS and c_swizzle(_IFACE, fo) != c_swizzle(_IFACE, fs):
        diffs.append("iswzB_as_C/iswzB:swizzle")
    if {"bsel", "hsel"} & (set(fo) | set(fs)) and select(_IFACE, fo) != select(_IFACE, fs):
        diffs.append("bsel/hsel:select")
    diffs += token_differences(oc, sc, ds.mnemonic or "", word)
    if not diffs:
        return "same", oc, sc, smn, ()
    unexplained = [d for d in diffs if not explained(d, ds.mnemonic or "")]
    return (
        ("differs" if unexplained else "explained"),
        oc,
        sc,
        smn,
        tuple(d if d in unexplained else f"explained:{d}" for d in diffs),
    )


_OWN = _SPEC = _STORE = None
_PIPES: tuple | None = None
_CACHE: dict[int, tuple] = {}


def _init(spec_path: str, shaders: str, spirv: bool = False) -> None:
    global _OWN, _SPEC, _STORE, _IFACE, _PIPES
    _OWN, _SPEC, _STORE = OwnTable(), EncodingSpec(spec_path), ShaderStore(shaders)
    _IFACE = Interface()
    if spirv:
        from sm86.pipeline import Pipeline  # noqa: PLC0415  (loads libshaderc and SPIRV-Tools: only when asked)

        _PIPES = (Pipeline(_OWN), Pipeline(_SPEC))


def _spirv(pipe, shader) -> tuple[str, bytes]:
    r = pipe.run(shader)
    if not r.ok:
        return r.step, r.detail.encode()
    return "ok", r.spv + b"|" + json.dumps(r.interface, sort_keys=True).encode()


def _program(shader) -> bytes:
    end = min(len(shader.code), shader.word(0x38) or len(shader.code))
    return shader.code[SPH_BYTES:end] if shader.has_sph else shader.code[:end]


def _glsl(dec: ProgramDecoder, shader) -> tuple[str, str]:
    sph, insns, stop = dec.program(shader)
    if stop is not None:
        return "decode", f"word {len(insns)} opcode {stop.opcode:#x}: {stop.status}"
    try:
        return "ok", translate(sph, insns, shader.stage, shader.compute_shape, shader.c1, Options(),
                               shader.compute_textures).glsl
    except Unsupported as e:
        return "translate", str(e)


def one(job: tuple[str, bool, bool]) -> dict:
    key, glsl, spirv = job
    shader = _STORE.load(key)
    code = _program(shader)
    words = Counter()
    for pc in range(0, len(code) - 15, 16):
        w = int.from_bytes(code[pc : pc + 16], "little")
        r = _CACHE.get(w)
        if r is None:
            if len(_CACHE) > 200_000:
                _CACHE.clear()
            r = _CACHE[w] = compare_word(_OWN, _SPEC, w)
        words[r] += 1
    out = {"key": key, "stage": shader.stage, "words": words}
    if glsl:
        out["own"] = _glsl(ProgramDecoder(_OWN), shader)
        out["spec"] = _glsl(ProgramDecoder(_SPEC), shader)
    if spirv:
        assert _PIPES is not None
        own, spec = (_spirv(p, shader) for p in _PIPES)
        out["spirv"] = glsl_outcome((own[0], own[1].hex()), (spec[0], spec[1].hex()))
        out["spirv_bytes"] = len(own[1]) if own[0] == "ok" else 0
    return out


def glsl_outcome(own: tuple[str, str], spec: tuple[str, str]) -> str:
    if own[0] == "ok" and spec[0] == "ok":
        return "identical" if own[1] == spec[1] else "glsl-differs"
    if own[0] == spec[0] and own[1] == spec[1]:
        return "same-failure"
    if own[0] == "decode" and spec[0] != "decode":
        return "own-cannot-decode"
    if own[0] == spec[0]:
        return "failure-text-differs"
    return "outcome-differs"


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--shaders", type=Path, default=ROOT / "build" / "shaders")
    ap.add_argument("--spec")
    ap.add_argument("--glsl", action="store_true", help="also translate every program with both and compare the GLSL")
    ap.add_argument("--spirv", action="store_true",
                    help="also run the whole pipeline with both and compare the SPIR-V and the interface")  # fmt: skip
    ap.add_argument("--jobs", type=int, default=JOBS)
    ap.add_argument("--only", nargs="*", default=[], help="key prefixes")
    args = ap.parse_args(argv)
    try:
        spec_path = str(locate.require(args.spec))
    except locate.SpecMissing as e:
        print(f"{e}\nThis comparison needs a specification to check against; the own table alone needs none.")
        return 2
    keys = [k for k in ShaderStore(args.shaders).keys() if not args.only or k.startswith(tuple(args.only))]
    if not keys:
        print(f"no shaders in {args.shaders}: extract or dump them first (tools/shaders/README.md)")
        return 1
    t = time.perf_counter()
    totals: Counter = Counter()
    pairs: dict[str, Counter] = defaultdict(Counter)  # by own class only: the specification's names are not shown
    by_spec: dict[str, Counter] = defaultdict(Counter)  # counted only: no name of it is written
    undecoded: Counter = Counter()
    shaders_same = 0
    outcomes: Counter = Counter()
    spirv_outcomes: Counter = Counter()
    spirv_bytes = 0
    glsl_rows = []
    init = (spec_path, str(args.shaders), args.spirv)
    with ProcessPoolExecutor(min(args.jobs, JOBS), initializer=_init, initargs=init) as pool:
        for r in pool.map(one, [(k, args.glsl, args.spirv) for k in keys], chunksize=8):
            same = True
            for (status, oc, sc, smn, diffs), n in r["words"].items():
                by_spec[sc][status] += n
                totals[status] += n
                if status not in ("same", "explained", "both-undecoded"):
                    same = False
                if status == "own-undecoded":
                    undecoded[smn] += n
                pc = pairs[oc if oc != "-" else f"-({smn})"]
                pc["instructions"] += n
                pc[status] += n
                for d in diffs:
                    pc[d] += n
            shaders_same += same
            if args.spirv:
                spirv_outcomes[r["spirv"]] += 1
                spirv_bytes += r["spirv_bytes"]
                if r["spirv"] != "identical":
                    glsl_rows.append((r["key"], r["stage"], f"spirv {r['spirv']}", "", ""))
            if args.glsl:
                o = glsl_outcome(r["own"], r["spec"])
                outcomes[o] += 1
                if o != "identical":
                    glsl_rows.append(
                        (
                            r["key"],
                            r["stage"],
                            o,
                            *(f"{s}: {m[:200]}" if s != "ok" else "ok" for s, m in (r["own"], r["spec"])),
                        )
                    )
    secs = time.perf_counter() - t
    OUT.mkdir(parents=True, exist_ok=True)
    stem = f"compare-{args.shaders.name}{'-glsl' if args.glsl else ''}{'-spirv' if args.spirv else ''}"
    with (OUT / f"{stem}.tsv").open("w", encoding="utf-8", newline="\n") as f:
        f.write("own_class\tinstructions\tsame\texplained\tdiffers\town_undecoded\tdifferences\n")
        for oc, c in sorted(pairs.items(), key=lambda kv: -kv[1]["instructions"]):
            diffs = "; ".join(f"{k}={v}" for k, v in sorted(c.items()) if ":" in k)
            f.write(
                f"{oc}\t{c['instructions']}\t{c['same']}\t{c['explained']}\t{c['differs']}\t"
                f"{c['own-undecoded']}\t{diffs}\n"
            )
        f.write("\nexplained difference\tinstruction\twhy the translation does not change\n")
        for (d, op), why in EXPLAINED.items():
            f.write(f"{d}\t{op}\t{why}\n")
        for op, (names, why) in READS_ONLY.items():
            f.write(f"any field but {', '.join(sorted(names)) or 'the guard'}\t{op}\t{why}\n")
        if glsl_rows:
            f.write("\nkey\tstage\toutcome\town\tspec\n")
            for row in glsl_rows:
                f.write("\t".join(row) + "\n")
    summary = {
        "date": time.strftime("%Y-%m-%d %H:%M"),
        "processor": platform.processor(),
        "cpus": os.cpu_count(),
        "jobs": min(args.jobs, JOBS),
        "seconds": round(secs, 1),
        "shaders": len(keys),
        "shaders_decoded_identically": shaders_same,
        "instructions": sum(totals.values()),
        "instructions_by_status": dict(totals),
        "own_undecoded_by_spec_mnemonic": dict(undecoded.most_common()),
        "spec_classes_used": sum(1 for k in by_spec if k != "-"),
        "spec_classes_every_word_decoded_by_own": sum(
            1 for k, c in by_spec.items() if k != "-" and not c["own-undecoded"] and not c["differs"]
        ),
        "own_classes_used": sum(1 for k in pairs if not k.startswith("-")),
        "own_classes_differing": sum(1 for k, c in pairs.items() if c["differs"] and not k.startswith("-")),
    }
    if args.glsl:
        summary["glsl"] = dict(outcomes)
    if args.spirv:
        summary["spirv_and_interface"] = dict(spirv_outcomes)
        summary["spirv_and_interface_bytes_compared"] = spirv_bytes
    (OUT / f"{stem}.json").write_text(json.dumps(summary, indent=1), encoding="utf-8")
    print(json.dumps(summary, indent=1))
    print(f"-> {OUT / stem}.tsv / .json")
    # a pass: every word the own table decodes reads the same to the translator, and every program it decodes whole
    # translates to the same GLSL; words it cannot decode are the gap list (docs/dev/reference/sm86-table.md)
    bad = {k: n for k, n in totals.items() if k not in ("same", "explained", "own-undecoded")}
    # the same failure with both models (step and text) is the translator's gap, not the table's: both decodes agree
    ok_glsl = ("identical", "same-failure", "own-cannot-decode")
    bad_glsl = {k: n for k, n in (outcomes + spirv_outcomes).items() if k not in ok_glsl}
    if bad or bad_glsl:
        print(f"FAIL: {bad or ''} {bad_glsl or ''}: the own classes concerned are in the .tsv")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
