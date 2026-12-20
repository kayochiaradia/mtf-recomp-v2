"""SM86 program -> GLSL 4.6: the program's control flow and main(), around the Builder's per-instruction statements.

Control flow: every branch target and every instruction after a branch starts a `case` of a switch on `pc` inside a
loop, so any jump is `pc = T; continue;` and straight code falls through; that form is correct for any flow. When the
branches nest, flow.py structures them into if / else and do / while instead (checked against the branch graph by
flow_sim before use), which drivers compile far faster.

Ported from mkw-recomp 6de36c19 `sm86/translate/glsl/core.py` translate, inline_single_call, brx_targets (MIT;
THIRD_PARTY_NOTICES.md). Changed here: stage names, the geometry and tessellation stages (Options: the draw-time state
a stage's GLSL needs), the passthrough geometry program, the at-exit handler check, no task / mesh / first-store /
bindless paths.
"""

from __future__ import annotations

import re
import struct
from dataclasses import dataclass

from sm86.front import flow
from sm86.front.program import Insn, Sph

from . import subroutines
from .attrs import GS_INPUT_VERTICES
from .builder import Builder
from .common import PT, Unsupported, pred, reg
from .head import TESS_DOMAINS, TESS_SPACINGS, declarations

STAGES = ("vertex", "fragment", "geometry", "tess_control", "tess_eval", "compute")
# What an exited lane of a compute program with BAR must not do (Builder.zombie): the writes others see.
ZOMBIE_SKIPS = frozenset({"STG", "STS", "ATOMG", "ATOMS", "ATOM", "RED", "SUST", "SURED", "SUATOM"})


# doc: docs/dev/reference/sm86-interface.md#specialization
@dataclass(frozen=True)
class Options:
    """Draw-time state a program's GLSL depends on that the shader does not hold. The defaults are what MTF's own
    draws use where known (docs/dev/reference/sm86-interface.md#specialization says which are assumed)."""

    gs_input: str = "triangles"
    tess_domain: str = "quads"
    tess_spacing: str = "equal_spacing"
    tess_winding: str = "ccw"
    # every generic output of a stage before the fragment stage starts at (0, 0, 0, 1), as on the console; False: left
    # undefined (the translation before 2026-12-08), only to compare pictures (sm86-translator.md#attributes)
    init_outputs: bool = True
    # a passthrough program that fans out by its viewport mask moves each vertex by its viewport's coefficients (the
    # `viewport_fix` binding) so a viewport past the device's limits keeps the game's picture; False: no binding (the
    # translation before 2026-12-08; sm86-translator.md#viewport-mask-and-layer)
    viewport_fix: bool = True

    def check(self) -> None:
        if self.gs_input not in GS_INPUT_VERTICES:
            raise ValueError(f"gs_input {self.gs_input!r}: one of {', '.join(GS_INPUT_VERTICES)}")
        if self.tess_domain not in TESS_DOMAINS or self.tess_spacing not in TESS_SPACINGS or \
                self.tess_winding not in ("cw", "ccw"):
            raise ValueError(f"tessellation mode {self.tess_domain}/{self.tess_spacing}/{self.tess_winding}")


@dataclass
class Translation:
    glsl: str
    builder: Builder
    structured: bool
    # what flow.structure was given (statements, branches), for the flow check; None when it was not tried
    flow: tuple[list[str], dict[int, tuple[int, str | None]]] | None = None


def inline_single_call(insns: list[Insn]) -> list[Insn]:
    """A subroutine with one caller placed at its call: the body moved after the CALL, both CALL and RET dropped, so
    control falls into it and back out in list order and flow.py can structure the program. Branch targets are
    absolute pcs, so moving code keeps them. Only when CALL and RET are unpredicated, the body [target, RET] is
    contiguous, nothing else jumps into it and the instruction before it does not fall into it."""
    calls = [k for k, i in enumerate(insns) if i.op == "CALL"]
    rets = [k for k, i in enumerate(insns) if i.op == "RET"]
    if len(calls) != 1 or len(rets) != 1:
        return insns
    c, r = calls[0], rets[0]
    call, ret = insns[c], insns[r]
    if any(x.v("Pg", PT) != PT or x.v("Pg@not", 0) for x in (call, ret)):
        return insns
    target = call.pc + 16 + 4 * call.sv("Sa")
    t = next((k for k, i in enumerate(insns) if i.pc == target), None)
    if t is None or not (c < t <= r or r < c):
        return insns
    if t <= c <= r or t == 0 or insns[t - 1].op not in ("EXIT", "BRA") or insns[t - 1].v("Pg", PT) != PT:
        return insns
    body = range(t, r)
    lo, hi = insns[t].pc, ret.pc
    for k, i in enumerate(insns):
        if k in body or i.op not in ("BRA", "CALL"):
            continue
        dest = i.pc + 16 + 4 * i.sv("sImm" if i.op == "BRA" else "Sa")
        if lo <= dest <= hi and k != c:
            return insns
    for k in body:
        i = insns[k]
        if i.op == "BRA" and not lo <= i.pc + 16 + 4 * i.sv("sImm") <= hi:
            return insns
    rest = [i for k, i in enumerate(insns) if k not in body and k not in (c, r)]
    at = rest.index(insns[c + 1]) if c + 1 < len(insns) else len(rest)
    return rest[:at] + [insns[k] for k in body] + rest[at:]


