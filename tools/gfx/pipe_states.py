"""The shipped pipeline state list: merges PCs' pipeline key lists into the sorted text list the repository ships
(assets/pipeline-states/pipeline-states.txt), and checks it.

doc: docs/dev/reference/vk-pipelines.md#the-shipped-list

Why: the Vulkan back end makes the pipelines of a PC's own key list ahead of their draws, but that list only knows what
that PC drew; on a first start, and for every court, character or mode not played there yet, pipelines are made on the
thread that draws (150 to 196 in a piloted run of 2026-12-11). The runtime also reads this shipped list
(runtime/gfx/vk/vk_pipe_states.c), so every installation makes those pipelines ahead from its first start. The list
holds shader keys (SHA-256 hashes), formats and state bits, never shader code or game data (AGENTS.md, the exception of
2026-12-11; docs/decisions/0015-shipped-pipeline-states.md). The idea of a list of states in the repository is
Longshot's (GPL-3, ideas only: docs/research/pipeline-states-longshot.md); the format and the code are this project's.

The text: '#' lines are comments; the first other line is the header "mtf-pipeline-states 1"; then one pipeline a line,
sorted, each once. A compute pipeline is "cs=<key>". A graphics pipeline is its shader keys (vs fs gs tcs tes) and the
fields of its state that differ from the defaults of FIELDS, in FIELDS' order, as name=value. The runtime's FIELDS
(vk_pipe_states.c) is the same table; tests/test_pipe_states.py compares the two and holds both readers to one fixture.

What the list may hold, so that it means the same on every GPU (vk-pipelines.md#the-shipped-list): formats are the
format table's (runtime/gfx/vk/vk_format.c), which the runtime maps to the device it runs on (D24 depth where the device
has none); merge only lists made on a device with D24 depth (every NVIDIA GPU; the log's caps line says d24s8 yes),
because a device without it lists the substitute, which other devices would make for nothing.

Run:
  uv run python tools/gfx/pipe_states.py merge RUN/cache/vk-pipeline-keys-*.bin ... [--into FILE] [--replace]
        [--shaders DIR ...]
      the union of FILE (unless --replace) and the lists (per-PC .bin key lists or text lists), sorted, each once,
      each checked as the runtime checks it, without the records whose shader keys are not among the translations of
      DIR (default: the static extraction's build/sm86/out/shaders-static, read from its shaders.pack index;
      --shaders none keeps them); FILE is written only when something changed
  uv run python tools/gfx/pipe_states.py check [FILE] [--shaders DIR ...]
      the file as the runtime reads it, sorted, each once, every line as the writer writes it (exit 1 otherwise);
      with --shaders, every key among the translations
"""

from __future__ import annotations

import argparse
import importlib.util
import math
import struct
import sys
from pathlib import Path
from types import ModuleType

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_LIST = ROOT / "assets" / "pipeline-states" / "pipeline-states.txt"
DEFAULT_SHADERS = ROOT / "build" / "sm86" / "out" / "shaders-static"
HEADER = "mtf-pipeline-states 1"
COMMENT = (
    "# Mario Tennis Fever recomp: the shipped pipeline state list. Shader keys (SHA-256 hashes), formats and state\n"
    "# bits of pipelines PCs made for the game's draws; no shader code and no game data (AGENTS.md, decision 0015).\n"
    "# Written by tools/gfx/pipe_states.py merge: do not edit by hand.\n"
    "# Format: docs/dev/reference/vk-pipelines.md#the-shipped-list\n"
)
KEYS_MAX = 32768  # VK_KEYS_MAX: the runtime reads at most this many records


def _load(relative: str, name: str) -> ModuleType:
    """A script beside this one by path (the tools folders are not packages)."""
    if name in sys.modules:
        return sys.modules[name]
    spec = importlib.util.spec_from_file_location(name, ROOT / relative)
    assert spec and spec.loader
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


pipe_keys = _load("tools/gfx/pipe_keys.py", "mtf_pipe_keys")
shader_pack = _load("tools/shaders/pack.py", "mtf_shader_pack")

