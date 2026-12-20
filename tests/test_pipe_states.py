"""Tests for tools/gfx/pipe_states.py, the shipped pipeline state list
(docs/dev/reference/vk-pipelines.md#the-shipped-list): the writer and reader on one fixture (the same text
runtime/tests/test_vk_parts.c gfx-vk-pipe-states reads with the runtime, and the same record hashes), the field table
against the runtime's (vk_pipe_states.c FIELDS), every way a line is refused, the merge of per-PC key lists written here
(union, sorted, each once, invalid records refused, records whose shader keys a made-up shader pack lacks dropped), and
the committed list itself (as the runtime reads it, sorted, in the writer's form). No game files.
"""

import contextlib
import io
import re
import struct
import tempfile
import unittest
from pathlib import Path

from _load import ROOT, load

ps = load("tools/gfx/pipe_states.py", "pipe_states_test")
pipe_keys = ps.pipe_keys
shader_pack = ps.shader_pack

# runtime/tests/test_vk_parts.c GOLDEN holds the same text and the same three hashes
GOLDEN = (
    "# made-up records: a compute pipeline, a graphics one with most fields, one with a geometry stage\n"
    "mtf-pipeline-states 1\n"
    "cs=" + "11" * 32 + "\n"
    "vs=" + "a1" * 32 + " fs=" + "b2" * 32 + " va0=a40000 va3=1 inst=4 ct0=37 ct1=43 depth=129 stencil=129 blend=1"
    " cmask=fffffff0 bl0=010203040506 patch=4 vpfix=1 psize=40000000\n"
    "vs=" + "c3" * 32 + " gs=" + "d4" * 32 + " smask=f depth=125 topo=0 samples=4\n"
)
HASHES = (0x8CD8C7B98AFE27C5, 0x61CE9EC5029165CB, 0x7A7A8D69231B2CFB)


def state_of(rec: bytes) -> tuple:
    return pipe_keys.STATE.unpack_from(rec, ps.STATE_AT)


def graphics(n: int, vs: int = 0xA1, fs: int = 0xB2) -> bytes:
    """A graphics record as the runtime writes one (vk_keys_rec_make): keys, the state, its hash."""
    body = bytearray(ps.REC_SIZE)
    body[0:32], body[32:64] = bytes([vs]) * 32, bytes([fs]) * 32
    fields = list(pipe_keys.STATE.unpack(bytes(pipe_keys.STATE.size)))
    fields[5] = n                       # va0
    fields[22] = 1                      # sample mask
    fields[23] = 37                     # target 0: R8G8B8A8_UNORM
    fields[31] = fields[32] = 129       # D24_UNORM_S8_UINT
    fields[34] = 0xFFFFFFFF
    fields[84], fields[85], fields[86], fields[87] = 3, 1, 2, 3
    fields[90], fields[91] = 1, 3
    fields[95] = 1.0
    body[ps.STATE_AT : ps.STATE_AT + pipe_keys.STATE.size] = pipe_keys.STATE.pack(*fields)
    return ps.seal(body)


def compute(byte: int) -> bytes:
    body = bytearray(ps.REC_SIZE)
    body[160:192] = bytes([byte]) * 32
    return ps.seal(body)


def key_file(records: list[bytes]) -> bytes:
    return pipe_keys.HEADER.pack(pipe_keys.MAGIC, 2, ps.REC_SIZE, len(records), 0) + b"".join(records)


def fake_pack(folder: Path, keys: dict[bytes, int]) -> None:
    """A shaders.pack with only its header and index (what the merge reads), entries sorted by key."""
    folder.mkdir(parents=True, exist_ok=True)
    out = shader_pack.HEAD.pack(shader_pack.MAGIC, shader_pack.VERSION, len(keys))
    for key in sorted(keys):
        out += shader_pack.ENTRY.pack(key, 0, 0, 0, 0, keys[key])
    (folder / "shaders.pack").write_bytes(out)