def brx_targets(insns: list[Insn], c1: bytes) -> set[int]:
    """Where the BRX jumps of a program may land: ptxas lowers a switch to `LDC Rn, c[0x1][Ri]` from a jump table of
    absolute pcs in the program's own constants (c1), then `BRX Rn` with an offset that cancels pc + 16: the targets
    are the table's words that are instruction pcs. Without that shape (or without c1, which a run's dump does not
    keep) every instruction may be a target."""
    pcs = {i.pc for i in insns}
    words = struct.unpack_from(f"<{len(c1) // 4}I", c1) if c1 else ()
    found: set[int] = set()
    for k, i in enumerate(insns):
        if i.op not in ("BRX", "BRXU"):
            continue
        ra, off = (i.v("URa"), i.sv("UR_offset")) if i.op == "BRXU" else (i.v("Ra"), i.sv("Ra_offset"))
        src = next((p for p in reversed(insns[:k]) if "Rd" in p.f and p.v("Rd") == ra), None) if i.op == "BRX" else None
        iv = None
        if src and src.op == "LDC":
            iv = next((v for n, v in src.f.items() if n.startswith("ConstBankAddress")), None)
        if not iv or next(v for _, v in iv.slot_values) != 1:
            return pcs
        base = i.pc + 16 + 4 * off
        hit = {(w + base) & 0xFFFFFFFF for w in words} & pcs
        if not hit:
            return pcs
        found |= hit
    return found


def check_atexit(insns: list[Insn]) -> None:
    """A geometry program sets ATEXIT_PC (BMOV) to a handler `OUT.FINAL; BMOV; EXIT` placed after its last EXIT; the
    translation drops the BMOV and lets EXIT return, which is only right when the handler does nothing else."""
    for k, i in enumerate(insns):
        if i.op == "OUT" and i.sym("type") == "FINAL":
            before = insns[k - 1] if k else None
            if before is None or before.op != "EXIT" or before.v("Pg", PT) != PT or before.v("Pg@not", 0):
                raise Unsupported("OUT.FINAL reachable outside an at-exit handler")
            for j in insns[k + 1:]:
                if j.op == "EXIT":
                    break
                if j.op not in ("BMOV", "NOP"):
                    raise Unsupported(f"at-exit handler runs {j.op}")


def branch_targets(insns: list[Insn], c1: bytes) -> set[int]:
    targets = {0}
    for i in insns:
        if i.op == "BRA":
            targets |= {i.pc + 16 + 4 * i.sv("sImm"), i.pc + 16}
        elif i.op == "CALL":
            # CALL.REL.NOINC is a plain jump: the caller stored its return address itself (MOV Rn, pc + 16 just before)
            targets |= {i.pc + 16 + 4 * i.sv("Sa"), i.pc + 16}
        elif i.op in ("RET", "EXIT"):
            targets.add(i.pc + 16)
    if any(i.op in ("BRX", "BRXU") for i in insns):
        targets |= brx_targets(insns, c1)
    return targets


def guard(i: Insn) -> str | None:
    if i.v("Pg", PT) != PT or i.v("Pg@not", 0):
        return pred(i.v("Pg"), i.v("Pg@not"))
    if i.v("UPg", PT) != PT or i.v("UPg@not", 0):
        return pred(i.v("UPg"), i.v("UPg@not"), True)
    return None


