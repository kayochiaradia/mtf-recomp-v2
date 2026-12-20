"""Tests for sm86/front: the NVN2 container (the key, the code's trim, c1, refused control sections), the shader folder
(sm86/front/store.py), the BNSH walk (sm86/front/bnsh.py) and the program header's fields, on bytes made here; and,
with the project's own table, a program's decode stopping where the control section says. No game shader is read.
"""

from __future__ import annotations

import hashlib
import struct
import tempfile
import unittest
from pathlib import Path

import _sm86

from sm86.front import bnsh
from sm86.front.container import (
    CONTROL_BYTES,
    CONTROL_MAGIC,
    NOP_LOW16,
    ContainerError,
    code_length,
    from_area,
    from_dump,
    shader_key,
)
from sm86.front.program import ProgramDecoder, Sph
from sm86.front.store import ShaderStore
from tools.shaders import programs


def insn(low: int) -> bytes:
    return low.to_bytes(16, "little")


HEADER = struct.pack("<32I", *_sm86.sph("fragment"))


class ContainerTest(unittest.TestCase):
    def test_code_length_stops_at_padding(self) -> None:
        code = HEADER + insn(0x1234) + insn(0x5678) + bytes(16) + insn(0x9)
        self.assertEqual(code_length(code), 0x80 + 32)
        # a NOP followed by another program's header ends the program too
        code = HEADER + insn(0x1234) + insn(NOP_LOW16) + HEADER + insn(1)
        self.assertEqual(code_length(code), 0x80 + 32)
        self.assertEqual(code_length(insn(1) + insn(2)), 32)  # compute: no header

    def test_key_is_control_and_trimmed_code(self) -> None:
        code = HEADER + insn(0x1234) + bytes(16)
        ctl = _sm86.control(len(code), stage=1)
        expect = hashlib.sha256(ctl + code[:0x90]).hexdigest()
        self.assertEqual(shader_key(ctl, code), expect)
        self.assertEqual(from_dump(ctl, code[:0x90]).key, expect)

    def test_from_area_takes_c1(self) -> None:
        area = HEADER + insn(0x1234) + bytes(16) + b"C1C1C1C1" + bytes(8)
        s = from_area(_sm86.control(len(area), stage=1, c1=(8, 0xA0)), area)
        self.assertEqual((s.c1, len(s.code), s.stage, s.has_sph), (b"C1C1C1C1", 0x90, "fragment", True))

    def test_refused_control_sections(self) -> None:
        with self.assertRaisesRegex(ContainerError, "magic"):
            from_dump(bytes(CONTROL_BYTES), b"")
        with self.assertRaisesRegex(ContainerError, "bytes, not"):
            from_dump(_sm86.control(16)[:0x40], b"")
        with self.assertRaisesRegex(ContainerError, "declares"):
            from_area(_sm86.control(0x100), bytes(0x40))

    def test_compute_shape(self) -> None:
        ctl = bytearray(_sm86.control(32, stage=5))
        struct.pack_into("<4I", ctl, 0x58, 16, 16, 0, 1024)
        s = from_dump(bytes(ctl), insn(1) + insn(2))
        self.assertEqual((s.stage, s.has_sph, s.compute_shape), ("compute", False, (16, 16, 1, 1024)))


class StoreTest(unittest.TestCase):
    def test_save_load_and_a_misnamed_file(self) -> None:
        with tempfile.TemporaryDirectory() as d:
            store = ShaderStore(d)
            self.assertFalse(store.exists())
            area = HEADER + insn(7) + bytes(16) + b"constant"
            s = from_area(_sm86.control(len(area), stage=1, c1=(8, 0xA0)), area)
            store.save(s)
            self.assertEqual(store.keys(), [s.key])
            back = store.load(s.key)
            self.assertEqual((back.code, back.c1, back.control), (s.code, s.c1, s.control))
            other = "0" * 64
            for suffix in (".ctl", ".code"):
                (Path(d) / f"{s.key}{suffix}").rename(Path(d) / f"{other}{suffix}")
            with self.assertRaisesRegex(ContainerError, "not to their name"):
                store.load(other)


