"""Tests for sm86/front/flow.py and flow_sim.py on made-up statement lists: an if, an if / else, a loop, a flagged
jump to a later join, the refusal of a jump into another branch's part (found by the flow check on 07/12/2026), and
the simulation's detection of a structuring that runs other statements.
"""

from __future__ import annotations

import unittest

from sm86.front import flow, flow_sim


def stmts(n: int) -> list[str]:
    return [f"s{k};" for k in range(n)]


def same(st: list[str], br: dict, seeds: int = 64) -> bool:
    mk, nb = flow_sim.markers(st), flow_sim.named(br)
    return flow_sim.diff(mk, nb, flow._structure(mk, nb), seeds) is None


class FlowTest(unittest.TestCase):
    def test_if_and_if_else(self) -> None:
        st, br = stmts(6), {1: (4, "p0")}
        out = flow.structure(st, br)
        self.assertIn("    if (!(p0)) {", out)
        # 1: if p0 goto 4 (else); 3: goto 5 (join): then = 2, else = 4
        st, br = stmts(6), {1: (4, "p0"), 3: (5, None)}
        out = flow.structure(st, br)
        self.assertIn("    } else {", out)
        self.assertTrue(same(st, br))

    def test_loop(self) -> None:
        st, br = stmts(5), {3: (1, "p1")}
        out = flow.structure(st, br)
        self.assertIn("    do {", out)
        self.assertTrue(any(x.startswith("    } while ((p1)") for x in out))

    def test_flagged_jump_to_an_outer_join(self) -> None:
        # if (!a) { s2; if (b) goto 7; s4; } else-free; s5 s6 skipped by the flag; 7 joins
        st, br = stmts(9), {1: (6, "a"), 3: (7, "b")}
        self.assertTrue(same(st, br))

    def test_jump_into_the_other_part_of_an_if_is_refused(self) -> None:
        """VS bbf5b551...'s shape: four ifs deep, `@P0 BRA` lands inside the else-part of the outermost if. A flag
        cannot reach it (it skips the rest of the then-part, then control leaves the if); the simulation found it
        only when the path's four outcomes came up together, on the fifth outcome set."""
        st = stmts(14)
        # 1: if c1 goto 8 (else of the outer if); 3: if c3 goto 11 (inside that else); 7: goto 13 (end of then)
        br = {1: (8, "c1"), 3: (11, "c3"), 7: (13, None), 10: (12, "c10")}
        with self.assertRaises(flow.Fail):
            flow._structure(st, br)
        mk, nb = flow_sim.markers(st), flow_sim.named(br)
        self.assertIsNotNone(flow_sim.diff(mk, nb, ["        S0;", "        S13;"], 4))

    def test_structure_refuses_what_the_simulation_rejects(self) -> None:
        with self.assertRaises(flow.Fail):
            flow.structure(stmts(14), {1: (8, "c1"), 3: (11, "c3"), 7: (13, None), 10: (12, "c10")}, seeds=16)


if __name__ == "__main__":
    unittest.main()
