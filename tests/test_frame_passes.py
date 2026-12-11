"""Frame trace observations from synthetic Vulkan log lines, including two views of the same allocation."""

import unittest

from _load import load

passes = load("tools/gfx/frame_passes.py", "frame_passes_test")


def draw(n, colors, depth=0, viewport="0,0 80x60", test=0, write=0):
    return (f"draw {n}: mode 4; program 0x1 vs abc fs def; targets {colors} depth {depth} (80x60); "
            f"viewport {viewport} depth 0..1; blend 0 mask 0xffffffff; a2c 0, depth test {test} write {write} "
            "func 2, stencil 0, cull 0")


def trace(*commands):
    return [f"[  1.0] T100 vk trace f3: {c}\n" for c in commands]


class FramePassesTest(unittest.TestCase):
    def test_shadow_alias_and_late_view(self):
        lines = trace(draw(1, "0 0 0 0", 2, test=1, write=1), draw(2, "5 0 0 0"),
                      "  abc binding 1 (sampler2D): handle 0x2 -> view 7", draw(3, "8 0 0 0"),
                      draw(4, "8 0 0 0"), draw(5, "8 0 0 0", 2, "3,1 10x12", test=1),
                      "CopyTextureToTexture source: view 8 (80x60)",
                      "CopyTextureToTexture destination: view 12 (80x60)", "present view 12, crop 0,0 80x60")
        for view, fmt in ((5, 43), (7, 37)):
            lines.append(f"vk trace: view {view} (target), 80x60 layer 0 format {fmt}, "
                         "mean value 1.0 (storage 0x1000+0x8000, pool flags 0): saved\n")
        frame, groups, views = passes.parse(lines, None)
        self.assertEqual(frame, 3)
        self.assertEqual([p.draws for p in groups], [1, 1, 2, 1, 0, 0, 0])
        self.assertEqual(groups[2].reads, {7})
        self.assertEqual(groups[3].writes, {8})
        self.assertEqual(groups[3].reads, {2})
        self.assertEqual(groups[3].area, "3,1 10x12")
        links = [r[-1] for r in passes.rows(groups, views)]
        self.assertEqual(links, ["2->4", "5->3(alias? 7)", "8->5", "8->5", "", "12->7", ""])

    def test_binding_precedes_its_command(self):
        _, groups, _ = passes.parse(trace("  abc binding 1 (sampler2D): handle 1 -> view 4",
                                          "draw of program 7: binding failed: skipped",
                                          "  def binding 2 (uimage2D): handle 2 -> view 6",
                                          "dispatch 1x1x1: cs def", "present view 8, crop 0,0 80x60"), 3)
        self.assertEqual(groups[1].images, {6})
        self.assertFalse(groups[1].reads)

    def test_missing_or_cut_frame(self):
        for cmds, frame in [(trace("present view 1, crop 0,0 80x60"), 2), (trace(draw(1, "1 0 0 0")), 3)]:
            with self.assertRaisesRegex(ValueError, "complete traced frame"):
                passes.parse(cmds, frame)

    def test_masked_attachment_partial_clear_and_per_draw(self):
        lines = trace("ClearDepthStencil 1 (depth mask 0) stencil 1 mask 0: depth view 5, rect 2,3 80x60, 1 layers",
                      "ClearColor target 0 (view 9), rect 2,3 0x60",
                      "ClearDepthStencil 1 (depth mask 0) stencil 0 mask 0xf0: depth view 5, rect 2,3 80x60, 1 layers",
                      draw(1, "8 9 0 0").replace("0xffffffff", "0xf0"),
                      draw(2, "8 9 0 0").replace("0xffffffff", "0xf0"), "present view 9, crop 0,0 80x60")
        _, groups, _ = passes.parse(lines, 3, per_draw=True)
        self.assertEqual([p.writes for p in groups], [set(), set(), {5}, {9}, {9}, set()])
        self.assertEqual(groups[2].area, "2,3 80x60")
