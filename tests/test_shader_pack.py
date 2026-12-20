"""Tests for tools/shaders/pack.py, the writer of <folder>/shaders.pack that runtime/gfx/vk/vk_shader_pack.c reads:
the bytes it writes for two made-up translations (the same bytes runtime/tests/test_vk_pack.c reads back), the record's
fields, what it leaves out, the checks of its folder, and that its tables are the runtime's (the binding kinds and the
stage names are read from the C sources). No game files.
"""

import re
import struct
import tempfile
import unittest
from pathlib import Path

from _load import load

pack = load("tools/shaders/pack.py", "pack_test")
ROOT = Path(__file__).resolve().parents[1]

# The pack of GOOD and BAD below; runtime/tests/test_vk_pack.c holds the same text and reads it with the runtime's
# reader
GOLDEN = (
    "4d54465348504b00010000000200000011111111111111111111111111111111111111111111111111111111111111118000000000000000"
    "1800000055000000a800000005000000ababababababababababababababababababababababababababababababababf000000000000000"
    "18000000c60000008202000001000000030223070006010000000000050000000000000034120000050100ff010000000000000000000000"
    "000000000000000000000000000000000000000000002d00612062696e646c6573732068616e646c65202862616e6b203329206973206e6f"
    "7420696d706c656d656e74656400000003022307000601000000000005000000000000003412000001030201010000000f00000009000000"
    "0200000000020000080000000800000001000000260000000000010400000000000000006002000000000000000000000000000000000000"
    "00000000000000000100040200000100300000000000000073616d706c65723244536861646f770000000000000000000200030001000000"
    "100000000000000000000000000000000000000000000000000000000000000073686164657244656d6f7465546f48656c706572496e766f"
    "636174696f6e00776172703332000000"
)
SPV = struct.pack("<6I", 0x07230203, 0x10600, 0, 5, 0, 0x1234)
GOOD = {
    "format": 1,
    "stage": "fragment",
    "bindings": [
        {"binding": 0, "kind": "uniform_bank", "bank": 4, "fixed_bytes": [304, 308, 592]},
        {"binding": 1, "kind": "texture", "type": "sampler2DShadow", "handle": {"bank": 2, "byte": 48},
         "bindless": False},
        {"binding": 2, "kind": "storage", "address": {"bank": 0, "byte": 16}, "written": True, "atomic": False},
    ],
    "needs": ["shaderDemoteToHelperInvocation", "warp32"],
    "state": {"targets_mask": "0xf", "writes_depth": False, "kills": True, "workgroup": [8, 8, 1], "shared_bytes": 512,
              "input_topology": "lines_adjacency"},  # fmt: skip
    "io": {"inputs": [{"generic": 0}, {"generic": 3}], "outputs": [{"generic": 1}]},
}
BAD = {
    "format": 1,
    "stage": "compute",
    "bindings": [
        {"binding": 0, "kind": "texture", "type": "sampler2D", "handle": {"bank": 3, "byte": 8}, "bindless": True}
    ],
    "needs": [],
}  # fmt: skip
KEY_GOOD, KEY_BAD = "ab" * 32, "11" * 32


def make(folder: Path, files: dict[str, tuple[bytes, object | bytes]]) -> None:
    import json

    for key, (spv, desc) in files.items():
        (folder / f"{key}.spv").write_bytes(spv)
        (folder / f"{key}.json").write_bytes(desc if isinstance(desc, bytes) else json.dumps(desc).encode())