STAGES = ("vs", "fs", "gs", "tcs", "tes", "cs")
STATE_AT = 32 * len(STAGES)  # VkKeyRec: six keys, then VkGfxKey, then the hash
REC_SIZE = STATE_AT + pipe_keys.STATE.size + 8
# VkGfxKey's members in order, with their sizes (pipe_keys.STATE is the same layout): offsets inside the state
_MEMBERS = (
    ("shader", 40), ("vattr", 64), ("vinstance", 4), ("sample_mask", 4), ("color_fmt", 32), ("depth_fmt", 4),
    ("stencil_fmt", 4), ("blend_enable", 4), ("channel_mask", 4), ("blend", 48), ("color_int", 1),
    ("topology_class", 1), ("samples", 1), ("polygon_mode", 1), ("patch_points", 1), ("depth_clamp", 1), ("a2c", 1),
    ("depth_minus_one", 1), ("logic_op", 1), ("vp_fix", 1), ("fxaa_off", 1), ("pad", 1), ("point_size", 4),
)
MEMBER_AT: dict[str, int] = {}
_at = 0
for _name, _size in _MEMBERS:
    MEMBER_AT[_name] = _at
    _at += _size
assert _at == pipe_keys.STATE.size

KEY, HEX, DEC, BLEND, FLOAT = "KEY", "HEX", "DEC", "BLEND", "FLOAT"
# (name, kind, count, size, member, default): runtime/gfx/vk/vk_pipe_states.c FIELDS, in the same order. member is the
# VkGfxKey member, or key[i] for a shader key. An indexed field (count > 1) is written with its index: va0, ct3, bl0.
FIELDS: tuple[tuple[str, str, int, int, str, int], ...] = (
    ("vs", KEY, 1, 32, "key[0]", 0),
    ("fs", KEY, 1, 32, "key[1]", 0),
    ("gs", KEY, 1, 32, "key[2]", 0),
    ("tcs", KEY, 1, 32, "key[3]", 0),
    ("tes", KEY, 1, 32, "key[4]", 0),
    ("cs", KEY, 1, 32, "key[5]", 0),
    ("va", HEX, 16, 4, "vattr", 0),
    ("inst", HEX, 1, 4, "vinstance", 0),
    ("smask", HEX, 1, 4, "sample_mask", 1),
    ("ct", DEC, 8, 4, "color_fmt", 0),
    ("depth", DEC, 1, 4, "depth_fmt", 0),
    ("stencil", DEC, 1, 4, "stencil_fmt", 0),
    ("blend", HEX, 1, 4, "blend_enable", 0),
    ("cmask", HEX, 1, 4, "channel_mask", 0xFFFFFFFF),
    ("bl", BLEND, 8, 6, "blend", 0),
    ("cint", HEX, 1, 1, "color_int", 0),
    ("topo", DEC, 1, 1, "topology_class", 3),
    ("samples", DEC, 1, 1, "samples", 1),
    ("poly", DEC, 1, 1, "polygon_mode", 2),
    ("patch", DEC, 1, 1, "patch_points", 3),
    ("clamp", DEC, 1, 1, "depth_clamp", 0),
    ("a2c", DEC, 1, 1, "a2c", 0),
    ("depthm1", DEC, 1, 1, "depth_minus_one", 1),
    ("logic", DEC, 1, 1, "logic_op", 3),
    ("vpfix", DEC, 1, 1, "vp_fix", 0),
    ("psize", FLOAT, 1, 4, "point_size", 0x3F800000),
)
CS_FIELD = 5


def field_at(member: str) -> int:
    """The member's offset in the record (VkKeyRec)."""
    if member.startswith("key["):
        return 32 * int(member[4])
    return STATE_AT + MEMBER_AT[member]


def fnv1a(data: bytes) -> int:
    return pipe_keys.fnv1a(data)