class _Body:
    """The per-instruction statements in both forms: `body` (the switch) and `stmts` + `branches` (for flow.py)."""

    def __init__(self, b: Builder, insns: list[Insn], targets: set[int]) -> None:
        self.b, self.insns, self.targets = b, insns, targets
        self.body: list[str] = []
        self.stmts: list[str] = []
        self.branches: dict[int, tuple[int, str | None]] = {}
        self.index = {i.pc: k for k, i in enumerate(insns)}
        self.flow_input: tuple[list[str], dict[int, tuple[int, str | None]]] | None = None
        self.call_jumps = not any(i.op == "RET" for i in insns)
        self.inline = subroutines.calls(insns) or {}
        rets = {r for _, r in self.inline.values()}
        self.structurable = not any(
            i.op in ("BRX", "BRXU") or (i.op == "RET" and k not in rets)
            or (i.op == "CALL" and not self.call_jumps and k not in self.inline)
            for k, i in enumerate(insns)
        )

    def jump(self, target: int, cond: str | None) -> None:
        self.branches[len(self.stmts)] = (self.index.get(target, len(self.insns)), cond)
        if target not in self.index and target < self.insns[-1].pc + 16:
            self.structurable = False  # into the middle of nothing known

    def control(self, i: Insn) -> str:
        b = self.b
        if i.op == "CALL":
            if i.sym("depth") != "NOINC":
                raise Unsupported(f"CALL.{i.sym('depth')}")
            target = i.pc + 16 + 4 * i.sv("Sa")
            if self.call_jumps:
                b.fold.clear()
                self.jump(target, guard(i) if i.v("Pg", PT) != PT or i.v("Pg@not", 0) else None)
            return f"{{ pc = {target}u; continue; }}"
        if i.op == "RET":
            if i.sym("depth") != "NODEC" or i.sym("addr") != "REL":
                raise Unsupported(f"RET.{i.sym('addr')}.{i.sym('depth')}")
            b.regs.add(i.v("Ra"))
            return f"{{ pc = {reg(i.v('Ra'))} + {(i.pc + 16 + 4 * i.sv('Ra_offset')) & 0xFFFFFFFF}u; continue; }}"
        if i.op in ("BRX", "BRXU"):
            base = b.ureg(i.v("URa")) if i.has("URa") else reg(i.v("Ra"))
            if not i.has("URa"):
                b.regs.add(i.v("Ra"))
            off = i.sv("UR_offset" if i.op == "BRXU" else "Ra_offset")
            return f"{{ pc = {base} + {(i.pc + 16 + 4 * off) & 0xFFFFFFFF}u; continue; }}"
        # BRA
        b.fold.clear()
        target = i.pc + 16 + 4 * i.sv("sImm")
        stmt = "return;" if target == i.pc else f"{{ pc = {target}u; continue; }}"  # the closing self-loop
        # BRA's own predicate operand: the jump is taken when the guard and it both hold
        pp = pred(i.v("Pp"), i.v("Pp@not")) if i.has("Pp") and (i.v("Pp", PT) != PT or i.v("Pp@not", 0)) else None
        if pp and target != i.pc:
            stmt = f"if ({pp}) {stmt}"
        if target != i.pc:
            cond = guard(i)
            if pp:
                cond = pp if cond is None else f"({cond}) && ({pp})"
            self.jump(target, cond)
        return stmt

    def add(self, i: Insn) -> None:
        b = self.b
        if i.pc in self.targets:
            self.body.append(f"    case {i.pc}u:")
            if i.pc:
                b.fold.clear()  # another path may arrive here
                b.texture_bases.clear()
                b.texture_handles.clear()
        b.predicated = guard(i) is not None
        if i.op in ("CALL", "RET", "BRX", "BRXU", "BRA"):
            stmt = self.control(i)
        else:
            b.fold_new.clear()
            stmt = b.insn(i)
            if b.compute_textures and i.has("URd"):
                stmt = b.track_texture(i) + stmt
            b.track_ssbo(i)
            for n in {int(x) for x in re.findall(r"\br(\d+) = ", stmt or "")} - b.fold_new:
                b.fold.pop(n, None)  # written outside dst(): no longer what the fold knew
        if stmt:
            if b.zombie and i.op in ZOMBIE_SKIPS:
                stmt = f"if (!exited) {{ {stmt} }}"
            g = guard(i)
            if g:
                stmt = f"if ({g}) {{ {stmt} }}"
            self.body.append(f"        {stmt}")
        self.stmts.append(stmt if i.op not in ("BRA", "CALL") or len(self.stmts) not in self.branches else "")

    def structured(self) -> list[str] | None:
        if self.structurable and self.inline:
            if subroutines.returns(self.insns, self.stmts, self.inline):
                self.stmts, self.branches = subroutines.splice(self.stmts, self.branches, self.inline)
            else:
                return None  # a RET that may go elsewhere: only the switch follows it
        if not self.structurable:
            return None
        if not self.branches:
            return [f"        {x}" for x in self.stmts if x]
        self.flow_input = (list(self.stmts), dict(self.branches))
        try:
            return flow.structure(self.stmts, self.branches)
        except flow.Fail:
            return None


