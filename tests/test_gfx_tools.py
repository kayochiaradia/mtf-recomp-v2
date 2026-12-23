"""Tests for the graphics tools: tools/gfx/capture_read.py on capture files written here record by record (every
record type, a cut file, a malformed submission), and tools/survey/nvn_names.py (the kind rules, the file it writes,
and its check against a made-up front end), tools/gfx/shader_stats.py on shaders made here,
tools/gfx/frame_stats.py on frame tables made here, and tools/gfx/pipe_keys.py on pipeline key files made here. No game
files.
"""

import contextlib
import hashlib
import io
import struct
import tempfile
import unittest
from pathlib import Path

from _load import load

capture_read = load("tools/gfx/capture_read.py", "capture_read_test")
nvn_names = load("tools/survey/nvn_names.py", "nvn_names_test")
shader_stats = load("tools/gfx/shader_stats.py", "shader_stats_test")
frame_stats = load("tools/gfx/frame_stats.py", "frame_stats_test")
pipe_keys = load("tools/gfx/pipe_keys.py", "pipe_keys_test")


def rec(kind: int, body: bytes) -> bytes:
    return struct.pack("<II", kind, len(body)) + body


def op(proc: int, *words: int) -> bytes:
    return struct.pack("<HHI", proc, 1 + len(words), 1) + b"".join(struct.pack("<Q", w) for w in words)


def names() -> bytes:
    out = b""
    for pid, name, sig in ((3, "nvnCommandBufferReportValue", "uI"), (7, "nvnCommandBufferDrawArrays", "iii")):
        out += rec(1, struct.pack("<HBB", pid, len(name), len(sig)) + name.encode() + sig.encode())
    return out


def present(frame: int, view: int) -> bytes:
    return rec(8, struct.pack("<QQiiiiiiQ", 1, frame, view, 0, 0, 2560, 1440, 1, 16666667 * frame))


def capture(frames: int, end: bool = True) -> bytes:
    data = b"NVNCAP01" + struct.pack("<II", 1, 0) + names()
    data += rec(2, struct.pack("<QQQII", 1, 0x8000000000, 0x10000, 0x21, 1))
    data += rec(12, struct.pack("<5Q", 2, 0x8000010000, 1, 0, 0x10000))
    data += rec(3, struct.pack("<25i", *range(25)) + struct.pack("<3Q", 0x8000000000, 0x1000, 0))
    data += rec(4, struct.pack("<I", 1) + bytes(40))
    data += rec(5, struct.pack("<QiII", 9, 1, 4, 8) + bytes(32) + bytes(12))
    data += rec(6, struct.pack("<QII", 5, 3, 1) + struct.pack("<8Q", 9, 0, 0, 0, 0, 0, 0, 0))
    for f in range(1, frames + 1):
        data += rec(9, struct.pack("<QQ", 0x8000000000, 16) + bytes(16))
        data += rec(13, struct.pack("<QQ", 0x8000000000, 0x1000))
        ops = op(3, 0x1234, 0x8000000100) + op(7, 4, 0, 3) + op(7, 4, 3, 3)
        data += rec(7, struct.pack("<QII", 1, 3, 0) + ops)
        data += rec(10, struct.pack("<II6iQQ", 1, 1, 0, 0, 0, 2, 1, 1, 8, 8) + bytes(8))
        data += present(f, 1)
    if end:
        data += rec(11, struct.pack("<Q", frames))
    return data


class CaptureReadTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def write(self, data: bytes) -> Path:
        p = self.dir / "t.nvncap"
        p.write_bytes(data)
        return p

    def test_every_record(self):
        cap = capture_read.read(self.write(capture(3)))
        s = capture_read.summary(cap)
        self.assertEqual(s["frames"], 3)
        self.assertEqual(s["end record"], 3)
        self.assertEqual(s["submits"], 3)
        self.assertEqual(s["commands"], 9)
        self.assertEqual(s["memory bytes"], 48)
        self.assertEqual(s["host writes"], 3)
        self.assertEqual((s["pools"], s["mappings"], s["texture views"], s["samplers"]), (1, 1, 1, 1))
        self.assertEqual(s["shaders by stage"], {"fragment": 1})
        self.assertEqual(s["programs"], 1)
        self.assertEqual(s["top commands"][0], ("nvnCommandBufferDrawArrays", 6))
        f = cap.frames[1]
        self.assertEqual(f.number, 2)
        self.assertEqual(f.present["crop"], [0, 0, 2560, 1440])
        self.assertEqual(f.texels_bytes, 8)
        self.assertEqual(cap.frames[0].new_objects["shader"], 1)   # objects count in the frame that made them
        self.assertEqual(cap.maps[0]["physical"], 1)

    def test_shader_constants(self):
        # version 3: a SHADER record ends with the shader's own constants (bank 1), the rest of the record
        data = b"NVNCAP01" + struct.pack("<II", 3, 0) + names()
        data += rec(5, struct.pack("<QiII", 9, 1, 4, 8) + bytes(32) + bytes(12) + bytes(range(16)))
        data += rec(5, struct.pack("<QiII", 10, 0, 4, 8) + bytes(32) + bytes(12))
        cap = capture_read.read(self.write(data))
        self.assertEqual((cap.shaders[9]["c1"], cap.shaders[10]["c1"]), (16, 0))

    def test_main_prints(self):
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            self.assertEqual(capture_read.main([str(self.write(capture(2))), "--frames", "1"]), 0)
            self.assertEqual(capture_read.main([str(self.write(capture(2))), "--json"]), 0)
        self.assertIn("2 frames (END record: 2)", out.getvalue())
        self.assertIn('"commands": 6', out.getvalue())

    def test_cut_and_unfinished(self):
        data = capture(2, end=False)
        cap = capture_read.read(self.write(data))
        self.assertIsNone(cap.end_frames)   # a run that ended before the frame count: no END record
        with self.assertRaises(capture_read.CaptureError):
            capture_read.read(self.write(data[:-5]))
        with contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(capture_read.main([str(self.dir / "t.nvncap")]), 1)

    def test_refused(self):
        with self.assertRaises(capture_read.CaptureError):
            capture_read.read(self.write(b"NOTACAPT" + bytes(8)))
        with self.assertRaises(capture_read.CaptureError):
            capture_read.read(self.write(b"NVNCAP01" + struct.pack("<II", 4, 0)))   # versions 1 to 3 are known
        base = b"NVNCAP01" + struct.pack("<II", 1, 0)
        for data in (base[:8], base[:15], base + rec(1, b"\0\0\5\0"), base + rec(4, bytes(43)),
                     base + rec(10, struct.pack("<II", 1, 1) + bytes(40))):
            with self.subTest(data=data), self.assertRaises(capture_read.CaptureError):
                capture_read.read(self.write(data))
        bad_count = rec(7, struct.pack("<QII", 1, 2, 0) + op(3, 1, 2))
        with self.assertRaises(capture_read.CaptureError):
            capture_read.read(self.write(base + bad_count))
        past = rec(7, struct.pack("<QII", 1, 1, 0) + struct.pack("<HHI", 3, 9, 0))
        with self.assertRaises(capture_read.CaptureError):
            capture_read.read(self.write(base + past))
        with self.assertRaises(capture_read.CaptureError):
            capture_read.read(self.write(base + rec(99, b"")))
        with self.assertRaises(capture_read.CaptureError):
            capture_read.read(self.write(base + rec(9, struct.pack("<QQ", 0, 32) + bytes(16))))