def seal(body: bytearray | bytes) -> bytes:
    """The record: its 416 bytes and their hash (vk_keys_rec_seal)."""
    body = bytes(body[: REC_SIZE - 8])
    return body + struct.pack("<Q", fnv1a(body))


# Formats a key may hold (vk_pipe_keys.c known_format): none, the core ones, A1B5G5R5_UNORM_PACK16_KHR.
FORMAT_LAST_CORE, FORMAT_A1B5G5R5 = 184, 1000470000


def check_record(rec: bytes) -> str | None:
    """Why the runtime refuses the record (vk_pipe_keys.c vk_keys_rec_check), or None."""
    if len(rec) != REC_SIZE:
        return f"{len(rec)} bytes, not {REC_SIZE}"
    if struct.unpack_from("<Q", rec, REC_SIZE - 8)[0] != fnv1a(rec[: REC_SIZE - 8]):
        return "its hash does not match its bytes"
    keys = [rec[32 * i : 32 * i + 32] for i in range(6)]
    state = rec[STATE_AT : STATE_AT + pipe_keys.STATE.size]
    if any(keys[5]):
        if any(any(k) for k in keys[:5]):
            return "a compute shader and a graphics stage"
        return "a compute pipeline with a state" if any(state) else None
    if not any(keys[0]):
        return "no vertex shader"
    f = pipe_keys.STATE.unpack(state)
    if any(f[0:5]):
        return "a shader named by a run's id"

    def known(x: int) -> bool:
        return x <= FORMAT_LAST_CORE or x == FORMAT_A1B5G5R5

    for t, x in enumerate(f[23:31]):
        if not known(x):
            return f"target {t}'s format {x}"
    if not known(f[31]) or not known(f[32]):
        return f"depth or stencil format {f[31]}/{f[32]}"
    topo, samples, poly, patch, clamp, a2c, dm1, logic, vpfix, fxaa_off, pad = (
        f[84], f[85], f[86], f[87], f[88], f[89], f[90], f[91], f[92], f[93], f[94])
    if topo not in (0, 1, 3, 10):
        return f"topology class {topo}"
    if not samples or samples > 64 or samples & (samples - 1):
        return f"{samples} samples"
    if not patch or patch > 32:
        return f"{patch} patch points"
    if poly > 3 or clamp > 1 or a2c > 1 or dm1 > 1 or logic > 15 or f[33] > 0xFF or f[21] > 0xFFFF or vpfix > 1 \
            or fxaa_off or pad:
        return "a field out of its range"
    if not math.isfinite(f[95]) or f[95] < 0 or f[95] > 8192:
        return f"point size {f[95]}"
    return None


def _value(kind: str, size: int, raw: bytes, default: int) -> str | None:
    """The text of one value, None when it is the default (or zero bytes for keys and blend)."""
    if kind in (KEY, BLEND):
        return raw.hex() if any(raw) else None
    v = int.from_bytes(raw, "little")
    if v == default:
        return None
    return f"{v:08x}" if kind == FLOAT else f"{v}" if kind == DEC else f"{v:x}"


def line_of(rec: bytes) -> str:
    """The record's line (vk_pipe_states.c vk_states_line)."""
    compute = any(rec[32 * CS_FIELD : 32 * CS_FIELD + 32])
    out = []
    for i, (name, kind, count, size, member, default) in enumerate(FIELDS):
        if compute and i != CS_FIELD:
            continue
        at = field_at(member)
        for k in range(count):
            text = _value(kind, size, rec[at + k * size : at + (k + 1) * size], default)
            if text is not None:
                out.append(f"{name}{k if count > 1 else ''}={text}")
    return " ".join(out)


_HEXDIGITS = frozenset("0123456789abcdef")


def _field(name: str) -> tuple[int, int] | None:
    """(field number, index) a name means (vk_pipe_states.c field_of), or None."""
    for i, f in enumerate(FIELDS):
        if f[0] == name:
            return i, 0
    for i, (fname, _kind, count, _size, _member, _default) in enumerate(FIELDS):
        rest = name[len(fname):]
        if count == 1 or not name.startswith(fname) or not 1 <= len(rest) <= 2 or not rest.isdigit() \
                or (len(rest) == 2 and rest[0] == "0") or not rest.isascii():
            continue
        return (i, int(rest)) if int(rest) < count else None
    return None