def prologue(b: Builder, opts: Options) -> list[str]:
    regs = ", ".join([f"r{n} = 0u" for n in sorted(b.regs)] + [f"ur{n} = 0u" for n in sorted(b.uregs)]) or "rdummy = 0u"
    preds = ", ".join([f"p{n} = false" for n in range(7)] + [f"up{n} = false" for n in range(7)])
    # precise: no FMUL + FADD fused into an FMA by the compiler, so two programs computing one position (a depth
    # pre-pass and an EQUAL colour pass) get the same bits, as on the console
    out = [f"    precise uint {regs};", f"    bool {preds};", "    uint loops = 0u;"]
    out.extend(f"    uint tex_addr{n} = 0u;" for n in sorted(b.texture_selectors))
    if b.zombie:
        out.append("    bool exited = false;")
    if b.stage == "vertex":
        out.append("    gl_PointSize = POINT_SIZE;")  # first: a program that writes its own overrides it
    if b.stage in ("vertex", "tess_eval"):
        # the position components a program does not write are (0, 0, 0, 1) on the console; Vulkan leaves them
        # undefined (mkw-recomp: full-screen passes writing only x and y came out wrong on Intel and Adreno)
        out.append("    gl_Position = vec4(0.0, 0.0, 0.0, 1.0);")
    return out + initial_outputs(b, opts)


# doc: docs/dev/reference/sm86-translator.md#attributes
def initial_outputs(b: Builder, opts: Options) -> list[str]:
    """The generic outputs a stage hands the next one start at (0, 0, 0, 1): on the console a component the program
    does not write reads so in the next stage (the old project, 621e5b0: the ball trail's vertex program writes x, y
    and z of a generic and its fragment program multiplies the opacity by w); Vulkan leaves it undefined, and NVIDIA's
    driver hands on what an earlier draw left there. A tessellation control program starts its own invocation's
    vertex. A passthrough geometry program copies its inputs instead (passthrough_main)."""
    if not opts.init_outputs or b.stage not in ("vertex", "tess_control", "tess_eval", "geometry"):
        return []
    if getattr(b, "passthrough", False):
        return []
    mine = "[gl_InvocationID]" if b.stage == "tess_control" else ""
    return [f"    out_attr{g}{mine} = vec4(0.0, 0.0, 0.0, 1.0);" for g in sorted(b.out_attrs)]


def passthrough_main(b: Builder, opts: Options) -> list[str]:
    """A passthrough geometry program (SPH word 0 bit 24) hands the input primitive on unchanged and only writes
    per-primitive outputs (the layer, the viewport mask). Without NV_geometry_shader_passthrough the primitive is
    emitted here: every generic the previous stage may have written is copied (all 32: the program does not say
    which), and a viewport mask fans out over invocations, one viewport each, none when the mask is 0. A program
    that writes the mask and no layer sends copy k to layer k as well: the game's shadow program draws each caster
    into the cascades of one array that way, viewport k being cascade k (measured:
    docs/dev/reference/sm86-translator.md#viewport-mask-and-layer)."""
    n = GS_INPUT_VERTICES[opts.gs_input]
    verts = {1: [0], 2: [0, 1], 4: [1, 2], 3: [0, 1, 2], 6: [0, 2, 4]}[n]
    lines = ["void main() {", "    sm_main();"]
    if b.viewport_fanout:
        lines.append(f"    if (((pt_vmask >> uint(gl_InvocationID % {b.viewport_fanout})) & 1u) == 0u) return;")
    if b.viewport_fix:
        lines.append(f"    vec4 vpk = vpfix.k[gl_InvocationID % {b.viewport_fanout}];")
    for v in verts:
        lines.append(f"    gl_Position = gl_in[{v}].gl_Position;")
        if b.viewport_fix:
            lines.append("    gl_Position.xy = gl_Position.xy * vpk.xy + gl_Position.w * vpk.zw;")
        lines += [f"    out_attr{g} = in_attr{g}[{v}];" for g in range(32)]
        if "Layer" in b.pt_written:
            lines.append("    gl_Layer = pt_layer;")
        elif b.viewport_fanout:
            lines.append(f"    gl_Layer = gl_InvocationID % {b.viewport_fanout};")
        if b.viewport_fanout:
            lines.append(f"    gl_ViewportIndex = gl_InvocationID % {b.viewport_fanout};")
        lines.append("    EmitVertex();")
    return lines + ["    EndPrimitive();", "}"]


