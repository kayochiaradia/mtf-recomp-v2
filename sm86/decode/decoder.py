"""Decode a 128-bit SM86 instruction word against an encoding specification, and re-encode it for the round-trip check.

Why: the translator reads instructions by field name (`Ra`, `Sb_bank`, `fcomp`...) and never by bit position; this is
the one place that turns words into those fields. A word decodes when exactly one primary class of its opcode accepts
every pinned value; the class's fields are then read out with their enum names. `reencode` writes a decode back
through the specification (constants from the class, enum fields through their names, table fields through the
table's encode map), so a decode that dropped or misread a field shows as a bit that differs (`selfcheck`).

Ported from nvsass-disassembler @ 28f9064 `sass_decode.py` (MIT, LICENSE.nvsass-disassembler), through mkw-recomp
6de36c19 `sm86/decode/sass_decode.py` (MIT: the read plan and enum-name map resolved once per class);
THIRD_PARTY_NOTICES.md. Changed here: the command line is gone (tools/shaders/sass_list.py lists a program), the
decode result carries its fields by name (`Decoded.fields`), and the read plan is kept per specification.
"""

from __future__ import annotations

from collections import Counter

from .spec import WORD_BITS, EncodingSpec, InstructionClass, Item, Slot


class ItemValue:
    """What one assignment holds in a word: its value per slot, its enum names, or the table row it came from."""

    __slots__ = ("item", "slot_values", "symbols", "table_inputs", "table_ambiguous", "notes")

    def __init__(self, item: Item) -> None:
        self.item = item
        self.slot_values: list[tuple[Slot, int]] = []
        self.symbols: list[str] | None = None
        self.table_inputs: str | None = None
        self.table_ambiguous = False
        self.notes: list[str] | tuple = ()

    @property
    def value(self) -> int | None:
        return self.slot_values[0][1] if self.slot_values else None

    @property
    def width(self) -> int:
        return sum(slot.width for slot, _ in self.slot_values)


class Decoded:
    """The decode of one word: `status` is ok, unknown-opcode, unmatched, ambiguous or alternate-only."""

    def __init__(self, word: int, opcode: int) -> None:
        self.word = word
        self.opcode = opcode
        self.status = "unmatched"
        self.cls: InstructionClass | None = None
        self.matches: list[InstructionClass] = []
        self.alternates: list[InstructionClass] = []
        self.rejections: dict[str, list[tuple]] = {}
        self.values: list[ItemValue] = []
        self.fields: dict[str, ItemValue] = {}
        self.unused_residue = 0

    @property
    def mnemonic(self) -> str | None:
        if self.cls is None:
            return None
        return self.cls.mnemonic[-1] if self.cls.mnemonic else self.cls.name


def constraint_failures(cls: InstructionClass, word: int) -> list[tuple[str, str, int]]:
    """The pinned values `word` contradicts in `cls`, as (item, slot, observed); empty when the class fits."""
    bad = []
    for item in cls.items:
        if item.allowed is None:
            continue
        for slot in item.slots:
            if slot.width and slot.extract(word) not in item.allowed:
                bad.append((item.name, slot.name, slot.extract(word)))
    return bad


class _Plans:
    """Per specification and class, what reading a class's fields needs, resolved once: the slots' runs, the enum's
    value -> names map, the call table's rows (the decoder's hottest path)."""

    def __init__(self, spec: EncodingSpec) -> None:
        self.spec = spec
        self.names: dict[str, dict[int, list[str]]] = {}
        self.plans: dict[str, list[tuple]] = {}

    def enum_names(self, type_name: str) -> dict[int, list[str]] | None:
        if type_name not in self.names:
            table = self.spec.enum_tables.get(type_name)
            if not table:
                return None
            by_value: dict[int, list[str]] = {}
            for n, v in table["values"].items():
                by_value.setdefault(v, []).append(n)
            self.names[type_name] = {v: sorted(ns) for v, ns in by_value.items()}
        return self.names[type_name]

    def plan(self, cls: InstructionClass) -> list[tuple]:
        plan = self.plans.get(cls.name)
        if plan is not None:
            return plan
        plan = []
        for item in cls.items:
            names = unnamed = rows = no_row = None
            if item.kind == "field" and item.format_type:
                names = self.enum_names(item.format_type) or {}
                unnamed = "value not named by its type" if item.format_type in self.spec.enum_tables else None
            elif item.kind == "call":
                table = self.spec.tables.get(item.call_name)
                if table and table.get("decode") and len(item.slots) == 1:
                    rows, no_row = table["decode"], "no table row produces this value"
                elif len(item.slots) > 1:
                    no_row = "pair-form call, slots read raw"
            plan.append((item, [(s, s.runs) for s in item.slots], names, unnamed, rows, no_row))
        self.plans[cls.name] = plan
        return plan