class BnshTest(unittest.TestCase):
    def test_stage_groups_and_attribute_mask(self) -> None:
        area = HEADER + insn(7) + bytes(16)
        vs = _sm86.control(len(area), stage=0)
        fs = _sm86.control(len(area), stage=1)
        pair = _sm86.bnsh_file([(vs, area), (fs, area)])
        buffer = bytearray(0x300)
        buffer[:12] = b"FSHA    \x00\x00\x08\x00"
        struct.pack_into("<Q", buffer, 0x48, 0x80)
        struct.pack_into("<H", buffer, 0x78, 1)
        struct.pack_into("<QQ", buffer, 0xA8, 0x188, 0x190)
        struct.pack_into("<Q", buffer, 0x128, len(buffer))
        buffer[0x16C] = 2
        buffer[0x188:0x18C] = bytes((0, 3, 1, 4))
        struct.pack_into("<I", buffer, 0x194, 2)
        for off, text in ((0x1B0, b"_i0"), (0x1C0, b"_w0")):
            struct.pack_into("<Q", buffer, off, off + 0x80)
            struct.pack_into("<H3s", buffer, off + 0x80, 3, text)
        buffer += pair + pair
        self.assertEqual(programs.program_flags(buffer), {0x300: 8})
        struct.pack_into("<Q", buffer, 0x80, 0x260)
        struct.pack_into("<H13s", buffer, 0x260, 13, b"pfx_ssao_blur")
        self.assertEqual(programs.program_flags(buffer), {0x300: 8 | (8 << 16)})
        grouped = bnsh.programs(buffer)
        self.assertEqual([(base, len(rows)) for base, rows in grouped], [(0x300, 2), (0x300 + len(pair), 2)])
        self.assertEqual(bnsh.records(buffer)[0], grouped[0][1] + grouped[1][1])
        buffer[0x189] = 16
        with self.assertRaisesRegex(ValueError, "input location"):
            programs.program_flags(buffer)
        with self.assertRaisesRegex(ValueError, "outside"):
            programs.program_flags(buffer[:64])

    def test_graphics_program_index(self) -> None:
        with tempfile.TemporaryDirectory() as d:
            folder = Path(d)
            key = bytes([1]) * 64 + bytes(96)
            programs.write(folder, {key: 128})
            data = (folder / programs.NAME).read_bytes()
            body = data[programs.HEADER.size:]
            self.assertEqual(programs.HEADER.unpack_from(data), (b"MTFPROG\0", 1, 1, hashlib.sha256(body).digest()))
            self.assertEqual(programs.ENTRY.unpack(body), (key, 128))
            with self.assertRaises(ValueError):
                programs.write(folder, {bytes(160): 7})
            self.assertEqual((folder / programs.NAME).read_bytes(), data)

    def test_walks_the_tables_and_ignores_look_alikes(self) -> None:
        area = HEADER + insn(7) + bytes(16)
        ctl = _sm86.control(len(area), stage=1)
        blob = bytearray(_sm86.bnsh_file([(ctl, area)]))
        recs, lone = bnsh.records(bytes(blob))
        self.assertEqual(len(recs), 1)
        c, d, size = recs[0]
        self.assertEqual((blob[c:c + 4], size, blob[d:d + 4]),
                         (struct.pack("<I", CONTROL_MAGIC), len(area), HEADER[:4]))
        # three words that look like a descriptor (control offset, code offset + 0x100, the same size) are not one:
        # the old search found 98 such places in the game (docs/dev/game/rendering.md#shaders)
        blob += struct.pack("<QQI", c, d + 0x100, size) + bytes(4)
        self.assertEqual(bnsh.records(bytes(blob))[0], recs)
        self.assertEqual(lone, [])

    def test_lone_control_and_broken_tables(self) -> None:
        area = insn(1) + bytes(16)
        blob = _sm86.bnsh_file([]) + _sm86.control(len(area), stage=5)
        recs, lone = bnsh.records(blob)
        self.assertEqual((recs, len(lone)), ([], 1))
        broken = bytearray(_sm86.bnsh_file([(_sm86.control(len(area), stage=5), area)]))
        broken[0x60:0x64] = b"xxxx"
        with self.assertRaisesRegex(bnsh.BnshError, "grsc"):
            bnsh.records(bytes(broken))


class SphTest(unittest.TestCase):
    def test_fields(self) -> None:
        w = _sm86.sph("geometry", w0=(1 << 24) | (1 << 15), w1=0x123 | (5 << 24), w2=4 << 24, w3=7 << 24, w4=3)
        s = Sph("geometry", tuple(w))
        self.assertEqual((s.gs_passthrough, s.kills, s.local_memory_bytes, s.patch_attributes, s.gs_invocations,
                          s.gs_topology, s.gs_max_vertices),
                         (True, True, 0x123, 5, 4, "triangle_strip", 3))  # fmt: skip
        f = Sph("fragment", tuple(_sm86.sph("fragment", w6=(2 << 0) | (1 << 8), w18=0xF, w19=2)))
        self.assertEqual((f.imap_mode(0, 0), f.imap_mode(1, 0), f.imap_mode(1, 1), f.omap_targets, f.omap_depth),
                         (2, 1, 0, 0xF, True))  # fmt: skip


class ProgramTest(unittest.TestCase):
    def test_decode_stops_where_the_control_section_says(self) -> None:
        table = _sm86.table()
        exit_ = _sm86.encode(table, "exit")
        s = _sm86.shader("vertex", [_sm86.encode(table, "mov__RI", Rd=0, Sb=5), exit_, exit_])
        ctl = bytearray(s.control)
        struct.pack_into("<I", ctl, 0x38, 0x80 + 32)  # the last word is past the instructions: data
        s = from_dump(bytes(ctl), s.code)
        sph, insns, stop = ProgramDecoder(table).program(s)
        self.assertEqual(([i.op for i in insns], stop, sph.stage), (["MOV", "EXIT"], None, "vertex"))

    def test_an_undecodable_word_stops_with_its_decode(self) -> None:
        table = _sm86.table()
        s = _sm86.shader("compute", [_sm86.encode(table, "exit"), (1 << 128) - 1])
        _, insns, stop = ProgramDecoder(table).program(s)
        self.assertEqual(len(insns), 1)
        self.assertIsNotNone(stop)
        self.assertNotEqual(stop.status, "ok")


if __name__ == "__main__":
    unittest.main()
