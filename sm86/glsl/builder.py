"""SM86 -> GLSL: the Builder, which turns one instruction into GLSL statements on the program's registers, and records
what the program uses (registers, banks, buffers, textures, inputs, outputs, needs) for its declarations and its
interface.

Registers R0..R254 are `uint` variables (RZ reads 0), predicates P0..P6 `bool` (PT true), uniform registers UR0..UR62
`uint` (URZ reads 0). Float operations go through uintBitsToFloat / floatBitsToUint. Constant bank N is `cbN.d[]`
(uvec4, std140): byte A is `.d[A >> 4][(A >> 2) & 3]`; at a computed address its word view `cbNw` (mem.cb_word).

Dispatch is a table (OPS: mnemonic -> method), so an instruction the table does not name fails with its class and
nothing is guessed. Ported from mkw-recomp 6de36c19 `sm86/translate/glsl/core.py` (MIT; THIRD_PARTY_NOTICES.md): the
operand helpers and the arithmetic cases. Changed here: the table, stage names, no specialization of constant words, no
MKW-only paths (base-instance read stays: it is NVN's driver word, not the game's).
"""

from __future__ import annotations

from sm86.front.program import Insn, Sph

from .alu import AluOps
from .attrs import AttrOps
from .common import FMUL_SCALE, MUFU, RZ, TURNS, URZ, Unsupported, pred, reg
from .mem import MemOps
from .tex import TexOps
from .thread import ThreadOps

# Instructions that change nothing a translation keeps: convergence and scoreboard hints (BSSY / BSYNC / BREAK only
# steer the warp's reconvergence; BREAK's BRA with the same predicate does the jump), dependency barriers.
NO_OPS = frozenset({"NOP", "DEPBAR", "BSSY", "BSYNC", "BREAK", "WARPSYNC", "ERRBAR"})
# mnemonic -> Builder method (one table for every instruction the translator knows)
OPS = {
    "FMUL": "fmul", "FADD": "fadd", "FFMA": "ffma", "MOV": "mov", "UMOV": "umov", "MUFU": "mufu", "FMNMX": "fmnmx",
    "FSEL": "fsel", "FSETP": "setp", "ISETP": "setp", "UISETP": "setp", "MEMBAR": "membar", "BAR": "bar",
    "KILL": "kill", "UPOPC": "upopc", "USHF": "ushf",
    "F2FP": "f2fp", "R2UR": "r2ur", "I2F": "i2f", "UP2UR": "up2ur", "P2R": "p2r", "TXQ": "txq", "FLO": "flo",
    "SGXT": "sgxt", "IABS": "iabs", "UBREV": "ubrev", "PRMT": "prmt", "UFLO": "uflo", "R2P": "r2p", "ULEA": "ulea",
    "USEL": "usel", "UPLOP3": "uplop3", "SUST": "sust", "SULD": "suld", "SURED": "sured", "SUATOM": "suatom",
    "IPA": "ipa", "ULDC": "uldc", "LDG": "global_mem", "STG": "global_mem", "LDC": "ldc", "TEX": "tex", "TLD4": "tex",
    "TLD": "tld", "TMML": "tmml", "S2R": "s2r", "S2UR": "s2r", "CS2R": "cs2r", "LDS": "shared_mem", "STS": "shared_mem",
    "LDL": "local_mem", "STL": "local_mem", "LDSM": "ldsm", "HMMA": "hmma", "MOVM": "movm", "HMNMX2": "hmnmx2",
    "SHFL": "shfl", "VOTE": "vote", "VOTEU": "vote", "PLOP3": "plop3", "LEA": "lea", "IADD3": "iadd3", "IMAD": "imad",
    "SHF": "shf", "LOP3": "lop3", "ULOP3": "ulop3", "SEL": "sel", "F2I": "f2i", "I2FP": "i2fp", "FRND": "frnd",
    "FSET": "fset", "UIADD3": "uiadd3", "UIMAD": "uimad", "IMNMX": "imnmx", "ATOMG": "atom_global",
    "RED": "atom_global", "HADD2": "hadd2", "HSETP2": "hsetp2", "MATCH": "match", "POPC": "popc", "REDUX": "redux",
    "FSWZADD": "fswzadd", "ALD": "attr_mem", "AST": "attr_mem", "ISBERD": "isberd", "OUT": "out", "BMOV": "bmov",
    "LEPC": "lepc", "EXIT": "exit",
}  # fmt: skip


