"""Tests for the hardware-use tools: tools/gfx/flicker.py on frames made here (a flash is flagged, motion and a cut
are not, the PNG reader reads what the writer wrote), and tools/gfx/hw_measure.py's summary on made-up runs. No game
files.
"""

import tempfile
import unittest
from pathlib import Path

import numpy as np
from _load import load

flicker = load("tools/gfx/flicker.py", "flicker_test")
hw_measure = load("tools/gfx/hw_measure.py", "hw_measure_test")


def frame(shade: int = 40) -> np.ndarray:
    return np.full((96, 128, 3), shade, dtype=np.uint8)


class FlickerTest(unittest.TestCase):
    def test_flash_is_flagged(self):
        a, b, c = frame(), frame(), frame()
        b[32:64, 64:96] = 255  # one tile white for one frame
        flags = flicker.flag_tiles(a, b, c, 32, 12.0, 0.35)
        self.assertEqual(int(flags.sum()), 1)
        self.assertTrue(flags[1, 2])
        self.assertEqual(flicker.regions(flags), [(1, 2, 1, 3, 2)])

    def test_motion_and_cut_are_not(self):
        a, b, c = frame(), frame(), frame()
        a[32:64, 0:32] = 255  # an object moving one tile a frame
        b[32:64, 32:64] = 255
        c[32:64, 64:96] = 255
        self.assertFalse(flicker.flag_tiles(a, b, c, 32, 12.0, 0.35).any())
        # a cut: the picture changes once and stays
        self.assertFalse(flicker.flag_tiles(frame(10), frame(200), frame(200), 32, 12.0, 0.35).any())
        self.assertFalse(flicker.flag_tiles(frame(10), frame(10), frame(200), 32, 12.0, 0.35).any())

    def test_flash_inside_motion(self):
        rng = np.random.default_rng(1)
        base = rng.integers(0, 255, (96, 160, 3), dtype=np.uint8)
        a, b, c = base[:, 0:128].copy(), base[:, 8:136].copy(), base[:, 16:144].copy()  # the picture scrolls
        b[0:32, 0:32] = 0
        a[0:32, 0:32] = c[0:32, 0:32] = 128  # a calm corner of the scrolling picture, black for one frame
        flags = flicker.flag_tiles(a, b, c, 32, 12.0, 0.35)
        self.assertTrue(flags[0, 0])
        self.assertEqual(int(flags.sum()), 1)

    def test_png_round_trip_and_main(self):
        with tempfile.TemporaryDirectory() as d:
            folder = Path(d)
            frames = [frame(), frame(), frame(), frame()]
            frames[2][0:32, 0:32, 1] = 250
            for k, f in enumerate(frames):
                flicker.write_png(folder / f"run-f{100 + k:05d}.png", f)
            self.assertTrue((flicker.read_png(folder / "run-f00102.png") == frames[2]).all())
            self.assertEqual(flicker.frame_number(folder / "run-f00102.png"), 102)
            self.assertIsNone(flicker.frame_number(folder / "sheet.png"))


class MeasureTest(unittest.TestCase):
    def test_summary_medians(self):
        def run(ws: int, heap: int, cpu: float) -> dict:
            return {
                "exit": 0,
                "samples": [
                    {
                        "working_set": ws,
                        "private_working_set": ws,
                        "commit": ws,
                        "gpu_dedicated": 5,
                        "gpu_shared": 1,
                        "t": 1.0,
                    }
                ],
                "account": {
                    "mem": {"host": {"guest heap": (heap, heap // 2)}},
                    "cpu": [
                        {"thread": "vk-replay", "label": "", "cpu_s": str(cpu + 1.0), "user_s": "9", "kernel_s": "9"},
                        {
                            "thread": "guest-51",
                            "label": "game thread 0x51 'Main' prio 40: 9 SVCs",
                            "cpu_s": "2.0",
                            "user_s": "2.0",
                            "kernel_s": "0.0",
                        },
                    ],
                },
            }

        s = hw_measure.summarize([run(100, 10, 1.0), run(300, 30, 3.0), run(200, 20, 2.0)])
        self.assertEqual(s["outside"]["working_set"], {"last": 200, "peak": 200})
        self.assertEqual(s["mem"]["host"]["guest heap"], (20, 10))
        self.assertEqual(s["cpu"]["vk-replay"], 3.0)
        self.assertEqual(s["cpu"]["game thread 0x51 'Main' prio 40"], 2.0)


if __name__ == "__main__":
    unittest.main()