class FixtureTest(unittest.TestCase):
    def test_golden_reads_and_writes_back(self) -> None:
        records, problems, lines = ps.read_text(GOLDEN)
        self.assertEqual(problems, [])
        self.assertEqual(len(records), 3)
        self.assertEqual(tuple(struct.unpack_from("<Q", r, 416)[0] for r in records), HASHES)
        self.assertEqual(ps.write_text(records), ps.COMMENT + GOLDEN.split("\n", 1)[1])
        for r, line in zip(records, lines, strict=True):
            self.assertEqual(ps.line_of(r), line)
            self.assertIsNone(ps.check_record(r))
        f = state_of(records[1])
        self.assertEqual(records[1][0:32], b"\xa1" * 32)
        self.assertEqual((f[5], f[8], f[21], f[22]), (0xA40000, 1, 4, 1))      # va0, va3, inst, smask (default)
        self.assertEqual((f[23], f[24], f[31], f[32]), (37, 43, 129, 129))
        self.assertEqual((f[33], f[34]), (1, 0xFFFFFFF0))
        self.assertEqual(f[35:41], (1, 2, 3, 4, 5, 6))
        self.assertEqual(f[84:93], (3, 1, 2, 4, 0, 0, 1, 3, 1))          # topo .. vpfix: defaults and the line's
        self.assertEqual(f[95], 2.0)
        g = state_of(records[2])
        self.assertEqual(records[2][64:96], b"\xd4" * 32)
        self.assertEqual((g[22], g[31], g[84], g[85], g[87], g[95]), (0xF, 125, 0, 4, 3, 1.0))
        self.assertEqual(records[0][160:192], b"\x11" * 32)
        self.assertFalse(any(records[0][: 160] + records[0][192:416]))   # a compute record: its key and nothing else

    def test_crlf_and_spaces_read_the_same(self) -> None:
        a, _, _ = ps.read_text(GOLDEN)
        b, problems, _ = ps.read_text(GOLDEN.replace("\n", "\r\n"))
        self.assertEqual((a, problems), (b, []))
        head, body = GOLDEN.split("mtf-pipeline-states 1\n")
        spaced = "\n".join(" " * (i + 1) + line.replace(" ", "  ") + " " for i, line in enumerate(body.splitlines()))
        c, problems, _ = ps.read_text(head + "mtf-pipeline-states 1\n" + spaced + "\n")
        self.assertEqual((a, problems), (c, []))

    def test_refused_lines(self) -> None:
        vs, fs = "vs=" + "a1" * 32, " fs=" + "b2" * 32
        bad = [
            vs + " foo=1",                       # not a field
            vs + " " + vs[0:],                   # given twice
            "vs=" + "A1" * 32,                   # upper case
            "vs=" + "a1" * 31 + "a",             # 63 digits
            "cs=" + "11" * 32 + " ct0=37",       # a compute record with a state
            vs + " cs=" + "11" * 32,             # cs not first
            vs + fs + " inst=04",                # a leading zero
            vs + fs + " samples=300",            # past a byte
            vs + fs + " samples=3",              # not a power of two (the runtime's range check)
            vs + fs + " va16=1",                 # no 17th attribute
            vs + fs + " va01=1",                 # an index with a leading zero
            "fs=" + "b2" * 32,                   # no vertex shader
            vs + fs + " psize=7fc00000",         # NaN
            vs + fs + " ct0=5000",               # not a format
            vs + fs + " ct0=37=1",               # not a value
        ]
        for line in bad:
            with self.subTest(line=line[-24:]), self.assertRaises(ValueError):
                ps.record_of(line)
        text = "mtf-pipeline-states 1\n" + "\n".join(bad) + "\n" + GOLDEN.split("\n", 2)[2]
        records, problems, _ = ps.read_text(text)
        self.assertEqual((len(records), len(problems)), (3, len(bad)))   # the good ones kept

    def test_header(self) -> None:
        for text in ("mtf-pipeline-states 2\ncs=" + "11" * 32 + "\n", "# only a comment\n", ""):
            records, problems, _ = ps.read_text(text)
            self.assertEqual(records, [])
            self.assertEqual(len(problems), 1)

    def test_fields_match_the_runtime(self) -> None:
        src = (ROOT / "runtime/gfx/vk/vk_pipe_states.c").read_text(encoding="utf-8")
        rows = re.findall(r'\{"(\w+)", K_(\w+), (\d+), (\d+), '
                          r"(?:\(uint16_t\)offsetof\(VkKeyRec, (key\[\d\])\)|S\((\w+)\)), (0x[0-9a-f]+u?|\d+)\}", src)
        c = tuple((n, k, int(cnt), int(sz), key or member, int(d.rstrip("u"), 0))
                  for n, k, cnt, sz, key, member, d in rows)
        self.assertEqual(c, ps.FIELDS)
        self.assertIn('HEADER[] = "' + ps.HEADER + '"', src)
        keys_c = (ROOT / "runtime/gfx/vk/vk_int.h").read_text(encoding="utf-8")
        self.assertIn(f"VK_KEYS_MAX = {ps.KEYS_MAX}", keys_c)

    def test_runtime_records_round_trip(self) -> None:
        for rec in (graphics(0), graphics(0x12345), compute(0x33)):
            self.assertIsNone(ps.check_record(rec))
            self.assertEqual(ps.record_of(ps.line_of(rec)), rec)