class NvnNamesTest(unittest.TestCase):
    def test_kinds(self):
        procs = {
            "nvnBufferBuilderSetDevice": 1,    # plain data, pure: the driver's code
            "nvnBufferGetAddress": 1,
            "nvnQueueGetError": 1,             # a host object's procedure: a trap unless allowed
            "nvnWindowGetNumTextures": 1,      # allowed
            "nvnSamplerPoolInitialize": 1,     # Sampler(?!Pool): not plain data
            "nvnBlendStateSetDefaults": 0,     # not pure
            "nvnQueueSubmitCommands": 0,       # host
            "nvnDeviceMessageBufferReset": 1,  # plain-looking but denied
        }
        k = nvn_names.kinds(procs, {"nvnQueueSubmitCommands"})
        self.assertEqual(k, {
            "nvnBufferBuilderSetDevice": "D", "nvnBufferGetAddress": "D", "nvnQueueGetError": "T",
            "nvnWindowGetNumTextures": "D", "nvnSamplerPoolInitialize": "T", "nvnBlendStateSetDefaults": "T",
            "nvnQueueSubmitCommands": "H", "nvnDeviceMessageBufferReset": "T",
        })  # fmt: skip

    def test_check(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "a.c").write_text("NVN_HOST(nvnQueueFinish) {}\n", encoding="utf-8")
            (root / "nvn_cmd_sig.inc").write_text('NVN_CMD(nvnCommandBufferDrawArrays, "iii")\n', encoding="utf-8")
            procs = root / "procs.tsv"
            procs.write_text("# survey\nnvnQueueFinish\t0x10\t0\nnvnCommandBufferDrawArrays\t0x20\t0\n"
                             "nvnBufferGetSize\t0x30\t1\n", encoding="utf-8")  # fmt: skip
            inc = root / "nvn_names.inc"
            saved = nvn_names.NVN, nvn_names.INC, nvn_names.PROCS
            nvn_names.NVN, nvn_names.INC, nvn_names.PROCS = root, inc, procs
            try:
                k = nvn_names.kinds(nvn_names.read_procs(procs), nvn_names.host_names())
                inc.write_text(nvn_names.render(k), encoding="utf-8")
                self.assertEqual(nvn_names.check(), [])
                self.assertEqual(nvn_names.read_inc()["nvnBufferGetSize"], "D")
                inc.write_text(inc.read_text(encoding="utf-8").replace("nvnQueueFinish, H", "nvnQueueFinish, T"),
                               encoding="utf-8")  # fmt: skip
                errors = nvn_names.check()
                self.assertTrue(any("nvnQueueFinish has a host function" in e for e in errors), errors)
                lines = inc.read_text(encoding="utf-8").splitlines()
                inc.write_text("\n".join([lines[0], *reversed(lines[3:])]) + "\n", encoding="utf-8")
                self.assertTrue(any("not sorted" in e for e in nvn_names.check()))
            finally:
                nvn_names.NVN, nvn_names.INC, nvn_names.PROCS = saved


def shader_files(folder: Path, stage: int, code: bytes, declared: int | None = None, rename: bool = False) -> str:
    """A dumped shader as the runtime writes it: <key>.ctl (0xd8 bytes) and <key>.code."""
    control = bytearray(0xD8)
    struct.pack_into("<I", control, 0, 0x98761234)
    struct.pack_into("<I", control, 0x44, len(code) if declared is None else declared)
    struct.pack_into("<H", control, 0x56, stage)
    key = hashlib.sha256(bytes(control) + code).hexdigest()
    name = ("0" * 64) if rename else key
    (folder / f"{name}.ctl").write_bytes(bytes(control))
    (folder / f"{name}.code").write_bytes(code)
    return name


def sph(kind: int) -> bytes:
    """A shader program header of SPH type 1 (vertex .. fragment = kind 1..5), version 4, padded to 0x80 bytes."""
    return struct.pack("<I", 1 | 4 << 5 | kind << 10) + bytes(0x7C)


