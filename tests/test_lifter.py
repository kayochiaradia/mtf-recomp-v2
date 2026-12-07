"""Tests for recomp/lifter.py on synthetic instruction words: the C11 memory order of every atomic and barrier form,
pointer authentication as the identity, MTE without tag checks, system registers, and the encodings it must refuse.

The memory order cannot be seen in a one-thread differential run (tests/test_lift_diff.py: the result of a relaxed
and a sequentially consistent CAS are the same there), so it is checked in the C the lifter writes, against the
mapping docs/dev/reference/lifter.md#memory-order gives.
"""

import unittest

import _fake  # noqa: F401  (puts recomp/ on the path)
from lifter import Lifter, Unsupported

PC = 0x7000000100


def lift(w):
    return Lifter(0x7000000000).lift(w, PC)


def orders(code):
    """The __ATOMIC_* orders named in code, in order."""
    import re
    return re.findall(r'__ATOMIC_(\w+)', code)


class MemoryOrderTests(unittest.TestCase):
    def test_load_acquire_store_release_and_rcpc(self):
        self.assertIn('lda32(', lift(0x88DFFC20).code)        # LDAR: RCsc acquire, seq_cst in cpu.h
        self.assertIn('ldapr32(', lift(0xB8BFC020).code)      # LDAPR: RCpc, acquire
        self.assertIn('stl32(', lift(0x889FFC20).code)        # STLR
        self.assertIn('ldapr32(', lift(0x995FC020).code)      # LDAPUR (RCpc2)
        self.assertIn('stl64(', lift(0xD9008020).code)        # STLUR
        self.assertIn('ldapr8(', lift(0x19800020).code)       # LDAPURSB: sign-extended
        self.assertIn('(int8_t)', lift(0x19800020).code)

    def test_exclusives_by_o0(self):
        self.assertIn('ldx32(', lift(0x885F7C20).code)        # LDXR
        self.assertIn('ldax32(', lift(0x885FFC20).code)       # LDAXR
        self.assertIn('stx32(', lift(0x88027C20).code)        # STXR
        self.assertIn('stlx32(', lift(0x8802FC20).code)       # STLXR
        self.assertIn('ldxp128(c, c->x[1], 0)', lift(0xC87F0820).code)    # LDXP: no acquire
        self.assertIn('ldxp128(c, c->x[1], 1)', lift(0xC87F8820).code)    # LDAXP
        self.assertIn(', 1);', lift(0xC8238820).code)                     # STLXP: release

    def test_cas_success_and_failure_orders(self):
        self.assertEqual(orders(lift(0x88A27C20).code), ['RELAXED', 'RELAXED'])    # CAS
        self.assertEqual(orders(lift(0x88E27C20).code), ['SEQ_CST', 'SEQ_CST'])    # CASA
        self.assertEqual(orders(lift(0x88A2FC20).code), ['SEQ_CST', 'RELAXED'])    # CASL: no acquire on failure
        self.assertEqual(orders(lift(0x88E2FC20).code), ['SEQ_CST', 'SEQ_CST'])    # CASAL

    def test_lse_and_swp_orders(self):
        for w, want in ((0xB8220020, 'RELAXED'), (0xB8A20020, 'SEQ_CST'), (0xB8620020, 'SEQ_CST'),
                        (0xB8E20020, 'SEQ_CST'), (0xB822003F, 'RELAXED'), (0xB8228020, 'RELAXED'),
                        (0xB8E28020, 'SEQ_CST')):
            self.assertEqual(orders(lift(w).code), [want], f'{w:08x}')
        self.assertIn('atomic_smax32(', lift(0xB8224020).code)                     # LDSMAX: signed CAS loop
        self.assertIn('atomic_umin32(', lift(0xB8227020).code)

    def test_barriers(self):
        self.assertEqual(orders(lift(0xD50339BF).code), ['ACQUIRE'])    # DMB ISHLD
        self.assertEqual(orders(lift(0xD5033ABF).code), ['RELEASE'])    # DMB ISHST
        for w in (0xD5033BBF, 0xD5033F9F, 0xD5033FDF):                  # DMB ISH, DSB SY, ISB
            self.assertEqual(orders(lift(w).code), ['SEQ_CST'], f'{w:08x}')
        self.assertIn('excl_addr = ~0ull', lift(0xD503305F).code)       # CLREX drops the monitor


