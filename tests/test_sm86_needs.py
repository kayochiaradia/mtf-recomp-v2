"""Every need the translator can write is a name the Vulkan back end's capability table knows.

Why: `vk_caps_need` (runtime/gfx/vk/vk_caps.c) answers a name it does not know with "left to the driver", the one path
where a program runs without its need checked (docs/dev/reference/vk-caps.md#shader-needs). A new capability in
`sm86/spirv/features.py` or a new limit in `sm86/glsl/head.py` that the table lacks would take that path on a vendor
whose driver is stricter than the one the game was developed on. Reads the two sources as text; no GPU, no game.
"""

from __future__ import annotations

import re
import unittest
from pathlib import Path

from sm86.glsl.head import STAGE_LIMITS
from sm86.spirv.features import CAPABILITIES

ROOT = Path(__file__).resolve().parents[1]
CAPS = ROOT / "runtime" / "gfx" / "vk" / "vk_caps.c"
TRANSLATE = ROOT / "sm86" / "glsl" / "translate.py"


def table_names() -> set[str]:
    """The quoted names in vk_caps_need's three tables (subgroup classes, limits, features) and its special needs."""
    text = CAPS.read_text(encoding="utf-8")
    body = text[text.index("int vk_caps_need(") : text.index("int vk_caps_compute_fits(")]
    names = set(re.findall(r'\{"([A-Za-z0-9_]+)",', body))
    names |= set(re.findall(r'strcmp\(need, "([a-z0-9_]+)"\)', body))
    return names


def translator_needs() -> set[str]:
    out: set[str] = set()
    for need in CAPABILITIES.values():
        if need:
            out |= set(need.split("+"))
    out |= {limit for limit, _kinds, _n in STAGE_LIMITS}
    out |= set(re.findall(r'"(max[A-Za-z]+)>=\d+"', TRANSLATE.read_text(encoding="utf-8")))
    out |= {"quad_lanes", "warp32"}
    return out


class NeedsKnown(unittest.TestCase):
    def test_every_need_is_in_the_table(self):
        known = table_names()
        wanted = {n.split(":", 1)[1] if n.startswith("subgroup:") else n for n in translator_needs()}
        self.assertEqual(sorted(wanted - known), [], "needs the back end's table does not name")

    def test_the_reader_finds_names(self):
        known = table_names()
        for name in ("shaderStorageImageReadWithoutFormat", "maxPerStageDescriptorSampledImages", "ballot", "warp32"):
            self.assertIn(name, known)


if __name__ == "__main__":
    unittest.main()
