"""The SM86 encoding specification as the decoder reads it: per instruction class, the constraints a 128-bit word must
meet and the bit slots its fields are read from.

Why: decoding is driven by a table, never by hand-written opcode cases, so a class the game uses is decoded with the
same rule as every other. The table is an `instructions.json` already on the developer's machine (decision 0010: this
project never builds or ships one; `locate.py` finds it). Anything that offers the attributes of `EncodingSpec`
(`classes`, `by_opcode`, `opcode_of`, `enum_tables`, `tables`, `slots`) can stand in for it; the project's own table
(decision 0010, option 4) will.

Ported from nvsass-disassembler @ 28f9064 `sass_spec.py` (MIT, LICENSE.nvsass-disassembler), through mkw-recomp
6de36c19 `sm86/decode/sass_spec.py` (MIT), which reads a slot a run of bits at a time; THIRD_PARTY_NOTICES.md.
Changed here: the class is `EncodingSpec`, it loads from a path only (no bundled data folder), and a file that is not
a specification says so.
"""

from __future__ import annotations

import json
from pathlib import Path

WORD_BITS = 128


class SpecError(Exception):
    """The file is not a specification the decoder can use."""


class Slot:
    """One bit slot of the catalogue: `positions` is its ascending list of word bits, element i being field bit i."""

    __slots__ = ("name", "positions", "width", "mask", "runs")

    def __init__(self, name: str, positions: list[int]) -> None:
        self.name = name
        self.positions = positions
        self.width = len(positions)
        mask = 0
        for p in positions:
            mask |= 1 << p
        self.mask = mask
        # (word bit, run mask, field bit) per run of consecutive positions: extract() reads a run in one shift, the
        # decoder's hottest loop (mkw-recomp measured 60.9 -> 36.6 s for 300,000 words)
        self.runs: list[tuple[int, int, int]] = []
        for i, p in enumerate(positions):
            if self.runs and p == self.runs[-1][0] + self.runs[-1][1].bit_length():
                start, m, at = self.runs[-1]
                self.runs[-1] = (start, (m << 1) | 1, at)
            else:
                self.runs.append((p, 1, i))

    def extract(self, word: int) -> int:
        v = 0
        for p, m, i in self.runs:
            v |= ((word >> p) & m) << i
        return v

    def deposit(self, word: int, value: int) -> int:
        for i, p in enumerate(self.positions):
            if (value >> i) & 1:
                word |= 1 << p
            else:
                word &= ~(1 << p)
        return word


class Item:
    """One `ENCODING` assignment of a class: `kind` is `constant`, `field` or `call`; `slots` the bit slots its value
    is written to (two for the pair form `A,B = Call(x,y)`); `allowed` the values it can hold, None for any."""

    __slots__ = ("name", "kind", "value", "is_starred", "slots", "format_type", "call_name", "allowed")

    def __init__(self, name: str, entry: dict, slots: list[Slot], allowed: set[int] | None) -> None:
        self.name = name
        self.kind = entry["kind"]
        self.value = entry.get("value")
        self.is_starred = bool(entry.get("is_starred"))
        self.slots = slots
        self.format_type = entry.get("format_type")
        self.call_name = entry.get("call_name")
        self.allowed = allowed


class InstructionClass:
    """One class: its mnemonic, its assignments, and the opcode constant that indexes it."""

    def __init__(self, name: str, raw: dict, slots: dict[str, Slot], enum_tables: dict, tables: dict,
                 is_alternate: bool = False) -> None:
        self.name = name
        self.is_alternate = is_alternate
        self.mnemonic = raw["mnemonic"]
        self.items: list[Item] = []
        self.opcode: Item | None = None
        covered = 0
        for item_name, entry in raw["slot_values"].items():
            item_slots = [slots[s] for s in entry["bit_slot"]]
            item = Item(item_name, entry, item_slots, _allowed_values(entry, enum_tables, tables))
            self.items.append(item)
            for s in item_slots:
                covered |= s.mask
            if item_name == "Opcode" and item.kind == "constant":
                self.opcode = item
        # bits the class does not assign (nvsass-disassembler verified them equal to the class's `_unused` mask)
        self.covered_mask = covered
        self.unused_mask = ((1 << WORD_BITS) - 1) & ~covered


def _allowed_values(entry: dict, enum_tables: dict, tables: dict) -> set[int] | None:
    """The values an assignment can put in its slot: a constant's one value; a field of a declared type the values it
    enumerates; a table call the outputs its rows list (when every row's output is an integer); else None."""
    kind = entry["kind"]
    if kind == "constant":
        return {int(entry["value"])}
    if kind == "field":
        ftype = entry.get("format_type")
        if ftype and ftype in enum_tables:
            return set(enum_tables[ftype]["values"].values())
        return None
    if kind == "call":
        table = tables.get(entry.get("call_name"))
        if table and table.get("decode"):
            values = set()
            for key in table["decode"]:
                try:
                    values.add(int(key, 0))
                except ValueError:
                    return None  # an output that is not an integer: the set is incomplete, so no constraint
            return values
    return None


class EncodingSpec:
    """The decoding model of one architecture, loaded from an `instructions.json`."""

    def __init__(self, path: Path | str) -> None:
        self.path = Path(path)
        try:
            with open(self.path, encoding="utf-8") as handle:
                doc = json.load(handle)
            self.meta = doc["meta"]
            self.enum_tables = doc["enum_tables"]
            self.tables = doc["tables"]
            catalogue, instructions = doc["bit_slot_catalog"], doc["instructions"]
        except (OSError, ValueError, KeyError, TypeError) as e:
            raise SpecError(f"{self.path}: not an SM86 encoding specification ({type(e).__name__}: {e})") from e
        self.slots = {name: Slot(name, info["bit_positions"]) for name, info in catalogue.items()}
        self.classes = [InstructionClass(name, raw, self.slots, self.enum_tables, self.tables,
                                         bool(raw.get("is_alternate"))) for name, raw in instructions.items()]
        without = [c.name for c in self.classes if not c.opcode]
        if without:
            raise SpecError(f"{self.path}: {len(without)} classes carry no Opcode constant, first {without[0]!r}")
        layouts = {tuple(s.name for s in c.opcode.slots) for c in self.classes if c.opcode}
        if len(layouts) != 1:
            raise SpecError(f"{self.path}: the opcode sits in {len(layouts)} layouts; the decoder needs one (sm_80+)")
        self.opcode_slots = [self.slots[n] for n in next(iter(layouts))]
        self.by_opcode: dict[int, list[InstructionClass]] = {}
        for c in self.classes:
            assert c.opcode is not None
            self.by_opcode.setdefault(int(c.opcode.value), []).append(c)

    def opcode_of(self, word: int) -> int:
        return self.opcode_slots[0].extract(word)