class MergeTest(unittest.TestCase):
    def run_tool(self, *args: str) -> int:
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            return ps.main(list(args))

    def test_merge_ignores_stale_patch_size_on_triangles(self) -> None:
        old = bytearray(graphics(2))
        old[ps.field_at("patch_points")] = 4
        patch = bytearray(old)
        patch[ps.field_at("topology_class")] = 10
        patch[96:160] = b"\x12" * 64
        with tempfile.TemporaryDirectory() as tmp:
            src, out = Path(tmp) / "local.bin", Path(tmp) / "shipped.txt"
            out.write_text(ps.write_text([ps.seal(old)]), encoding="utf-8")
            src.write_bytes(key_file([graphics(2), ps.seal(patch), compute(8)]))
            self.assertEqual(self.run_tool("merge", str(src), "--into", str(out), "--shaders", "none"), 0)
            self.assertEqual(set(ps.read_list(out)[0]), {graphics(2), ps.seal(patch), compute(8)})

    def test_merge_union_sorted_once(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            a, b = d / "a.bin", d / "b.bin"
            a.write_bytes(key_file([graphics(1), graphics(2), compute(0x33)]))
            broken = bytearray(graphics(9))
            broken[300] ^= 1   # its hash no longer matches: refused alone
            b.write_bytes(key_file([graphics(2), graphics(3), bytes(broken), graphics(4, vs=0xEE)]))
            fake_pack(d / "shaders", {b"\xa1" * 32: 0, b"\xb2" * 32: 1, b"\x33" * 32: 5, b"\xee" * 32: 1})
            out = d / "list.txt"
            shaders = str(d / "shaders")
            self.assertEqual(self.run_tool("merge", str(a), str(b), "--into", str(out), "--shaders", shaders), 0)
            records, problems, lines = ps.read_text(out.read_text(encoding="utf-8"))
            self.assertEqual(problems, [])
            self.assertEqual(lines, sorted(lines))
            # graphics(4, vs=0xee) is dropped: 0xee is a fragment shader's key, not a vertex one's
            self.assertEqual(set(records), {graphics(1), graphics(2), graphics(3), compute(0x33)})
            self.assertEqual(self.run_tool("check", str(out), "--shaders", str(d / "shaders")), 0)
            before = out.read_bytes()
            self.assertEqual(self.run_tool("merge", str(a), "--into", str(out), "--shaders", str(d / "shaders")), 0)
            self.assertEqual(out.read_bytes(), before)   # nothing new: the same bytes
            c = d / "c.bin"
            c.write_bytes(key_file([graphics(5)]))
            self.assertEqual(self.run_tool("merge", str(c), "--into", str(out), "--shaders", "none"), 0)
            self.assertEqual(len(ps.read_text(out.read_text(encoding="utf-8"))[0]), 5)   # the file's records kept
            self.assertEqual(self.run_tool("merge", str(c), "--into", str(out), "--replace", "--shaders", "none"), 0)
            self.assertEqual(ps.read_text(out.read_text(encoding="utf-8"))[0], [graphics(5)])

    def test_version_1_list_merges(self) -> None:
        rec = graphics(7)
        legacy = rec[:160] + rec[192:416]
        legacy += struct.pack("<Q", ps.fnv1a(legacy))
        data = pipe_keys.HEADER.pack(pipe_keys.MAGIC, 1, 392, 1, 0) + legacy
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "v1.bin"
            p.write_bytes(data)
            self.assertEqual(ps.read_list(p), ([rec], []))

    def test_check_finds_order_and_form(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "x.txt"
            body = GOLDEN.split("\n", 2)[2].splitlines()
            p.write_text("mtf-pipeline-states 1\n" + "\n".join(reversed(body)) + "\n", encoding="utf-8")
            self.assertEqual(self.run_tool("check", str(p)), 1)   # not sorted
            p.write_text("mtf-pipeline-states 1\n" + body[0] + "\n" + body[0] + "\n", encoding="utf-8")
            self.assertEqual(self.run_tool("check", str(p)), 1)   # repeated
            p.write_text("mtf-pipeline-states 1\n" + body[2].replace(" smask=f", "") + " smask=f\n", encoding="utf-8")
            self.assertEqual(self.run_tool("check", str(p)), 1)   # fields out of the writer's order
            p.write_text(GOLDEN, encoding="utf-8")
            self.assertEqual(self.run_tool("check", str(p)), 0)


class CommittedListTest(unittest.TestCase):
    def test_the_shipped_list_reads_whole(self) -> None:
        """The repository's list: every line read as the runtime reads it, sorted, once, in the writer's form."""
        self.assertTrue(ps.DEFAULT_LIST.is_file(), f"missing shipped pipeline list: {ps.DEFAULT_LIST}")
        with contextlib.redirect_stdout(io.StringIO()) as out:
            self.assertEqual(ps.check(ps.DEFAULT_LIST, None), 0, out.getvalue())
        self.assertLess(ps.DEFAULT_LIST.stat().st_size, 2 * 1024 * 1024)   # tools/git/check_content.py's limit


if __name__ == "__main__":
    unittest.main()
