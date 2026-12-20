"""SM86 -> GLSL: Builder methods for a stage's inputs and outputs: IPA (fragment inputs), ALD / AST (attribute loads and
stores of every graphics stage, per vertex and per patch), ISBERD and OUT (geometry and tessellation). A mixin: it uses
the Builder's operand helpers (src_u, dst...) and state.

Why one place: an attribute's byte address names the same thing in every stage, and the declarations (head.py) are
written from what these methods record (in_attrs, out_attrs, patch_in, patch_out, builtins). docs/dev/reference/
sm86-translator.md#attributes has the address table.

Facts: the attribute addresses, which stage reads which through a vertex index, ISBERD and SR_INVOCATIONINFO are
Ryujinx 1.3.2's reading (MIT: `Translation/AttributeConsts.cs`, `Instructions/AttributeMap.cs`,
`Instructions/InstEmitAttribute.cs`, as vendored in nxnative's dm/third_party/ryujinx; facts, no code). IPA and its w
fold are ported from mkw-recomp 6de36c19 `sm86/translate/glsl/mem.py` (MIT; THIRD_PARTY_NOTICES.md).
"""

from __future__ import annotations

from sm86.front.program import Insn

from .common import RZ, URZ, Unsupported

# doc: docs/dev/reference/sm86-translator.md#attributes
GENERIC_LO, GENERIC_HI = 0x80, 0x280
PATCH_GENERIC = 0x18  # per-patch generic words from here (Ryujinx UserAttributePerPatchBase)
# Per-patch generic k sits at location PATCH_LOCATION_TOP - k: per-patch and per-vertex locations may not overlap, and
# the TCS and TES are translated apart, so both take this rule (Ryujinx picks free locations at link time instead). The
# top keeps locations 0..29 inside the 120 per-patch output components Vulkan guarantees
# (maxTessellationControlPerPatchOutputComponents: 30 vec4 locations). At 31 the stadium grass's program lost the RTX
# 5080 seconds after its first draw, a page fault with no shader named (measured 2026-12-08,
# sm86-translator.md#attributes).
PATCH_LOCATION_TOP = 29
# Outputs dropped by name: 0x5c is written by many vertex programs and has no known meaning (mkw-recomp guessed a
# shading rate, nxnative drops it too); the interface lists it so the back end sees it went.
DROPPED_OUTPUTS = {0x5C: "unknown vertex output (no documented meaning; nxnative and mkw-recomp drop it)"}
# The GS input vertex counts per input topology (the draw's state; Ryujinx InputTopology.ToInputVertices)
GS_INPUT_VERTICES = {"points": 1, "lines": 2, "lines_adjacency": 4, "triangles": 3, "triangles_adjacency": 6}
# Stages whose inputs are arrays over the primitive's or patch's vertices
VERTEX_ARRAY_IN = ("geometry", "tess_control", "tess_eval")