def _parse_value(kind: str, size: int, text: str) -> bytes | None:
    if kind in (KEY, BLEND, FLOAT):
        digits = 8 if kind == FLOAT else 2 * size
        if len(text) != digits or not set(text) <= _HEXDIGITS:
            return None
        return int(text, 16).to_bytes(4, "little") if kind == FLOAT else bytes.fromhex(text)
    limit = 8 if kind == HEX else 10
    digits = _HEXDIGITS if kind == HEX else frozenset("0123456789")
    if not text or len(text) > limit or (len(text) > 1 and text[0] == "0") or not set(text) <= digits:
        return None
    v = int(text, 16 if kind == HEX else 10)
    if v >= 1 << (8 * size):
        return None
    return v.to_bytes(size, "little")


def record_of(line: str) -> bytes:
    """The record of a line (vk_pipe_states.c parse_line); ValueError says why it is refused."""
    rec = bytearray(REC_SIZE)
    compute = line.lstrip(" ").startswith("cs=")   # spaces between fields, and before the first, are not fields
    if not compute:
        for _name, kind, count, size, member, default in FIELDS:
            if kind != KEY and default:
                for k in range(count):
                    at = field_at(member) + k * size
                    rec[at : at + size] = default.to_bytes(size, "little")
    seen: set[tuple[int, int]] = set()
    for token in line.split(" "):
        if not token:
            continue
        name, eq, text = token.partition("=")
        found = _field(name) if eq else None
        if found is None:
            raise ValueError(f'"{token[:40]}" is not a field')
        if found in seen:
            raise ValueError(f"{FIELDS[found[0]][0]} given twice")
        seen.add(found)
        if compute and found[0] != CS_FIELD:
            raise ValueError(f"a compute record with {FIELDS[found[0]][0]}")
        if not compute and found[0] == CS_FIELD:
            raise ValueError("cs is not the first field")
        _name, kind, _count, size, member, _default = FIELDS[found[0]]
        value = _parse_value(kind, size, text)
        if value is None:
            raise ValueError(f"{_name}={text[:70]} is not a value of that field")
        at = field_at(member) + found[1] * size
        rec[at : at + len(value)] = value
    out = seal(rec)
    why = check_record(out)
    if why:
        raise ValueError(why)
    return out


def read_text(text: str) -> tuple[list[bytes], list[str], list[str]]:
    """A list's records (each once, in the text's order), the problems the runtime would log (refused lines, the
    header), and the lines as written (for the order and the writer's form)."""
    records: list[bytes] = []
    problems: list[str] = []
    lines: list[str] = []
    seen: set[bytes] = set()
    header = False
    for number, raw in enumerate(text.split("\n"), 1):
        line = raw[:-1] if raw.endswith("\r") else raw
        if not line or line.startswith("#"):
            continue
        if not header:
            if line != HEADER:
                return [], [f'line {number}: "{line[:40]}" is not the header "{HEADER}"'], []
            header = True
            continue
        try:
            rec = record_of(line)
        except ValueError as e:
            problems.append(f"line {number} refused: {e}")
            continue
        lines.append(line)
        if rec not in seen:
            seen.add(rec)
            records.append(rec)
    if not header:
        problems.append(f'no header "{HEADER}"')
    return records, problems, lines


def write_text(records: list[bytes]) -> str:
    """The list's text: the comment, the header, the lines sorted, each once."""
    return COMMENT + HEADER + "\n" + "".join(f"{line}\n" for line in sorted({line_of(r) for r in records}))


