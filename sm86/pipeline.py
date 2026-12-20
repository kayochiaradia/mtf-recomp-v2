"""One shader from its bytes to checked SPIR-V and its interface: decode -> GLSL -> SPIR-V -> validation -> needs.

Why one place: every tool (translate_all.py, the gate's --check, tests) runs the same steps in the same order, and a
failure always carries the step that failed (Result.step) and a reason a person can act on (Result.detail). Each
step's time is kept, so the results table can say where the time goes.
"""

from __future__ import annotations

import time
from dataclasses import dataclass, field

from sm86.decode.spec import EncodingSpec
from sm86.front import flow
from sm86.front.container import Shader
from sm86.front.program import ProgramDecoder
from sm86.glsl import Options, Unsupported, translate
from sm86.interface import describe
from sm86.spirv import features
from sm86.spirv.shaderc import Shaderc
from sm86.spirv.validate import Validator

# doc: docs/dev/reference/sm86-translator.md#failures
STEPS = ("decode", "translate", "compile", "validate", "needs")


@dataclass
class Result:
    key: str
    stage: str
    step: str = ""  # the step that failed; "" when the shader translated
    detail: str = ""
    instructions: int = 0
    glsl: str = ""
    spv: bytes = b""
    interface: dict = field(default_factory=dict)
    ms: dict[str, float] = field(default_factory=dict)
    flow: tuple | None = None  # what flow.structure was given (Translation.flow), for flow_check
    structured: bool = False

    @property
    def ok(self) -> bool:
        return not self.step


class Pipeline:
    """The steps with their tools, created once per process (libshaderc and SPIRV-Tools load in __init__)."""

    def __init__(self, spec: EncodingSpec, opts: Options | None = None) -> None:
        self.decoder = ProgramDecoder(spec)
        self.compiler = Shaderc()
        self.validator = Validator()
        self.opts = opts or Options()

    def run(self, shader: Shader) -> Result:
        r = Result(shader.key, shader.stage)
        t = time.perf_counter()

        def lap(step: str) -> None:
            nonlocal t
            now = time.perf_counter()
            r.ms[step] = round((now - t) * 1000, 3)
            t = now

        sph, insns, stop = self.decoder.program(shader)
        r.instructions = len(insns)
        lap("decode")
        if stop is not None:
            return self._fail(r, "decode", f"word {len(insns)} decodes to no single class: {stop.status}")
        try:
            tr = translate(sph, insns, shader.stage, shader.compute_shape, shader.c1, self.opts,
                           shader.compute_textures)
        except Unsupported as e:
            return self._fail(r, "translate", str(e))
        r.glsl, r.flow, r.structured = tr.glsl, tr.flow, tr.structured
        lap("translate")
        # a switch program is not optimised: slower and larger with -O (sm86/spirv/shaderc.py)
        r.spv, err = self.compiler.compile(tr.glsl, shader.stage, f"{shader.key[:16]}.{shader.stage}", tr.structured)
        lap("compile")
        if err:
            return self._fail(r, "compile", err.strip().splitlines()[0] if err.strip() else "glslang failed")
        err = self.validator.check(r.spv)
        lap("validate")
        if err:
            return self._fail(r, "validate", err.splitlines()[0])
        try:
            needs = features.needs(r.spv)
        except features.Unknown as e:
            return self._fail(r, "needs", str(e))
        r.interface = describe(shader, sph, tr.builder, self.opts, needs, tr.structured, len(r.spv))
        lap("needs")
        return r

    @staticmethod
    def flow_check(r: Result, seeds: int = 16) -> str:
        """The flow check of one translated program: "ok" when the structuring it uses is also the one chosen when
        every candidate is simulated on `seeds` sets of branch outcomes (the translator itself uses 4), "switch" when
        it kept the switch, "straight" when it has no branch to structure; otherwise "DIFF" and why."""
        if r.flow is None:
            return "straight" if r.structured else "switch"
        if not r.structured:
            return "switch"
        stmts, branches = r.flow
        used = flow.structure(stmts, branches)
        try:
            strict = flow.structure(stmts, branches, seeds)
        except flow.Fail:
            return f"DIFF: refused on {seeds} outcome sets"
        return "ok" if strict == used else f"DIFF: another structuring on {seeds} outcome sets"

    @staticmethod
    def _fail(r: Result, step: str, detail: str) -> Result:
        r.step, r.detail = step, detail
        return r