def translate(sph: Sph | None, insns: list[Insn], stage: str, shape: tuple[int, int, int, int] = (1, 1, 1, 0),
              c1: bytes = b"", opts: Options = Options(), compute_textures: range = range(0)) -> Translation:
    """GLSL of one program. shape: the compute workgroup and shared bytes (container.Shader.compute_shape); c1: the
    program's own constants, where a BRX's jump table is."""
    if stage not in STAGES:
        raise Unsupported(f"stage {stage}")
    if not insns:
        raise Unsupported("no instruction decoded")
    if sph is None and stage != "compute":
        raise Unsupported(f"{stage} program without a program header (SPH) at the start of its code")
    opts.check()
    b = Builder(sph, stage, shape)
    if stage == "compute" and compute_textures and any(i.op == "TEX" and i.has("URc") for i in insns):
        b.compute_textures = compute_textures
    if stage == "geometry" and sph is not None and sph.gs_passthrough:
        b.passthrough = True
        b.pt_written = set()
    insns = inline_single_call(insns)
    check_atexit(insns)
    # On the console a warp that exited no longer counts for BAR.SYNC; in Vulkan an invocation that returned never
    # reaches the barrier. A predicated EXIT in a compute program with BAR marks the lane exited instead: it goes on
    # through the barriers with its stores and atomics skipped, and out of the votes.
    b.zombie = stage == "compute" and any(i.op == "BAR" for i in insns)
    body = _Body(b, insns, branch_targets(insns, c1))
    for i in insns:
        body.add(i)
    structured = body.structured()
    extra = b.global_search_fns() + b.ipa_dyn_fns()  # before the declarations: they read bank 0 and inputs
    if getattr(b, "passthrough", False):
        extra = [*passthrough_globals(b), *extra]
        b.in_attrs |= set(range(32))
        b.out_attrs |= set(range(32))
        # 32 vec4 in and out: past the 64 components Vulkan guarantees each way (its "Required Limits" table)
        b.needs.update(("maxGeometryInputComponents>=128", "maxGeometryOutputComponents>=128"))
        if b.viewport_fanout and sph.gs_invocations > 1:
            raise Unsupported("viewport mask in a passthrough geometry program with invocations")
        b.viewport_fix = bool(b.viewport_fanout) and opts.viewport_fix
    head = declarations(b, opts, extra)
    entry = "void sm_main() {" if getattr(b, "passthrough", False) else "void main() {"
    decl = prologue(b, opts)
    if structured is not None:
        prog = [entry, *decl, *structured, "}"]
    else:
        main = [*decl, "    uint pc = 0u;", "    for (; loops < LOOP_CAP; loops++) {", "    switch (pc) {"]
        prog = [entry, *main, *body.body, "    default: return;", "    }", "    }", "}"]
    if getattr(b, "passthrough", False):
        prog += passthrough_main(b, opts)
    text = "\n".join([*head, *prog, ""])
    # warp32 (sm86/glsl/common.py): any warp operation, in the body or through a helper; quad operations and FSWZADD's
    # quad lanes (gl_SubgroupInvocationID & 3u) need only quad_lanes
    helpers = b.uses_shfl or b.uses_ldsm or b.uses_hmma or b.uses_movm
    if helpers or re.search(r"\bwarp_|\bsubgroup(?!Quad)[A-Z]|gl_Subgroup(?!InvocationID & 3u)", "\n".join(prog)):
        b.needs.add("warp32")
    return Translation(text, b, structured is not None, body.flow_input)


def passthrough_globals(b: Builder) -> list[str]:
    out = []
    if "Layer" in b.pt_written:
        out.append("int pt_layer = 0;")
    if b.viewport_fanout:
        out.append("uint pt_vmask = 1u;")
    return out
