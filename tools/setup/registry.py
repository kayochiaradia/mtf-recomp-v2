"""The table of the preparation's steps, in the order they run (docs/dev/reference/setup-steps.md#the-steps).

Why: one place says which steps exist and their order; a new step is a new file in tools/setup/steps/ and a row
here. The order is the pipeline's: the NVN tables come before the capture because the capture boots the game, and
the runtime does not start without them; the shaders come after the capture because the NRO holds shaders too.
doc: docs/dev/reference/setup-steps.md#the-steps

Usage: registry.load() -> the steps; registry.load(path) -> the STEPS of another file (the tests' made-up steps)
"""

from __future__ import annotations

import importlib.util
import sys
from pathlib import Path

from tools.setup.step import Step
from tools.setup.steps import (
    capture,
    check,
    environment,
    extract,
    finish,
    graphics,
    lift,
    lift_nro,
    link,
    link_nro,
    nvn,
    romfs,
    shader_extract,
    shader_pack,
    shader_translate,
    vendor,
)

STEPS: list[Step] = [
    environment.Environment(),
    check.Check(),
    extract.Extract(),
    romfs.Romfs(),
    lift.Lift(),
    link.Link(),
    nvn.Nvn(),
    capture.Capture(),
    lift_nro.LiftNro(),
    link_nro.LinkNro(),
    shader_extract.ShaderExtract(),
    shader_translate.ShaderTranslate(),
    shader_pack.ShaderPack(),
    graphics.Graphics(),
    finish.Finish(),
    vendor.Vendor(),
]


def load(path: str | None = None) -> list[Step]:
    """The steps: this table, or the STEPS list of the Python file at path (the tests' made-up steps)."""
    if not path:
        return STEPS
    spec = importlib.util.spec_from_file_location("mtf_setup_steps", Path(path))
    if not spec or not spec.loader:
        raise ImportError(f"{path} is not a Python file")
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module   # as an import does: inspect finds a step's source through it
    spec.loader.exec_module(module)
    return list(module.STEPS)