class ShaderStatsTest(unittest.TestCase):
    def test_inventory(self):
        with tempfile.TemporaryDirectory() as d:
            folder = Path(d)
            shader_files(folder, 0, sph(1) + bytes(16 * 10))   # vertex, 10 instructions
            shader_files(folder, 1, sph(5) + bytes(16 * 4))    # fragment, 4
            shader_files(folder, 5, bytes(16 * 7), declared=0x200)   # compute, no header, 7
            inv = shader_stats.inventory(folder)
            self.assertEqual(inv["shaders"], 3)
            self.assertEqual(inv["by_stage"], {"compute": 1, "fragment": 1, "vertex": 1})
            self.assertEqual(inv["with_sph"], 2)
            self.assertEqual(inv["instructions"], {"total": 21, "min": 4, "median": 7, "max": 10})
            self.assertEqual(inv["damaged"], [])
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                self.assertEqual(shader_stats.main([d]), 0)
            self.assertIn("3 shaders", out.getvalue())

    def test_damaged(self):
        with tempfile.TemporaryDirectory() as d:
            folder = Path(d)
            shader_files(folder, 1, sph(5) + bytes(16), rename=True)          # name is not the key
            shader_files(folder, 1, sph(5) + bytes(16), declared=0x10)        # more code than declared
            shader_files(folder, 5, bytes(20))                                # not whole instructions
            (folder / ("f" * 64 + ".code")).write_bytes(bytes(16))            # no control section
            inv = shader_stats.inventory(folder)
            problems = sorted(p for x in inv["damaged"] for p in x["problems"])
            self.assertEqual(len(inv["damaged"]), 3)
            self.assertTrue(any("SHA-256" in p for p in problems))
            self.assertTrue(any("more than" in p for p in problems))
            self.assertTrue(any("16-byte" in p for p in problems))
            self.assertEqual(inv["orphan_code_files"], ["f" * 64 + ".code"])
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(shader_stats.main([d]), 1)
                self.assertEqual(shader_stats.main([str(folder / "nothing")]), 2)

    def test_sph_stage(self):
        self.assertEqual(shader_stats.sph_stage(sph(1)), 0)
        self.assertEqual(shader_stats.sph_stage(sph(5)), 4)
        self.assertEqual(shader_stats.sph_stage(bytes(16)), -1)
        self.assertEqual(shader_stats.sph_stage(b""), -1)


VK_COLUMNS = ["frame", "display_ns", "queued_to_done_ms", "done_to_shown_ms", "shown_ms", "gpu_ms", "pipelines",
              "pipeline_ms", "upload_mib", "record_ms", "game_wait_ms"]
GUEST_COLUMNS = ["frame", "display_ms", "present_ms", "thread_cpu_ms", "process_cpu_ms", "memory_mib"]
WAIT_COLUMNS = ["mutex_sleeps", "mutex_handover_ms", "mutex_handover_max_ms", "kern_lock_contended",
                "kern_lock_wait_ms", "condvar_sleeps", "address_sleeps", "sync_sleeps", "thread_sleeps"]


def tsv_line(values: list[object]) -> str:
    return chr(9).join(str(v) for v in values) + chr(10)


