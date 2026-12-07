"""The project's own SM86 encoding table (sm86/table/*.toml) loaded as the decoder reads a specification.

Why: decision 0010 option 4. The table is written from published encodings (Mesa's NAK encoder and nouveau's GV100
emitter, MIT; facts from nxnative's docs) and lives in the tree, so the decoder needs no developer's file. It offers
the attributes `EncodingSpec` offers (`classes`, `by_opcode`, `opcode_of`, `enum_tables`, `tables`, `slots`,
`opcode_slots`, `meta`, `path`) and builds the same `InstructionClass` objects, so decoder.py, the front end and the
translator read either source through one interface (Adapter) and nothing downstream changes.

The files hold data only: slots are written as bit ranges, fields as one line each, classes as lists of fields and
named field groups, every class with the source it was written from (docs/dev/reference/sm86-table.md).
"""

from __future__ import annotations

import re
import tomllib
from pathlib import Path

from .spec import WORD_BITS, InstructionClass, Slot

ROOT = Path(__file__).resolve().parents[2]
FOLDER = ROOT / "sm86" / "table"
INDEX = "index.toml"
CBUF_CALL = "ConstBankAddress"

# doc: docs/dev/reference/sm86-table.md#the-file-format
# one field line: "<name> <bits>[|<bits>] [<enum> | call:<NAME>] [=<constant>]"; bits "-" is a field over no bits: a
# value the row implies for every word it accepts (its enum's value 0), where behaviour fixes the value the translator
# reads but no word shows where it is encoded
_FIELD = re.compile(
    r"^(?P<name>\S+)\s+(?P<bits>[0-9.,|]+|-)(?:\s+(?P<type>(?!=)\S+))?(?:\s*=\s*(?P<const>\S+))?$"
)
NO_BITS = "-"


class TableError(Exception):
    """The table files are not a table the decoder can use; the message names the file and the line."""


def bits_text(mask: int) -> str:
    """The bits of `mask` as the table files write them: '40..43,90' (half-open ranges)."""
    out, b = [], 0
    while mask >> b:
        if mask >> b & 1:
            e = b
            while mask >> e & 1:
                e += 1
            out.append(str(b) if e == b + 1 else f"{b}..{e}")
            b = e
        else:
            b += 1
    return ",".join(out)


def parse_bits(text: str) -> list[int]:
    """'16..24' -> 16..23, '91' -> [91], '0..12,91' -> 0..11 and 91 (field bit i is the i-th position listed)."""
    out: list[int] = []
    for part in text.split(","):
        if ".." in part:
            lo, hi = (int(x) for x in part.split(".."))
            if not 0 <= lo < hi <= WORD_BITS:
                raise ValueError(f"bad range {part}")
            out.extend(range(lo, hi))
        else:
            b = int(part)
            if not 0 <= b < WORD_BITS:
                raise ValueError(f"bad bit {part}")
            out.append(b)
    if len(set(out)) != len(out):
        raise ValueError(f"{text}: a bit listed twice")
    return out