def read_list(path: Path) -> tuple[list[bytes], list[str]]:
    """The records of a per-PC key list (.bin, version 1 or 2) or of a text list, and its problems."""
    data = path.read_bytes()
    if data[:8] == pipe_keys.MAGIC:
        found, problems = pipe_keys.raw(data)
        out, bad = [], []
        for i, rec in found:
            why = check_record(rec)
            if why:
                bad.append(f"record {i} refused: {why}")
            else:
                out.append(rec)
        return out, [p for p in problems if not p.startswith("a version 1 list")] + bad
    records, problems, _lines = read_text(data.decode("utf-8", "replace"))
    return records, problems


def translations(folders: list[Path]) -> dict[bytes, int]:
    """Every translated key of the folders' packs and its stage (the shaders.pack index: the header and the entries,
    never a listing of the folder: the static extraction has 70,000 loose files). OSError/ValueError: a pack missing or
    not one."""
    out: dict[bytes, int] = {}
    for folder in folders:
        pack = folder / "shaders.pack"
        with pack.open("rb") as f:
            head = f.read(shader_pack.HEAD.size)
            if len(head) != shader_pack.HEAD.size:
                raise ValueError(f"{pack}: no header")
            magic, version, count = shader_pack.HEAD.unpack(head)
            if magic != shader_pack.MAGIC or version != shader_pack.VERSION:
                raise ValueError(f"{pack}: not a shader pack of version {shader_pack.VERSION}")
            index = f.read(count * shader_pack.ENTRY.size)
            if len(index) != count * shader_pack.ENTRY.size:
                raise ValueError(f"{pack}: its index is cut")
        for i in range(count):
            key, _off, _spv, _rec, _json, stage = shader_pack.ENTRY.unpack_from(index, i * shader_pack.ENTRY.size)
            out.setdefault(key, stage)
    return out


def untranslated(rec: bytes, table: dict[bytes, int]) -> str | None:
    """The first shader key of the record that the table lacks at its stage (its stage name and key), or None."""
    for s, name in enumerate(STAGES):
        key = rec[32 * s : 32 * s + 32]
        if any(key) and table.get(key) != s:
            return f"{name} {key.hex()}"
    return None


def _shader_folders(arg: list[str] | None) -> list[Path] | None:
    if arg == ["none"]:
        return None
    return [Path(a) for a in arg] if arg else [DEFAULT_SHADERS]


def normalize(rec: bytes) -> bytes:
    """Match vk_keys_normalize after validation. Only a patch list consumes the tessellation patch size."""
    patch = field_at("patch_points")
    if rec[patch] in (0, 3) or rec[field_at("topology_class")] == 10:  # compute, default, or PATCH_LIST
        return rec
    body = bytearray(rec)
    body[patch] = 3
    return seal(body)


def merge(into: Path, lists: list[Path], replace: bool, shaders: list[Path] | None) -> int:
    old: list[bytes] = []
    if into.is_file() and not replace:
        old, problems, _lines = read_text(into.read_text(encoding="utf-8"))
        if problems:
            print(f"{into}: {len(problems)} problems, the first: {problems[0]}", file=sys.stderr)
            return 1
    table = None
    if shaders is not None:
        try:
            table = translations(shaders)
        except (OSError, ValueError) as e:
            print(f"pipe_states: the translations: {e} (--shaders none keeps every key)", file=sys.stderr)
            return 2
    merged = dict.fromkeys(map(normalize, old))
    added = refused = dropped = 0
    missing: set[str] = set()
    for path in lists:
        records, problems = read_list(path)
        for p in problems:
            print(f"{path}: {p}")
        refused += sum(p.startswith("record") or p.startswith("line") for p in problems)
        new = 0
        for rec in map(normalize, records):
            if rec in merged:
                continue
            why = untranslated(rec, table) if table is not None else None
            if why:
                dropped += 1
                missing.add(why)
                continue
            merged[rec] = None
            new += 1
        added += new
        print(f"{path}: {len(records)} pipelines, {new} new")
    kept = list(merged)
    if table is not None:   # the file's own records too: a translation the extraction no longer has
        gone = [r for r in kept if untranslated(r, table)]
        for r in gone:
            missing.add(untranslated(r, table) or "")
        dropped += len(gone)
        gone_set = set(gone)
        kept = [r for r in kept if r not in gone_set]
    if len(kept) > KEYS_MAX:
        print(f"pipe_states: {len(kept)} pipelines: the runtime reads {KEYS_MAX} (VK_KEYS_MAX)", file=sys.stderr)
        return 1
    text = write_text(kept)
    compute = sum(any(r[32 * CS_FIELD : 32 * CS_FIELD + 32]) for r in kept)
    print(f"{into}: {len(kept)} pipelines ({compute} compute), {added} added, {refused} refused, {dropped} dropped for "
          f"a shader key not among the translations ({len(missing)} keys), {len(text.encode())} bytes")
    if into.is_file() and into.read_text(encoding="utf-8") == text:
        print(f"{into}: unchanged")
        return 0
    into.parent.mkdir(parents=True, exist_ok=True)
    tmp = into.with_suffix(".tmp")
    tmp.write_text(text, encoding="utf-8", newline="\n")
    tmp.replace(into)
    return 0