class PackTest(unittest.TestCase):
    def folder(self, files: dict[str, tuple[bytes, object | bytes]]) -> Path:
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        folder = Path(tmp.name)
        make(folder, files)
        return folder

    def test_golden_bytes(self) -> None:
        """The writer's bytes for two translations: what the runtime's reader is tested on."""
        folder = self.folder({KEY_GOOD: (SPV, GOOD), KEY_BAD: (SPV, BAD)})
        n, size, left_out = pack.pack(folder)
        data = (folder / "shaders.pack").read_bytes()
        self.assertEqual((n, size, left_out, len(data)), (2, 464, [], 464))
        self.assertEqual(data.hex(), GOLDEN)
        self.assertEqual(pack.pack(folder, readers=1), (n, size, left_out))
        self.assertEqual((folder / "shaders.pack").read_bytes(), data)
        self.assertEqual(pack.HEAD.size, 16)
        self.assertEqual(pack.ENTRY.size, 56)

    def test_layout(self) -> None:
        """The index is sorted by key, each entry says where its SPIR-V and record are and the loose .json's size."""
        data = bytes.fromhex(GOLDEN)
        magic, version, count = pack.HEAD.unpack_from(data)
        self.assertEqual((magic, version, count), (b"MTFSHPK\0", 1, 2))
        keys = []
        for i in range(count):
            key, off, spv, rec, json_size, stage = pack.ENTRY.unpack_from(data, 16 + 56 * i)
            keys.append(key.hex())
            self.assertEqual(off % 8, 0)
            self.assertEqual(data[off : off + spv], SPV)
            self.assertEqual(len(data[off + spv + (-spv % 8) : off + spv + (-spv % 8) + rec]), rec)
            self.assertEqual(stage, 1 if key.hex() == KEY_GOOD else 5)
            self.assertEqual(json_size, {KEY_GOOD: 642, KEY_BAD: 168}[key.hex()])
        self.assertEqual(keys, sorted(keys))

    def test_record_fields(self) -> None:
        stage, rec = pack.iface_record(GOOD)
        self.assertEqual(stage, 1)
        head = pack.RECORD.unpack_from(rec)
        # stage, bindings, flags (kills), gs_input (lines), format, targets, inputs, outputs, shared, workgroup, needs,
        # refuse
        self.assertEqual(head, (1, 3, 2, 1, 1, 15, 9, 2, 512, 8, 8, 1, 38, 0))
        b0 = pack.BINDING.unpack_from(rec, pack.RECORD.size)
        self.assertEqual(b0[:5], (0, 1, 4, 0, 0))
        self.assertEqual(b0[6:8], (0, 608))  # byte, bank_need: 592 rounded to 16, plus one vec4
        b1 = pack.BINDING.unpack_from(rec, pack.RECORD.size + 40)
        shadow = b"sampler2DShadow" + bytes(9)
        self.assertEqual((b1[1], b1[2], b1[5], b1[6], b1[8]), (4, 2, 1, 48, shadow))  # kind texture, shadow flag
        b2 = pack.BINDING.unpack_from(rec, pack.RECORD.size + 80)
        self.assertEqual((b2[1], b2[3], b2[4]), (3, 1, 0))  # storage, written, not atomic
        self.assertTrue(rec.endswith(b"shaderDemoteToHelperInvocation\0warp32\0"))

    def test_defaults_as_the_runtime_reads_them(self) -> None:
        """What vk_shader.c's reader gives for what a description leaves out."""
        stage, rec = pack.iface_record({"format": 1, "stage": "vertex", "bindings": [{"binding": 3, "kind": "image"}]})
        self.assertEqual(stage, 0)
        head = pack.RECORD.unpack_from(rec)
        self.assertEqual(head[3], -1)  # no input topology
        b = pack.BINDING.unpack_from(rec, pack.RECORD.size)
        self.assertEqual((b[0], b[1], b[3]), (3, 5, 1))  # an image with no "written": assumed written
        self.assertEqual(pack.iface_record({"stage": "no such stage"})[0], pack.UNKNOWN_STAGE)
        stage, rec = pack.iface_record({"format": 1, "stage": "geometry", "bindings": [{"kind": "mystery"}]})
        self.assertEqual(pack.RECORD.unpack_from(rec)[13], len(b"binding kind mystery unknown here"))
        self.assertTrue(rec.endswith(b"binding kind mystery unknown here"))
        _, rec = pack.iface_record({"stage": "fragment", "bindings": [{"kind": "uniform_bank"}] * 65})
        self.assertEqual(pack.RECORD.unpack_from(rec)[1], 65)  # counted, not stored: the runtime refuses the count
        self.assertEqual(len(rec), pack.RECORD.size)

    def test_left_out(self) -> None:
        """A translation the record cannot hold stays loose; so does a file that is not JSON."""
        long_needs = dict(GOOD, needs=["x" * 40] * 8)
        folder = self.folder({KEY_GOOD: (SPV, GOOD), KEY_BAD: (SPV, long_needs), "cd" * 32: (SPV, b"{not json"),
                              "ef" * 32: (SPV[:-1], GOOD), "01" * 32: (SPV, dict(GOOD, stage="mesh"))})  # fmt: skip
        (folder / ("22" * 32 + ".spv")).write_bytes(SPV)  # no .json beside it
        n, _, left_out = pack.pack(folder)
        self.assertEqual(n, 1)
        self.assertEqual(len(left_out), 4)
        for k in (KEY_BAD, "cd" * 32, "ef" * 32, "01" * 32):
            self.assertTrue(any(k[:16] in line for line in left_out), k)

    def test_tables_are_the_runtimes(self) -> None:
        """The binding kinds, the stage names and the limits are those vk_int.h and vk_shader.c have."""
        header = (ROOT / "runtime/gfx/vk/vk_int.h").read_text(encoding="utf-8")
        names = re.search(r"enum \{ (VKB_UNIFORM_BANK = 1(?:, VKB_\w+)*) \};", header)
        assert names
        enum = {n.split(" = ")[0]: i + 1 for i, n in enumerate(names.group(1).split(", "))}
        shader = (ROOT / "runtime/gfx/vk/vk_shader.c").read_text(encoding="utf-8")
        kinds = dict(re.findall(r'\{"(\w+)", (VKB_\w+)\}', shader))
        self.assertEqual({k: enum[v] for k, v in kinds.items()}, pack.KINDS)
        stage_json = re.search(r"STAGE_JSON\[\] = \{([^}]*)\}", shader)
        assert stage_json
        self.assertEqual(tuple(re.findall(r'"(\w+)"', stage_json.group(1))), pack.STAGES)
        self.assertEqual(int(re.search(r"VK_STAGE_BINDINGS = (\d+)", header).group(1)), pack.MAX_BINDINGS)  # type: ignore[union-attr]
        self.assertEqual(int(re.search(r"VK_IFACE_NEEDS = (\d+)", header).group(1)) - 1, pack.MAX_NEEDS_BYTES)  # type: ignore[union-attr]
        self.assertEqual(int(re.search(r"VK_IFACE_REFUSE = (\d+)", header).group(1)) - 1, pack.MAX_REFUSE_BYTES)  # type: ignore[union-attr]
        c_pack = (ROOT / "runtime/gfx/vk/vk_shader_pack.c").read_text(encoding="utf-8")
        for name, want in (("HEAD_BYTES", pack.HEAD.size), ("ENTRY_BYTES", pack.ENTRY.size), ("VERSION", pack.VERSION),
                           ("REC_HEAD", pack.RECORD.size), ("REC_BINDING", pack.BINDING.size)):  # fmt: skip
            self.assertEqual(int(re.search(rf"\b{name} = (\d+)", c_pack).group(1)), want, name)  # type: ignore[union-attr]

    def test_main(self) -> None:
        folder = self.folder({KEY_GOOD: (SPV, GOOD)})
        self.assertEqual(pack.main(["--dir", str(folder)]), 0)
        self.assertTrue((folder / "shaders.pack").is_file())
        self.assertEqual(pack.main(["--dir", str(folder / "nowhere")]), 2)


if __name__ == "__main__":
    unittest.main()
