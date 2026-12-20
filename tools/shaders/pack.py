"""Packs a folder of translated shaders (<key>.spv and <key>.json) into <folder>/shaders.pack: one file the runtime
reads at the start instead of the loose files, with each interface description already decoded to a binary record.

Why: the Vulkan back end loaded each translation at its first use on the replay thread: 88 loads of 7 to 9 ms in the
play session of 2026-12-10, half a frame each, and a cold read of the 734 loose files took 1.6 s on one thread (warm: 74
to 82 ms; docs/dev/reference/vk-shaders.md#timing-the-translated-shader-load). One file reads in one go, and the record
saves the JSON parse. The idea of the pack file is mkw-recomp's tools/shaders/pack.py (MIT, 8bd338a, see
THIRD_PARTY_NOTICES.md); the format, the record and the checks are this project's.

Format (docs/dev/reference/vk-shaders.md#the-pack, little endian). Header 16 bytes: "MTFSHPK\\0", u32 version (1), u32
count. Then count entries of 56 bytes sorted by key: key[32] (the SHA-256, binary), u64 offset of its data, u32 bytes
of SPIR-V, u32 bytes of record, u32 bytes of the loose .json (the runtime compares the loose files' sizes with it), u8
stage (0 vertex, 1 fragment, 2 geometry, 3 tess control, 4 tess evaluation, 5 compute), 3 zero bytes. The data of an
entry is its SPIR-V, zero padded to 8, then its record, zero padded to 8. The record is what runtime/gfx/vk/vk_shader.c
reads from the JSON (VkIface): this script mirrors that reading, and tests/test_shader_pack.py holds both to one
fixture. A translation this script cannot hold (no JSON, a stage it does not know, a needs list longer than the record
keeps) is left out of the pack and the runtime reads its loose files, as it does for any key the pack lacks.

The runtime uses the pack only while no loose file of a key it holds has another size than the one recorded; the
translator (tools/shaders/translate_all.py) writes the pack again at the end of every run that writes files.

Usage: uv run python tools/shaders/pack.py [--dir build/sm86/out/shaders]   (about a second for the game's own set;
the static extraction takes the time of reading its files once, see docs/dev/reference/vk-shaders.md#the-static-pack)
The pack holds the game's translations: it stays under build/.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import struct
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

MAGIC = b"MTFSHPK\0"
VERSION = 1
NAME = "shaders.pack"
ENTRY = struct.Struct("<32sQIIIB3x")
HEAD = struct.Struct("<8sII")
# the head of a record: stage, binding count, flags, gs_input, format, outputs_mask, inputs_mask, outputs_generic,
# shared_bytes, workgroup x3, needs bytes, refuse bytes
RECORD = struct.Struct("<BBBbIIIIIIIIHH")
# a binding: binding, kind, bank, written, atomic, type flags, 1 pad, byte, bank_need, type[24]
BINDING = struct.Struct("<HBBBBBxII24s")
STAGES = ("vertex", "fragment", "geometry", "tess_control", "tess_eval", "compute")
UNKNOWN_STAGE = 255
# runtime/gfx/vk/vk_int.h: enum { VKB_UNIFORM_BANK = 1, VKB_BANK_WORDS, VKB_STORAGE, VKB_TEXTURE, VKB_IMAGE,
# VKB_VIEWPORT_FIX }; tests/test_shader_pack.py holds this table to the C sources
KINDS = {"uniform_bank": 1, "bank_words": 2, "storage": 3, "texture": 4, "image": 5, "viewport_fix": 6}
MAX_BINDINGS = 64  # VK_STAGE_BINDINGS: a stage with more is refused by the runtime with its count
MAX_NEEDS_BYTES = 255  # VkIface.needs
MAX_REFUSE_BYTES = 95  # VkIface.refuse
TYPE_BYTES = 23  # VkBinding.type holds 24 with its end
HEX = re.compile(r"[0-9a-f]{64}")
ALIGN = 8


class Unpackable(Exception):
    """A translation the record cannot hold: it stays a loose file."""


def number(v: object, default: int = 0) -> int:
    """json_int: a JSON number cut to an integer; anything else, or a missing member, the default."""
    return int(v) if isinstance(v, (int, float)) and not isinstance(v, bool) else default


def hexnum(v: object) -> int:
    """vk_shader.c hexnum: a number, or a string read as C's strtoul(.., 0) reads it (its leading digits)."""
    if isinstance(v, bool) or v is None:
        return 0
    if isinstance(v, (int, float)):
        return int(v) & 0xFFFFFFFF
    if isinstance(v, str):
        m = re.match(r"\s*([+-]?)(0[xX][0-9a-fA-F]+|0[0-7]*|[1-9][0-9]*)", v)
        return int(m.group(2), 0) & 0xFFFFFFFF if m and m.group(1) != "-" else 0
    return 0