def check(path: Path, shaders: list[Path] | None) -> int:
    text = path.read_text(encoding="utf-8")
    records, problems, lines = read_text(text)
    if lines != sorted(lines):
        problems.append("the lines are not sorted")
    if len(set(lines)) != len(lines):
        problems.append(f"{len(lines) - len(set(lines))} lines repeat an earlier one")
    for line in lines:
        canonical = line_of(record_of(line))
        if canonical != line:
            problems.append(f"a line not as the writer writes it: {line[:60]}... (the writer: {canonical[:60]}...)")
            break
    if len(records) > KEYS_MAX:
        problems.append(f"{len(records)} pipelines: the runtime reads {KEYS_MAX}")
    if shaders is not None:
        try:
            table = translations(shaders)
        except (OSError, ValueError) as e:
            print(f"pipe_states: the translations: {e}", file=sys.stderr)
            return 2
        missing = [m for m in (untranslated(r, table) for r in records) if m]
        if missing:
            problems.append(f"{len(missing)} pipelines name a shader key not among the translations, the first: "
                            f"{missing[0]}")
    compute = sum(any(r[32 * CS_FIELD : 32 * CS_FIELD + 32]) for r in records)
    keys = {r[32 * s : 32 * s + 32] for r in records for s in range(6)} - {bytes(32)}
    pairs = {(r[0:32], r[32:64]) for r in records if not any(r[32 * CS_FIELD : 32 * CS_FIELD + 32])}
    print(f"{path}: {len(records)} pipelines ({compute} compute, {len(pairs)} vertex and fragment shader pairs, "
          f"{len(keys)} shader keys), {len(text.encode())} bytes")
    for p in problems:
        print(f"problem: {p}")
    return 1 if problems else 0


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    m = sub.add_parser("merge", help="merge key lists into the shipped list")
    m.add_argument("lists", nargs="+", type=Path)
    m.add_argument("--into", type=Path, default=DEFAULT_LIST)
    m.add_argument("--replace", action="store_true", help="start from nothing instead of the file's own records")
    m.add_argument("--shaders", nargs="+", metavar="DIR", help="folders whose shaders.pack lists the translations "
                   "(default: build/sm86/out/shaders-static; none: keep every key)")
    c = sub.add_parser("check", help="check the shipped list")
    c.add_argument("file", nargs="?", type=Path, default=DEFAULT_LIST)
    c.add_argument("--shaders", nargs="+", metavar="DIR", help="also check every key against these folders' packs")
    a = ap.parse_args(argv)
    if a.cmd == "merge":
        for p in a.lists:
            if not p.is_file():
                print(f"{p}: no such file", file=sys.stderr)
                return 2
        return merge(a.into, a.lists, a.replace, _shader_folders(a.shaders))
    if not a.file.is_file():
        print(f"{a.file}: no such file", file=sys.stderr)
        return 2
    return check(a.file, [Path(s) for s in a.shaders] if a.shaders else None)


if __name__ == "__main__":
    sys.exit(main())
