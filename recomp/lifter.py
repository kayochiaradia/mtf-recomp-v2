"""AArch64 -> C: one instruction word to C statements over the guest Cpu (runtime/cpu/cpu.h).

Why: the game's code is AArch64 and must run natively on x86-64 (no interpreter, no JIT: AGENTS.md). Integer, memory,
system and control-flow instructions are translated here; FP / AdvSIMD / crypto / CRC32 go to recomp/simd_c.py, which
lowers them to portable C over runtime/cpu/simd.h.

Adapted from mkw-recomp recomp/lifter.py @ 6de36c19aea8e8818a0b20ae403e7e72a40a162a (MIT, Copyright (c) 2026 Adrià;
recomp/LICENSE.mkw-recomp), which took it from totk-pc-recomp recomp/ (MIT, Copyright (c) 2026 Valiantsin Dzerakh;
recomp/LICENSE.totk-pc-recomp), itself adapted from LAS Recomp tools/lifter.py @ da35b83 (MIT, Copyright (c) 2026
Peiikai). Changes against mkw-recomp, each measured on 1.1.1's main and sdk or taken from the Arm ARM:

- Memory order. AArch64 acquire/release accesses are RCsc: a store-release followed by a load-acquire stays in
  order, which C11 guarantees only between seq_cst operations (the usual C11 -> AArch64 mapping read backwards:
  seq_cst load = LDAR, store = STLR, read-modify-write = LDADDAL/CASAL/SWPAL). So LDAR/LDAXR/STLR/STLXR and every
  CAS/SWP/LD<op> with A or L set are __ATOMIC_SEQ_CST; LDAPR/LDAPUR (RCpc, made for C11 acquire) are __ATOMIC_ACQUIRE;
  forms without A or L are __ATOMIC_RELAXED. mkw-recomp used acquire/release for LDAR/STLR (x86's store buffer can
  then reorder STLR x; LDAR y) and seq_cst for every CAS. On x86-64 only STLR's code changes (mov -> xchg).
- Barriers: DMB *LD is an acquire fence, DMB *ST a release fence (on x86-64 both are compiler barriers only, which is
  exact: TSO already keeps load-load, load-store and store-store order), every other DMB/DSB/ISB a seq_cst fence.
  mkw-recomp made every barrier a full fence (an mfence each; 201 DMB ISHLD and 3 DMB ISHST in sdk).
- Exclusives: LDXR/STXR relaxed, LDAXR/STLXR seq_cst (o0 was ignored before).
- Stricter decoding: reserved bits that mkw-recomp did not check now raise Unsupported instead of lifting another
  instruction (RMIF/SETF8/SETF16 in the ADC space, CCMP/CCMN o2/o3, SMULH/UMULH o0 and Ra, extended-register shift
  above 4, EXTR o0 and N, PAC Z-forms with Rn != 31, the branch-register forms).
- New forms (none occurs in 1.1.1's main or sdk; kept for the NRO of a later phase): BRAA/BRAB/BLRAA/BLRAB and their
  Z forms (pointer authentication is the identity, see below), LDRAA/LDRAB, LDAPUR*/STLUR* (RCpc unscaled, ARMv8.4),
  the MTE tag stores STZG/ST2G/STZ2G and LDG besides STG.
- No inline-asm path: mkw-recomp kept a `simd='asm'` mode for AArch64 hosts that its generator never used; every host
  runs the portable C (recomp/simd_c.py).

Pointer authentication is the identity: PACIBSP/AUTIBSP and the other hint forms are no-ops, PAC*/AUT*/XPAC* leave the
register as it is, RETAB/RETAA return, BRAA/BLRAA branch to the register. Pointers are never signed here, so signing,
stripping and authenticating an unsigned pointer all give the pointer back (as on the console for a pointer that was
signed and then authenticated with the right modifier); the code never sees a signed value. 1.1.1's main and sdk use
PACIBSP 21,734 times, AUTIBSP 4,918, RETAB 23,657, PACIA 2, XPACI 3 (measured, tools/cpu/lift_coverage.py).

MTE: the console's CPU checks no tags. STG and ST2G store only an allocation tag, so data memory is unchanged and only
the base writeback remains; STZG/STZ2G also zero the 16/32 data bytes they tag; LDG reads tag 0 into bits 56-59. 1.1.1's
sdk has one STG (in libunwind's stack retagging loop, run only for a frame whose CIE asks for MTE tags).
"""

from __future__ import annotations

# Cpu struct offsets (must match runtime/cpu/cpu.h)
OFF_X = 0
OFF_SP = 256
OFF_PC = 264
OFF_NZCV = 272
OFF_V = 512

COND_NAMES = ['eq', 'ne', 'cs', 'cc', 'mi', 'pl', 'vs', 'vc', 'hi', 'ls', 'ge', 'lt', 'gt', 'le', 'al', 'nv']

RELAXED, ACQUIRE, RELEASE, SEQ_CST = '__ATOMIC_RELAXED', '__ATOMIC_ACQUIRE', '__ATOMIC_RELEASE', '__ATOMIC_SEQ_CST'


class Unsupported(Exception):
    pass


def bits(w, lo, n):
    return (w >> lo) & ((1 << n) - 1)


def sext(v, n):
    return v - (1 << n) if v & (1 << (n - 1)) else v


def ones(n):
    return (1 << n) - 1


def ror(v, r, size):
    r %= size
    return ((v >> r) | (v << (size - r))) & ones(size) if r else v


def replicate(v, esize, size):
    out = 0
    for i in range(0, size, esize):
        out |= v << i
    return out