def flag(obj: object, key: str) -> int:
    """json_bool: 1 only for true."""
    return 1 if isinstance(obj, dict) and obj.get(key) is True else 0


def member(obj: object, key: str) -> object:
    return obj.get(key) if isinstance(obj, dict) else None


def binding_record(b: object) -> tuple[bytes, str]:
    """One binding as the runtime's parse_binding reads it: (its 40 bytes, "") or (b"", why it is refused)."""
    kind_name = member(b, "kind")
    kind = KINDS.get(kind_name, 0) if isinstance(kind_name, str) else 0
    if not kind:
        return b"", f"binding kind {kind_name if isinstance(kind_name, str) else '(none)'} unknown here"
    number_ = number(member(b, "binding"))
    bank = byte = bank_need = written = atomic = flags = 0
    typ = b""
    if kind in (1, 2):  # uniform_bank, bank_words
        bank = number(member(b, "bank")) & 0xFF
        fixed = member(b, "fixed_bytes")
        for c in fixed if isinstance(fixed, (list, dict)) else []:
            v = c if isinstance(fixed, list) else fixed[c]
            n = number(v) & 0xFFFFFFFF
            if n + 16 > bank_need:
                bank_need = ((n & ~15) + 16) & 0xFFFFFFFF
    elif kind != 6:  # storage, texture, image
        h = member(b, "address" if kind == 3 else "handle")
        bank, byte = number(member(h, "bank")) & 0xFF, number(member(h, "byte")) & 0xFFFFFFFF
        written, atomic = flag(b, "written"), flag(b, "atomic")
        if kind == 5 and "written" not in b:
            written = 1  # a translation before "written": assume it
        if flag(b, "bindless"):
            return b"", f"a bindless handle (bank {bank}) is not implemented"
        t = member(b, "type")
        if isinstance(t, str):
            raw = t.encode("utf-8")
            typ = raw[:TYPE_BYTES]
            flags = ("Shadow" in t) | ("MS" in t) << 1 | (t[:1] == "i") << 2 | (t[:1] == "u") << 3
    return BINDING.pack(number_ & 0xFFFF, kind, bank, written, atomic, flags, byte, bank_need, typ), ""


def iface_record(j: dict) -> tuple[int, bytes]:
    """The record of one interface description: (its stage, its bytes). Raises Unpackable."""
    stage_name = j.get("stage")
    stage = STAGES.index(stage_name) if stage_name in STAGES else UNKNOWN_STAGE
    bindings = j.get("bindings")
    items = bindings if isinstance(bindings, list) else []
    nbind = len(items)
    if nbind > 255:
        raise Unpackable(f"{nbind} bindings")
    body, refuse = b"", ""
    for b in items if nbind <= MAX_BINDINGS else []:
        rec, why = binding_record(b)
        if why:
            body, refuse = b"", why
            break
        body += rec
    st = j.get("state")
    wg = member(st, "workgroup")
    workgroup = [0, 0, 0]
    for i, c in enumerate(wg if isinstance(wg, list) else []):
        workgroup[0 if i == 0 else 1 if i == 1 else 2] = number(c) & 0xFFFFFFFF
    topo = member(st, "input_topology")
    gs_input = -1 if not isinstance(topo, str) else 0 if topo == "points" else 1 if topo.startswith("lines") else 4
    io = j.get("io")
    masks = []
    for which in ("inputs", "outputs"):
        mask, listing = 0, member(io, which)
        for c in listing if isinstance(listing, list) else []:
            g = number(member(c, "generic"), -1)
            if 0 <= g < 32:
                mask |= 1 << g
        masks.append(mask)
    needs = j.get("needs")
    names = [n for n in needs if isinstance(n, str)] if isinstance(needs, list) else []
    needs_bytes = b"".join(n.encode("utf-8") + b"\0" for n in names)
    if len(needs_bytes) > MAX_NEEDS_BYTES:
        raise Unpackable("a needs list of more than 255 bytes")
    refuse_bytes = refuse.encode("utf-8")
    if len(refuse_bytes) > MAX_REFUSE_BYTES:
        raise Unpackable("a refusal text of more than 95 bytes")
    flags = flag(st, "writes_depth") | flag(st, "kills") << 1 | flag(st, "layer_is_viewport") << 2
    flags |= flag(st, "passthrough") << 3
    shared = number(member(st, "shared_bytes")) & 0xFFFFFFFF
    head = RECORD.pack(stage, nbind, flags, gs_input, number(j.get("format")) & 0xFFFFFFFF,
                       hexnum(member(st, "targets_mask")), masks[0], masks[1], shared, *workgroup,
                       len(needs_bytes), len(refuse_bytes))  # fmt: skip
    return stage, head + body + needs_bytes + refuse_bytes


