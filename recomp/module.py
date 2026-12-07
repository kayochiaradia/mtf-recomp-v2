"""One loaded module (NSO or NRO) as the generator and its analyses see it: image at a guest base, .text as words,
function seeds, and bounded-cache instruction lifting.

Why: recomp/gen.py, recomp/jumptables.py and the tools in tools/cpu/ all need the same view of a module; the NRO that
`main` unpacks at run time (a later phase captures it as a file) is lifted exactly like the ExeFS NSOs, so nothing
here depends on the container.

Adapted from mkw-recomp recomp/module.py @ 6de36c19aea8e8818a0b20ae403e7e72a40a162a (MIT, Copyright (c) 2026 Adrià;
recomp/LICENSE.mkw-recomp), whose seeds and .eh_frame_hdr reader come from LAS Recomp tools/analyze.py and
tools/gen.py @ da35b83 (MIT, Copyright (c) 2026 Peiikai). Changes: the executable is an NSO or an NRO
(recomp/executable.py load, attribute `exe` where mkw-recomp had `nso`); the seeds
keep their sources (seed_sources), and DT_INIT and DT_FINI are seeds
(the Switch 2 NSOs start with the word 0x1 at offset 0, not a branch to the entry, so the module's own start is only
known from these and the exports); no image patches (no code mods in this project).
"""

from __future__ import annotations

import struct
from collections import OrderedDict
from pathlib import Path

import numpy as np
from executable import load
from lifter import Insn, Lifter, Unsupported, hx
from nso import R_AARCH64_JUMP_SLOT, R_AARCH64_RELATIVE

LIFT_CACHE = 1 << 16  # lifted instructions kept per module; analyses revisit nearby addresses only


def _read_encoded(img, off, enc, pc_base):
    """One DWARF-encoded pointer of .eh_frame_hdr: (value, size in bytes)."""
    fmt, app = enc & 0x0F, enc & 0x70
    if fmt == 0x0B:  # sdata4
        v, size = struct.unpack_from('<i', img, off)[0], 4
    elif fmt == 0x03:  # udata4
        v, size = struct.unpack_from('<I', img, off)[0], 4
    elif fmt in (0x0C, 0x04):  # sdata8, udata8
        v, size = struct.unpack_from('<q' if fmt == 0x0C else '<Q', img, off)[0], 8
    else:
        raise ValueError(f'unsupported pointer encoding {enc:#x}')
    if app == 0x10:  # pcrel
        v += off
    elif app == 0x30:  # datarel
        v += pc_base
    return v, size


class Module:
    def __init__(self, name, source, base):
        """name: the module's name in the layout (recomp/layout.py); source: its NSO or NRO file, or an Executable
        already in memory (tools/cpu/lift_diff.py builds one from test words); base: its guest base."""
        self.name = name
        if isinstance(source, (str, Path)):
            self.path, self.exe = Path(source), load(Path(source))
        else:
            self.path, self.exe = None, source
        self.kind = self.exe.kind
        self.base = base
        n = self.exe
        self.image = bytes(n.image)
        # the code starts after the container's header inside .text (an NRO's 0x80 bytes; none for an NSO)
        # doc: docs/dev/reference/layout.md#module-kinds
        head = getattr(n, 'header_size', 0)
        self.lo = base + n.text[0] + head
        self.hi = base + n.text[0] + n.text[1]
        self.words = np.frombuffer(self.image, dtype='<u4', count=(n.text[1] - head) // 4, offset=n.text[0] + head)
        self.lifter = Lifter(base)
        self._cache = OrderedDict()

    # ---- memory

    def in_text(self, a):
        return self.lo <= a < self.hi and a % 4 == 0

    def in_image(self, a, n=1):
        return self.base <= a and a + n <= self.base + len(self.image)

    def word(self, a):
        return int(self.words[(a - self.lo) >> 2])

    def read(self, a, n, signed=False):
        """Little-endian integer of n bytes at guest address a (unrelocated image)."""
        o = a - self.base
        return int.from_bytes(self.image[o:o + n], 'little', signed=signed)

    # ---- lifting

    def lift(self, a):
        """Lifted instruction at a; Unsupported becomes an rt_udf trap that names the reason."""
        ins = self._cache.get(a)
        if ins is not None:
            self._cache.move_to_end(a)
            return ins
        try:
            ins = self.lifter.lift(self.word(a), a)
        except Unsupported as e:
            ins = Insn('trap', f'rt_udf(c, {hx(a)}); /* {e} */')
        self._cache[a] = ins
        if len(self._cache) > LIFT_CACHE:
            self._cache.popitem(last=False)
        return ins

    # ---- function seeds

    def eh_frame_functions(self):
        """Function starts from .eh_frame_hdr's binary search table (absolute addresses)."""
        img, hdr = self.image, self.exe.eh_start
        if not hdr or hdr + 4 > len(img) or img[hdr] != 1:   # version 1 is the only one defined
            return []
        _, ptr_enc, cnt_enc, tbl_enc = img[hdr:hdr + 4]
        if cnt_enc == 0xFF or tbl_enc == 0xFF:   # DW_EH_PE_omit: no search table
            return []
        off = hdr + 4
        _, sz = _read_encoded(img, off, ptr_enc, hdr)
        off += sz
        count, sz = _read_encoded(img, off, cnt_enc, hdr)
        off += sz
        starts = []
        for _ in range(count):
            loc, sz = _read_encoded(img, off, tbl_enc, hdr)
            off += sz
            _, sz = _read_encoded(img, off, tbl_enc, hdr)
            off += sz
            starts.append(self.base + loc)
        return starts

    # doc: docs/dev/reference/lifter.md#function-discovery
    def seed_sources(self):
        """{address: [where it comes from]} of the known function starts inside .text: .eh_frame_hdr, exported FUNC
        symbols, R_AARCH64_RELATIVE targets, DT_INIT and DT_FINI, and the lazy-binding entry (PLT0) that every
        R_AARCH64_JUMP_SLOT word holds before binding (tools/cpu/lift_coverage.py shows the sources as evidence)."""
        out = {}

        def add(a, why):
            if self.in_text(a):
                out.setdefault(a, []).append(why)

        for a in self.eh_frame_functions():
            add(a, '.eh_frame_hdr')
        for name, info, shndx, value, _ in self.exe.syms:
            if shndx and (info & 0xF) == 2:
                add(self.base + value, f'exported {name}')
        for off, typ, _, addend in self.exe.relocs:
            if typ == R_AARCH64_RELATIVE:
                add(self.base + addend, f'relocation at {self.name}+{off:#x}')
        # A lazily bound module (nn::ro::LoadModule without BindFlag_Now) leaves each jump slot at its file value plus
        # the base: PLT0, which pushes x16/x30 and jumps to the resolver through GOT[2]. Only data points there.
        lazy = {int.from_bytes(self.image[off:off + 8], 'little') for off, typ, _, _ in self.exe.relocs
                if typ == R_AARCH64_JUMP_SLOT and off + 8 <= len(self.image)}
        for off in sorted(lazy):
            add(self.base + off, 'lazy-binding entry (PLT0)')
        for off, why in ((self.exe.init, 'DT_INIT'), (self.exe.fini, 'DT_FINI')):
            if off:
                add(self.base + off, why)
        return out

    def seeds(self):
        """Known function starts (absolute, sorted): the keys of seed_sources()."""
        return sorted(self.seed_sources())