class AttrOps:
    # ---- the w fold of perspective inputs (fragment)
    def fold_set(self, i: Insn, state: tuple) -> None:
        n = i.v("Rd")
        if n != RZ and not self.predicated and i.sym("sat") != "SAT":
            self.fold[n] = state
            self.fold_new.add(n)

    def fold_ipa_w(self, i: Insn) -> str | None:
        """(attr * w) * (1 / w) as attr: the console hands a perspective varying times w and the shader multiplies by
        the reciprocal of w (IPA.PASS a[0x7c], MUFU.RCP), two multiplies the driver cannot fold since w * (1 / w) is
        not 1 in floats; the varying is then the value Vulkan interpolated, as on the console up to rounding."""
        if not (i.has("Ra") and i.has("Rb")) or any(
            i.v(f"{r}@negate", 0) or i.v(f"{r}@absolute", 0) for r in ("Ra", "Rb")
        ):
            return None
        a, b = self.fold.get(i.v("Ra")), self.fold.get(i.v("Rb"))
        for x, y in ((a, b), (b, a)):
            if x and y and x[0] == "aw" and y == ("rw",):
                return x[1]
        return None

    def sph_perspective(self, attr: int) -> bool:
        """Fragment input map: the first used component of a generic input says its interpolation (2 = perspective)."""
        return next((m == 2 for m in (self.sph.imap_mode(attr, c) for c in range(4)) if m), False)

    # ---- IPA
    def ipa(self, i: Insn) -> str:
        """IPA as Ryujinx reads it: a perspective input is the interpolated value times gl_FragCoord.w (the hardware
        hands the shader value * w); MUL then multiplies by Rb; CONSTANT reads a flat input as it is."""
        if not i.has("attr"):
            return self.ipa_indexed(i)
        addr = i.v("attr") * 4
        op = i.sym("ipaop")
        persp, plain = False, None
        if 0x70 <= addr < 0x80:
            v = f"gl_FragCoord[{(addr - 0x70) >> 2}]"
        elif GENERIC_LO <= addr < GENERIC_HI:
            attr, comp = (addr - GENERIC_LO) // 16, ((addr - GENERIC_LO) >> 2) & 3
            self.in_attrs.add(attr)
            v = plain = f"in_attr{attr}[{comp}]"
            persp = bool(self.sph and self.sph_perspective(attr)) and op != "CONSTANT"
            if persp:
                v = f"({v} * gl_FragCoord.w)"
        else:
            v = self.system_in(addr, "IPA")
        if op == "MUL" and persp and self.fold.get(i.v("Rb")) == ("rw",):
            return self.dst_f(i, plain)  # fold_ipa_w
        if op == "MUL":
            v = f"({v} * {self.src_f(i, 'b')})"
        elif op not in ("PASS", "", "CONSTANT"):
            raise Unsupported(f"IPA.{op}")
        out = self.dst_f(i, v)
        if op in ("PASS", "") and addr == 0x7C:
            self.fold_set(i, ("w",))
        elif op in ("PASS", "") and persp:
            self.fold_set(i, ("aw", plain))
        return out

    def ipa_indexed(self, i: Insn) -> str:
        """IPA.PASS a[URa + offset]: an input picked at run time. ipa_dyn (ipa_dyn_fns) reads any generic input the
        input map marks used, with the same perspective factor as a fixed IPA, and FragCoord; any other address reads
        0."""
        if not i.has("URa") or i.sym("ipaop") not in ("PASS", "") or not self.sph:
            raise Unsupported(f"{i.cls}: attribute address in a register")
        self.ipa_dyn = True
        off = i.v("URa_offset") * 4
        addr = f"({self.ureg(i.v('URa'))} + {off:#x}u)" if i.v("URa") != URZ else f"{off:#x}u"
        return self.dst_f(i, f"ipa_dyn({addr})")

    def ipa_dyn_fns(self) -> list[str]:
        if not getattr(self, "ipa_dyn", False):
            return []
        cases = [f"    case {0x70 + 4 * c:#x}u: return gl_FragCoord[{c}];" for c in range(4)]
        for a in range(32):
            if not any(self.sph.imap_mode(a, c) for c in range(4)):
                continue
            self.in_attrs.add(a)
            w = " * gl_FragCoord.w" if self.sph_perspective(a) else ""
            cases += [f"    case {GENERIC_LO + 16 * a + 4 * c:#x}u: return in_attr{a}[{c}]{w};" for c in range(4)]
        return ["float ipa_dyn(uint a) {", "    switch (a) {", *cases, "    }", "    return 0.0;", "}"]

    # ---- system values (inputs other than generics and the position)
    def system_in(self, addr: int, what: str) -> str:
        """An input word that is no generic: a float expression (integers as their bits, booleans all ones)."""
        st = self.stage
        if addr == 0x60 and st in ("geometry", "tess_control", "tess_eval", "fragment"):
            return f"intBitsToFloat({'gl_PrimitiveIDIn' if st == 'geometry' else 'gl_PrimitiveID'})"
        if addr == 0x64 and st == "fragment":
            return "intBitsToFloat(gl_Layer)"
        if addr == 0x68 and st == "fragment":
            return "intBitsToFloat(gl_ViewportIndex)"
        if addr in (0x2E0, 0x2E4) and st == "fragment":
            return f"gl_PointCoord[{(addr - 0x2E0) >> 2}]"
        if addr == 0x3FC and st == "fragment":
            return "uintBitsToFloat(gl_FrontFacing ? 0xffffffffu : 0u)"
        if addr in (0x2F0, 0x2F4) and st == "tess_eval":
            return f"gl_TessCoord[{(addr - 0x2F0) >> 2}]"
        if addr == 0x2F8 and st == "vertex":
            # Maxwell's InstanceId does not include the draw's base instance; Vulkan's InstanceIndex does
            return "intBitsToFloat(gl_InstanceIndex - gl_BaseInstance)"
        if addr == 0x2FC and st == "vertex":
            return "intBitsToFloat(gl_VertexIndex)"
        raise Unsupported(f"{what} a[{addr:#x}] in a {st} program")

    # ---- ALD / AST
    def attr_in(self, addr: int, vertex: str | None) -> str:
        """An input attribute word (ALD io=I). vertex: the primitive's or patch's vertex index (geometry and
        tessellation stages), None in the vertex stage."""
        if GENERIC_LO <= addr < GENERIC_HI:
            g, c = (addr - GENERIC_LO) // 16, ((addr - GENERIC_LO) >> 2) & 3
            self.in_attrs.add(g)
            return f"in_attr{g}[{vertex}][{c}]" if vertex else f"in_attr{g}[{c}]"
        if 0x70 <= addr < 0x80 and vertex:
            return f"gl_in[{vertex}].gl_Position[{(addr - 0x70) >> 2}]"
        return self.system_in(addr, "ALD")

    def attr_out(self, addr: int, read: bool = False) -> str | None:
        """An output attribute word (AST, or ALD io=O reading one back); None for an output dropped by name. A
        tessellation control program's per-vertex outputs are its own invocation's (gl_InvocationID)."""
        st = self.stage
        if getattr(self, "passthrough", False):
            return self.passthrough_out(addr, read)
        mine = "[gl_InvocationID]" if st == "tess_control" else ""
        if GENERIC_LO <= addr < GENERIC_HI:
            g, c = (addr - GENERIC_LO) // 16, ((addr - GENERIC_LO) >> 2) & 3
            self.out_attrs.add(g)
            return f"out_attr{g}{mine}[{c}]"
        if 0x70 <= addr < 0x80:
            pos = "gl_out[gl_InvocationID].gl_Position" if st == "tess_control" else "gl_Position"
            return f"{pos}[{(addr - 0x70) >> 2}]"
        if addr == 0x6C:
            self.builtins_out.add("PointSize")
            return "gl_out[gl_InvocationID].gl_PointSize" if st == "tess_control" else "gl_PointSize"
        if 0x2C0 <= addr < 0x2E0 and st != "tess_control":
            self.clip = max(self.clip, ((addr - 0x2C0) >> 2) + 1)
            return f"gl_ClipDistance[{(addr - 0x2C0) >> 2}]"
        if addr in (0x64, 0x68) and st != "tess_control":
            name = "gl_Layer" if addr == 0x64 else "gl_ViewportIndex"
            self.builtins_out.add(name[3:])
            return f"#int {name}"  # an integer output: attr_mem converts
        if addr == 0x60 and st == "geometry":
            return "#int gl_PrimitiveID"
        if addr in DROPPED_OUTPUTS and not read:
            self.dropped.add(addr)
            return None
        raise Unsupported(f"{'ALD.O' if read else 'AST'} a[{addr:#x}] in a {st} program")

    def passthrough_out(self, addr: int, read: bool) -> str:
        """A passthrough geometry program's outputs are per primitive only: the layer and the viewport mask (bit k
        sends the primitive to viewport k; NV_viewport_array2). Both go to variables translate.passthrough_main
        applies to every vertex it emits; anything else would change a vertex it does not own."""
        if read:
            raise Unsupported(f"ALD.O a[{addr:#x}] in a passthrough geometry program")
        if addr == 0x64:
            self.pt_written.add("Layer")
            self.builtins_out.add("Layer")
            return "#int pt_layer"
        if addr == 0x3A0:
            self.viewport_fanout = 16  # NVN's viewports (one invocation each; 16 <= the 32 Vulkan guarantees)
            self.builtins_out.update(("ViewportIndex", "Layer"))   # the layer: the viewport's, or the program's own
            return "#uint pt_vmask"
        raise Unsupported(f"AST a[{addr:#x}] in a passthrough geometry program")

    def patch_word(self, addr: int, out: bool) -> str:
        """A per-patch word (ALD.P / AST.P): the tessellation levels, then per-patch generics from 0x18."""
        if addr < 0x10:
            return f"gl_TessLevelOuter[{addr >> 2}]"
        if addr < 0x18:
            return f"gl_TessLevelInner[{(addr - 0x10) >> 2}]"
        if addr >= 0x200:
            raise Unsupported(f"per-patch a[{addr:#x}]")
        k, c = (addr - PATCH_GENERIC) >> 4, ((addr - PATCH_GENERIC) >> 2) & 3
        (self.patch_out if out else self.patch_in).add(k)
        return f"patch_attr{k}[{c}]"

    def attr_mem(self, i: Insn) -> str:
        """ALD / AST with a constant address (Ra = RZ): consecutive words from Rd / to Rb. ALD's Rb is the vertex index
        (from ISBERD) in the geometry and tessellation stages; .P reads or writes per-patch words; ALD io=O reads an
        output back (gl_TessCoord is read so too: Ryujinx CanLoadOutput)."""
        if i.v("Ra") != RZ:
            raise Unsupported(f"{i.op} with an attribute address in a register")
        n = {"32": 1, "64": 2, "96": 3, "128": 4}.get(i.sym("sz"))
        if n is None:
            raise Unsupported(f"{i.op}.{i.sym('sz')}")
        base, store = i.v("Ra_offset"), i.op == "AST"
        patch = i.sym("p") == "P"
        if patch and self.stage not in ("tess_control", "tess_eval"):
            raise Unsupported(f"{i.op}.P in a {self.stage} program")
        output = store or (i.sym("io") == "O" and not (self.stage == "tess_eval" and base in (0x2F0, 0x2F4)))
        vertex = None
        per_vertex = base not in (0x60, 0x2F0, 0x2F4)  # the primitive id and the tessellation coordinates are not
        if not store and not output and not patch and self.stage in VERTEX_ARRAY_IN and per_vertex:
            vertex = self.vertex_index(i)
        stmts = []
        for k in range(n):
            addr = base + 4 * k
            if patch:
                target = self.patch_word(addr, store or output)
            elif output:
                target = self.attr_out(addr, read=not store)
            else:
                target = self.attr_in(addr, vertex)
            reg_n = (i.v("Rb") if store else i.v("Rd"))
            r = reg_n + k if reg_n != RZ else RZ
            if store:
                if target is None:
                    continue
                if r != RZ:
                    self.regs.add(r)
                value = f"r{r}" if r != RZ else "0u"
                if target.startswith("#uint "):
                    stmts.append(f"{target[6:]} = {value};")
                else:
                    stmts.append(f"{target[5:]} = int({value});" if target.startswith("#int ") else
                                 f"{target} = uintBitsToFloat({value});")
            elif r != RZ:
                self.regs.add(r)
                stmts.append(f"r{r} = uint({target[5:]});" if target.startswith("#int ") else
                             f"r{r} = floatBitsToUint({target});")
        if vertex is not None and i.v("Rd") <= i.v("Rb") < i.v("Rd") + n - 1:
            # ALD reads its index once. Write an aliased index register last so every
            # component still uses the incoming value, even when the first load is a float.
            stmts.append(stmts.pop(i.v("Rb") - i.v("Rd")))
        return " ".join(stmts)

    def vertex_index(self, i: Insn) -> str:
        """ALD's Rb as an index into the primitive's or patch's vertices, bounded: an index past them reads vertex 0
        (the compiler writes 0x80000000 for a vertex a smaller primitive lacks)."""
        if not i.has("Rb") or i.v("Rb") == RZ:
            raise Unsupported(f"ALD without a vertex index in a {self.stage} program")
        self.regs.add(i.v("Rb"))
        count = "gl_in.length()" if self.stage == "geometry" else "gl_PatchVerticesIn"
        return f"(r{i.v('Rb')} < uint({count}) ? int(r{i.v('Rb')}) : 0)"

    # ---- ISBERD, OUT, BMOV, LEPC
    def isberd(self, i: Insn) -> str:
        """ISBERD.MAP [Ra + offset]: the primitive's vertex map. Ryujinx takes it as the identity (the map entry of
        vertex v of primitive 0 is v, with SR_INVOCATIONINFO's primitive index 0), so the address is the vertex index
        ALD then reads with. Other forms (outputs, other bases) are not established and stay unsupported."""
        if i.sym("io") != "I" or i.sym("base") != "MAP" or i.sym("skew") not in ("noskew", "") or \
                i.sym("sz") not in ("U8", ""):
            raise Unsupported(f"ISBERD.{i.sym('io')}.{i.sym('base')}.{i.sym('skew')}.{i.sym('sz')}")
        if self.stage not in VERTEX_ARRAY_IN:
            raise Unsupported(f"ISBERD in a {self.stage} program")
        off = i.v("Ra_offset")
        a = self.src_u(i, "a")
        return self.dst(i, f"({a} + {off:#x}u)" if off else a)

    def out(self, i: Insn) -> str:
        """OUT.EMIT / OUT.CUT / OUT.EMIT_THEN_CUT: EmitVertex / EndPrimitive; Rd gets the next output vertex handle,
        which only later ASTs and OUTs read and which the translation does not need (Ra copied). OUT.FINAL only runs in
        the at-exit handler (BMOV ATEXIT_PC), where a GLSL geometry program needs nothing."""
        if self.stage != "geometry":
            raise Unsupported(f"OUT in a {self.stage} program")
        kind = i.sym("type")
        calls = {"EMIT": "EmitVertex();", "CUT": "EndPrimitive();", "EMIT_THEN_CUT": "EmitVertex(); EndPrimitive();",
                 "FINAL": ""}.get(kind)  # fmt: skip
        if calls is None:
            raise Unsupported(f"OUT.{kind}")
        if kind == "FINAL":
            return ""
        if i.has("Rb") and i.v("Rb") != RZ:
            raise Unsupported("OUT with a stream (Rb): only stream 0 is translated")
        self.emits = True
        copy = self.dst(i, self.src_u(i, "a")) if i.has("Rd") else ""
        return f"{calls} {copy}".strip()

    def bmov(self, i: Insn) -> str:
        """BMOV to ATEXIT_PC (the only BMOV class the programs use, the specification's format names the register):
        where EXIT goes first. The translation checks the handler there is OUT.FINAL / EXIT only
        (translate.check_atexit), so the move itself does nothing."""
        if not i.cls.startswith("bmov_dst64"):
            raise Unsupported(f"{i.cls}: BMOV to a convergence barrier")
        self.atexit = True
        return ""

    def lepc(self, i: Insn) -> str:
        """LEPC Rd: the 64-bit address of the instruction. Only an at-exit target is built from it (BMOV), so its
        offset in the program stands in for the address, high word 0."""
        n = i.v("Rd")
        if n == RZ:
            return ""
        self.regs.update((n, n + 1))
        return f"r{n} = {i.pc:#x}u; r{n + 1} = 0u;"