def decode_bit_masks(N, imms, immr, size, immediate):
    x = (N << 6) | (~imms & 0x3F)
    if x == 0:
        raise Unsupported('reserved bitmask')
    length = x.bit_length() - 1
    if length < 1:
        raise Unsupported('reserved bitmask')
    levels = ones(length)
    if immediate and (imms & levels) == levels:
        raise Unsupported('reserved bitmask')
    S = imms & levels
    R = immr & levels
    diff = (S - R) & 0x3F
    esize = 1 << length
    d = diff & ones(length)
    welem = ones(S + 1)
    telem = ones(d + 1)
    wmask = replicate(ror(welem, R, esize), esize, size)
    tmask = replicate(telem, esize, size)
    return wmask, tmask


def hx(v):
    return f'0x{v:x}ull'


# doc: docs/dev/reference/lifter.md#memory-order
def rmw_order(acquire, release):
    """C11 order of an AArch64 read-modify-write or exclusive with the A (acquire) and L/R (release) bits: relaxed
    without either, seq_cst with any (RCsc; see the module docstring)."""
    return SEQ_CST if acquire or release else RELAXED


# ---------------------------------------------------------------- register helpers

def X(r):
    return '0ull' if r == 31 else f'c->x[{r}]'


def XS(r):
    return 'c->sp' if r == 31 else f'c->x[{r}]'


def W(r):
    return '0u' if r == 31 else f'(uint32_t)c->x[{r}]'


def WS(r):
    return '(uint32_t)c->sp' if r == 31 else f'(uint32_t)c->x[{r}]'


def R(sf, r, sp=False):
    if sf:
        return XS(r) if sp else X(r)
    return WS(r) if sp else W(r)


def set_reg(sf, r, expr, sp=False):
    """Statement writing expr to Rd (zero-extending 32-bit results)."""
    if r == 31 and not sp:
        return f'(void)({expr});'
    dst = 'c->sp' if r == 31 else f'c->x[{r}]'
    if sf:
        return f'{dst} = (uint64_t)({expr});'
    return f'{dst} = (uint32_t)({expr});'


def shift_expr(sf, val, typ, amt):
    if amt == 0 and typ != 3:
        return val
    if typ == 0:
        return f'({val} << {amt})'
    if typ == 1:
        return f'({val} >> {amt})'
    if typ == 2:
        return f'(uint64_t)((int64_t){val} >> {amt})' if sf else f'(uint32_t)((int32_t){val} >> {amt})'
    return f'ROR{64 if sf else 32}({val}, {amt})'


def extend_expr(r, option, shift):
    base = X(r)
    e = {
        0: f'(uint64_t)(uint8_t){base}',
        1: f'(uint64_t)(uint16_t){base}',
        2: f'(uint64_t)(uint32_t){base}',
        3: base,
        4: f'(uint64_t)(int64_t)(int8_t){base}',
        5: f'(uint64_t)(int64_t)(int16_t){base}',
        6: f'(uint64_t)(int64_t)(int32_t){base}',
        7: base,
    }[option]
    return f'({e} << {shift})' if shift else e


def cond_expr(cond):
    return f'COND_{COND_NAMES[cond].upper()}(c)' if cond < 14 else '1'


# ---------------------------------------------------------------- instruction classes

class Insn:
    """Result of lifting one instruction."""
    __slots__ = ('kind', 'code', 'target', 'cond')

    def __init__(self, kind, code='', target=None, cond=None):
        self.kind = kind      # 'op', 'b', 'bcond', 'bl', 'blr', 'br', 'ret', 'trap'
        self.code = code      # C statements (for 'op' and 'trap')
        self.target = target  # branch target (int) or register expr
        self.cond = cond      # condition expr for 'bcond'


