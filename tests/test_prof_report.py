"""Tests for tools/perf/prof_report.py on a profile made here: the records are read back, chains are named innermost
first (a lifted function by its guest module and offset), a waiting run is split over a slow frame by time, the top
tables and the folded stacks count the busy samples. No game files, no executable: the symbol tables are given.
"""

import io
import struct
import tempfile
import unittest
from pathlib import Path

from _load import load

pr = load("tools/perf/prof_report.py", "prof_report_test")

EXE = "C:/somewhere/mtf-recomp.exe"
BASE = 0x7FF600000000
SYMS = {EXE: [(0x1000, "host_main"), (0x2000, "f_7000e49c70"), (0x3000, "vk_replay"), (0x4000, "f_7000001000")]}


def rec(kind: str, payload: bytes) -> bytes:
    return kind.encode() + struct.pack("<I", len(payload)) + payload


def make() -> bytes:
    out = [b"MTFPROF1", rec("I", struct.pack("<IIIQQQQ", 1, 1000, 42, 0, 0, 0, 0))]
    out.append(rec("M", struct.pack("<QQ", BASE, 0x10000) + EXE.encode()))
    out.append(rec("T", struct.pack("<I", 7) + b"guest-1\0MainThread p44\0"))
    out.append(rec("T", struct.pack("<I", 8) + b"vk-replay\0\0"))
    # chains: host_main -> sdk f (node 2); host_main -> main f (node 3); vk_replay alone (node 4)
    out.append(rec("N", struct.pack("<IIQ", 1, 0, BASE + 0x1010)))
    out.append(rec("N", struct.pack("<IIQ", 2, 1, BASE + 0x2004)))
    out.append(rec("N", struct.pack("<IIQ", 3, 1, BASE + 0x4008)))
    out.append(rec("N", struct.pack("<IIQ", 4, 0, BASE + 0x3001)))
    ms = 1_000_000
    for f, t in ((1, 16), (2, 32), (3, 332), (4, 348)):  # frame 3 is 300 ms long
        out.append(rec("F", struct.pack("<QQ", f, t * ms)))
    for i in range(300):  # the main thread in the sdk function during the slow frame, 1 ms apart
        out.append(rec("S", struct.pack("<QQIIIB", (32 + i) * ms, i * ms, 7, 2, 3, 0)))
    for i in range(10):  # before it, in the main module's function
        out.append(rec("S", struct.pack("<QQIIIB", (20 + i) * ms, 0, 7, 3, 2, 0)))
    # the replay thread waits from 0 to 348 ms: 348 samples, 300 of them in the slow frame
    out.append(rec("R", struct.pack("<QQQIIIIB", 0, 348 * ms, 5, 8, 4, 1, 348, 1)))
    out.append(rec("E", struct.pack("<10Q", 348, 658, 348, 0, 4, 10 * ms, 348 * 40_000, 300_000, 348 * ms, 2)))
    return b"".join(out)


class Args:
    top, threads, thread, frames, slow, hitches, hitch_top, chain_depth = 5, 4, None, None, 200.0, 4, 4, 8
    waiting, folded, json, focus = True, None, None, "host_main"


class ProfReportTest(unittest.TestCase):
    def setUp(self):
        self.p = pr.read_profile(make())
        guests = [pr.GuestModule("main", 0x7000000000, 0xDC0000), pr.GuestModule("sdk", 0x7000E00000, 0xFF0000)]
        guests[1].names = [(0x49C00, 0x100, "nn::os::WaitSomething")]
        self.namer = pr.Namer(self.p, guests=guests, tables=SYMS)

    def test_records(self):
        p = self.p
        self.assertEqual(len(p.samples), 310)
        self.assertEqual(len(p.runs), 1)
        self.assertEqual(len(p.frames), 4)
        self.assertEqual(p.end["rounds"], 348)
        self.assertEqual(pr.thread_name(p, 7), "MainThread p44 [guest-1]")
        self.assertFalse(p.cut_short)
        self.assertTrue(pr.read_profile(make()[:-20]).cut_short)  # a run that died before the end record

    def test_names(self):
        ch = pr.Chains(self.p, self.namer)
        self.assertEqual(ch.names(2), ["sdk+0x49c70 nn::os::WaitSomething", "host_main"])
        self.assertEqual(ch.names(3), ["main+0x1000", "host_main"])
        self.assertEqual(self.namer.name(0x1234), "?0x1234")

    def test_slow_frame_and_run_split(self):
        hitches = pr.slow_frames(self.p, 200.0)
        self.assertEqual(hitches, [(32 * 1_000_000, 332 * 1_000_000, 3)])
        w = pr.run_weight(self.p.runs[0], *hitches[0][:2])
        self.assertAlmostEqual(w, 300.0, places=3)

    def test_report_and_folded(self):
        out = io.StringIO()
        with tempfile.TemporaryDirectory() as d:
            args = Args()
            args.folded = str(Path(d) / "f.txt")
            res = pr.report(self.p, self.namer, args, out)
            folded = Path(args.folded).read_text(encoding="utf-8").splitlines()
        text = out.getvalue()
        self.assertIn("300 busy samples", text)
        self.assertIn("frame 3: 300.0 ms between presents", text)
        self.assertIn("busy samples through 'host_main': 310 of 310", text)
        self.assertIn("300  96.8%  sdk+0x49c70 nn::os::WaitSomething", text)  # what runs inside it
        self.assertIn("vk-replay: vk_replay", text)  # where the waiting thread waits
        main = res["threads"]["MainThread p44 [guest-1]"]
        self.assertEqual(main["busy"], 310)
        self.assertEqual(main["self"][0], ("sdk+0x49c70 nn::os::WaitSomething", 300))
        self.assertEqual(res["hitches"][0]["frame"], 3)
        self.assertEqual(folded[0], "MainThread p44 [guest-1];host_main;sdk+0x49c70 nn::os::WaitSomething 300")


if __name__ == "__main__":
    unittest.main()
