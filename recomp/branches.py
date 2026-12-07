"""Direct branches of AArch64 code: their targets, over a whole .text at once (numpy) or for one word.

Why: function discovery (recomp/gen.py), the patch checks (recomp/patches.py), coverage reachability
(tools/cpu/lift_coverage.py) and the spin-wait finder (tools/cpu/spin_waits.py) all need the same decoding of B, BL,
B.cond, CBZ/CBNZ and TBZ/TBNZ; one copy here keeps them agreeing. The vectorised decoder is mkw-recomp's
recomp/gen.py discover() (@ 6de36c19aea8e8818a0b20ae403e7e72a40a162a, MIT, recomp/LICENSE.mkw-recomp) taken out of
that function; the B.cond mask now requires bit 24 = 0 like recomp/lifter.py (mkw-recomp accepted 1, which its lifter
also lifted; here such a word is unallocated and traps).
"""

from __future__ import annotations

import numpy as np

# (mask, value, immediate bits at bit 5 or 0) of the conditional forms: B.cond, CBZ/CBNZ, TBZ/TBNZ.
CONDITIONAL = ((0xFF000010, 0x54000000, 19), (0x7E000000, 0x34000000, 19), (0x7E000000, 0x36000000, 14))


def sext(v, n):
    """Sign-extend the n-bit fields of the integer array v (returned as int64)."""
    v = np.asarray(v).astype(np.int64)
    return np.where(v & (1 << (n - 1)), v - (1 << n), v)


def direct(words):
    """(sources, targets, is_call) as word indices into words, for every B, BL, B.cond, CBZ/CBNZ and TBZ/TBNZ whose
    target lies inside words; is_call marks BL."""
    w = np.asarray(words)
    n = len(w)
    b = np.flatnonzero((w & 0x7C000000) == 0x14000000).astype(np.int64)
    src, tgt, call = [b], [b + sext(w[b] & 0x03FFFFFF, 26)], [(w[b] >> 31).astype(bool)]
    for mask, val, nb in CONDITIONAL:
        s = np.flatnonzero((w & mask) == val).astype(np.int64)
        src.append(s)
        tgt.append(s + sext((w[s] >> 5) & ((1 << nb) - 1), nb))
        call.append(np.zeros(len(s), dtype=bool))
    src, tgt, call = np.concatenate(src), np.concatenate(tgt), np.concatenate(call)
    ok = (tgt >= 0) & (tgt < n)
    return src[ok], tgt[ok], call[ok]


def target_array(words):
    """Per word: the index of its direct branch target inside words, or -1 (not a direct branch, or outside)."""
    src, tgt, _ = direct(words)
    out = np.full(len(words), -1, dtype=np.int64)
    out[src] = tgt
    return out


def target(w, a):
    """Target address of the direct branch w at address a (b, bl, b.cond, cbz / cbnz, tbz / tbnz), or None."""
    if w & 0x7C000000 == 0x14000000:
        return a + ((((w & 0x3FFFFFF) ^ 0x2000000) - 0x2000000) << 2)
    for mask, val, nb in CONDITIONAL:
        if w & mask == val:
            half = 1 << (nb - 1)
            return a + (((((w >> 5) & ((1 << nb) - 1)) ^ half) - half) << 2)
    return None