class PacTests(unittest.TestCase):
    def test_authenticated_branches_keep_their_kind(self):
        self.assertEqual(lift(0xD65F0FFF).kind, 'ret')     # RETAB
        self.assertEqual(lift(0xD65F0BFF).kind, 'ret')     # RETAA
        for w, kind in ((0xD71F0801, 'br'), (0xD73F0801, 'blr'), (0xD61F081F, 'br'), (0xD63F081F, 'blr')):
            ins = lift(w)
            self.assertEqual((ins.kind, ins.target), (kind, 'c->x[0]'), f'{w:08x}')

    def test_sign_and_authenticate_change_nothing(self):
        for w in (0xD503233F, 0xD50323FF, 0xDAC10020, 0xDAC11820, 0xDAC143E0, 0xD50320FF):
            ins = lift(w)
            self.assertEqual(ins.kind, 'op')
            self.assertNotIn('c->x[', ins.code, f'{w:08x} writes a register')

    def test_ldraa_is_a_load_with_a_scaled_10_bit_offset(self):
        self.assertIn('c->x[1] + 0x8ull', lift(0xF8201420).code)          # LDRAA x0, [x1, #8]
        code = lift(0xF8FFFC20).code                                      # LDRAB x0, [x1, #-8]!
        self.assertIn('0xfffffffffffffff8ull', code)
        self.assertIn('c->x[1] = ea', code)


class MteTests(unittest.TestCase):
    def test_tag_stores_change_no_data(self):
        self.assertNotIn('ea', lift(0xD9200820).code)                     # STG [x1]: nothing
        self.assertIn('c->x[1] = ea', lift(0xD9200420).code)              # STG post-index: the writeback only
        self.assertNotIn('memset', lift(0xD9200420).code)
        self.assertIn('memset((void *)(uintptr_t)(ea & ~15ull), 0, 16)', lift(0xD9600820).code)   # STZG
        self.assertIn(', 0, 32)', lift(0xD9E00820).code)                  # STZ2G

    def test_ldg_reads_tag_zero(self):
        self.assertIn('& ~(0xfull << 56)', lift(0xD9601020).code)


class SystemRegisterTests(unittest.TestCase):
    def test_reads(self):
        self.assertIn('RT_TICK_HZ', lift(0xD53BE000).code)       # CNTFRQ_EL0
        self.assertIn('rt_ticks()', lift(0xD53BE040).code)      # CNTVCT_EL0
        self.assertIn('0x8444c004', lift(0xD53B0020).code)      # CTR_EL0
        self.assertIn('(4ull)', lift(0xD53B00E0).code)          # DCZID_EL0: 64-byte DC ZVA
        self.assertIn('c->tpidrro', lift(0xD53BD060).code)

    def test_writes_and_cache_maintenance(self):
        self.assertIn('rt_fpcr_sync(c)', lift(0xD51B4400).code)                 # MSR FPCR
        self.assertIn('0xf0000000', lift(0xD51B4200).code)                      # MSR NZCV
        self.assertIn('& ~63ull), 0, 64)', lift(0xD50B7420).code)               # DC ZVA
        self.assertEqual(lift(0xD50B7E20).code, '/* cache maintenance */')     # DC CIVAC


class StrictDecodeTests(unittest.TestCase):
    def test_reserved_fields_are_refused(self):
        for w, why in ((0xB8A0C020, 'LDAPR with Rs != 31'), (0x7A400810, 'CCMP with o3 = 1'),
                       (0xBA000400, 'RMIF (FlagM, not lifted: absent from main and sdk)')):
            with self.assertRaises(Unsupported, msg=why):
                lift(w)

    def test_traps(self):
        self.assertTrue(lift(0x00008002).code.startswith('rt_udf(c, '))
        self.assertTrue(lift(0).code.startswith('rt_udf(c, '))
        self.assertTrue(lift(0xD4200000).code.startswith('rt_brk(c, '))
        self.assertTrue(lift(0xD4000021).code.startswith('rt_svc(c, 1, '))

    def test_only_the_portable_simd_lowering(self):
        with self.assertRaises(ValueError):
            Lifter(0x7000000000, simd='asm')


if __name__ == '__main__':
    unittest.main()