class Builder(AluOps, AttrOps, MemOps, TexOps, ThreadOps):
    def __init__(self, sph: Sph | None, stage: str, shape: tuple[int, int, int, int] = (1, 1, 1, 0)) -> None:
        self.sph, self.stage, self.shape = sph, stage, shape
        self.cbufs: set[int] = set()
        self.bank_indexed = False  # LDC.IS can select the inline bank through its address register
        self.cbufs_w: set[int] = set()  # banks also read at computed addresses, through their word view
        self.cb_fixed: dict[int, set[int]] = {}  # bank -> bytes read at fixed addresses (the interface's list)
        self.in_attrs: set[int] = set()
        self.out_attrs: set[int] = set()
        self.patch_in: set[int] = set()
        self.patch_out: set[int] = set()
        self.builtins_out: set[str] = set()
        self.dropped: set[int] = set()
        self.clip = 0
        self.regs: set[int] = set()
        self.uregs: set[int] = set()
        self.needs: set[str] = set()
        self.uses_lop3 = self.uses_subgroup = self.uses_shfl = self.uses_shared = self.uses_prmt = False
        self.uses_arith = self.uses_nminmax = self.uses_u64 = self.uses_shadow_lod = self.uses_demote = False
        self.uses_ldsm = self.uses_hmma = self.uses_movm = self.uses_shfl4 = self.uses_quad = False
        self.txq_tex: set[tuple[int, int]] = set()
        self.lmem_bytes = 0
        self.zombie = False  # a compute program with BAR: a predicated EXIT keeps the lane going (translate)
        self.emits = self.atexit = False
        self.viewport_fanout = 0  # geometry: viewport mask emulated by invocations (translate.passthrough_main)
        self.viewport_fix = False  # that program also corrects each viewport's position (the viewport_fix binding)
        self.images: dict[tuple[int, int], str] = {}
        self.images_written: set[tuple[int, int]] = set()   # stored to (SUST, SURED, SUATOM)
        self.textures: dict[tuple[int, int], str] = {}
        self.compute_textures = range(0)
        self.texture_bases: dict[int, int] = {}  # UR -> constant part of an eight-byte table address
        self.texture_handles: set[int] = set()  # URs loaded from that table in this block
        self.texture_selectors: set[int] = set()  # address snapshots to declare in main
        self.ssbos: set[int] = set()  # bank 0 offsets of the storage buffer addresses read
        self.ssbos_written: set[int] = set()
        self.ur_ssbo: dict[int, int] = {}  # uniform register -> the c[0] offset its 64-bit value came from
        self.reg_ssbo: dict[int, int] = {}  # register -> the storage buffer its address points into
        self.ur_derived: dict[int, int] = {}  # uniform register -> storage buffer it points into (not the base)
        self.gsearch_load = self.gsearch_store = False
        # IPA w fold: register -> ("w",) gl_FragCoord.w, ("rw",) its reciprocal, ("aw", plain) a perspective input
        # times w; valid in straight-line code, forgotten at jump targets, after jumps and when a predicated
        # instruction may write the register (predicated: set by translate for the current one).
        self.fold: dict[int, tuple] = {}
        self.fold_new: set[int] = set()
        self.predicated = False
        self.bindings: list[dict] = []

    # ---- operands
    def const(self, bank: int, byte: int) -> str:
        """A constant word at a fixed address. c[0][0x644] in a vertex program is the draw's base instance, which
        NVN's indirect draws write from the GPU's arguments: read as gl_BaseInstance (nxnative DMSH_C0_BASE_INSTANCE,
        mkw-recomp's reading; a fact of NVN's driver segment)."""
        if bank == 0 and byte == 0x644 and self.stage == "vertex":
            return "uint(gl_BaseInstance)"
        self.cbufs.add(bank)
        self.cb_fixed.setdefault(bank, set()).add(byte)
        return f"cb{bank}.d[{byte >> 4}][{(byte >> 2) & 3}]"

    def src_u(self, i: Insn, slot: str) -> str:
        """Operand slot 'a'/'b'/'c' as a uint expression: register, uniform register, immediate or constant."""
        if i.has(f"R{slot}"):
            n = i.v(f"R{slot}")
            if n != RZ:
                self.regs.add(n)
            return reg(n)
        if i.has(f"UR{slot}"):
            return self.ureg(i.v(f"UR{slot}"))
        if i.has(f"S{slot}"):
            return f"{i.v(f'S{slot}') & 0xFFFFFFFF:#x}u"
        for k, iv in i.f.items():
            if k.startswith("ConstBankAddress") and f"S{slot}_bank" in k:
                bank, word = (v for _, v in iv.slot_values)
                return self.const(bank, word * 4)
        raise Unsupported(f"{i.cls}: operand {slot}")

    @staticmethod
    def operand(i: Insn, slot: str) -> str:
        """Name of operand slot's field, whose @negate/@absolute/@invert flags go with it (a uniform register is URb or
        URc: reading Sc's flags for it dropped a minus in mkw-recomp)."""
        return next((n for n in (f"R{slot}", f"UR{slot}", f"S{slot}") if i.has(n)), f"S{slot}")

    def src_f(self, i: Insn, slot: str) -> str:
        e = f"uintBitsToFloat({self.src_u(i, slot)})"
        name = self.operand(i, slot)
        if i.v(f"{name}@absolute", 0):
            e = f"abs({e})"
        if i.v(f"{name}@negate", 0):
            e = f"(-{e})"
        return e

    def dst(self, i: Insn, expr_u: str) -> str:
        if i.has("URd"):
            n = i.v("URd")
            if n == URZ:
                return ""
            self.uregs.add(n)
            return f"ur{n} = {expr_u};"
        n = i.v("Rd")
        if n == RZ:
            return ""
        self.regs.add(n)
        self.fold.pop(n, None)
        return f"r{n} = {expr_u};"

    def dst_f(self, i: Insn, expr_f: str) -> str:
        if i.sym("sat") == "SAT":
            self.uses_nminmax = True
            expr_f = f"nclamp({expr_f}, 0.0, 1.0)"
        return self.dst(i, f"floatBitsToUint({expr_f})")

    # ---- instructions
    def insn(self, i: Insn) -> str:
        op = i.op
        if op in NO_OPS:
            return ""
        method = OPS.get(op)
        if method is None:
            raise Unsupported(i.cls)
        return getattr(self, method)(i)

    def fmul(self, i: Insn) -> str:
        # .D2/.D4/.D8 and .M2/.M4/.M8 scale the product by a power of two before .SAT
        scale = FMUL_SCALE.get(i.sym("scale"), "")
        plain = None if scale else self.fold_ipa_w(i)
        if plain:
            return self.dst_f(i, plain)
        return self.dst_f(i, f"({self.src_f(i, 'a')} * {self.src_f(i, 'b')}{scale})")

    def fadd(self, i: Insn) -> str:
        return self.dst_f(i, f"({self.src_f(i, 'a')} + {self.src_f(i, 'c')})")

    def ffma(self, i: Insn) -> str:
        return self.dst_f(i, f"fma({self.src_f(i, 'a')}, {self.src_f(i, 'b')}, {self.src_f(i, 'c')})")

    def mov(self, i: Insn) -> str:
        return self.dst(i, self.src_u(i, "b"))

    def umov(self, i: Insn) -> str:
        n = i.v("URd")
        if n == URZ:
            return ""
        self.uregs.add(n)
        return f"ur{n} = {self.src_u(i, 'b')};"

    def mufu(self, i: Insn) -> str:
        fn = i.sym("mufuop")
        if fn not in MUFU:
            raise Unsupported(f"MUFU.{fn}")
        x = self.src_f(i, "b")
        if fn in TURNS:  # SM70+ MUFU.SIN/COS take turns
            x = f"({x} * 6.2831853071795864)"
        w = fn == "RCP" and i.has("Rb") and self.fold.get(i.v("Rb")) == ("w",) and x == f"uintBitsToFloat(r{i.v('Rb')})"
        out = self.dst_f(i, MUFU[fn].format(x))
        if w:
            self.fold_set(i, ("rw",))
        return out

    def fmnmx(self, i: Insn) -> str:
        p = pred(i.v("Pp"), i.v("Pp@not"))
        a, b = self.src_f(i, "a"), self.src_f(i, "b")
        self.uses_nminmax = True
        return self.dst_f(i, f"({p} ? nmin({a}, {b}) : nmax({a}, {b}))")

    def fsel(self, i: Insn) -> str:
        return self.dst_f(i, f"({pred(i.v('Pp'), i.v('Pp@not'))} ? {self.src_f(i, 'a')} : {self.src_f(i, 'b')})")

    def membar(self, i: Insn) -> str:
        """MEMBAR orders this thread's memory accesses for the others: .CTA as groupMemoryBarrier, the rest as
        memoryBarrier (Ryujinx InstEmitBarrier)."""
        return "groupMemoryBarrier();" if i.sym("sco") == "CTA" else "memoryBarrier();"

    def bar(self, i: Insn) -> str:
        if i.sym("barmode") != "SYNC" or i.v("Sb", 0) != 0:
            raise Unsupported(f"BAR.{i.sym('barmode')}")
        if self.stage != "compute":
            raise Unsupported(f"BAR in a {self.stage} program")
        return "barrier();"

    def kill(self, i: Insn) -> str:
        """KILL as demote, not discard: the lane stays a helper to the end, so derivatives of its quad stay defined
        (as DXVK and Dawn lower discard; mkw-recomp measured NVIDIA hangs with OpKill in divergent flow)."""
        self.uses_demote = True
        return f"if ({pred(i.v('Pp'), i.v('Pp@not'))}) demote;"

    def upopc(self, i: Insn) -> str:
        return self.dst(i, f"uint(bitCount({self.src_u(i, 'b')}))")

    def ushf(self, i: Insn) -> str:
        return self.shf(i, "U")
