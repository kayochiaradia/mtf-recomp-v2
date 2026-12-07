"""Instruction class of an AArch64 word, from one table of (mask, value, class) rows.

Why: tools/cpu/lift_coverage.py reports per class (how many LSE atomics, PAC instructions, barriers... a module has,
and which classes its traps fall in) and tools/cpu/lift_diff.py names its cases the same way. The rows follow the Arm
ARM's encoding index (DDI 0487, "A64 instruction set encoding"), with the ARMv8.1-8.5 families this game uses split
out: LSE atomics, CAS, SWP, LDAPR (RCpc), pointer authentication, MTE. A new class is a new row. Written for this
project from the encoding tables; nothing copied.

Usage: from insn_class import classify; classify(0xd65f0fff) -> 'pac branch'
       uv run python tools/cpu/insn_class.py WORD...   prints the class of each hex word
"""

from __future__ import annotations

import sys

# System registers named in the classes (op0, op1, CRn, CRm, op2) -> name.
SYSREGS = {
    (3, 3, 13, 0, 3): 'tpidrro_el0', (3, 3, 13, 0, 2): 'tpidr_el0', (3, 3, 14, 0, 0): 'cntfrq_el0',
    (3, 3, 14, 0, 1): 'cntpct_el0', (3, 3, 14, 0, 2): 'cntvct_el0', (3, 3, 4, 2, 0): 'nzcv',
    (3, 3, 4, 4, 0): 'fpcr', (3, 3, 4, 4, 1): 'fpsr', (3, 3, 0, 0, 7): 'dczid_el0', (3, 3, 0, 0, 1): 'ctr_el0',
}


def _sysreg_rows():
    rows = []
    for (op0, op1, crn, crm, op2), name in SYSREGS.items():
        field = op0 << 19 | op1 << 16 | crn << 12 | crm << 8 | op2 << 5
        rows.append((0xFFFFFFE0, 0xD5200000 | field, f'mrs {name}'))
        rows.append((0xFFFFFFE0, 0xD5000000 | field, f'msr {name}'))
    return rows


