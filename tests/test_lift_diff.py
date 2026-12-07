"""Differential tests of the lifted C against Unicorn (tools/cpu/lift_diff.py), one run per instruction class: the
ARMv8.1-8.5 classes the game uses (LSE atomics, CAS/CASP, SWP, LDAPR, LDAPUR/STLUR, pointer authentication, MTE),
the v8.0 ordered and exclusive forms, barriers, flags, FP/SIMD and integer data processing; FP/SIMD also on the
noavx2 CPU variant (x86-64-v2, software fma).

Needs a clang (tools/cpu/toolchain.py: MTF_CLANG, PATH or build/toolchain/) and Unicorn (the dev group of
pyproject.toml); each test is skipped with the reason when one is missing. The gate (tools/gate.py, lifter stage)
requires both, so a skip here cannot pass the gate unnoticed.
"""

import contextlib
import io
import unittest

from _load import load

lift_diff = load("tools/cpu/lift_diff.py", "lift_diff")
toolchain = load("tools/cpu/toolchain.py", "toolchain")

try:
    import unicorn  # noqa: F401
    HAVE_UNICORN = True
except ImportError:
    HAVE_UNICORN = False

CASES = 25   # per class; tools/cpu/lift_diff.py runs more on its own


@unittest.skipUnless(toolchain.find_clang(), toolchain.NO_CLANG)
@unittest.skipUnless(HAVE_UNICORN, "Unicorn is missing: uv sync --group dev")
class LiftDiffTests(unittest.TestCase):
    def run_classes(self, classes, seed=7, variant='avx2'):
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            code = lift_diff.main(['--n', str(CASES), '--seed', str(seed), '--classes', classes, '--variant', variant])
        return code, out.getvalue()

    def test_armv8_1_to_8_5_classes(self):
        for cls in ('lse', 'cas', 'casp', 'ldapr', 'rcpc2', 'pac', 'mte'):
            with self.subTest(cls=cls):
                code, out = self.run_classes(cls)
                self.assertEqual(code, 0, out)
                self.assertIn(f'{CASES} of {CASES} agree', out)

    def test_ordered_exclusive_and_barriers(self):
        code, out = self.run_classes('ordered,exclusive,exclusive-pair,barrier')
        self.assertEqual(code, 0, out)

    def test_flags_simd_and_integer(self):
        code, out = self.run_classes('flags,simd,simd-mem,int')
        self.assertEqual(code, 0, out)

    def test_fp_on_the_noavx2_variant(self):
        # x86-64-v2 has no FMA: clang calls fma/fmaf, runtime/cpu/fma.c answers, and every result must still be the
        # reference's to the bit (FMADD/FMSUB, FMLA/FMLS, FRECPS/FRSQRTS are in the class)
        code, out = self.run_classes('simd,flags', seed=11, variant='noavx2')
        self.assertEqual(code, 0, out)
        self.assertIn('(noavx2;', out)

    def test_a_wrong_result_is_caught(self):
        # The harness must see a difference: flip bit 0 of every 64-bit constant in the C of one class.
        import re

        import gen
        original = gen.Emitter.function

        def broken(self, entry, end):
            lines, refs = original(self, entry, end)
            return [re.sub(r'0x([0-9a-f]+)ull', lambda m: hex(int(m.group(1), 16) ^ 1) + 'ull', ln)
                    for ln in lines], refs

        gen.Emitter.function = broken
        try:
            code, out = self.run_classes('rcpc2')
        finally:
            gen.Emitter.function = original
        self.assertEqual(code, 1, out)
        self.assertIn('MISMATCH', out)


if __name__ == '__main__':
    unittest.main()
