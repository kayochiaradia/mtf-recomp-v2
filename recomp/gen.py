"""Generate C for the game's modules: function discovery, then parallel emission into chunked C files.

Why: the lifter (recomp/lifter.py) turns one instruction into C; this turns whole modules into compilable C, one
`void f_<addr>(Cpu *c)` per guest function, with jump tables resolved, flags and the most used registers in locals,
and the tables rt_dispatch needs for indirect branches.

Usage:
  uv run python recomp/gen.py --exefs build/game/1.1.1/exefs [--out build/generated/1.1.1] [--jobs N]
        [--modules main,sdk] [--limit N] [--chunk-fns N] [--chunk-bytes B] [--big-fn B] [--patches FILE]
      every ExeFS module (or --modules), with the layout of the ExeFS and the reserved NRO slot (recomp/layout.py)
  uv run python recomp/gen.py --module FILE [--name NAME] [--base ADDR] [--out DIR] [--jobs N] ...
      one module alone (an NSO or the captured NRO) into <out>/<name>/, nothing else rewritten: its base is the one
      <out>/layout.json gives NAME (the NRO's slot), or --base when the layout has no such name

--out defaults to build/generated/<version> (recomp/versions.py, from --exefs or the folder of --module); --patches
to build/patches/<version>.txt when that file exists (tools/cpu/spin_waits.py --write makes it).

Output, under --out:
  layout.h, layout.json        module bases and the NRO slot (written by --exefs runs only)
  <mod>/<mod>_NNNN.c           one `void f_<addr>(Cpu *c)` per guest function, about --chunk-bytes of C per file
  <mod>/<mod>_table.c          sorted <mod>_fn_addrs[] / <mod>_fn_ptrs[] / <mod>_fn_count for rt_dispatch
  <mod>/manifest.json          kind, base, chunk list, function count, statistics and timings
  patches.h                    patch sets for the runtime (recomp/patches.py)
Every file starts with GENERATED_MARKER, which tools/git/check_content.py refuses.

Function discovery runs in this process, vectorised over the module's .text words. Function starts are the module
seeds (.eh_frame_hdr, exported FUNC symbols, RELATIVE relocation targets, DT_INIT / DT_FINI), every BL target, and
code addresses materialised by ADR or ADRP+ADD (except an ADR that anchors a jump table: one with a `br` in the next
16 instructions, or one an ADD register form uses as its base right after). A function is [start, next start). A
direct branch whose target lies outside its function makes the target a new start, until no new start appears.

Emission runs in worker processes, one chunk per task. Each worker loads the modules itself, lifts one function at a
time and resolves its jump tables (recomp/jumptables.py), so memory per worker does not grow with the module. Chunks
are sized from a per-instruction estimate of the C they produce, so their names and contents only depend on the
input; a chunk whose text did not change is not rewritten and keeps its mtime.

Adapted from mkw-recomp recomp/gen.py @ 6de36c19aea8e8818a0b20ae403e7e72a40a162a (MIT, Copyright (c) 2026 Adrià;
recomp/LICENSE.mkw-recomp), itself adapted from LAS Recomp tools/gen.py @ da35b83 (MIT, Copyright (c) 2026 Peiikai).
Changes: modules of either kind and the single-module mode (--module, recomp/layout.py place()); the marker
MTF_RECOMP_...; the patch table holds sets, sites and spins only (no spans, mods or image patches: no code mods
here); every module's manifest names its kind, build id and the instructions that lift to a trap; the inline-asm
check is gone with the asm lifter.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import multiprocessing as mp
import os
import re
import sys
import time
from collections import Counter
from concurrent.futures import ProcessPoolExecutor, as_completed
from concurrent.futures.process import BrokenProcessPool
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'recomp'))

import branches  # noqa: E402
import flags  # noqa: E402
import jumptables  # noqa: E402
import layout as layout_mod  # noqa: E402
import nso  # noqa: E402
import patches  # noqa: E402
import regs  # noqa: E402
from layout import GENERATED_MARKER, LayoutError  # noqa: E402
from lifter import hx  # noqa: E402
from module import Module  # noqa: E402
from versions import (  # noqa: E402
    DRAW_SKIP_SITES,
    FRAME_LIMITERS,
    SCENE_SCALE_GATES,
    STEP_SCALE_SITES,
    STEP_TICK_BYPASSES,
    STEP_TICK_SITES,
    VersionError,
    detect,
    marked_loops,
)


def frame_link_sites(mod, entry, end, insns, successors, loops=None):
    """Locate the marked loop (recomp/versions.py MARKED_LOOPS) of the function entry..end: its head, the branch that
    decides whether a picture is drawn and which edge draws. None when no marked loop lies in this function.
    Resolve the draw edge from reachability before the next pass, including a compiler-inverted branch.
    doc: docs/dev/reference/frame-pipeline.md#frame-link
    """
    if loops is None:
        loops = marked_loops(getattr(mod.exe, 'build_id', ''))
    found = [m for m in loops if entry <= mod.base + m.counted_pass < mod.base + m.draw_update < end]
    if not found:
        return None
    count = (mod.base + found[0].counted_pass - entry) // 4
    present = (mod.base + found[0].draw_update - entry) // 4
    edges = successors()
    candidates = {j for targets in edges[present:] for j in targets if j <= count}

    def dominates_counter(head):
        # A jump to an earlier block can be a join. A loop header dominates the counted pass.
        visited, pending = {head}, [0]
        while pending:
            i = pending.pop()
            if i in visited:
                continue
            if i in (count, present):
                return False
            visited.add(i)
            pending.extend(edges[i])
        return True

    heads = [candidate for candidate in candidates if dominates_counter(candidate)]
    if candidates and not heads:
        return None
    head = max(heads, default=0)
    before_present = {present}
    reverse = [[] for _ in edges]
    for i, targets in enumerate(edges):
        for j in targets:
            if j != head:
                reverse[j].append(i)
    todo = [present]
    while todo:
        for pred in reverse[todo.pop()]:
            if pred not in before_present:
                before_present.add(pred)
                todo.append(pred)
    # The counter and draw-byte decision are adjacent in this build. A path reaching only the next pass is a skip.
    for i in range(count, min(count + 16, present)):
        if insns[i].kind == 'bcond' and len(edges[i]) == 2:
            taken, fall = (j in before_present for j in edges[i])
            if taken != fall:
                return head, i, taken
    return None


TERMINATORS = ('b', 'br', 'ret', 'trap')
MUSTTAIL = '__attribute__((musttail)) return'

# Estimated bytes of C per instruction, by class, for chunking (estimate_sizes()). mkw-recomp's least squares over
# MK8DX's main, subsdk0 and sdk; only the chunk sizes depend on them, never the C.
EST_INT = 62
EST_SIMD = 75
EST_SIMD_LDST = 48
EST_FN = 38          # per function: signature, FN_ENTER, closing brace
EST_BR_LABELS = 10   # per instruction of a function with a `br`: switch cases, or labels if it falls back


def fname(a):
    return f'f_{a:x}'


def header(what):
    return f'// {GENERATED_MARKER}: {what}, generated by recomp/gen.py from game code. Do not edit or commit.\n'


# ------------------------------------------------------------------------------------------------ discovery

# doc: docs/dev/reference/lifter.md#function-discovery
def discover(mod):
    """Function starts of mod as a sorted int64 array of word indices into mod.words, plus discovery statistics."""
    w = mod.words
    n = len(w)

    def idx(mask):
        return np.flatnonzero(mask).astype(np.int64)

    seeds = (np.asarray(mod.seeds(), dtype=np.int64) - mod.lo) >> 2

    # BL targets are function starts; the other direct branches' targets join the fixpoint below.
    src, tgt, is_bl = branches.direct(w)
    bl_tgt = tgt[is_bl]
    br_src, br_tgt = src[~is_bl], tgt[~is_bl]

    # ADR: pc + imm21. ADRP: page + (imm21 << 12), then ADD (imm, 64-bit, unshifted) of the same register within
    # 8 instructions. Targets must be aligned and in .text.
    def imm21(s):
        v = w[s]
        return branches.sext(((v >> 5) & 0x7FFFF) << 2 | ((v >> 29) & 3), 21)

    pc0 = np.int64(mod.lo)
    adr = idx((w & 0x9F000000) == 0x10000000)
    # Clang's jump tables add a table entry to an ADR anchor, the first case block, then `br`. That anchor is not a
    # function (it would split the switch): an ADR with a `br` in the next 16 instructions is not a seed, nor is one
    # whose register is the base of an ADD (shifted or extended register) in the next 4 instructions
    # (`adr xA, L; ldrb wO, [..]; add xA, xA, wO, lsl #2`), however far the scheduler moved the `br`.
    br = idx((w & 0xFFFFFC1F) == 0xD61F0000)
    nxt = np.searchsorted(br, adr)
    has_br = nxt < len(br)
    near = np.zeros(len(adr), dtype=bool)
    near[has_br] = br[nxt[has_br]] - adr[has_br] <= 16
    rd = w[adr] & 31
    for k in range(1, 5):
        x = w[np.minimum(adr + k, n - 1)]
        near |= (((x & 0xFF200000) == 0x8B000000) | ((x & 0xFFE00000) == 0x8B200000)) & (((x >> 5) & 31) == rd)
    adr = adr[~near]
    adr_bytes = pc0 + adr * 4 + imm21(adr)
    is_adrp = (w & 0x9F000000) == 0x90000000
    add = idx((w & 0xFFC00000) == 0x91000000)
    rn = ((w[add] >> 5) & 31).astype(np.int64)
    found = np.full(len(add), -1, dtype=np.int64)
    # An instruction between the two that writes the register (data processing, or a load) ends the search: in
    # `adrp x12, P; add x12, x10, x11; add x12, x12, #0x10` the last add is not P + 0x10 (mkw-recomp issue #40, a
    # function start inside a switch).
    dp = ((w & 0x1C000000) == 0x10000000) | ((w & 0x0E000000) == 0x0A000000)
    load = ((w & 0x0A000000) == 0x08000000) & ((w >> 22) & 1 == 1)
    writes = (dp | load) & ~is_adrp
    clobbered = np.zeros(len(add), dtype=bool)
    for k in range(1, 9):
        p = add - k
        cand = (found < 0) & (p >= 0) & ~clobbered
        pc = np.where(cand, p, 0)
        same = (w[pc] & 31).astype(np.int64) == rn
        hit_k = cand & is_adrp[pc] & same
        found[hit_k] = p[hit_k]
        clobbered |= cand & ~hit_k & writes[pc] & same
    hit = found >= 0
    p = found[hit]
    page = ((pc0 + p * 4) & ~np.int64(0xFFF)) + (imm21(p) << 12)
    add_bytes = page + ((w[add[hit]] >> 10) & 0xFFF).astype(np.int64)
    mat = np.concatenate([adr_bytes, add_bytes])
    mat = mat[(mat >= mod.lo) & (mat < mod.hi) & (mat % 4 == 0)]
    mat = (mat - pc0) >> 2

    starts = np.unique(np.concatenate([seeds, bl_tgt, mat]))
    stats = {'seeds': int(len(seeds)), 'bl_targets': int(len(np.unique(bl_tgt))),
             'materialised_targets': int(len(np.unique(mat))), 'initial_starts': int(len(starts))}

    rounds = 0
    while True:
        rounds += 1
        f = np.searchsorted(starts, br_src, side='right') - 1
        live = f >= 0
        f = np.where(live, f, 0)
        lo = starts[f]
        hi = np.where(f + 1 < len(starts), starts[np.minimum(f + 1, len(starts) - 1)], n)
        out = live & ((br_tgt < lo) | (br_tgt >= hi))
        new = np.setdiff1d(br_tgt[out], starts, assume_unique=False)
        if not len(new):
            break
        starts = np.union1d(starts, new)
    stats['rounds'] = rounds
    stats['functions'] = int(len(starts))
    return starts, stats


SETJMP_NAMES = frozenset({'setjmp', '_setjmp', '__setjmp', 'sigsetjmp'})


def setjmp_owners(mod, starts):
    """Function starts (absolute) of mod that call setjmp: through a PLT stub of an imported setjmp, or directly an
    exported one. They get a host setjmp point of their own (the runtime's rt_sj_owner, a later phase) so that a guest
    longjmp can come back into them. starts: sorted absolute function starts."""
    n = mod.exe
    names = {mod.base + off: n.syms[sym][0] for off, typ, sym, _ in n.relocs
             if typ in (nso.R_AARCH64_JUMP_SLOT, nso.R_AARCH64_GLOB_DAT) and 0 < sym < len(n.syms)}
    w = mod.words.astype(np.int64)
    pcs = mod.lo + 4 * np.arange(len(w), dtype=np.int64)
    # PLT stub: ADRP x16, P; LDR x17, [x16, #o]; ADD x16, x16, #o; BR x17. Its GOT slot is P + o.
    m = np.flatnonzero(((w[:-3] & 0x9F00001F) == 0x90000010) & ((w[1:-2] & 0xFFC003FF) == 0xF9400211)
                       & ((w[2:-1] & 0xFFC003FF) == 0x91000210) & (w[3:] == 0xD61F0220))
    page = (pcs[m] & ~0xFFF) + (branches.sext(((w[m] >> 5) & 0x7FFFF) << 2 | ((w[m] >> 29) & 3), 21) << 12)
    got = page + (((w[m + 1] >> 10) & 0xFFF) << 3)
    targets = {int(a) for a, g in zip(pcs[m], got, strict=True) if names.get(int(g)) in SETJMP_NAMES}
    targets |= {mod.base + value for name, info, shndx, value, _ in n.syms
                if shndx and (info & 0xF) == 2 and name in SETJMP_NAMES}
    if not targets:
        return set()
    bl = np.flatnonzero((w & 0xFC000000) == 0x94000000)
    tgt = pcs[bl] + 4 * branches.sext(w[bl] & 0x03FFFFFF, 26)
    sites = pcs[bl][np.isin(tgt, np.fromiter(targets, dtype=np.int64))]
    i = np.searchsorted(starts, sites, side='right') - 1
    return {int(starts[k]) for k in i[i >= 0]}


def estimate_sizes(mod, starts):
    """Estimated bytes of C per function (for chunking only; the manifest records the real sizes)."""
    w = mod.words
    cost = np.full(len(w), EST_INT, dtype=np.int64)
    cost[(w & 0x0E000000) == 0x0E000000] = EST_SIMD                    # FP/AdvSIMD data processing
    cost[((w & 0x0A000000) == 0x08000000) & (((w >> 26) & 1) == 1)] = EST_SIMD_LDST  # FP/SIMD load/store
    has_br = np.zeros(len(w), dtype=np.int64)
    has_br[np.flatnonzero((w & 0xFFFFFC1F) == 0xD61F0000)] = 1           # BR Xn
    csum = np.concatenate([[0], np.cumsum(cost)])
    bsum = np.concatenate([[0], np.cumsum(has_br)])
    ends = np.append(starts[1:], len(w))
    size = csum[ends] - csum[starts] + EST_FN
    with_br = (bsum[ends] - bsum[starts]) > 0
    size[with_br] += (ends[with_br] - starts[with_br]) * EST_BR_LABELS
    return size


def partition(est, max_fns, max_bytes, big_fn):
    """Contiguous [i0, i1) function ranges: at most max_fns functions and about max_bytes of C each; a function
    estimated above big_fn gets a file of its own so large functions compile in parallel."""
    chunks, i0, size = [], 0, 0
    for i, s in enumerate(est.tolist()):
        if s > big_fn:
            if i > i0:
                chunks.append((i0, i))
            chunks.append((i, i + 1))
            i0, size = i + 1, 0
            continue
        if i > i0 and (i - i0 >= max_fns or size + s > max_bytes):
            chunks.append((i0, i))
            i0, size = i, 0
        size += s
    if len(est) > i0:
        chunks.append((i0, len(est)))
    return chunks


# ------------------------------------------------------------------------------------------------ emission

class Emitter:
    """C for the functions of one module. starts is the set of every function start of the module."""

    def __init__(self, mod, starts, patched=None, reg_locals=regs.LOCALS, callee_saved=True, spins=None):
        self.mod = mod
        self.starts = starts
        self.patched = dict(patched or {})   # {address: (set index, [replacement words])} (recomp/patches.py)
        self.spins = spins or {}       # {spin wait back-edge: its head} (recomp/patches.py `spin`)
        self.reg_locals = reg_locals   # recomp/regs.py: registers per function in C locals
        self.kept = regs.CALLEE_SAVED if callee_saved else frozenset()   # not reloaded after a call
        self.sj_owners = setjmp_owners(mod, np.fromiter(sorted(starts), dtype=np.int64))
        # Import wrappers are fixed at boot. Mark the lifted reader itself for a session enabled live.
        self.pad_readers = {mod.base + value for name, info, shndx, value, _ in mod.exe.syms
                            if shndx and (info & 15) == 2 and name.startswith('_ZN2nn3hid12GetNpadStateE')}
        self.scale_gate = SCENE_SCALE_GATES.get(getattr(mod.exe, 'build_id', ''))
        # Draw skip (recomp/versions.py DRAW_SKIP_SITES): where a step's choice is made, and the stretch of the
        # frame's end a step without a picture passes by (where it leaves, where it comes back).
        point, bypass = DRAW_SKIP_SITES.get(getattr(mod.exe, 'build_id', ''), (None, None))
        self.skip_point = None if point is None else mod.base + point
        self.skip_bypass = None if bypass is None else (mod.base + bypass[0], mod.base + bypass[1])
        limiter = FRAME_LIMITERS.get(getattr(mod.exe, 'build_id', ''))
        self.limiter = None if limiter is None else mod.base + limiter[0]
        self.limiter_rate = None if limiter is None else mod.base + limiter[1]
        self.step_scale = frozenset(mod.base + s for s in STEP_SCALE_SITES.get(getattr(mod.exe, 'build_id', ''), ()))
        # Step counters of the match (recomp/versions.py STEP_TICK_SITES): an add or sub of an immediate that counts a
        # step; on a step that begins no game step (above 60 steps a second) the same instruction with immediate 0.
        # doc: docs/dev/reference/frame-pipeline.md#step-counters
        for off in STEP_TICK_SITES.get(getattr(mod.exe, 'build_id', ''), ()):
            a = mod.base + off
            w = mod.word(a)
            if w & 0x1F800000 != 0x11000000 or not (w >> 10) & 0xFFF:
                raise patches.PatchError(f'{a:#x}: a step counter must be an add or sub of an immediate ({w:08x})')
            if a in self.patched:
                raise patches.PatchError(f'{a:#x}: a step counter that is also a patched site')
            self.patched[a] = ('tick', [w & ~(0x1FFF << 10)])   # imm12 and its shift cleared: #0
        # The same for a stretch of step-counting code: on a step that begins no game step, from the first instruction
        # straight to the second (recomp/versions.py STEP_TICK_BYPASSES).
        self.tick_bypass = {mod.base + leave: mod.base + rejoin
                            for leave, rejoin in STEP_TICK_BYPASSES.get(getattr(mod.exe, 'build_id', ''), ())}
        self.uses_patches = False
        self.stats = Counter()
        self.unsupported = Counter()
        self.trap_sites = []           # [(address, word, reason)] of every instruction lifted to rt_udf

    def scan(self, insns, entry, end):
        """Labels and jump tables of one function: {pc: sorted targets} for resolved tables, 'all' for an
        unresolved computed br."""
        mod, labels, tables = self.mod, set(), {}
        for i, ins in enumerate(insns):
            k = ins.kind
            if k in ('b', 'bcond'):
                if entry <= ins.target < end:
                    labels.add(ins.target)
            elif k == 'br':
                a = entry + 4 * i
                kind, jt = jumptables.branch_targets(mod, a, entry, end)
                if kind is jumptables.BrKind.CUT_WINDOW:
                    self.stats['cut_windows'] += 1
                if jt:
                    tables[a] = jt
                    labels.update(jt)
                    self.stats['jump_tables'] += 1
                    self.stats['jump_table_targets'] += len(jt)
                elif kind is not jumptables.BrKind.POINTER:
                    tables[a] = 'all'
                    self.stats['all_label_fallbacks'] += 1
                else:
                    self.stats['br_dispatch'] += 1
            elif k == 'trap':
                self.stats['traps'] += 1
                c = ins.code
                if c.startswith('rt_udf'):
                    a = entry + 4 * i
                    msg = c[c.index('/*') + 2:c.rindex('*/')].strip() if '/*' in c else 'undefined encoding'
                    self.trap_sites.append((a, mod.word(a), msg))
                    if '/*' in c:
                        self.stats['unsupported'] += 1
                        self.unsupported[re.sub(r'\b[0-9a-f]{8}\b', '', msg).strip()] += 1
        return labels, tables

    def replacements(self, a):
        """Lifted replacement words of the patched site a."""
        return [self.mod.lifter.lift(w, a) for w in self.patched[a][1]]

    @staticmethod
    def flow(insns, entry, end, tables):
        """Successors of each instruction inside the function [entry, end). Index len(insns) stands for falling
        through into the next function and has none."""
        def idx(t):
            return [(t - entry) // 4] if entry <= t < end else []

        succ = []
        for i, ins in enumerate(insns):
            k = ins.kind
            if k in ('op', 'bl', 'blr'):
                succ.append([i + 1])
            elif k == 'b':
                succ.append(idx(ins.target))
            elif k == 'bcond':
                succ.append(idx(ins.target) + [i + 1])
            elif k == 'br':
                jt = tables.get(entry + 4 * i)
                succ.append([t for x in jt for t in idx(x)] if jt and jt != 'all' else [])
            else:   # ret, trap
                succ.append([])
        succ.append([])
        return succ

    def flag_plan(self, insns, entry, end, tables, succ):
        """recomp/flags.py plan for the function: each instruction's flag use over the flow succ (flow())."""
        n = len(insns)
        calls, effects, exits = set(), [], {n}
        for i, ins in enumerate(insns):
            k, a = ins.kind, entry + 4 * i
            if k in ('bl', 'blr'):
                calls.add(i)
            elif k in ('b', 'bcond') and not entry <= ins.target < end:
                exits.add(i)
            elif k == 'br':
                exits.add(i)   # through rt_dispatch, also a table's default
            if a in self.patched:
                effects.append(self.patched_effect(ins, a))
                if any(r.kind == 'bl' for r in self.replacements(a)):
                    calls.add(i)
            else:
                effects.append(flags.effect(ins.cond if k == 'bcond' else ins.code or ''))
        effects.append((False, None))
        return flags.plan(effects, succ, calls, exits)

    def patched_effect(self, ins, a):
        """Flag effect of a patched site: both alternatives must have the same one, in at most one word each."""
        alts = []
        for words in ([ins], self.replacements(a)):
            fx = [flags.effect(w.code or '') for w in words if w.kind == 'op']
            fx = [e for e in fx if e[0] or e[1]]
            if len(fx) > 1:
                raise patches.PatchError(f'{a:#x}: several flag-using words in one alternative')
            alts.append(fx[0] if fx else (False, None))
        if alts[0][1] != alts[1][1]:
            raise patches.PatchError(f'{a:#x}: the alternatives write different flags ({alts[0][1]}, {alts[1][1]})')
        if (alts[0][1] or alts[0][0] or alts[1][0]) and ins.kind == 'bl':
            raise patches.PatchError(f'{a:#x}: a patched call that uses flags')
        return alts[0][0] or alts[1][0], alts[0][1]

    def function(self, entry, end):
        """(lines of C, referenced function starts) for the guest function [entry, end)."""
        mod, starts = self.mod, self.starts
        insns = [mod.lift(a) for a in range(entry, end, 4)]
        labels, tables = self.scan(insns, entry, end)
        # A step without a picture goes from one instruction of the frame's end straight to a later one (recomp/
        # versions.py DRAW_SKIP_SITES): past the present and the acquire of the next window texture, the call that ends
        # just before the second.
        # doc: docs/dev/reference/frame-pipeline.md#steps-without-a-picture
        skip_leave = skip_rejoin = None
        if self.skip_bypass and entry <= self.skip_bypass[0] < end:
            skip_leave, skip_rejoin = self.skip_bypass
            if (not skip_leave < skip_rejoin < end or insns[(skip_leave - entry) // 4].kind != 'op'
                    or insns[(skip_rejoin - entry) // 4 - 1].kind != 'bl'):
                raise patches.PatchError(f'{skip_leave:#x}: expected the present stretch of the frame\'s end, from a '
                                         f'plain instruction to the one after the call at {skip_rejoin - 4:#x}')
            labels.add(skip_rejoin)
        # Tick bypasses inside this function (recomp/versions.py STEP_TICK_BYPASSES): leave at a plain instruction,
        # come back further on in the same function.
        # doc: docs/dev/reference/frame-pipeline.md#step-counters
        tick_leave = {}
        for leave, rejoin in self.tick_bypass.items():
            if entry <= leave < end:
                if not leave < rejoin < end or insns[(leave - entry) // 4].kind != 'op' or leave in self.patched:
                    raise patches.PatchError(f'{leave:#x}: a tick bypass must leave at a plain instruction and come '
                                             f'back further on in its function ({rejoin:#x})')
                tick_leave[leave] = rejoin
                labels.add(rejoin)
        # Keep the original test and both paths. Only the full-resolution choice may take
        # the existing exit early. Never redirect a different instruction after an update.
        # doc: docs/dev/reference/vi.md#native-render-resolution
        scale_test = None
        if self.scale_gate and entry <= mod.base + self.scale_gate[0] < end:
            scale_test, leave = (mod.base + offset for offset in self.scale_gate)
            check = insns[(scale_test - entry) // 4]
            if (check.kind != 'bcond' or check.target != leave or not scale_test < leave < end
                    or insns[(leave - entry) // 4].kind != 'ret'):
                raise patches.PatchError(f'{scale_test:#x}: expected the scene scale test and its early return')
            self.stats['scene_scale_gates'] += 1
        trace = frame_link_sites(mod, entry, end, insns, lambda: self.flow(insns, entry, end, tables))
        if trace:
            self.stats['frame_link_loops'] += 1
        refs = set()
        # A setjmp caller is re-entered at the setjmp's return address after a guest longjmp, so it is built like a
        # function with an unresolved computed br: every instruction a label.
        sj_owner = entry in self.sj_owners
        all_labels = 'all' in tables.values() or sj_owner
        if sj_owner:
            self.stats['setjmp_owners'] += 1
        if all_labels:
            labels = set(range(entry, end, 4))
        # An unresolved computed br re-enters the function through fb_<entry>, a C function of its own, which local
        # flags would not survive; such functions keep NZCV in c->nzcv. The same holds for registers in locals
        # (recomp/regs.py): fb_<entry> keeps them in the Cpu too.
        local = not all_labels
        spill, reload, reload_call = (regs.SPILL, regs.RELOAD, regs.RELOAD_CALL) if local else ('', '', '')
        succ = self.flow(insns, entry, end, tables) if local else None
        if local and skip_leave is not None:
            # the flags' and the registers' plans see the edge
            succ[(skip_leave - entry) // 4].append((skip_rejoin - entry) // 4)
        if local:
            for leave, rejoin in tick_leave.items():
                succ[(leave - entry) // 4].append((rejoin - entry) // 4)
        fp = self.flag_plan(insns, entry, end, tables, succ) if local else None
        if fp and fp.used:
            self.stats['local_flag_functions'] += 1
            self.stats['flag_reads_direct'] += sum(1 for k in fp.reader if k and k != 'nz')
            self.stats['flag_reads_packed'] += sum(1 for k in fp.reader if k == 'nz')
            self.stats['flag_entry_functions'] += fp.entry
            self.stats['flag_entry_reads'] += fp.entry_read
            self.stats['flag_reads_after_call'] += fp.after_call
            self.stats['flag_publishing_exits'] += sum(1 for k in fp.exit if k)

        def fx(i, code):
            return fp.rewrite(i, code) if fp and fp.used else code

        def publish(i):
            return fp.publish(i) if fp and fp.used else ''

        def jump(t, i):
            if entry <= t < end:
                return f'goto L_{t:x};'
            if t in starts:
                refs.add(t)
                return f'{publish(i)}{spill}{MUSTTAIL} {fname(t)}(c);'
            self.stats['external_branches'] += 1
            return f'{publish(i)}{spill}c->pc = {hx(t)}; {MUSTTAIL} rt_dispatch(c);'

        if all_labels:
            # An unresolved computed br re-enters the function through fb_<entry>, which switches on c->pc to any
            # instruction. A goto to a shared dispatch block inside the body instead turns every instruction into
            # a loop header, and clang's loop passes then take tens of seconds on one function.
            fb = f'fb_{entry:x}'
            cases = ' '.join(f'case {hx(t)}: goto L_{t:x};' for t in range(entry, end, 4))
            redispatch = f'{MUSTTAIL} {fb}(c);'
            enter = f'rt_sj_owner(c, {fb}, {hx(entry)}, {hx(end)});' if sj_owner else redispatch
            out = [f'static void {fb}(Cpu *c);',
                   f'void {fname(entry)}(Cpu *c) {{', f'    FN_ENTER({hx(entry)});', f'    c->pc = {hx(entry)};',
                   f'    {enter}', '}',
                   f'static void {fb}(Cpu *c) {{', f'    switch (c->pc) {{ {cases} default: break; }}',
                   f'    {MUSTTAIL} rt_dispatch(c);']
        else:
            redispatch = f'{MUSTTAIL} rt_dispatch(c);'
            out = [f'void {fname(entry)}(Cpu *c) {{', f'    FN_ENTER({hx(entry)});']
            if fp.used:
                out.append('    ' + fp.decl())

        def call(t, a):
            if t in starts:
                refs.add(t)
                return f'c->x[30] = {hx(a + 4)}; {spill}{fname(t)}(c);{reload_call}'
            self.stats['external_calls'] += 1
            return f'c->x[30] = {hx(a + 4)}; {spill}c->pc = {hx(t)}; rt_dispatch(c);{reload_call}'

        def op(i, code):
            code = fx(i, code)
            return f'{spill}{code}{reload}' if regs.ESCAPE.search(code) else code

        def patch(i, ins, a):
            """if (switch) { replacement } else { original } for a patched site (recomp/patches.py); a step counter's
            switch is a step that begins no game step (STEP_TICK_SITES)."""
            k, words = self.patched[a]
            if ins.kind not in ('op', 'bl'):
                raise patches.PatchError(f'{a:#x}: patched instruction is a {ins.kind}')
            repl = []
            for j, (w, r) in enumerate(zip(words, self.replacements(a), strict=True)):
                if r.kind == 'op':
                    repl.append(op(i, r.code))
                elif r.kind == 'bl' and j == len(words) - 1:
                    repl.append(call(r.target, a))
                else:
                    raise patches.PatchError(f'{a:#x}: replacement word {w:08x} is a {r.kind}')
            orig = op(i, ins.code) if ins.kind == 'op' else call(ins.target, a)
            if k == 'tick':
                # doc: docs/dev/reference/frame-pipeline.md#step-counters
                self.stats['step_tick_sites'] += 1
                return (f'    {{ extern int rt_step_tick; if (!__atomic_load_n(&rt_step_tick, __ATOMIC_RELAXED)) '
                        f'{{ {" ".join(repl)} }} else {{ {orig} }} }}')
            self.uses_patches = True
            self.stats['patched_sites'] += 1
            return f'    if (rt_patch_on[{k}]) {{ {" ".join(repl)} }} else {{ {orig} }}'

        body = []   # (instruction index or None for a label, line); a line belongs to the instruction it lifts

        def emit(i, line):
            body.append((i, line))

        # Calls up to each instruction: a loop with none needs a compiler barrier on its back-edge (below).
        calls = [0]
        for ins in insns:
            calls.append(calls[-1] + (ins.kind in ('bl', 'blr', 'trap')))

        k = None
        for i, ins in enumerate(insns):
            a = entry + 4 * i
            if a in labels:
                emit(None, f'L_{a:x}:;')
            k = ins.kind
            if i == 0 and entry in self.pad_readers:
                emit(i, '    if (__builtin_expect(__atomic_load_n(&frame_link_latency, __ATOMIC_ACQUIRE), 0)) '
                        'frame_link_input();')
            if trace and i == trace[0]:
                emit(i, '    if (RT_FRAME_LINK_ON()) frame_link_step();')
            if a == self.limiter:
                # doc: docs/dev/reference/frame-pipeline.md#step-clock
                if i:
                    raise patches.PatchError(f'{a:#x}: the frame limiter is not a function start')
                emit(i, '    { extern int frame_limiter_step(void *); '
                        f'if (frame_limiter_step((void *)(uintptr_t){hx(self.limiter_rate)})) {{ {spill}return; }} }}')
                self.stats['frame_limiters'] += 1
            if a == self.skip_point:
                emit(i, '    { extern void draw_skip_point(void); draw_skip_point(); }')
                self.stats['draw_skip_sites'] += 1
            if a in tick_leave:
                # A step that begins no game step passes the step-counting stretch by.
                # doc: docs/dev/reference/frame-pipeline.md#step-counters
                emit(i, '    { extern int rt_step_tick; '
                        f'if (!__atomic_load_n(&rt_step_tick, __ATOMIC_RELAXED)) {{ goto L_{tick_leave[a]:x}; }} }}')
                self.stats['step_tick_bypasses'] += 1
            if a == skip_leave:
                # A step without a picture: recorded and submitted as a frame, never presented.
                # doc: docs/dev/reference/frame-pipeline.md#steps-without-a-picture
                emit(i, '    { extern int rt_draw_skip; '
                        f'if (__atomic_load_n(&rt_draw_skip, __ATOMIC_ACQUIRE)) {{ goto L_{skip_rejoin:x}; }} }}')
                self.stats['draw_skip_sites'] += 1
            code = ins.code
            if a in self.step_scale:
                # The game-speed float stored times what a step is worth at the current step rate.
                # doc: docs/dev/reference/frame-pipeline.md#step-rate
                if k != 'op' or a in self.patched or len(re.findall(r'ST32\(ea, VS32\(\d+\)\)', code or '')) != 1:
                    raise patches.PatchError(f'{a:#x}: expected the store of the game-speed float (str sN, [xM])')
                code = ('{ extern uint32_t step_rate_scale_bits(uint32_t); '
                        + re.sub(r'ST32\(ea, (VS32\(\d+\))\)', r'ST32(ea, step_rate_scale_bits(\1))', code) + ' }')
                self.stats['step_scale_sites'] += 1
            if a in self.patched:
                emit(i, patch(i, ins, a))
            elif k == 'op':
                emit(i, '    ' + op(i, code))
            elif k == 'trap':
                emit(i, f'    {spill}{fx(i, ins.code)}')
            elif k in ('b', 'bcond'):
                j = jump(ins.target, i)
                if self.spins.get(a) == ins.target and entry <= ins.target < end:
                    j = f'rt_spin_gate(c, {hx(ins.target)}); {j}'   # a pass of a spin wait
                    self.stats['spin_gates'] += 1
                elif entry <= ins.target <= a and calls[i] == calls[(ins.target - entry) // 4]:
                    # A loop without calls: guest loads are plain C loads, so clang may hoist one another thread
                    # changes out of the loop and leave a jmp to itself (seen in mkw-recomp, MK8DX main+0x27ebb20).
                    # The barrier makes every pass reload memory, as the guest does.
                    j = f'__asm__ volatile("" ::: "memory"); {j}'
                    self.stats['loop_barriers'] += 1
                if a == scale_test:
                    emit(i, '    if (__atomic_load_n(&rt_scene_scale_fixed, __ATOMIC_ACQUIRE) || '
                         f'({fx(i, ins.cond)})) {{ {j} }}')
                elif trace and i == trace[1]:
                    # The game's draw edge of a step without a picture is a skip for the frame link: no picture id.
                    drawn = 'frame_link_draw();'
                    if skip_leave is not None:
                        drawn = ('{ extern int rt_draw_skip; if (__atomic_load_n(&rt_draw_skip, __ATOMIC_ACQUIRE)) '
                                 'frame_link_skip(); else frame_link_draw(); }')
                    on_taken, on_fall = (drawn, 'frame_link_skip();') if trace[2] else ('frame_link_skip();', drawn)
                    j = f'if (RT_FRAME_LINK_ON()) {on_taken} {j}'
                    emit(i, f'    if ({fx(i, ins.cond)}) {{ {j} }}')
                    emit(i, f'    if (RT_FRAME_LINK_ON()) {on_fall}')
                else:
                    emit(i, '    ' + j if k == 'b' else f'    if ({fx(i, ins.cond)}) {{ {j} }}')
            elif k == 'bl':
                emit(i, '    ' + call(ins.target, a))
            elif k == 'blr':
                emit(i, f'    c->pc = {ins.target}; c->x[30] = {hx(a + 4)}; {spill}rt_dispatch(c);{reload_call}')
            elif k == 'br':
                jt = tables.get(a)
                if jt == 'all':
                    emit(i, f'    c->pc = {ins.target}; {redispatch}')
                elif jt:
                    cases = ' '.join(f'case {hx(t)}: goto L_{t:x};' for t in jt)
                    emit(i, f'    switch ({ins.target}) {{ {cases} default: break; }}')
                    emit(i, f'    {publish(i)}{spill}c->pc = {ins.target}; {redispatch}')
                else:
                    emit(i, f'    {publish(i)}{spill}c->pc = {ins.target}; {MUSTTAIL} rt_dispatch(c);')
            elif k == 'ret':
                if trace:
                    emit(i, '    if (RT_FRAME_LINK_ON()) frame_link_leave();')
                emit(i, f'    {spill}return;')
            else:
                raise ValueError(f'{a:#x}: unknown instruction kind {k!r}')
        n = len(insns)
        if k not in TERMINATORS:  # falls through into the next function
            if end < mod.hi:
                emit(n, '    ' + jump(end, n))
            else:
                emit(n, f'    {spill}rt_udf(c, {hx(end)});')
        if local:
            texts = [''] * (n + 1)
            for i, line in body:
                if i is not None:
                    texts[i] += line
            clean = {i for i, ins in enumerate(insns) if entry + 4 * i not in self.patched
                     and (ins.kind in ('bl', 'blr') or (ins.kind == 'op' and regs.RELOAD in texts[i]))}
            rp = regs.plan(texts, succ, clean, self.reg_locals, self.kept)
            if rp.regs:
                out.append('    ' + rp.decl())
            self.stats['local_reg_functions'] += bool(rp.regs)
            self.stats['reg_spills'] += sum(len(s) for s in rp.spill)
            out += [line if i is None else rp.resolve(i, line) for i, line in body]
        else:
            out += [line for _, line in body]
        out.append('}')
        self.stats['functions'] += 1
        self.stats['instructions'] += len(insns)
        return out, refs


def chunk_text(name, number, emitter, fns):
    """C text of one chunk. fns: [(entry, end)]."""
    body, refs = [], set()
    emitter.uses_patches = False
    for entry, end in fns:
        lines, r = emitter.function(entry, end)
        body.append('\n'.join(lines))
        refs |= r
    # Every referenced function gets a prototype, including ones defined later in this chunk.
    protos = ''.join(f'void {fname(r)}(Cpu *c);\n' for r in sorted(refs))
    return (header(f'{name} chunk {number:04d}') + '#include "cpu.h"\n#include "simd.h"\n\n' + protos + '\n'
            + '\n\n'.join(body) + '\n')


class CorruptText(Exception):
    """The text of a chunk had a NUL byte before it was written."""


def write_if_changed(path, text):
    """Returns True if the file was written. An unchanged file keeps its mtime, so the build skips it. A changed one
    is written under a temporary name, read back and renamed into place, so a reader never sees it half written
    (mkw-recomp #434: a chunk with a NUL byte in it once reached the compiler)."""
    data = text.encode()
    if (nul := data.find(b'\0')) >= 0:
        raise CorruptText(f'{path.name}: the generated text has a NUL byte at {nul} of {len(data)}')
    try:
        if path.stat().st_size == len(data) and path.read_bytes() == data:
            return False
    except FileNotFoundError:
        pass
    tmp = path.with_name(f'.{path.name}.{os.getpid()}.tmp')
    for attempt in range(3):
        tmp.write_bytes(data)
        back = tmp.read_bytes()
        if back == data:
            break
        diff = next((i for i, (a, b) in enumerate(zip(back, data, strict=False)) if a != b),
                    min(len(back), len(data)))
        print(f'gen: {path.name} read back differently (attempt {attempt + 1}, {len(back)} of {len(data)} bytes, '
              f'first difference at {diff}, {back.count(0)} NUL): writing again', file=sys.stderr)
    else:
        tmp.unlink(missing_ok=True)
        raise OSError(f'{path.name}: written three times and read back differently (the disk or the memory)')
    try:
        _retry(os.replace, tmp, path)
    except OSError:
        tmp.unlink(missing_ok=True)
        raise
    return True


def _retry(fn, *args):
    """Windows refuses to rewrite or delete a file another process has open or mapped (clang maps its sources, so a
    build running on the output holds them; so can a scanner or an editor). Waits up to 30 s for it."""
    for i in range(120):
        try:
            return fn(*args)
        except OSError as e:
            if i == 119 or isinstance(e, FileNotFoundError):
                raise
            time.sleep(0.25)


# ------------------------------------------------------------------------------------------------ workers

_W = {}  # worker state: 'mods' {name: (path, base)}, 'starts' {name: sorted array}, 'emitters' {name: Emitter}


def _worker_init(mods, starts, table, opts):
    _W['mods'] = mods
    _W['starts'] = starts
    _W['patches'] = table
    _W['opts'] = opts   # Emitter keyword arguments
    _W['emitters'] = {}


def _emitter(name):
    e = _W['emitters'].get(name)
    if e is None:
        path, base = _W['mods'][name]
        mod = Module(name, path, base)
        e = _W['emitters'][name] = Emitter(mod, set(_W['starts'][name].tolist()),
                                           _W['patches'].for_module(name, base),
                                           spins=_W['patches'].spins_for(name, base), **_W['opts'])
    return e


def _emit_chunk(task):
    """Worker: write one chunk. Returns its statistics."""
    name, number, path, fns = task
    t0 = time.perf_counter()
    e = _emitter(name)
    e.stats.clear()
    e.unsupported.clear()
    e.trap_sites.clear()
    error = None
    for _attempt in (1, 2):
        text = chunk_text(name, number, e, fns)
        try:
            written, error = write_if_changed(Path(path), text), None
            break
        except CorruptText as ex:  # once more from scratch: memory that flips a byte does not do it twice in one place
            print(f'gen: {ex}: building the chunk again', file=sys.stderr)
            written, error = False, f'{path}: {ex}'
        except OSError as ex:
            written, error = False, f'{path}: {ex}'
            break
    return {'module': name, 'number': number, 'file': Path(path).name, 'functions': len(fns), 'bytes': len(text),
            'written': written, 'error': error, 'seconds': time.perf_counter() - t0, 'stats': dict(e.stats),
            'unsupported': dict(e.unsupported), 'trap_sites': list(e.trap_sites)}


# ------------------------------------------------------------------------------------------------ driver

def table_text(name, addrs):
    lines = [header(f'{name} function table'), '#include "cpu.h"\n\n']
    lines += [f'void {fname(a)}(Cpu *c);\n' for a in addrs]
    lines.append(f'\nconst uint64_t {name}_fn_addrs[] = {{\n')
    lines.append(',\n'.join(hx(a) for a in addrs))
    lines.append(f'\n}};\nconst GuestFn {name}_fn_ptrs[] = {{\n')
    lines.append(',\n'.join(fname(a) for a in addrs))
    lines.append(f'\n}};\nconst uint64_t {name}_fn_count = {len(addrs)};\n')
    return ''.join(lines)


def remove_stale(moddir, name, nchunks, errors):
    """Delete chunks an earlier run wrote beyond this run's count, and temporary files an interrupted run left."""
    pat = re.compile(re.escape(name) + r'_(\d{4})\.c')
    removed = 0
    for p in moddir.iterdir():
        m = pat.fullmatch(p.name)
        if (m and int(m.group(1)) >= nchunks) or (p.name.startswith('.') and p.name.endswith('.tmp')):
            try:
                _retry(p.unlink)
                removed += 1
            except OSError as ex:
                errors.append(f'{p}: {ex}')
    return removed


def _int(text):
    return int(text, 0)


def parse_args(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    src = ap.add_mutually_exclusive_group(required=True)
    src.add_argument('--exefs', type=Path, help='the ExeFS folder: lift its modules (or --modules)')
    src.add_argument('--module', type=Path, help='one NSO or NRO file to lift alone')
    ap.add_argument('--name', help='--module: its name in the layout (default: the file name without extension)')
    ap.add_argument('--base', type=_int, help='--module: its guest base, when the layout has no such name')
    ap.add_argument('--out', type=Path, default=None, help='where the C goes (default: build/generated/<version>)')
    ap.add_argument('--modules', default='', help='--exefs: comma-separated; default: every module of the ExeFS')
    ap.add_argument('--jobs', type=int, default=os.cpu_count() or 4)
    ap.add_argument('--limit', type=int, default=0, help='emit only the first N functions of each module')
    ap.add_argument('--chunk-fns', type=int, default=3000, help='functions per chunk at most')
    ap.add_argument('--chunk-bytes', type=int, default=3000000, help='estimated bytes of C per chunk')
    ap.add_argument('--big-fn', type=int, default=300000,
                    help='estimated bytes of C from which a function gets its own chunk')
    ap.add_argument('--patches', type=Path, default=None,
                    help='patch table (recomp/patches.py; default: build/patches/<version>.txt when it exists)')
    ap.add_argument('--reg-locals', type=int, default=regs.LOCALS,
                    help=f'guest registers per function kept in C locals (recomp/regs.py; default {regs.LOCALS})')
    ap.add_argument('--no-callee-saved-trust', action='store_true',
                    help='reload X19-X29 and SP after every call too, instead of trusting AAPCS64 (slower; for '
                         'telling a broken callee from a generator bug)')
    args = ap.parse_args(argv)
    if args.exefs is not None and (args.name or args.base is not None):
        ap.error('--name and --base go with --module')
    if args.module is not None and args.modules:
        ap.error('--modules goes with --exefs')
    return args


# doc: docs/dev/reference/layout.md#lifting-one-module-alone
def plan_modules(args):
    """(entries to lift [(layout.Entry, path)], the whole layout [Entry], whether that layout is new and must be
    written, version or None). Writes nothing."""
    version = None
    exefs = args.exefs if args.exefs is not None else args.module.parent
    try:
        version = detect(exefs)
    except (VersionError, OSError) as e:
        if args.out is None:
            raise SystemExit(f'gen: no --out and no supported version found beside the input: {e}') from None
    if args.out is None:
        args.out = ROOT / 'build' / 'generated' / version.name
    if args.patches is None and version is not None:
        default = ROOT / 'build' / 'patches' / f'{version.name}.txt'
        if default.is_file():
            args.patches = default
    if args.exefs is not None:
        entries = layout_mod.layout(args.exefs)
        want = args.modules.split(',') if args.modules else [e.name for e in entries if e.kind == 'nso']
        known = {e.name: e for e in entries}
        unknown = [n for n in want if n not in known or known[n].kind != 'nso']
        if unknown:
            raise SystemExit(f'gen: not an ExeFS module of {args.exefs}: {", ".join(unknown)}')
        return [(known[n], args.exefs / n) for n in want], entries, True, version
    # The layout the module is placed in: the one an earlier run wrote to --out, else the one of the ExeFS the file
    # sits in (then written too, so the next module lifted alone into --out lands in the same layout), else none.
    name = args.name or args.module.stem
    fresh = False
    if (args.out / 'layout.json').is_file():
        existing = layout_mod.read(args.out)
    elif version is not None:
        existing, fresh = layout_mod.layout(exefs), True
    else:
        existing = []
    entry = layout_mod.place(existing, name, args.module, args.base)
    return [(entry, args.module)], existing, fresh, version


def main(argv=None):
    args = parse_args(argv)
    opts = {'reg_locals': args.reg_locals, 'callee_saved': not args.no_callee_saved_trust}
    t0 = time.perf_counter()
    try:
        todo, entries, fresh, version = plan_modules(args)
    except (LayoutError, nso.NsoError, OSError) as e:
        print(f'gen: {e}', file=sys.stderr)
        return 1
    if version is not None:
        print(f'gen: Mario Tennis Fever {version.name}: writing {args.out}'
              + (f' with {args.patches}' if args.patches else ''), file=sys.stderr)
    args.out.mkdir(parents=True, exist_ok=True)
    if fresh:
        layout_mod.write(entries, args.out)
    names = list(dict.fromkeys([e.name for e in entries] + [e.name for e, _ in todo]))
    try:
        table = patches.load(args.patches, names)
    except (patches.PatchError, OSError) as e:
        print(f'gen: {e}', file=sys.stderr)
        return 1
    if fresh:
        write_if_changed(args.out / 'patches.h', patches.header_text(table, GENERATED_MARKER, args.patches))

    paths, starts_abs, info, tasks = {}, {}, {}, []
    for entry, path in todo:
        name, base = entry.name, entry.base
        t = time.perf_counter()
        mod = Module(name, path, base)
        try:
            patches.check(table, mod, name)
        except patches.PatchError as e:
            print(f'gen: {e}', file=sys.stderr)
            return 1
        starts, dstats = discover(mod)
        est = estimate_sizes(mod, starts)
        abs_starts = mod.lo + starts * 4
        n = len(starts) if not args.limit else min(args.limit, len(starts))
        ends = np.append(abs_starts[1:], mod.hi)
        chunks = partition(est[:n], args.chunk_fns, args.chunk_bytes, args.big_fn)
        moddir = args.out / name
        moddir.mkdir(parents=True, exist_ok=True)
        for number, (i0, i1) in enumerate(chunks):
            fns = list(zip(abs_starts[i0:i1].tolist(), ends[i0:i1].tolist(), strict=True))
            tasks.append((int(est[i0:i1].sum()), (name, number, str(moddir / f'{name}_{number:04d}.c'), fns)))
        paths[name] = (str(path), base)
        starts_abs[name] = abs_starts
        # the input file's SHA-256: for an NRO it is what nn::ro is handed at run time, which the runtime compares
        # with the module it was built with (docs/dev/reference/nro-module.md#the-lifted-module-and-its-hash)
        sha = hashlib.sha256(Path(path).read_bytes()).hexdigest()
        info[name] = {'entry': entry, 'build_id': mod.exe.build_id, 'sha256': sha, 'lo': mod.lo, 'hi': mod.hi,
                      'emitted': abs_starts[:n].tolist(), 'chunks': len(chunks), 'discover': dstats,
                      'discover_seconds': time.perf_counter() - t, 'moddir': moddir}
        print(f'{name}: {mod.kind} at {base:#x}, {dstats["functions"]} functions ({dstats["seeds"]} seeds, '
              f'{dstats["rounds"]} rounds), {len(chunks)} chunks, discovery {time.perf_counter() - t:.1f}s',
              file=sys.stderr, flush=True)
        del mod

    # Largest chunks first, so the pool does not end on a long tail.
    tasks.sort(key=lambda t: -t[0])
    results = {name: [] for name in info}
    done_at, errors = {}, []
    t_emit = time.perf_counter()
    # An executor, not mp.Pool: a Pool replaces a worker that died (killed, out of memory) and waits for its lost
    # chunk forever (mkw-recomp #506); the executor raises BrokenProcessPool and the run fails with its error.
    ctx = mp.get_context('spawn')
    with ProcessPoolExecutor(max(1, args.jobs), mp_context=ctx, initializer=_worker_init,
                             initargs=(paths, starts_abs, table, opts)) as pool:
        futures = [pool.submit(_emit_chunk, t) for _, t in tasks]
        try:
            for i, r in enumerate(f.result() for f in as_completed(futures)):
                results[r['module']].append(r)
                if r['error']:
                    errors.append(r['error'])
                done_at[r['module']] = time.perf_counter() - t_emit
                if (i + 1) % 200 == 0 or i + 1 == len(tasks):
                    print(f'emitted {i + 1}/{len(tasks)} chunks, {time.perf_counter() - t_emit:.0f}s',
                          file=sys.stderr, flush=True)
        except BrokenProcessPool as e:
            for f in futures:
                f.cancel()
            done = sum(len(rs) for rs in results.values())
            print(f'gen: a worker process ended without its result (killed, out of memory or crashed; {done} of '
                  f'{len(tasks)} chunks done): {e}', file=sys.stderr)
            return 1

    for name, d in info.items():
        rs = sorted(results[name], key=lambda r: r['number'])
        moddir, entry = d['moddir'], d['entry']
        stats, unsupported = Counter(), Counter()
        traps = sorted(t for r in rs for t in r['trap_sites'])
        for r in rs:
            stats.update(r['stats'])
            unsupported.update(r['unsupported'])
        if not args.limit and stats['scene_scale_gates'] != int(d['build_id'] in SCENE_SCALE_GATES):
            print(f'{name}: the scene scale check is missing or ambiguous', file=sys.stderr)
            return 1
        if not args.limit and stats['frame_limiters'] != int(d['build_id'] in FRAME_LIMITERS):
            print(f'{name}: the frame limiter (recomp/versions.py FRAME_LIMITERS) was not found', file=sys.stderr)
            return 1
        skip_point, skip_bypass = DRAW_SKIP_SITES.get(d['build_id'], (None, None))
        if not args.limit and stats['draw_skip_sites'] != (skip_point is not None) + (skip_bypass is not None):
            print(f'{name}: a draw-skip site (recomp/versions.py DRAW_SKIP_SITES) was not found', file=sys.stderr)
            return 1
        if not args.limit and stats['step_scale_sites'] != len(STEP_SCALE_SITES.get(d['build_id'], ())):
            print(f'{name}: a game-speed store (recomp/versions.py STEP_SCALE_SITES) was not found', file=sys.stderr)
            return 1
        if not args.limit and (stats['step_tick_sites'] != len(STEP_TICK_SITES.get(d['build_id'], ())) or
                               stats['step_tick_bypasses'] != len(STEP_TICK_BYPASSES.get(d['build_id'], ()))):
            print(f'{name}: a step counter (recomp/versions.py STEP_TICK_SITES, STEP_TICK_BYPASSES) was not found',
                  file=sys.stderr)
            return 1
        if not args.limit and stats['frame_link_loops'] != len(marked_loops(d['build_id'])):
            print(f'{name}: frame-link loop could not be identified; check the counted pass and draw edge '
                  'before using this trace for latency measurements', file=sys.stderr)
        t = time.perf_counter()
        table_written = write_if_changed(moddir / f'{name}_table.c', table_text(name, d['emitted']))
        removed = remove_stale(moddir, name, d['chunks'], errors)
        manifest = {
            'module': name,
            'marker': GENERATED_MARKER,
            'kind': entry.kind,
            'build_id': d['build_id'],
            'file_sha256': d['sha256'],
            'base': f'{entry.base:#x}',
            'size': f'{entry.size:#x}',
            'text': [f'{d["lo"]:#x}', f'{d["hi"]:#x}'],
            'function_count': len(d['emitted']),
            'chunks': [r['file'] for r in rs],
            'table': f'{name}_table.c',
            'chunk_info': [{'file': r['file'], 'functions': r['functions'], 'bytes': r['bytes'],
                            'seconds': round(r['seconds'], 2)} for r in rs],
            'stats': {
                **d['discover'],
                'emitted_functions': stats['functions'],
                'instructions': stats['instructions'],
                'jump_tables': stats['jump_tables'],
                'jump_table_targets': stats['jump_table_targets'],
                'all_label_fallbacks': stats['all_label_fallbacks'],
                'cut_windows': stats['cut_windows'],
                'br_dispatch': stats['br_dispatch'],
                'traps': stats['traps'],
                'patched_sites': stats['patched_sites'],
                'setjmp_owners': stats['setjmp_owners'],
                'local_flag_functions': stats['local_flag_functions'],
                'flag_reads_direct': stats['flag_reads_direct'],
                'flag_reads_packed': stats['flag_reads_packed'],
                'flag_entry_functions': stats['flag_entry_functions'],
                'flag_entry_reads': stats['flag_entry_reads'],
                'flag_reads_after_call': stats['flag_reads_after_call'],
                'flag_publishing_exits': stats['flag_publishing_exits'],
                'local_reg_functions': stats['local_reg_functions'],
                'spin_gates': stats['spin_gates'],
                'loop_barriers': stats['loop_barriers'],
                'frame_link_loops': stats['frame_link_loops'],
                'scene_scale_gates': stats['scene_scale_gates'],
                'draw_skip_sites': stats['draw_skip_sites'],
                'frame_limiters': stats['frame_limiters'],
                'step_scale_sites': stats['step_scale_sites'],
                'step_tick_sites': stats['step_tick_sites'],
                'step_tick_bypasses': stats['step_tick_bypasses'],
                'unsupported': stats['unsupported'],
                'external_branches': stats['external_branches'],
                'external_calls': stats['external_calls'],
                'c_bytes': sum(r['bytes'] for r in rs),
                'largest_chunk_bytes': max((r['bytes'] for r in rs), default=0),
                'chunks_written': sum(r['written'] for r in rs) + table_written,
                'stale_chunks_removed': removed,
            },
            'unsupported_census': dict(unsupported.most_common(50)),
            # every instruction lifted to rt_udf, with its word and the reason (tools/cpu/lift_coverage.py
            # classifies them: undefined words, data in .text, or an encoding the lifter does not handle)
            'trap_sites': [[f'{a:#x}', f'{w:08x}', why] for a, w, why in traps],
            'timings': {
                'discover_s': round(d['discover_seconds'], 2),
                'emit_wall_s': round(done_at.get(name, 0.0), 2),
                'emit_worker_s': round(sum(r['seconds'] for r in rs), 2),
                'table_s': round(time.perf_counter() - t, 2),
            },
        }
        write_if_changed(moddir / 'manifest.json', json.dumps(manifest, indent=1) + '\n')
        s = manifest['stats']
        print(f'{name}: {s["emitted_functions"]} functions, {s["instructions"]} instructions, {len(rs)} chunks, '
              f'{s["c_bytes"] / 1e6:.0f} MB of C, {s["jump_tables"]} jump tables, {s["all_label_fallbacks"]} '
              f'all-label fallbacks, {s["br_dispatch"]} br via dispatch, {s["cut_windows"]} cut windows, '
              f'{s["traps"]} traps '
              f'({s["unsupported"]} unsupported encodings), {s["spin_gates"]} spin gates', file=sys.stderr)
    print(f'total {time.perf_counter() - t0:.0f}s', file=sys.stderr)
    if errors:
        print(f'{len(errors)} files could not be written or removed (held open by another process?):',
              file=sys.stderr)
        for e in errors:
            print(f'  {e}', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