def pad8(n: int) -> int:
    return n + -n % ALIGN


def padded(b: bytes) -> bytes:
    return b + bytes(-len(b) % ALIGN)


def keys(folder: Path) -> list[str]:
    """Every translation with both its files, by key."""
    names = set(os.listdir(folder))
    return sorted(n[:-4] for n in names if n.endswith(".spv") and HEX.fullmatch(n[:-4]) and n[:-4] + ".json" in names)


CHUNK = 256  # translations whose SPIR-V is in memory at once while the data is written


def pack(folder: Path, names: list[str] | None = None, *, readers: int = 8) -> tuple[int, int, list[str]]:
    """Writes folder/shaders.pack; (translations in it, bytes, keys left out with why).

    Two passes so that a folder of tens of thousands of translations (the static extraction: 35,045, about half a GiB)
    is never held in memory: the first reads each .json into its record and only measures the .spv, the second
    reads the .spv files again in chunks and writes them behind the index. The file is written under a temporary name
    and replaced at the end, so a run that stops leaves the old pack (or none) and no half-written one."""
    left_out: list[str] = []

    def measure(key: str) -> tuple[str, int, int, int, bytes] | None:
        spv_size = (folder / f"{key}.spv").stat().st_size
        text = (folder / f"{key}.json").read_bytes()
        try:
            stage, rec = iface_record(json.loads(text))
        except (Unpackable, ValueError) as e:
            left_out.append(f"{key[:16]}: {e}")
            return None
        if stage == UNKNOWN_STAGE or spv_size % 4:
            left_out.append(f"{key[:16]}: stage or SPIR-V size")
            return None
        return key, spv_size, stage, len(text), rec

    with ThreadPoolExecutor(readers) as pool:
        ordered = names if names is not None else keys(folder)
        found = []
        for at in range(0, len(ordered), CHUNK):
            found.extend(r for r in pool.map(measure, ordered[at : at + CHUNK]) if r)
    offset = HEAD.size + ENTRY.size * len(found)
    index = []
    for key, spv_size, stage, json_size, rec in found:
        index.append(ENTRY.pack(bytes.fromhex(key), offset, spv_size, len(rec), json_size, stage))
        offset += pad8(spv_size) + pad8(len(rec))

    def read(r: tuple[str, int, int, int, bytes]) -> bytes:
        spv = (folder / f"{r[0]}.spv").read_bytes()
        if len(spv) != r[1]:  # the file changed between the two passes: the pack would be wrong
            raise RuntimeError(f"{r[0]}.spv changed while the pack was written")
        return padded(spv) + padded(r[4])

    tmp = folder / (NAME + ".tmp")
    with tmp.open("wb") as out, ThreadPoolExecutor(readers) as pool:
        out.write(HEAD.pack(MAGIC, VERSION, len(found)))
        out.write(b"".join(index))
        for at in range(0, len(found), CHUNK):
            for block in pool.map(read, found[at : at + CHUNK]):
                out.write(block)
    os.replace(tmp, folder / NAME)
    return len(found), offset, sorted(left_out)


def index_keys(path: Path) -> set[str]:
    """The keys a pack holds, read from its index (the installer's pack step keeps the loose files of the others)."""
    with path.open("rb") as f:
        magic, version, count = HEAD.unpack(f.read(HEAD.size))
        if magic != MAGIC or version != VERSION:
            raise ValueError(f"{path} is not a shader pack of version {VERSION}")
        index = f.read(ENTRY.size * count)
    return {ENTRY.unpack_from(index, i * ENTRY.size)[0].hex() for i in range(count)}


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--dir", type=Path, help="the folder of translations (default build/sm86/out/shaders)")
    a = ap.parse_args(argv)
    folder = a.dir or Path(__file__).resolve().parents[2] / "build/sm86/out/shaders"
    if not folder.is_dir():
        print(f"pack.py: no folder {folder}", file=sys.stderr)
        return 2
    n, size, left_out = pack(folder)
    print(f"pack.py: {n} translations, {size / 2**20:.1f} MiB in {folder / NAME}")
    for line in left_out:
        print(f"pack.py: left out (the runtime reads its loose files): {line}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