class Lifter:
    def __init__(self, base, simd='c'):
        self.base = base  # absolute load address of the module (guest == host)
        if simd != 'c':
            raise ValueError(f'simd={simd!r}: only the portable C lowering exists (see the module docstring)')
        # simd_c imports lifter at module level, so this import cannot move to the top.
        from simd_c import SimdC
        self.sc = SimdC()

    def lift(self, w, pc):
        """pc is absolute. Returns an Insn; raises Unsupported for an encoding it does not translate."""
        op0 = bits(w, 25, 4)
        if (op0 & 0b1110) == 0b1000:
            return self.dp_imm(w, pc)
        if (op0 & 0b1110) == 0b1010:
            return self.branch_sys(w, pc)
        if (op0 & 0b0101) == 0b0100:
            return self.ldst(w, pc)
        if (op0 & 0b0111) == 0b0101:
            return self.dp_reg(w, pc)
        if (op0 & 0b0111) == 0b0111:
            return Insn('op', self.sc.dp(w, pc))
        # op0 0000 (UDF, padding, data), 0001/0011 (unallocated), 0010 (SVE): trap if ever executed
        return Insn('trap', f'rt_udf(c, {hx(pc)});')

    # ------------------------------------------------------------ data processing (imm)

    def dp_imm(self, w, pc):
        op = bits(w, 23, 3)
        sf = bits(w, 31, 1)
        rd, rn = bits(w, 0, 5), bits(w, 5, 5)
        if op in (0, 1):  # PC-relative
            imm = sext((bits(w, 5, 19) << 2) | bits(w, 29, 2), 21)
            if bits(w, 31, 1):
                val = (pc & ~0xFFF) + (imm << 12)
            else:
                val = pc + imm
            return Insn('op', set_reg(1, rd, hx(val & ones(64))))
        if op == 2:  # add/sub imm
            opc, S, sh = bits(w, 30, 1), bits(w, 29, 1), bits(w, 22, 1)
            imm = bits(w, 10, 12) << (12 if sh else 0)
            a = R(sf, rn, sp=True)
            if S:
                fn = ('subs' if opc else 'adds') + ('64' if sf else '32')
                return Insn('op', set_reg(sf, rd, f'{fn}(c, {a}, {hx(imm)})'))
            return Insn('op', set_reg(sf, rd, f'{a} {"-" if opc else "+"} {hx(imm)}', sp=True))
        if op == 4:  # logical imm
            opc, N = bits(w, 29, 2), bits(w, 22, 1)
            if not sf and N:
                raise Unsupported('logical imm N=1 32-bit')
            size = 64 if sf else 32
            imm, _ = decode_bit_masks(N, bits(w, 10, 6), bits(w, 16, 6), size, True)
            a = R(sf, rn)
            if opc == 0:
                return Insn('op', set_reg(sf, rd, f'{a} & {hx(imm)}', sp=True))
            if opc == 1:
                return Insn('op', set_reg(sf, rd, f'{a} | {hx(imm)}', sp=True))
            if opc == 2:
                return Insn('op', set_reg(sf, rd, f'{a} ^ {hx(imm)}', sp=True))
            return Insn('op', set_reg(sf, rd, f'logic{size}(c, {a} & {hx(imm)})'))
        if op == 5:  # move wide
            opc, hw = bits(w, 29, 2), bits(w, 21, 2)
            if not sf and hw > 1:
                raise Unsupported('movw hw')
            imm = bits(w, 5, 16) << (hw * 16)
            if opc == 0:
                return Insn('op', set_reg(sf, rd, hx(~imm & ones(64 if sf else 32))))
            if opc == 2:
                return Insn('op', set_reg(sf, rd, hx(imm)))
            if opc == 3:
                mask = ~(0xFFFF << (hw * 16)) & ones(64)
                return Insn('op', set_reg(sf, rd, f'({X(rd)} & {hx(mask)}) | {hx(imm)}'))
            raise Unsupported('movw opc')
        if op == 6:  # bitfield
            opc, N = bits(w, 29, 2), bits(w, 22, 1)
            immr, imms = bits(w, 16, 6), bits(w, 10, 6)
            size = 64 if sf else 32
            if N != sf or (not sf and (immr >= 32 or imms >= 32)):
                raise Unsupported('bitfield N')
            wmask, tmask = decode_bit_masks(N, imms, immr, size, False)
            src = R(sf, rn)
            rot = f'ROR{size}({src}, {immr})' if immr else src
            if opc == 2:  # UBFM
                return Insn('op', set_reg(sf, rd, f'{rot} & {hx(wmask & tmask)}'))
            if opc == 0:  # SBFM
                top = f'(uint{size}_t)(-(int{size}_t)(({src} >> {imms}) & 1))'
                return Insn('op', set_reg(
                    sf, rd, f'({top} & {hx(~tmask & ones(size))}) | ({rot} & {hx(wmask & tmask)})'))
            if opc == 1:  # BFM
                dst = R(sf, rd)
                bot = f'(({dst} & {hx(~wmask & ones(size))}) | ({rot} & {hx(wmask)}))'
                return Insn('op', set_reg(
                    sf, rd, f'({dst} & {hx(~tmask & ones(size))}) | ({bot} & {hx(tmask)})'))
            raise Unsupported('bitfield opc')
        if op == 7:  # EXTR
            rm, lsb = bits(w, 16, 5), bits(w, 10, 6)
            if bits(w, 29, 2) or bits(w, 21, 1) or bits(w, 22, 1) != sf or (not sf and lsb >= 32):
                raise Unsupported('extr')
            size = 64 if sf else 32
            if lsb == 0:
                return Insn('op', set_reg(sf, rd, R(sf, rm)))
            return Insn('op', set_reg(
                sf, rd, f'({R(sf, rm)} >> {lsb}) | ((uint{size}_t){R(sf, rn)} << {size - lsb})'))
        raise Unsupported(f'dp_imm {w:08x}')  # op 3: ADDG/SUBG (MTE)

    # ------------------------------------------------------------ branches / system

    def branch_sys(self, w, pc):
        if bits(w, 26, 5) == 0b00101:  # B / BL
            t = (pc + sext(bits(w, 0, 26), 26) * 4) & ones(64)
            return Insn('bl' if bits(w, 31, 1) else 'b', target=t)
        if bits(w, 24, 8) == 0b01010100 and not bits(w, 4, 1):  # B.cond
            t = pc + sext(bits(w, 5, 19), 19) * 4
            cond = bits(w, 0, 4)
            if cond >= 14:
                return Insn('b', target=t)
            return Insn('bcond', target=t, cond=f'COND_{COND_NAMES[cond].upper()}(c)')
        if bits(w, 25, 6) == 0b011010:  # CBZ/CBNZ
            sf, nz, rt = bits(w, 31, 1), bits(w, 24, 1), bits(w, 0, 5)
            t = pc + sext(bits(w, 5, 19), 19) * 4
            return Insn('bcond', target=t, cond=f'{R(sf, rt)} {"!=" if nz else "=="} 0')
        if bits(w, 25, 6) == 0b011011:  # TBZ/TBNZ
            b = (bits(w, 31, 1) << 5) | bits(w, 19, 5)
            nz, rt = bits(w, 24, 1), bits(w, 0, 5)
            t = pc + sext(bits(w, 5, 14), 14) * 4
            return Insn('bcond', target=t, cond=f'(({X(rt)} >> {b}) & 1) {"!=" if nz else "=="} 0')
        if bits(w, 25, 7) == 0b1101011:  # branch register
            return self.branch_reg(w)
        if bits(w, 24, 8) == 0b11010100:  # exception generation
            opc, op2, ll, imm = bits(w, 21, 3), bits(w, 2, 3), bits(w, 0, 2), bits(w, 5, 16)
            if op2:
                raise Unsupported('exception op2')
            if opc == 0 and ll == 1:
                return Insn('op', f'rt_svc(c, {imm}, {hx(pc)});')
            if opc == 1 and ll == 0:
                return Insn('trap', f'rt_brk(c, {imm}, {hx(pc)});')
            raise Unsupported('exception')
        if bits(w, 22, 10) == 0b1101010100:
            return self.system(w, pc)
        raise Unsupported(f'branch_sys {w:08x}')

    # doc: docs/dev/reference/lifter.md#pointer-authentication
    def branch_reg(self, w):
        """BR/BLR/RET and their pointer-authenticated forms (identity authentication, see the module docstring)."""
        opc, op2, op3, rn, op4 = bits(w, 21, 4), bits(w, 16, 5), bits(w, 10, 6), bits(w, 5, 5), bits(w, 0, 5)
        if op2 != 31:
            raise Unsupported('branch reg op2')
        if opc in (0, 1, 2) and op3 == 0 and op4 == 0:  # BR, BLR, RET
            return Insn(('br', 'blr')[opc], target=X(rn)) if opc < 2 else Insn('ret')
        if opc == 2 and op3 in (2, 3) and rn == 31 and op4 == 31:  # RETAA, RETAB
            return Insn('ret')
        if opc in (0, 1) and op3 in (2, 3) and op4 == 31:  # BRAAZ/BRABZ, BLRAAZ/BLRABZ
            return Insn(('br', 'blr')[opc], target=X(rn))
        if opc in (8, 9) and op3 in (2, 3):  # BRAA/BRAB, BLRAA/BLRAB: Rm/SP (op4) is only the modifier
            return Insn(('br', 'blr')[opc - 8], target=X(rn))
        raise Unsupported('branch reg variant')

    # doc: docs/dev/reference/lifter.md#barriers
    # doc: docs/dev/reference/lifter.md#system-registers
    def system(self, w, pc):
        L = bits(w, 21, 1)
        op0, op1, crn, crm, op2, rt = (bits(w, 19, 2), bits(w, 16, 3), bits(w, 12, 4),
                                       bits(w, 8, 4), bits(w, 5, 3), bits(w, 0, 5))
        if op0 == 0 and not L:
            if crn == 2 and op1 == 3 and rt == 31:
                # Hints: NOP, YIELD, WFE, WFI, SEV, SEVL, the PAC hint forms (PACIBSP, AUTIBSP, XPACLRI, *1716: the
                # identity), BTI, CSDB, ESB. None changes a register or memory the program can observe here (WFE may
                # always wake at once on the console too).
                return Insn('op', '/* hint */')
            if crn == 3 and op1 == 3 and rt == 31:  # barriers
                if op2 == 2:
                    return Insn('op', 'c->excl_addr = ~0ull;')   # CLREX
                if op2 == 5 and crm & 3 == 1:   # DMB OSHLD/NSHLD/ISHLD/LD: earlier loads before later accesses
                    return Insn('op', '__atomic_thread_fence(__ATOMIC_ACQUIRE);')
                if op2 == 5 and crm & 3 == 2:   # DMB OSHST/NSHST/ISHST/ST: earlier stores before later stores
                    return Insn('op', '__atomic_thread_fence(__ATOMIC_RELEASE);')
                if op2 in (4, 5, 6):            # DSB, DMB (full), ISB
                    return Insn('op', '__atomic_thread_fence(__ATOMIC_SEQ_CST);')
                if op2 == 7 and crm == 0:       # SB (speculation barrier)
                    return Insn('op', '/* sb */')
                raise Unsupported('barrier')
            raise Unsupported(f'pstate/system {w:08x}')
        if op0 == 1:  # SYS
            if not L and op1 == 3 and crn == 7 and crm == 4 and op2 == 1:
                # DC ZVA: DCZID_EL0 reads 4 below, a block of 2^4 words = 64 bytes, aligned down
                return Insn('op', f'memset((void*)(uintptr_t)({X(rt)} & ~63ull), 0, 64);')
            if not L and crn == 7:
                # DC CIVAC/CVAC/CVAU/CVAP, IC IVAU/IALLU: data and code here never need cache maintenance
                return Insn('op', '/* cache maintenance */')
            raise Unsupported(f'sys {w:08x}')
        key = (op0, op1, crn, crm, op2)
        if L:  # MRS
            src = {
                (3, 3, 13, 0, 3): 'c->tpidrro',
                (3, 3, 13, 0, 2): 'c->tpidr',
                (3, 3, 14, 0, 0): 'RT_TICK_HZ',  # CNTFRQ_EL0: 31.25 MHz on Switch 2 (runtime/cpu/cpu.h)
                (3, 3, 14, 0, 1): 'rt_ticks()',  # CNTPCT_EL0
                (3, 3, 14, 0, 2): 'rt_ticks()',  # CNTVCT_EL0
                (3, 3, 4, 2, 0): 'c->nzcv',
                (3, 3, 4, 4, 0): 'c->fpcr',
                (3, 3, 4, 4, 1): 'c->fpsr',
                (3, 3, 0, 0, 7): '4ull',            # DCZID_EL0: DC ZVA zeroes 64 bytes
                (3, 3, 0, 0, 1): '0x8444c004ull',   # CTR_EL0 of the Cortex-A78 cores: 64-byte cache lines
            }.get(key)
            if src is None:
                raise Unsupported(f'mrs {key}')
            return Insn('op', set_reg(1, rt, src))
        dst = {
            (3, 3, 13, 0, 2): 'c->tpidr = {v};',
            (3, 3, 4, 2, 0): 'c->nzcv = {v} & 0xf0000000ull;',
            (3, 3, 4, 4, 0): 'c->fpcr = {v} & 0x7c00000ull; rt_fpcr_sync(c);',
            (3, 3, 4, 4, 1): 'c->fpsr = {v} & 0xf800009full;',
        }.get(key)
        if dst is None:
            raise Unsupported(f'msr {key}')
        return Insn('op', dst.format(v=X(rt)))

    # ------------------------------------------------------------ loads / stores

    def ldst(self, w, pc):
        V = bits(w, 26, 1)
        if V:
            return Insn('op', self.sc.ldst(w, pc))
        if bits(w, 24, 6) == 0b001000:
            return self.ldst_excl(w, pc)
        if bits(w, 24, 6) == 0b011001 and not bits(w, 21, 1) and not bits(w, 10, 2):
            return self.ldapur(w)
        if bits(w, 27, 3) == 0b011 and bits(w, 24, 2) == 0:  # literal
            opc, rt = bits(w, 30, 2), bits(w, 0, 5)
            addr = pc + sext(bits(w, 5, 19), 19) * 4
            if opc == 0:
                return Insn('op', set_reg(0, rt, f'LD32({hx(addr)})'))
            if opc == 1:
                return Insn('op', set_reg(1, rt, f'LD64({hx(addr)})'))
            if opc == 2:
                return Insn('op', set_reg(1, rt, f'(int64_t)(int32_t)LD32({hx(addr)})'))
            return Insn('op', '/* prfm */')
        if (w & 0xFF000000) == 0xD9000000 and bits(w, 21, 1):
            return self.mte(w)
        if bits(w, 27, 3) == 0b101:
            return self.ldst_pair(w)
        if bits(w, 27, 3) == 0b111:
            return self.ldst_reg(w)
        raise Unsupported(f'ldst {w:08x}')

    # doc: docs/dev/reference/lifter.md#memory-tagging-mte
    def mte(self, w):
        """Tag stores and LDG (ARMv8.5 MTE) on a CPU that checks no tags: see the module docstring."""
        opc, imm9, mode, rn, rt = bits(w, 22, 2), sext(bits(w, 12, 9), 9), bits(w, 10, 2), bits(w, 5, 5), bits(w, 0, 5)
        off = imm9 << 4
        if mode == 0:
            if opc == 1:  # LDG Xt, [Xn|SP, #imm]: the allocation tag (0 here) into bits 56-59 of Xt
                return Insn('op', set_reg(1, rt, f'{X(rt)} & ~(0xfull << 56)'))
            raise Unsupported('mte mode 0')  # STZGM/STGM/LDGM (EL1 only)
        zero = {0: 0, 1: 16, 2: 0, 3: 32}[opc]   # STG, STZG, ST2G, STZ2G
        if not zero and mode == 2:
            return Insn('op', '/* mte tag store: no data change, no writeback */')
        ea = XS(rn) if mode == 1 else f'{XS(rn)} + {hx(off & ones(64))}'
        parts = [f'uint64_t ea = {ea};']
        if zero:
            parts.append(f'memset((void *)(uintptr_t)(ea & ~15ull), 0, {zero});')
        if mode != 2:  # post-index (1) or pre-index (3) writeback
            dst = 'c->sp' if rn == 31 else f'c->x[{rn}]'
            parts.append(f'{dst} = {"ea" if mode == 3 else f"ea + {hx(off & ones(64))}"};')
        return Insn('op', '{ ' + ' '.join(parts) + ' /* mte tag store */ }')

    # doc: docs/dev/reference/lifter.md#memory-order
    def ldapur(self, w):
        """LDAPUR*/STLUR* (ARMv8.4 RCpc with a signed unscaled offset): an acquire (RCpc) load or a release store."""
        size, opc, imm9, rn, rt = bits(w, 30, 2), bits(w, 22, 2), sext(bits(w, 12, 9), 9), bits(w, 5, 5), bits(w, 0, 5)
        nbits = 8 << size
        ea = f'{XS(rn)} + {hx(imm9 & ones(64))}'
        if opc == 0:
            return Insn('op', f'stl{nbits}({ea}, {X(rt)});')
        if opc == 1:
            return Insn('op', set_reg(1, rt, f'ldapr{nbits}({ea})'))
        if size == 3 or (size == 2 and opc == 3):
            raise Unsupported('ldapur opc')
        t = f'int{nbits}_t'
        return Insn('op', set_reg(1 if opc == 2 else 0, rt, f'(uint64_t)(int64_t)({t})ldapr{nbits}({ea})'))

    # doc: docs/dev/reference/lifter.md#exclusives
    def ldst_excl(self, w, pc):
        size, o2, L, o1, rs, o0, rn, rt = (bits(w, 30, 2), bits(w, 23, 1), bits(w, 22, 1), bits(w, 21, 1),
                                           bits(w, 16, 5), bits(w, 15, 1), bits(w, 5, 5), bits(w, 0, 5))
        nbits = 8 << size
        addr = XS(rn)
        if o1:
            if o2:
                return self.cas(size, L, o0, rs, rt, addr)
            if bits(w, 31, 1):
                return self.excl_pair(bits(w, 30, 1), L, o0, rs, bits(w, 10, 5), rt, addr)
            return self.casp(bits(w, 30, 1), L, o0, rs, rt, addr)
        if o2 == 0:  # LDXR/LDAXR (o0: acquire), STXR/STLXR (o0: release)
            if L:
                return Insn('op', set_reg(1, rt, f'{"ldax" if o0 else "ldx"}{nbits}(c, {addr})'))
            st = f'{"stlx" if o0 else "stx"}{nbits}(c, {addr}, {X(rt)})'
            return Insn('op', f'{{ uint32_t st = {st}; {set_reg(0, rs, "st")} }}')
        # LDAR/STLR (o0 = 1) and the LORegion forms LDLAR/STLLR (o0 = 0), which order at least as strongly
        if L:
            return Insn('op', set_reg(1, rt, f'lda{nbits}({addr})'))
        return Insn('op', f'stl{nbits}({addr}, {X(rt)});')

    def excl_pair(self, sz, L, o0, rs, rt2, rt, addr):
        """LDXP/LDAXP/STXP/STLXP. Two W registers form one 64-bit exclusive, two X registers one 128-bit."""
        if L:
            if sz:
                return Insn('op', f'{{ __uint128_t p = ldxp128(c, {addr}, {o0}); '
                                  f'{set_reg(1, rt, "(uint64_t)p")} {set_reg(1, rt2, "(uint64_t)(p >> 64)")} }}')
            return Insn('op', f'{{ uint64_t p = {"ldax" if o0 else "ldx"}64(c, {addr}); '
                              f'{set_reg(0, rt, "p")} {set_reg(0, rt2, "p >> 32")} }}')
        if sz:
            st = f'stxp128(c, {addr}, {X(rt)}, {X(rt2)}, {o0})'
        else:
            st = f'{"stlx" if o0 else "stx"}64(c, {addr}, (uint64_t){W(rt)} | ((uint64_t){W(rt2)} << 32))'
        return Insn('op', f'{{ uint32_t st = {st}; {set_reg(0, rs, "st")} }}')

    # doc: docs/dev/reference/lifter.md#memory-order
    def cas(self, size, acquire, release, rs, rt, addr):
        """CAS{A}{L}{B,H}: Rs is the compare value and receives the old memory value. A failed compare writes nothing,
        so its order is the load's: acquire (seq_cst) with A, relaxed without."""
        t = f'uint{8 << size}_t'
        ok = rmw_order(acquire, release)
        fail = SEQ_CST if acquire else RELAXED
        return Insn('op', f'{{ {t} e = ({t}){X(rs)}; __atomic_compare_exchange_n(({t} *)(uintptr_t)({addr}), &e, '
                          f'({t}){X(rt)}, 0, {ok}, {fail}); {set_reg(size == 3, rs, "e")} }}')

    def casp(self, sz, acquire, release, rs, rt, addr):
        """CASP{A}{L}: register pairs (Rs, Rs+1) compared and (Rt, Rt+1) stored as one 64- or 128-bit access."""
        if rs & 1 or rt & 1:
            raise Unsupported('casp odd register')
        if sz:
            t = '__uint128_t'
            e = f'(({t}){X(rs + 1)} << 64) | {X(rs)}'
            v = f'(({t}){X(rt + 1)} << 64) | {X(rt)}'
            lo, hi = set_reg(1, rs, '(uint64_t)e'), set_reg(1, rs + 1, '(uint64_t)(e >> 64)')
        else:
            t = 'uint64_t'
            e = f'(uint64_t){W(rs)} | ((uint64_t){W(rs + 1)} << 32)'
            v = f'(uint64_t){W(rt)} | ((uint64_t){W(rt + 1)} << 32)'
            lo, hi = set_reg(0, rs, 'e'), set_reg(0, rs + 1, 'e >> 32')
        ok, fail = rmw_order(acquire, release), SEQ_CST if acquire else RELAXED
        return Insn('op', f'{{ {t} e = {e}; __atomic_compare_exchange_n(({t} *)(uintptr_t)({addr}), &e, {v}, 0, '
                          f'{ok}, {fail}); {lo} {hi} }}')

    # doc: docs/dev/reference/lifter.md#memory-order
    def atomic(self, w):
        """LSE LD<op>{A}{L}{B,H} (ST<op> when Rt is XZR), SWP{A}{L}{B,H}, LDAPR{B,H}: Rt receives the old memory
        value, Rs is the operand."""
        size, A, Rl, rs, o3, opc, rn, rt = (bits(w, 30, 2), bits(w, 23, 1), bits(w, 22, 1), bits(w, 16, 5),
                                            bits(w, 15, 1), bits(w, 12, 3), bits(w, 5, 5), bits(w, 0, 5))
        nbits = 8 << size
        t = f'uint{nbits}_t'
        p, v = f'({t} *)(uintptr_t)({XS(rn)})', f'({t}){X(rs)}'
        order = rmw_order(A, Rl)
        if o3:
            if opc == 4 and rs == 31 and A and not Rl:  # LDAPR{B,H}: RCpc acquire (C11 acquire, made for it)
                return Insn('op', set_reg(size == 3, rt, f'ldapr{nbits}({XS(rn)})'))
            if opc:
                raise Unsupported('ldapr')
            expr = f'__atomic_exchange_n({p}, {v}, {order})'
        elif opc < 4:
            fn, operand = (('add', v), ('and', f'({t})~{X(rs)}'), ('xor', v), ('or', v))[opc]
            expr = f'__atomic_fetch_{fn}({p}, {operand}, {order})'
        else:
            fn = ('smax', 'smin', 'umax', 'umin')[opc - 4]
            expr = f'atomic_{fn}{nbits}({XS(rn)}, {v})'
        return Insn('op', set_reg(size == 3, rt, expr))

    def ldst_pair(self, w):
        opc, mode, L = bits(w, 30, 2), bits(w, 23, 2), bits(w, 22, 1)
        imm7, rt2, rn, rt = sext(bits(w, 15, 7), 7), bits(w, 10, 5), bits(w, 5, 5), bits(w, 0, 5)
        if opc == 3 or (opc == 1 and not L) or (opc == 1 and mode == 0):
            raise Unsupported('pair opc')   # opc 1 without L is STGP (MTE); with mode 0, reserved
        scale = 3 if opc == 2 else 2
        off = imm7 << scale
        base = XS(rn)
        post = mode == 1
        wb = mode in (1, 3)
        ea = base if post else (f'{base} + {off}' if off >= 0 else f'{base} - {-off}')
        lines = [f'uint64_t ea = {ea};']
        if L:
            if opc == 2:
                lines.append('uint64_t a = LD64(ea), b = LD64(ea + 8);')
            elif opc == 1:  # LDPSW
                lines.append('uint64_t a = (int64_t)(int32_t)LD32(ea), b = (int64_t)(int32_t)LD32(ea + 4);')
            else:
                lines.append('uint64_t a = LD32(ea), b = LD32(ea + 4);')
        else:
            if opc == 2:
                lines.append(f'ST64(ea, {X(rt)}); ST64(ea + 8, {X(rt2)});')
            else:
                lines.append(f'ST32(ea, {W(rt)}); ST32(ea + 4, {W(rt2)});')
        if wb:
            dst = 'c->sp' if rn == 31 else f'c->x[{rn}]'
            if not post:
                lines.append(f'{dst} = ea;')
            else:
                lines.append(f'{dst} = ea + {off};' if off >= 0 else f'{dst} = ea - {-off};')
        if L:
            lines.append(set_reg(1, rt, 'a'))
            lines.append(set_reg(1, rt2, 'b'))
        return Insn('op', '{ ' + ' '.join(lines) + ' }')

    def ldst_reg(self, w):
        size, opc, rn, rt = bits(w, 30, 2), bits(w, 22, 2), bits(w, 5, 5), bits(w, 0, 5)
        base = XS(rn)
        wb = None
        if bits(w, 24, 2) == 1:
            ea = f'{base} + {hx(bits(w, 10, 12) << size)}'
        elif bits(w, 24, 2) == 0:
            kind = bits(w, 10, 2)
            if bits(w, 21, 1):
                if kind == 0:
                    return self.atomic(w)
                if kind != 2:
                    return self.ldraa(w)
                rm, option, S = bits(w, 16, 5), bits(w, 13, 3), bits(w, 12, 1)
                if option not in (2, 3, 6, 7):
                    raise Unsupported('ldst reg option')
                ea = f'{base} + {extend_expr(rm, option, size if S else 0)}'
            else:
                imm9 = sext(bits(w, 12, 9), 9)
                sign_imm = f'+ {imm9}' if imm9 >= 0 else f'- {-imm9}'
                if kind in (0, 2):  # unscaled, unprivileged
                    ea = f'{base} {sign_imm}'
                elif kind == 1:  # post
                    ea = base
                    wb = f'{base} {sign_imm}'
                else:  # pre
                    ea = f'{base} {sign_imm}'
                    wb = 'ea'
        else:
            raise Unsupported('ldst reg')
        nbits = 8 << size
        if opc == 0:
            parts = [f'ST{nbits}(ea, {X(rt) if size == 3 else W(rt)});']
            load = None
        elif opc == 1:
            parts = [f'uint64_t v = LD{nbits}(ea);']
            load = set_reg(1, rt, 'v')
        elif size == 3:
            if opc == 2:
                return Insn('op', '/* prfm */')
            raise Unsupported('ldst size3 opc3')
        elif size == 2 and opc == 3:
            raise Unsupported('ldst size2 opc3')
        else:
            parts = [f'uint64_t v = (uint64_t)(int64_t)(int{nbits}_t)LD{nbits}(ea);']
            load = set_reg(1 if opc == 2 else 0, rt, 'v')
        parts.insert(0, f'uint64_t ea = {ea};')
        if wb:
            # writeback before the register load, so a load into rn wins
            parts.append(f'{"c->sp" if rn == 31 else f"c->x[{rn}]"} = {wb};')
        if load:
            parts.append(load)
        return Insn('op', '{ ' + ' '.join(parts) + ' }')

    # doc: docs/dev/reference/lifter.md#pointer-authentication
    def ldraa(self, w):
        """LDRAA/LDRAB Xt, [Xn|SP, #simm10 << 3]{!}: authenticate Xn (the identity here), then a 64-bit load; W = 1
        writes the address back."""
        if bits(w, 30, 2) != 3:
            raise Unsupported('ldst reg pac')
        # M (bit 23) picks key A or B, which identity authentication ignores; S (bit 22) is the offset's sign bit.
        off = sext((bits(w, 22, 1) << 9) | bits(w, 12, 9), 10) << 3
        rn, rt, wb = bits(w, 5, 5), bits(w, 0, 5), bits(w, 11, 1)
        parts = [f'uint64_t ea = {XS(rn)} + {hx(off & ones(64))};', 'uint64_t v = LD64(ea);']
        if wb:
            parts.append(f'{"c->sp" if rn == 31 else f"c->x[{rn}]"} = ea;')
        parts.append(set_reg(1, rt, 'v'))
        return Insn('op', '{ ' + ' '.join(parts) + ' }')

    # ------------------------------------------------------------ data processing (reg)

    def dp_reg(self, w, pc):
        sf = bits(w, 31, 1)
        rd, rn, rm = bits(w, 0, 5), bits(w, 5, 5), bits(w, 16, 5)
        size = 64 if sf else 32
        op1 = bits(w, 28, 1)
        if not op1:
            if bits(w, 24, 4) == 0b1010:  # logical shifted
                opc, sh, N, amt = bits(w, 29, 2), bits(w, 22, 2), bits(w, 21, 1), bits(w, 10, 6)
                if not sf and amt >= 32:
                    raise Unsupported('logical shift amount')
                b = shift_expr(sf, R(sf, rm), sh, amt)
                if N:
                    b = f'(uint{size}_t)~{b}'
                a = R(sf, rn)
                expr = {0: f'{a} & {b}', 1: f'{a} | {b}', 2: f'{a} ^ {b}', 3: f'{a} & {b}'}[opc]
                if opc == 3:
                    return Insn('op', set_reg(sf, rd, f'logic{size}(c, (uint{size}_t)({expr}))'))
                return Insn('op', set_reg(sf, rd, expr))
            if bits(w, 24, 4) == 0b1011:  # add/sub shifted or extended
                op, S = bits(w, 30, 1), bits(w, 29, 1)
                if bits(w, 21, 1) == 0:
                    sh, amt = bits(w, 22, 2), bits(w, 10, 6)
                    if sh == 3 or (not sf and amt >= 32):
                        raise Unsupported('add shift')
                    a = R(sf, rn)
                    b = shift_expr(sf, R(sf, rm), sh, amt)
                    sp_ok = False
                else:
                    if bits(w, 22, 2):
                        raise Unsupported('add ext opt')
                    option, amt = bits(w, 13, 3), bits(w, 10, 3)
                    if amt > 4:
                        raise Unsupported('add ext shift')
                    a = R(sf, rn, sp=True)
                    b = extend_expr(rm, option, amt)
                    if not sf:
                        b = f'(uint32_t)({b})'
                    sp_ok = not S
                if S:
                    fn = ('subs' if op else 'adds') + str(size)
                    return Insn('op', set_reg(sf, rd, f'{fn}(c, {a}, (uint{size}_t)({b}))'))
                return Insn('op', set_reg(sf, rd, f'{a} {"-" if op else "+"} {b}', sp=sp_ok))
            raise Unsupported(f'dp_reg {w:08x}')
        op2 = bits(w, 21, 4)
        if bits(w, 24, 4) == 0b1011:  # 3-source
            op54, op31, o0, ra = bits(w, 29, 2), bits(w, 21, 3), bits(w, 15, 1), bits(w, 10, 5)
            if op54:
                raise Unsupported('dp3 op54')
            sgn = '-' if o0 else '+'
            if op31 == 0:
                return Insn('op', set_reg(sf, rd, f'{R(sf, ra)} {sgn} {R(sf, rn)} * {R(sf, rm)}'))
            if not sf:
                raise Unsupported('dp3 32-bit')
            if op31 == 1:
                return Insn('op', set_reg(
                    1, rd, f'{X(ra)} {sgn} (uint64_t)((int64_t)(int32_t){W(rn)} * (int64_t)(int32_t){W(rm)})'))
            if op31 == 5:
                return Insn('op', set_reg(1, rd, f'{X(ra)} {sgn} (uint64_t){W(rn)} * (uint64_t){W(rm)}'))
            if op31 in (2, 6) and (o0 or ra != 31):
                raise Unsupported('mulh o0/ra')
            if op31 == 2:
                return Insn('op', set_reg(
                    1, rd, f'(uint64_t)(((__int128)(int64_t){X(rn)} * (__int128)(int64_t){X(rm)}) >> 64)'))
            if op31 == 6:
                return Insn('op', set_reg(1, rd, f'(uint64_t)(((unsigned __int128){X(rn)} * {X(rm)}) >> 64)'))
            raise Unsupported('dp3')
        if op2 == 0:  # add/sub with carry
            if bits(w, 10, 6):
                raise Unsupported('rmif/setf')  # RMIF, SETF8, SETF16 (ARMv8.4 flag manipulation) live here
            op, S = bits(w, 30, 1), bits(w, 29, 1)
            fn = ('sbc' if op else 'adc') + ('s' if S else '') + str(size)
            return Insn('op', set_reg(sf, rd, f'{fn}(c, {R(sf, rn)}, {R(sf, rm)})'))
        if op2 == 2:  # conditional compare
            op, S, imm_form, cond, nzcv = bits(w, 30, 1), bits(w, 29, 1), bits(w, 11, 1), bits(w, 12, 4), bits(w, 0, 4)
            if not S or bits(w, 10, 1) or bits(w, 4, 1):
                raise Unsupported('ccmp o2/o3')
            b = hx(rm) if imm_form else R(sf, rm)
            fn = ('subs' if op else 'adds') + str(size)
            return Insn('op', f'if ({cond_expr(cond)}) (void){fn}(c, {R(sf, rn)}, {b}); '
                              f'else c->nzcv = {hx(nzcv << 28)};')
        if op2 == 4:  # conditional select
            op, o2, cond = bits(w, 30, 1), bits(w, 10, 2), bits(w, 12, 4)
            if bits(w, 29, 1):
                raise Unsupported('csel S')
            b = R(sf, rm)
            alt = {(0, 0): b, (0, 1): f'{b} + 1', (1, 0): f'~{b}', (1, 1): f'-{b}'}.get((op, o2))
            if alt is None:
                raise Unsupported('csel variant')
            return Insn('op', set_reg(sf, rd, f'({cond_expr(cond)}) ? {R(sf, rn)} : (uint{size}_t)({alt})'))
        if op2 == 6:
            opcode = bits(w, 10, 6)
            if bits(w, 29, 1):
                raise Unsupported('dp1/dp2 S')
            if bits(w, 30, 1):  # 1-source
                if bits(w, 16, 5) == 1 and sf and opcode <= 0x11:
                    # PAC*/AUT*/XPAC*: signing, authenticating and stripping are the identity (module docstring).
                    # The Z forms (opcodes 8-15) and XPAC (16, 17) need Rn = 31.
                    if opcode >= 8 and rn != 31:
                        raise Unsupported('pac z-form rn')
                    return Insn('op', '/* pac */')
                if bits(w, 16, 5):
                    raise Unsupported('dp1 opcode2')
                a = R(sf, rn)
                expr = {
                    0: f'rbit{size}({a})',
                    1: f'rev16_{size}({a})',
                    2: f'__builtin_bswap32({a})' if not sf else f'rev32_64({a})',
                    3: f'__builtin_bswap64({a})' if sf else None,
                    4: f'clz{size}({a})',
                    5: f'cls{size}({a})',
                }.get(opcode)
                if expr is None:
                    raise Unsupported('dp1')
                return Insn('op', set_reg(sf, rd, expr))
            if 16 <= opcode <= 23:  # CRC32
                return Insn('op', self.sc.crc(w))
            if opcode == 12 and sf:  # PACGA Xd, Xn, Xm|SP: a 32-bit code in the top half, the low half 0
                # PAC* and AUT* are the identity here, so only the game's own use of the code matters: it compares one
                # with one computed again from the same values; any fixed function of both does (cpu.h rt_pacga).
                return Insn('op', set_reg(1, rd, f'((uint64_t)rt_pacga({R(1, rn)}, {R(1, rm, sp=True)}) << 32)'))
            a, b = R(sf, rn), R(sf, rm)
            expr = {
                2: f'udiv{size}({a}, {b})',
                3: f'sdiv{size}({a}, {b})',
                8: f'{a} << ({b} & {size - 1})',
                9: f'{a} >> ({b} & {size - 1})',
                10: f'(uint{size}_t)((int{size}_t){a} >> ({b} & {size - 1}))',
                11: f'ROR{size}({a}, {b} & {size - 1})',
            }.get(opcode)
            if expr is None:
                raise Unsupported('dp2')
            return Insn('op', set_reg(sf, rd, expr))
        raise Unsupported(f'dp_reg {w:08x}')