class FrameStatsTest(unittest.TestCase):
    """Frames 16.67 ms apart but one 40 ms gap with 3 pipelines; the scene's numbers and the hitch's columns."""

    def tables(self, d: Path) -> Path:
        t, lines = 0.0, [tsv_line(VK_COLUMNS)]
        for f in range(100, 161):
            t += 40.0 if f == 130 else 16.67
            pipes = 3 if f == 130 else 0
            lines.append(tsv_line([f, 0, 1.0, 1.0, f"{t:.3f}", f"{0.5 + f % 2:.3f}", pipes, f"{pipes * 2.0:.2f}",
                                   "0.00", "0.50", "0.00"]))
        log = d / "run.log"
        (d / "run-vk-frames.tsv").write_text("".join(lines), encoding="utf-8")
        guest = [tsv_line(GUEST_COLUMNS)] + [tsv_line([f, 0, 0, "2.000", 0, 0]) for f in range(100, 161)]
        (d / "run-frames.tsv").write_text("".join(guest), encoding="utf-8")
        return log

    def test_scene(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            log = self.tables(Path(tmp))
            vk = frame_stats._read(Path(tmp) / "run-vk-frames.tsv")
            s = frame_stats.scene_stats(vk, {f: 2.0 for f in range(100, 161)}, 100, 160)
            self.assertEqual(s["frames"], 61)
            self.assertEqual((s["over17"], s["over20"], s["over33"]), (1, 1, 1))
            self.assertAlmostEqual(s["max"], 40.0, places=2)
            self.assertAlmostEqual(s["p50"], 16.67, places=2)
            self.assertAlmostEqual(s["gpu_mean"], 1.0, delta=0.02)
            self.assertAlmostEqual(s["cpu_mean"], 2.0)
            gap, row = s["hitches"][0]
            self.assertEqual((row["frame"], row["pipelines"]), ("130", "3"))
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                self.assertEqual(frame_stats.main([str(log), "--scene", "x:100-160", "--hitches", "1"]), 0)
            self.assertIn("hitch: frame 130 40.0 ms after the previous", out.getvalue())
            self.assertIn("3 pipelines in 6.00 ms", out.getvalue())
            self.assertNotIn("display attempt", out.getvalue())

    def test_completion_observation(self) -> None:
        old = {"queued_to_done_ms": "881.636", "present_to_done_ms": "12.586"}
        self.assertEqual(frame_stats._completion(old), ", ready to presenter at least 869.049 ms")
        self.assertEqual(frame_stats._completion({"queued_to_done_ms": "0.25", "present_to_done_ms": "2"}), "")
        self.assertEqual(frame_stats._completion({}), "")
        split = {**old, "queued_to_ready_ms": "11.636", "ready_to_observed_ms": "870.000"}
        self.assertEqual(frame_stats._completion(split), ", queued to ready 11.636 ms, ready to presenter 870.000 ms")

    def test_live_tables_end_mid_row(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            log = self.tables(Path(tmp))
            with (Path(tmp) / "run-frames.tsv").open("a", encoding="utf-8") as f:
                f.write("161\t0")
            with (Path(tmp) / "run-vk-frames.tsv").open("a", encoding="utf-8") as f:
                f.write("161\t0\t1\t1\t1150\t1\t0\t0\t0\t0\t0.")
            with contextlib.redirect_stdout(io.StringIO()) as out:
                self.assertEqual(frame_stats.main([str(log)]), 0)
            self.assertIn("all (frames 100-160): 61 frames", out.getvalue())

    def test_hitch_display_times(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            log = self.tables(Path(tmp))
            path = log.parent / "run-vk-frames.tsv"
            rows = path.read_text(encoding="utf-8").splitlines()
            rows[0] += "\tacquire_ms\tslot_wait_ms\tcompose_ms\tpresent_lock_ms\twsi_ms\tfence_ms"
            for i in range(1, len(rows)):
                wsi = "25.010" if rows[i].startswith("130\t") else "0.000"
                rows[i] += f"\t0.1\t1\t0.2\t0.3\t{wsi}\t0.4"
            path.write_text("\n".join(rows), encoding="utf-8")
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                self.assertEqual(frame_stats.main([str(log), "--hitches", "1"]), 0)
            self.assertIn("acquire 0.1, slot 1, compose 0.2, present lock 0.3, WSI 25.010, fence 0.4", out.getvalue())

    def test_hitch_wait_columns(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            log = self.tables(Path(tmp))
            row = [130, 0, 0, 2, 0, 0, 8, 5.2, 2.1, 3, 0.4, 1, 2, 3, 4]
            (log.parent / "run-frames.tsv").write_text(tsv_line(GUEST_COLUMNS + WAIT_COLUMNS) + tsv_line(row),
                                                       encoding="utf-8")
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                self.assertEqual(frame_stats.main([str(log), "--hitches", "1"]), 0)
            self.assertIn("8 mutex sleeps, hand-over 5.2 ms total (2.1 ms max)", out.getvalue())
            self.assertIn("kern_lock waited 0.4 ms across 3 acquisitions", out.getvalue())
            self.assertNotIn("mutex spin", out.getvalue())

    def test_hitch_spin_columns(self) -> None:
        spin_columns = ["mutex_spin_handovers", "mutex_spin_timeouts", "mutex_spin_ms"]
        header = tsv_line(GUEST_COLUMNS + WAIT_COLUMNS + spin_columns)
        with tempfile.TemporaryDirectory() as tmp:
            log = self.tables(Path(tmp))
            recorded = [0] * len(WAIT_COLUMNS) + [7, 3, 0.125]
            for enabled, waits in [(True, recorded), (False, [""] * len(recorded))]:
                with self.subTest(enabled=enabled):
                    row = tsv_line([130, 0, 0, 2, 0, 0, *waits])
                    (log.parent / "run-frames.tsv").write_text(header + row, encoding="utf-8")
                    out = io.StringIO()
                    with contextlib.redirect_stdout(out):
                        self.assertEqual(frame_stats.main([str(log), "--hitches", "1"]), 0)
                    self.assertIn("hitch: frame 130", out.getvalue())
                    if enabled:
                        self.assertIn("mutex spin 7 hand-overs without sleep, 3 timeouts into sleep, 0.125 ms polling",
                                      out.getvalue())
                    else:
                        self.assertNotIn("mutex spin", out.getvalue())

    def test_display_reconnect(self) -> None:
        removed, arrived = "desktop: monitor removed at {:.3f} ms\n", "desktop: monitor arrived at {:.3f} ms\n"
        change = "[  1.000000] T1     desktop: display change 2560x1440 at {:.3f} ms\n"
        self.assertEqual(frame_stats.reconnects(change.format(5000)), [])
        log = removed.format(10000) + arrived.format(12000) + change.format(12500) + change.format(30000)
        self.assertEqual(frame_stats.reconnects(log), [(9500.0, 13500.0)])
        late = removed.format(10000) + arrived.format(60000) + change.format(60100)
        self.assertEqual(frame_stats.reconnects(late), [(9500.0, 11000.0), (59500.0, 61100.0)])
        spans = [(1000.0, 2000.0)]
        for shown, gap, inside in [(999.0, 17.0, False), (1001.0, 17.0, True), (2100.0, 400.0, True),
                                   (2100.0, 17.0, False)]:
            self.assertEqual(frame_stats._reconnect({"shown_ms": str(shown)}, gap, spans), inside)
        with tempfile.TemporaryDirectory() as tmp:
            path = self.tables(Path(tmp))
            rows = frame_stats._read(Path(tmp) / "run-vk-frames.tsv")
            at = next(float(r["shown_ms"]) for r in rows if r["frame"] == "130")
            for when, marked in [(at + 400, True), (at + 100000, False)]:
                with self.subTest(marked=marked):
                    path.write_text(removed.format(when), encoding="utf-8")
                    out = io.StringIO()
                    with contextlib.redirect_stdout(out):
                        self.assertEqual(frame_stats.main([str(path), "--hitches", "1"]), 0)
                    self.assertEqual("ms, display reconnect\n" in out.getvalue(), marked)
                    self.assertEqual("max 40.00 ms with them, 16.67 ms without" in out.getvalue(), marked)

    def test_missing_table(self) -> None:
        with tempfile.TemporaryDirectory() as tmp, contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(frame_stats.main([str(Path(tmp) / "none.log")]), 2)


def fnv1a(data: bytes) -> int:
    h = 0xCBF29CE484222325
    for b in data:
        h = ((h ^ b) * 0x100000001B3) % (1 << 64)
    return h or 1


def key_record(vs: int, fs: int, target_format: int, legacy: bool = False) -> bytes:
    """A record as runtime/gfx/vk/vk_pipe_keys.c writes it: six 32-byte keys (five in version 1), the 224-byte state,
    the hash."""
    keys = bytes([vs]) * 32 + (bytes([fs]) * 32 if fs else bytes(32)) + bytes(96 if legacy else 128)
    state = struct.pack("<5Q16I2I8I2I2I", *([0] * 5), *([0] * 16), 0, 1, target_format, *([0] * 7), 0, 0, 0, 15)
    state += bytes(48) + bytes([0, 3, 1, 0, 3, 0, 0, 0, 3]) + bytes(3) + struct.pack("<f", 1.0)
    assert len(state) == 224
    body = keys + state
    return body + struct.pack("<Q", fnv1a(body))


def compute_record(cs: int) -> bytes:
    """A compute pipeline's record: only its compute key (the sixth), a zero state."""
    body = bytes(160) + bytes([cs]) * 32 + bytes(224)
    return body + struct.pack("<Q", fnv1a(body))


def key_file(records: list[bytes], count: int | None = None, version: int = 2) -> bytes:
    n = len(records) if count is None else count
    return struct.pack("<8sIIII", b"MTFPKEYS", version, 392 if version == 1 else 424, n, 0) + b"".join(records)


class PipeKeysTest(unittest.TestCase):
    """tools/gfx/pipe_keys.py on key files made here: pipelines per shader pair, and the files it must refuse."""

    def test_pairs(self) -> None:
        recs = [key_record(0xA1, 0xB2, 37), key_record(0xA1, 0xB2, 44), key_record(0xA1, 0xC3, 37), key_record(7, 0, 0)]
        recs.append(compute_record(0xD4))
        records, problems = pipe_keys.parse(key_file(recs))
        self.assertEqual(problems, [])
        self.assertEqual(len(records), 5)
        self.assertEqual(records[4]["shaders"], {"cs": "d4" * 32})
        self.assertEqual(records[0]["shaders"]["vs"], "a1" * 32)
        self.assertEqual(records[1]["color_formats"][0], 44)
        self.assertEqual((records[0]["topology"], records[0]["samples"]), ("triangles", 1))
        self.assertNotIn("fs", records[3]["shaders"])
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "vk-pipeline-keys-10de-2c02.bin"
            path.write_bytes(key_file(recs))
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                self.assertEqual(pipe_keys.main([str(path)]), 0)
            self.assertIn("5 pipelines (1 compute), 3 vertex and fragment shader pairs", out.getvalue())
            self.assertIn("    2  vs a1a1a1a1a1a1 fs b2b2b2b2b2b2", out.getvalue())

    def test_version_1_is_read(self) -> None:
        """A list from before compute pipelines was listed: read, with a note that the runtime writes it again."""
        recs = [key_record(0xA1, 0xB2, 37, legacy=True), key_record(0xA1, 0xC3, 37, legacy=True)]
        records, problems = pipe_keys.parse(key_file(recs, version=1))
        self.assertEqual(len(records), 2)
        self.assertEqual(records[1]["shaders"]["fs"], "c3" * 32)
        self.assertEqual(len(problems), 1)
        self.assertIn("version 1", problems[0])
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "keys.bin"
            path.write_bytes(key_file(recs, version=1))
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(pipe_keys.main([str(path)]), 0)

    def test_refused(self) -> None:
        recs = [key_record(0xA1, 0xB2, 37), key_record(0xA1, 0xC3, 37)]
        self.assertTrue(pipe_keys.parse(key_file(recs, version=3))[1])
        records, problems = pipe_keys.parse(key_file(recs)[:-10])   # cut
        self.assertEqual((len(records), len(problems)), (1, 1))
        bad = bytearray(key_file(recs))
        bad[24 + 424 + 200] ^= 1   # a byte of the second record's state
        records, problems = pipe_keys.parse(bytes(bad))
        self.assertEqual(len(records), 1)
        self.assertIn("record 1: its hash does not match", problems[0])
        self.assertEqual(pipe_keys.parse(b"MTF")[1], ["3 bytes: no header"])
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "keys.bin"
            path.write_bytes(bytes(bad))
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(pipe_keys.main([str(path)]), 1)


if __name__ == "__main__":
    unittest.main()