_PLANS: dict[int, _Plans] = {}


def read_values(spec: EncodingSpec, cls: InstructionClass, word: int) -> list[ItemValue]:
    """Every assignment of `cls` read out of `word`."""
    plans = _PLANS.get(id(spec))
    if plans is None or plans.spec is not spec:
        plans = _PLANS[id(spec)] = _Plans(spec)
    out = []
    for item, slots, names, unnamed, rows, no_row in plans.plan(cls):
        iv = ItemValue(item)
        for slot, runs in slots:
            v = 0
            for p, m, i in runs:
                v |= ((word >> p) & m) << i
            iv.slot_values.append((slot, v))
        value = iv.value
        if names is not None:
            symbols = names.get(value)
            if symbols:
                iv.symbols = list(symbols)
            elif unnamed:
                iv.notes = [unnamed]
        elif rows is not None:
            found = rows.get(str(value))
            if found:
                iv.table_inputs = found[0]
                iv.table_ambiguous = len(found) > 1
            else:
                iv.notes = [no_row]
        elif no_row:
            iv.notes = [no_row]
        out.append(iv)
    return out


def decode(spec: EncodingSpec, word: int) -> Decoded:
    """The decode of `word`: the one primary class of its opcode that accepts it (alternate classes are listed with it;
    a word only an alternate accepts is decoded by it and marked alternate-only)."""
    result = Decoded(word, spec.opcode_of(word))
    candidates = spec.by_opcode.get(result.opcode, [])
    if not candidates:
        result.status = "unknown-opcode"
        return result
    for cls in candidates:
        bad = constraint_failures(cls, word)
        if bad:
            result.rejections[cls.name] = bad
        else:
            result.matches.append(cls)
    primaries = [c for c in result.matches if not c.is_alternate]
    result.alternates = [c for c in result.matches if c.is_alternate]
    if len(primaries) > 1:
        result.status = "ambiguous"
        return result
    if primaries or result.alternates:
        result.status = "ok" if primaries else "alternate-only"
        result.cls = primaries[0] if primaries else result.alternates[0]
        result.values = read_values(spec, result.cls, word)
        result.fields = {iv.item.name: iv for iv in result.values}
        result.unused_residue = word & result.cls.unused_mask
    return result


class ReencodeError(Exception):
    pass


def reencode(spec: EncodingSpec, decoded: Decoded, stats: Counter | None = None) -> int:
    """A word rebuilt from a decode through the specification (constants from the class, enum fields through their
    names, table fields through the table's encode map); bits the class does not assign are zero."""
    if decoded.cls is None:
        raise ReencodeError("no single matching class")
    word = written = 0
    for iv in decoded.values:
        for slot, observed in iv.slot_values:
            if slot.width == 0:
                continue
            if written & slot.mask:
                raise ReencodeError(f"slot {slot.name} overlaps a slot already written")
            value = _value_to_write(spec, iv, observed, stats)
            if value >> slot.width:
                raise ReencodeError(f"{iv.item.name}: value {value} does not fit slot {slot.name} ({slot.width} bits)")
            word = slot.deposit(word, value)
            written |= slot.mask
    return word


def _value_to_write(spec: EncodingSpec, iv: ItemValue, observed: int, stats: Counter | None) -> int:
    item = iv.item
    if item.kind == "constant":
        path, value = "constant", int(item.value)
    elif item.kind == "field" and iv.symbols:
        path, value = "enum name", int(spec.enum_tables[item.format_type]["values"][iv.symbols[0]])
    elif item.kind == "call" and iv.table_inputs is not None:
        path, value = "table row", int(spec.tables[item.call_name]["encode"][iv.table_inputs])
    else:
        path, value = "raw", observed
    if stats is not None:
        stats[path] += 1
    return value


def selfcheck(spec: EncodingSpec, decoded: Decoded, stats: Counter | None = None) -> tuple[bool, list[int], str]:
    """(the re-encoded word equals the original on every bit the class covers, the differing bits, a note)."""
    try:
        rebuilt = reencode(spec, decoded, stats)
    except (ReencodeError, KeyError) as exc:
        return False, [], f"re-encode failed: {exc}"
    assert decoded.cls is not None
    diff = (rebuilt ^ decoded.word) & decoded.cls.covered_mask
    return not diff, [b for b in range(WORD_BITS) if (diff >> b) & 1], ""


def describe(decoded: Decoded) -> str:
    """One line per decode: the word, its opcode, the mnemonic and class or why it did not decode."""
    head = f"0x{decoded.word:032x} opcode={decoded.opcode}"
    if decoded.cls is not None:
        return f"{head} {decoded.mnemonic} [{decoded.cls.name}]"
    if decoded.status == "ambiguous":
        return f"{head} <ambiguous: {', '.join(c.name for c in decoded.matches)}>"
    return f"{head} <{decoded.status}>"