class OwnTable:
    """The decoding model loaded from sm86/table/: what `EncodingSpec` offers, from the project's own files."""

    def __init__(self, folder: Path | str = FOLDER) -> None:
        self.path = Path(folder)
        index = self._read(self.path / INDEX)
        try:
            self.meta = dict(index["meta"])
            self.sources: dict[str, dict] = dict(index["sources"])
            self.enum_tables = {
                n: {"values": dict(e["values"]), "source": e.get("source", "")} for n, e in index["enums"].items()
            }
            groups: dict[str, list[str]] = dict(index.get("groups", {}))
            self.formsets: dict[str, dict] = dict(index.get("formsets", {}))
            files = list(self.meta["files"])
            self.unlisted_zero = {"zero": True, "free": False}[self.meta.get("unlisted_bits", "free")]
        except (KeyError, TypeError, AttributeError) as e:
            raise TableError(f"{self.path / INDEX}: not an index ({type(e).__name__}: {e})") from e
        self.tables: dict = {}
        self.slots: dict[str, Slot] = {}
        self.class_sources: dict[str, str] = {}
        self.classes: list[InstructionClass] = []
        self.opcode_slots = [self._slot(self.meta["opcode_bits"])]
        for name in files:
            doc = self._read(self.path / name)
            for k, raw in enumerate(doc.get("class", [])):
                where = f"{name} class {k + 1} ({raw.get('name', '?')})"
                try:
                    for one in self._expand(raw):
                        self.classes.append(self._class(one, groups, where))
                except (KeyError, TypeError, ValueError) as e:
                    raise TableError(f"{self.path / where}: {e}") from e
        seen: set[str] = set()
        self.by_opcode: dict[int, list[InstructionClass]] = {}
        for c in self.classes:
            if c.name in seen:
                raise TableError(f"{self.path}: class {c.name!r} defined twice")
            seen.add(c.name)
            assert c.opcode is not None
            self.by_opcode.setdefault(int(c.opcode.value), []).append(c)

    @staticmethod
    def _read(path: Path) -> dict:
        try:
            with open(path, "rb") as f:
                return tomllib.load(f)
        except (OSError, tomllib.TOMLDecodeError) as e:
            raise TableError(f"{path}: {e}") from e

    def _slot(self, bits: str) -> Slot:
        slot = self.slots.get(bits)
        if slot is None and bits == NO_BITS:
            slot = self.slots[bits] = Slot(bits, [])
        if slot is None:
            positions = parse_bits(bits)
            if positions != sorted(positions) and "," not in bits:
                raise ValueError(f"{bits}: positions must ascend")
            slot = self.slots[bits] = Slot(bits, positions)
        return slot

    def _entry(self, line: str, where: str) -> tuple[str, dict]:
        m = _FIELD.match(line.strip())
        if not m:
            raise ValueError(f"{where}: field line {line!r} is not '<name> <bits> [<type>] [=<value>]'")
        name, kind_type, const = m["name"], m["type"], m["const"]
        slot_names = [self._slot(b).name for b in m["bits"].split("|")]
        entry: dict = {"bit_slot": slot_names}
        if const is not None:
            entry.update(kind="constant", value=int(const, 0))
        elif kind_type and kind_type.startswith("call:"):
            entry.update(kind="call", call_name=kind_type[5:])
        else:
            entry["kind"] = "field"
            if kind_type:
                if kind_type not in self.enum_tables:
                    raise ValueError(f"{where}: field {name} names enum {kind_type!r}, which the index does not define")
                entry["format_type"] = kind_type
        if len(slot_names) > 1 and entry["kind"] != "call":
            raise ValueError(f"{where}: field {name} has several slots but is not a call")
        return name, entry

    # doc: docs/dev/reference/sm86-table.md#operand-forms
    def _expand(self, raw: dict) -> list[dict]:
        """A class row as written, or, with `formset`, one class per operand form: name `<name>__<token>`, opcode the
        9-bit opcode with the form in bits 9..11 and bit 91 as the form says (nak: encode_alu_base), the form's operand
        groups after the row's own (`forms` picks some of the set's forms)."""
        if "formset" not in raw:
            return [raw]
        fs = self.formsets.get(raw["formset"])
        if fs is None:
            raise ValueError(f"formset {raw['formset']!r} is not defined in the index")
        op9 = int(raw["opcode"])
        if op9 >> 9:
            raise ValueError(f"opcode {op9:#x} of a formset row must be the 9-bit opcode")
        out = []
        for form in raw.get("forms", [int(f) for f in fs]):
            f = fs.get(str(form))
            if f is None:
                raise ValueError(f"form {form} is not in formset {raw['formset']!r}")
            one = dict(raw)
            one["name"] = f"{raw['name']}__{f['token']}"
            one["opcode"] = op9 | int(form) << 9 | int(f.get("bit91", 0)) << 12
            one["use"] = list(raw.get("use", [])) + list(f["use"])
            out.append(one)
        return out

    def _class(self, raw: dict, groups: dict[str, list[str]], where: str) -> InstructionClass:
        name, mnemonic, opcode = raw["name"], raw["mnemonic"], int(raw["opcode"])
        source = raw.get("source", "")
        if source.split(":")[0] not in self.sources:
            raise ValueError(f"source {source!r} is not one of the index's sources")
        lines: list[str] = []
        for g in raw.get("use", []):
            if g not in groups:
                raise ValueError(f"group {g!r} is not defined in the index")
            lines.extend(groups[g])
        lines.extend(raw.get("fields", []))
        slot_values: dict[str, dict] = {
            "Opcode": {"kind": "constant", "value": opcode, "bit_slot": [self.opcode_slots[0].name]}
        }
        covered = self.opcode_slots[0].mask
        for line in lines:
            fname, entry = self._entry(line, where)
            if fname in slot_values:
                raise ValueError(f"field {fname} defined twice")
            for s in entry["bit_slot"]:
                if covered & self.slots[s].mask:
                    raise ValueError(f"field {fname} ({s}) overlaps another field of the class")
                covered |= self.slots[s].mask
            slot_values[fname] = entry
        # doc: docs/dev/reference/sm86-table.md#unlisted-bits
        unlisted = ((1 << WORD_BITS) - 1) & ~covered
        if self.unlisted_zero and unlisted:
            slot_values["unlisted"] = {
                "kind": "constant",
                "value": 0,
                "bit_slot": [self._slot(bits_text(unlisted)).name],
            }
        self.class_sources[name] = source
        return InstructionClass(
            name,
            {"mnemonic": [mnemonic], "slot_values": slot_values},
            self.slots,
            self.enum_tables,
            self.tables,
            bool(raw.get("alternate")),
        )

    def opcode_of(self, word: int) -> int:
        return self.opcode_slots[0].extract(word)