# First matching row wins, so a specific form comes before the family that contains it.
ROWS = [
    # reserved and unallocated top-level groups (op0, bits 28-25)
    (0xFFFFFFFF, 0x00000000, 'zero word'),
    (0xFFFF0000, 0x00000000, 'udf'),
    (0x1E000000, 0x00000000, 'unallocated'),
    (0x1A000000, 0x02000000, 'unallocated'),          # op0 0001, 0011
    (0x1E000000, 0x04000000, 'sve'),
    # data processing, immediate
    (0x1F000000, 0x10000000, 'pc-relative'),
    (0x1F800000, 0x11000000, 'add/sub imm'),
    (0x1F800000, 0x11800000, 'mte addg/subg'),
    (0x1F800000, 0x12000000, 'logical imm'),
    (0x1F800000, 0x12800000, 'move wide'),
    (0x1F800000, 0x13000000, 'bitfield'),
    (0x1F800000, 0x13800000, 'extract'),
    # branches, exceptions, system
    (0xFC000000, 0x94000000, 'bl'),
    (0xFC000000, 0x14000000, 'b'),
    (0xFF000010, 0x54000000, 'b.cond'),
    (0x7E000000, 0x34000000, 'cbz/cbnz'),
    (0x7E000000, 0x36000000, 'tbz/tbnz'),
    (0xFE1FF800, 0xD61F0800, 'pac branch'),           # op3 2/3: RETAA/RETAB, BRAA*, BLRAA*, the Z forms
    (0xFE1FFC1F, 0xD61F0000, 'br/blr/ret'),
    (0xFFE0001F, 0xD4000001, 'svc'),
    (0xFFE0001F, 0xD4200000, 'brk'),
    (0xFF000000, 0xD4000000, 'exception other'),
    (0xFFFFFF1F, 0xD503231F, 'pac hint'),             # PACIASP/PACIBSP/AUTIASP/AUTIBSP, *Z forms
    (0xFFFFFF3F, 0xD503211F, 'pac hint'),             # PACIA1716, PACIB1716, AUTIA1716, AUTIB1716
    (0xFFFFFFFF, 0xD50320FF, 'pac hint'),             # XPACLRI
    (0xFFFFFFFF, 0xD503203F, 'hint yield/wfe/sev'),
    (0xFFFFFFFF, 0xD503205F, 'hint yield/wfe/sev'),
    (0xFFFFFFFF, 0xD503207F, 'hint yield/wfe/sev'),
    (0xFFFFFFFF, 0xD503209F, 'hint yield/wfe/sev'),
    (0xFFFFFFFF, 0xD50320BF, 'hint yield/wfe/sev'),
    (0xFFFFF01F, 0xD503201F, 'hint'),
    (0xFFFFF0FF, 0xD503305F, 'clrex'),
    (0xFFFFF0FF, 0xD503309F, 'dsb'),
    (0xFFFFF3FF, 0xD50331BF, 'dmb ld'),
    (0xFFFFF3FF, 0xD50332BF, 'dmb st'),
    (0xFFFFF0FF, 0xD50330BF, 'dmb'),
    (0xFFFFF0FF, 0xD50330DF, 'isb'),
    (0xFFFFFFFF, 0xD50330FF, 'sb'),
    (0xFFF8F01F, 0xD500401F, 'pstate'),
    (0xFFFFFFE0, 0xD50B7420, 'dc zva'),
    (0xFFD80000, 0xD5080000, 'sys (cache)'),
    *_sysreg_rows(),
    (0xFFF00000, 0xD5300000, 'mrs other'),
    (0xFFF00000, 0xD5100000, 'msr other'),
    # loads and stores
    (0x3FA00000, 0x08A00000, 'cas'),
    (0xBFA00000, 0x08200000, 'casp'),
    (0xBFA00000, 0x88200000, 'exclusive pair'),
    (0x3FE00000, 0x08C00000, 'ldar'),
    (0x3FE00000, 0x08800000, 'stlr'),
    (0x3FE00000, 0x08400000, 'exclusive load'),
    (0x3FE00000, 0x08000000, 'exclusive store'),
    (0x3F200C00, 0x19000000, 'ldapur/stlur (rcpc2)'),
    (0xFF200000, 0xD9200000, 'mte tag'),
    (0xFE400000, 0x68000000, 'mte stgp'),
    (0x3F000000, 0x1C000000, 'simd ld literal'),
    (0x3F000000, 0x18000000, 'ld literal'),
    (0x3E000000, 0x2C000000, 'simd ld/st pair'),
    (0x3E000000, 0x28000000, 'ld/st pair'),
    (0x3FFFFC00, 0x38BFC000, 'ldapr'),
    (0x3F20FC00, 0x38208000, 'swp'),
    (0x3F208C00, 0x38208000, 'unallocated'),
    (0x3F208C00, 0x38200000, 'lse atomic'),
    (0xFF200400, 0xF8200400, 'pac load (ldraa/ldrab)'),
    (0x3E000000, 0x3C000000, 'simd ld/st'),
    (0x3E000000, 0x38000000, 'ld/st'),
    (0xBE000000, 0x0C000000, 'simd ld/st structure'),
    # data processing, register
    (0x1F000000, 0x0A000000, 'logical shifted'),
    (0x1F000000, 0x0B000000, 'add/sub register'),
    (0x1F000000, 0x1B000000, 'multiply'),
    (0x1FE0FC00, 0x1A000000, 'adc/sbc'),
    (0x1FE00000, 0x1A000000, 'flag manipulation (rmif/setf/cfinv)'),
    (0x1FE00000, 0x1A400000, 'conditional compare'),
    (0x1FE00000, 0x1A800000, 'conditional select'),
    (0x5FFF0000, 0x5AC10000, 'pac data'),
    (0x5FE00000, 0x5AC00000, 'data 1-source'),
    (0x5FE0E000, 0x1AC04000, 'crc32'),
    (0x5FE0FC00, 0x1AC03000, 'pacga'),
    (0x5FE00000, 0x1AC00000, 'data 2-source'),
    # FP and AdvSIMD
    (0xFFFE0C00, 0x4E280800, 'crypto aes'),
    (0xFFE08C00, 0x5E000000, 'crypto sha'),
    (0xFFFE0C00, 0x5E280800, 'crypto sha'),
    (0xFF000000, 0xCE000000, 'crypto (sha512/sha3/sm)'),
    (0x5F000000, 0x1E000000, 'fp scalar'),
    (0xDE000000, 0x5E000000, 'advsimd scalar'),
    (0x0E000000, 0x0E000000, 'advsimd vector'),
]


def classify(w: int) -> str:
    """Class name of the instruction word w: the first row of ROWS it matches, else 'unallocated'."""
    for mask, value, name in ROWS:
        if w & mask == value:
            return name
    return 'unallocated'


def main(argv: list[str] | None = None) -> int:
    args = sys.argv[1:] if argv is None else argv
    if not args:
        print(__doc__.split('\n\n')[-1], file=sys.stderr)
        return 2
    for a in args:
        print(f'{int(a, 16):08x} {classify(int(a, 16))}')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
