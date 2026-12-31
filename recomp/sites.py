"""The site tables of recomp/versions.py checked against one module, before anything of it is emitted.

Why: a site row is an offset typed from a reading of the game's code. A wrong one must stop the generator with the
table and the offset to fix, not lift into a stack write, a wild store or a flag read of nothing at run time. Every
row is checked here once per module (review of 2026-12-20, generator findings 1 and 3): the offset is an instruction
of the module's code, the instruction is the kind the table asks for, a bypass leaves at a plain instruction that writes
no flags and calls nothing of the runtime and comes back further on in the same function, and no instruction is a site
of two tables (the patch table's included). gen.main calls check() after a module's discovery, beside patches.check,
before the workers start; the Emitter calls it too, so every user of the Emitter gets the same answer.

What each row emits is here too (emitted(): a Site an instruction), so the Emitter has one path for every kind: a new
kind of site is a table in recomp/versions.py, a row of TABLES, its check and its emit function.

Usage: r = sites.rows(build_id)   {table name: row}, the build's rows of every table of recomp/versions.py
       sites.check(mod, starts, patched, r) raises patches.PatchError naming the table and the offset.
         mod: a recomp/module.py Module; starts: every function start of it (guest addresses);
         patched: the addresses the patch table replaces in it.
       sites.missing(r), sites.expected(r): the tables without a row; {emitter stat: sites the rows emit}.
       sites.emitted(mod, r): {guest address: Site} of every row (after check()), for recomp/gen.py's Emitter.
"""

from __future__ import annotations

import re
from bisect import bisect_right
from typing import Callable, NamedTuple

import flags
import regs
from lifter import hx
from patches import PatchError
from versions import (
    BANNER_TEXT_SITES,
    DRAW_SKIP_SITES,
    FRAME_LIMITERS,
    GLYPH_CACHE_SITES,
    HUD_WIDTH_SITES,
    LAYER_RECT_SITES,
    LAYER_SHAPE_SITES,
    LAYER_SIDE_SITES,
    MATCH_STEP_SITES,
    MOVIE_DRAW_SITES,
    PANE_SCALE_SITES,
    SAVE_REFUSED_SITES,
    SCENE_SCALE_GATES,
    SOUND_GAIN_SITES,
    STEP_FRAME_SITES,
    STEP_HOLD_SITES,
    STEP_KIND_SITES,
    STEP_PART_SITES,
    STEP_REST_SITES,
    STEP_SCALE_SITES,
    STEP_SECONDS_SITES,
    STEP_SOUND_SITES,
    STEP_TICK_BYPASSES,
    STEP_TICK_SITES,
    STEP_WHOLE_SITES,
    TEXT_ICON_SITES,
)

ADD_SUB_IMM = (0x1F800000, 0x11000000)   # (mask, value): add, adds, sub, subs of an immediate, 32 or 64 bits
CSET = (0xFFFF0FE0, 0x1A9F07E0)           # (mask, value): cset wN, any condition
FMUL_S = (0xFFE0FC00, 0x1E200800)         # (mask, value): fmul sD, sN, sM
LDR_W = 0xFFC00000, 0xB9400000         # ldr wD, [xN, #imm]
CSEL_W = 0xFFE00C00, 0x1A800000        # csel wD, wN, wM, cond
FMOV_SW = 0xFFFFFC00, 0x1E270000       # fmov sD, wN
FMOV_ONE, FMOV_MINUS_ONE = 0x1E2E1000, 0x1E3E1000   # fmov sD, #1.0; fmov sD, #-1.0
SCVTF_S = 0xFFFFFC00, 0x5E21D800       # scvtf sD, sN
MOVK_SIXTIETH = 0x72A00000 | 0x3C88 << 5   # movk wN, #0x3c88, lsl #16: the upper half of 1/60 as a float
FLOAT_STORE = re.compile(r'ST32\(ea, VS32\(\d+\)\)')
FLOAT_LOAD = re.compile(r'(c->v\[\d+\] = )(LD32\(ea\))')
WORD_LOAD = re.compile(r'(c->v\[\d+\] = |uint64_t v = )(LD32\(ea\))')     # the same, or ldr wN


class _Module:
    """One module's rows checked in turn: what each instruction is a site of, and its functions."""

    def __init__(self, mod, starts, patched):
        self.mod, self.base = mod, mod.base
        self.starts = sorted(starts)
        self.taken = {a: 'the patch table' for a in patched}

    def at(self, table, off):
        """The guest address of offset off, an instruction of the module's code."""
        a = self.base + off
        if not self.mod.in_text(a):
            raise PatchError(f'{table}: {off:#x} is not an instruction of the module\'s code')
        return a

    def take(self, table, a):
        """a is a site of table: of no other."""
        if a in self.taken:
            raise PatchError(f'{table}: {a - self.base:#x} is also a site of {self.taken[a]}')
        self.taken[a] = table

    def function(self, a):
        """[start, end) of the function holding a."""
        i = bisect_right(self.starts, a) - 1
        if i < 0:
            raise PatchError(f'{a - self.base:#x} is before the module\'s first function')
        return self.starts[i], self.starts[i + 1] if i + 1 < len(self.starts) else self.mod.hi

    def bypass(self, table, leave, rejoin):
        """A stretch passed by under a run-time switch: (leave, rejoin) guest addresses, checked."""
        start, end = self.function(leave)
        if not leave < rejoin < end:
            raise PatchError(f'{table}: a bypass must come back further on in the function it leaves '
                             f'({leave - self.base:#x} to {rejoin - self.base:#x})')
        ins = self.mod.lift(leave)
        if ins.kind != 'op':
            raise PatchError(f'{table}: a bypass must leave at a plain instruction ({leave - self.base:#x} is a '
                             f'{ins.kind})')
        # The goto runs before the instruction, but the flags' and the registers' plans see the edge after it: an
        # instruction that writes flags or calls the runtime would be taken as done on the path that skips it.
        if flags.effect(ins.code or '')[1] or regs.ESCAPE.search(ins.code or ''):
            raise PatchError(f'{table}: a bypass cannot leave at {leave - self.base:#x}, which writes the flags or '
                             f'calls the runtime: leave one instruction later or earlier')
        self.take(table, leave)


def _scale_gate(m, row):
    test, leave = (m.at('SCENE_SCALE_GATES', off) for off in row)
    check, ret = m.mod.lift(test), m.mod.lift(leave)
    start, end = m.function(test)
    if check.kind != 'bcond' or check.target != leave or not test < leave < end or ret.kind != 'ret':
        raise PatchError(f'SCENE_SCALE_GATES: {row[0]:#x} is not the scene scale test and its early return')
    m.take('SCENE_SCALE_GATES', test)


def _draw_skip(m, row):
    point, bypass = row
    if point is not None:
        a = m.at('DRAW_SKIP_SITES', point)
        # the point follows the call that waited for the step before's submit jobs
        if not m.mod.in_text(a - 4) or m.mod.lift(a - 4).kind not in ('bl', 'blr'):
            raise PatchError(f'DRAW_SKIP_SITES: the decision point {point:#x} does not follow a call')
        m.take('DRAW_SKIP_SITES', a)
    if bypass is not None:
        leave, rejoin = (m.at('DRAW_SKIP_SITES', off) for off in bypass)
        m.bypass('DRAW_SKIP_SITES', leave, rejoin)
        # the stretch ends with the acquire of the next window texture: it comes back after a call
        if m.mod.lift(rejoin - 4).kind != 'bl':
            raise PatchError(f'DRAW_SKIP_SITES: the present stretch must come back after a call ({bypass[1] - 4:#x} '
                             'is not one)')


def _limiter(m, row):
    fn, rate = row
    a = m.at('FRAME_LIMITERS', fn)
    if a not in set(m.starts):
        raise PatchError(f'FRAME_LIMITERS: {fn:#x} is not a function start')
    exe = m.mod.exe
    data = getattr(exe, 'data', (0, 0))
    lo, hi = data[0], data[0] + data[1] + getattr(exe, 'bss_size', 0)
    if rate % 4 or not (lo <= rate and rate + 4 <= hi):
        raise PatchError(f'FRAME_LIMITERS: the rate int {rate:#x} is not an aligned int of the module\'s data '
                         f'({lo:#x}-{hi:#x})')
    m.take('FRAME_LIMITERS', a)


def _step_scale(m, row):
    for off in row:
        a = m.at('STEP_SCALE_SITES', off)
        ins = m.mod.lift(a)
        if ins.kind != 'op' or len(FLOAT_STORE.findall(ins.code or '')) != 1:
            raise PatchError(f'STEP_SCALE_SITES: {off:#x} is not a store of the game-speed float (str sN, [xM])')
        m.take('STEP_SCALE_SITES', a)


def _step_seconds(m, row):
    for off, result in row:
        a = m.at('STEP_SECONDS_SITES', off)
        w = m.mod.word(a)
        if w & FMOV_SW[0] != FMOV_SW[1] or w & 31 != result:
            raise PatchError(f'STEP_SECONDS_SITES: {off:#x} is not a fmov to s{result} ({w:08x})')
        if not any(m.mod.in_text(b) and m.mod.word(b) == MOVK_SIXTIETH | (w >> 5) & 31 for b in range(a - 16, a, 4)):
            raise PatchError(f'STEP_SECONDS_SITES: {off:#x} does not take a 1/60 written just before it')
        m.take('STEP_SECONDS_SITES', a)


def _step_frame(m, row):
    for off, result in row:
        a = m.at('STEP_FRAME_SITES', off)
        w = m.mod.word(a)
        if w & SCVTF_S[0] != SCVTF_S[1] or w & 31 != result:
            raise PatchError(f'STEP_FRAME_SITES: {off:#x} is not a scvtf to s{result} ({w:08x})')
        m.take('STEP_FRAME_SITES', a)


def _step_part(m, row):
    for off, word, kind, result in row:
        a = m.at('STEP_PART_SITES', off)
        w = m.mod.word(a)
        if w != word:
            raise PatchError(f'STEP_PART_SITES: {off:#x} is {w:08x}, not {word:08x}')
        if kind not in STEP_PARTS or not 0 <= result < 31:
            raise PatchError(f'STEP_PART_SITES: {off:#x}: no kind {kind} for register {result}')
        m.take('STEP_PART_SITES', a)


def _step_hold(m, row):
    leave, rejoin = (m.at('STEP_HOLD_SITES', off) for off in row)
    m.bypass('STEP_HOLD_SITES', leave, rejoin)


def _step_whole(m, row):
    speed, calls = row
    if speed % 4:
        raise PatchError(f'STEP_WHOLE_SITES: {speed:#x} is not an aligned float')
    for leave, done in calls:
        a, b = m.at('STEP_WHOLE_SITES', leave), m.at('STEP_WHOLE_SITES', done)
        m.bypass('STEP_WHOLE_SITES', a, b)
        if m.mod.lift(b - 4).kind not in ('bl', 'blr'):
            raise PatchError(f'STEP_WHOLE_SITES: {done:#x} does not follow a call')
        m.take('STEP_WHOLE_SITES', b)


def _step_kind(m, row):
    a = m.at('STEP_KIND_SITES', row[0])
    if m.mod.lift(a).kind != 'op':
        raise PatchError(f'STEP_KIND_SITES: {row[0]:#x} is not a plain instruction')
    m.take('STEP_KIND_SITES', a)


def _match_step(m, row):
    a, start = m.at('MATCH_STEP_SITES', row[0]), m.at('MATCH_STEP_SITES', row[1])
    if m.mod.lift(a).kind != 'op':
        raise PatchError(f'MATCH_STEP_SITES: {row[0]:#x} is not a plain instruction')
    lo, hi = m.function(a)
    if lo != start:
        raise PatchError(f'MATCH_STEP_SITES: {row[0]:#x} is not in the function at {row[1]:#x}')
    returns = [p for p in range(lo, hi, 4) if m.mod.lift(p).kind == 'ret']
    if len(returns) != 1 or returns[0] < a:   # a second way out would skip the step's reading
        raise PatchError(f'MATCH_STEP_SITES: the function at {row[1]:#x} does not leave only after {row[0]:#x}')
    m.take('MATCH_STEP_SITES', a)


def _save_refused(m, row):
    a = m.at('SAVE_REFUSED_SITES', row)
    if m.mod.lift(a).kind != 'op':
        raise PatchError(f'SAVE_REFUSED_SITES: {row:#x} is not a plain instruction')
    m.take('SAVE_REFUSED_SITES', a)


def _sound_gain(m, row):
    for off, reg, number, serial in row:
        a = m.at('SOUND_GAIN_SITES', off)
        ins = m.mod.lift(a)
        if ins.kind != 'op' or len(FLOAT_LOAD.findall(ins.code or '')) != 1:
            raise PatchError(f'SOUND_GAIN_SITES: {off:#x} is not a load of a volume (ldr sN, [xM])')
        if not 0 <= reg < 31 or number % 4 or serial % 4:
            raise PatchError(f'SOUND_GAIN_SITES: x{reg} + {number:#x} is not where a sound keeps its number')
        m.take('SOUND_GAIN_SITES', a)


def _glyph_cache(m, row):
    off, result = row
    a = m.at('GLYPH_CACHE_SITES', off)
    w = m.mod.word(a)
    if w & LDR_W[0] != LDR_W[1] or w & 31 != result or result == 31:
        raise PatchError(f'GLYPH_CACHE_SITES: {off:#x} is not a load of the cache\'s error to w{result} ({w:08x})')
    m.take('GLYPH_CACHE_SITES', a)


def _text_icon(m, row):
    for off, word, _result, _code in row:
        a = m.at('TEXT_ICON_SITES', off)
        w = m.mod.word(a)
        if w != word:
            raise PatchError(f'TEXT_ICON_SITES: {off:#x} is {w:08x}, not {word:08x}')
        m.take('TEXT_ICON_SITES', a)


def _layer_shape(m, row):
    for off, result, layer, kind, done, got, views in row:
        a = m.at('LAYER_SHAPE_SITES', off)
        w = m.mod.word(a)
        if w & CSET[0] != CSET[1] or w & 31 != result:
            raise PatchError(f'LAYER_SHAPE_SITES: {off:#x} is not a cset of w{result} ({w:08x})')
        if not 0 <= layer < 31 or layer == result or kind % 4 or got % 8 or views % 4:
            raise PatchError(f'LAYER_SHAPE_SITES: x{layer} + {kind:#x} is not where a layer keeps its kind')
        if m.mod.lift(m.at('LAYER_SHAPE_SITES', done - 4)).kind != 'blr':
            raise PatchError(f'LAYER_SHAPE_SITES: {done:#x} does not follow the call that draws a layer')
        m.take('LAYER_SHAPE_SITES', a)
        m.take('LAYER_SHAPE_SITES', m.at('LAYER_SHAPE_SITES', done))


def _layer_rect(m, row):
    for off, field in row:
        a = m.at('LAYER_RECT_SITES', off)
        ins = m.mod.lift(a)
        if ins.kind != 'op' or len(FLOAT_LOAD.findall(ins.code or '')) != 1:
            raise PatchError(f'LAYER_RECT_SITES: {off:#x} is not a load of a view\'s rectangle (ldr sN, [xM])')
        if field not in (0, 1, 2):
            raise PatchError(f'LAYER_RECT_SITES: {field} is not a field of a rectangle')
        m.take('LAYER_RECT_SITES', a)


def _layer_side(m, row):
    for off, result in row:
        a = m.at('LAYER_SIDE_SITES', off)
        w = m.mod.word(a)
        if w & CSEL_W[0] != CSEL_W[1] or w & 31 != result:
            raise PatchError(f'LAYER_SIDE_SITES: {off:#x} is not a csel of w{result} ({w:08x})')
        m.take('LAYER_SIDE_SITES', a)


def _hud_width(m, row):
    for off in row:
        a = m.at('HUD_WIDTH_SITES', off)
        ins = m.mod.lift(a)
        if ins.kind != 'op' or len(WORD_LOAD.findall(ins.code or '')) != 1:
            raise PatchError(f'HUD_WIDTH_SITES: {off:#x} is not a load of the picture\'s width (ldr sN or wN, [xM])')
        m.take('HUD_WIDTH_SITES', a)


def _pane_scale(m, row):
    for off, result, width, height in row:
        a = m.at('PANE_SCALE_SITES', off)
        w = m.mod.word(a)
        if w & FMUL_S[0] != FMUL_S[1] or w & 31 != result or (w >> 16) & 31 != width:
            raise PatchError(f'PANE_SCALE_SITES: {off:#x} is not s{result} = a float times s{width} ({w:08x})')
        if len({result, width, height}) != 3 or not 0 <= height < 32:
            raise PatchError(f'PANE_SCALE_SITES: {off:#x} needs its result, width and height in three registers')
        m.take('PANE_SCALE_SITES', a)


def _movie_draw(m, row):
    jumps, (reg, offset), way_out = row
    out = m.at('MOVIE_DRAW_SITES', way_out)
    for off in jumps:
        a = m.at('MOVIE_DRAW_SITES', off)
        ins = m.mod.lift(a)
        if ins.kind != 'b' or not ins.target <= out:
            raise PatchError(f'MOVIE_DRAW_SITES: {off:#x} is not a jump to the player that ends at {way_out:#x}')
        m.take('MOVIE_DRAW_SITES', a)
    if not 0 <= reg < 8 or offset % 8:
        raise PatchError(f'MOVIE_DRAW_SITES: x{reg} + {offset:#x} is not where an argument keeps a pointer')
    m.take('MOVIE_DRAW_SITES', out)


def _banner_text(m, row):
    off, reg, offset = row
    a = m.at('BANNER_TEXT_SITES', off)
    if m.mod.lift(a).kind != 'blr' or not 19 <= reg < 29 or offset % 8:
        raise PatchError(f'BANNER_TEXT_SITES: {off:#x} is not a call with its command buffer at x{reg} + {offset:#x}')
    m.take('BANNER_TEXT_SITES', a)
    m.take('BANNER_TEXT_SITES', m.at('BANNER_TEXT_SITES', off + 4))


def _tick_sites(m, row, table='STEP_TICK_SITES'):
    for off in row:
        a = m.at(table, off)
        w = m.mod.word(a)
        rd, rn, imm, shifted = w & 31, (w >> 5) & 31, (w >> 10) & 0xFFF, (w >> 22) & 1
        # a counter's step: #1, unshifted, on a general register (31 would be SP, or a cmp/cmn)
        if w & ADD_SUB_IMM[0] != ADD_SUB_IMM[1] or imm != 1 or shifted or rd == 31 or rn == 31:
            raise PatchError(f'{table}: {off:#x} is not an add or sub of #1 on a register ({w:08x})')
        m.take(table, a)


def _rest_sites(m, row):
    _tick_sites(m, row, 'STEP_REST_SITES')


def _tick_bypasses(m, row):
    for leave, rejoin in row:
        m.bypass('STEP_TICK_BYPASSES', m.at('STEP_TICK_BYPASSES', leave), m.at('STEP_TICK_BYPASSES', rejoin))


def _step_sound(m, row):
    sent, start, ticks, ones = row
    job, begin = m.at('STEP_SOUND_SITES', sent), m.at('STEP_SOUND_SITES', start)
    if m.mod.lift(job).kind != 'b':
        raise PatchError(f'STEP_SOUND_SITES: {sent:#x} is not the jump to the pass')
    m.take('STEP_SOUND_SITES', job)
    # the count of a pass is settled under the pass's lock
    if m.mod.lift(begin).kind != 'op' or m.mod.lift(begin - 4).kind != 'bl':
        raise PatchError(f'STEP_SOUND_SITES: {start:#x} does not follow a call')
    m.take('STEP_SOUND_SITES', begin)
    _tick_sites(m, ticks, 'STEP_SOUND_SITES')
    for off, reg in ones:
        a = m.at('STEP_SOUND_SITES', off)
        if m.mod.word(a) not in (FMOV_ONE | reg, FMOV_MINUS_ONE | reg):
            raise PatchError(f'STEP_SOUND_SITES: {off:#x} is not a fmov of 1 or -1 to s{reg} ({m.mod.word(a):08x})')
        m.take('STEP_SOUND_SITES', a)


class Site(NamedTuple):
    """What the generator emits at one instruction for a row (one site an instruction: check()'s rule). The Emitter
    (recomp/gen.py) counts it once under stat, the stat of its table, when it emits it."""
    stat: str = ''                                     # set by emitted(): the table's
    before: Callable[[str], str] | None = None         # (spill) -> a line of C before the instruction
    rejoin: int | None = None                          # a bypass: where it comes back (a label, an edge of the flow)
    store: Callable[[str], str] | None = None          # the instruction's C -> the C emitted for it
    words: tuple = ()                                  # an alternative of the instruction, under a switch: its words
    wrap: Callable[[str, str], str] | None = None      # (alternative, original) -> the line
    gate: Callable[[str], str] | None = None           # a conditional branch's condition -> the condition emitted
    picture: bool = False                              # the bypass of a step without a picture (the frame link asks)


# doc: docs/dev/reference/vi.md#native-render-resolution
# The scene scale test keeps the original test and both paths; only the full-resolution choice may take the existing
# exit early. Never redirect a different instruction after an update.
def _scale_gate_emit(mod, row):
    yield mod.base + row[0], Site(gate=lambda cond: f'__atomic_load_n(&rt_scene_scale_fixed, __ATOMIC_ACQUIRE) || '
                                                    f'({cond})')


# doc: docs/dev/reference/frame-pipeline.md#steps-without-a-picture
# The decision point asks whether the step shows a picture; a step without one goes from the bypass's first
# instruction straight to its second: past the present and the acquire of the next window texture, recorded and
# submitted as a frame, never presented.
def _draw_skip_emit(mod, row):
    point, bypass = row
    if point is not None:
        yield mod.base + point, Site(
            before=lambda spill: '    { extern void draw_skip_point(void); draw_skip_point(); }')
    if bypass is not None:
        rejoin = mod.base + bypass[1]
        yield mod.base + bypass[0], Site(
            rejoin=rejoin, picture=True,
            before=lambda spill: ('    { extern int rt_draw_skip; '
                                  f'if (__atomic_load_n(&rt_draw_skip, __ATOMIC_ACQUIRE)) {{ goto L_{rejoin:x}; }} }}'))


# doc: docs/dev/reference/frame-pipeline.md#step-clock
# The game's frame limiter returns at its entry when the runtime's step clock paced the step.
def _limiter_emit(mod, row):
    rate = mod.base + row[1]
    yield mod.base + row[0], Site(
        before=lambda spill: ('    { extern int frame_limiter_step(void *); '
                              f'if (frame_limiter_step((void *)(uintptr_t){hx(rate)})) {{ {spill}return; }} }}'))


# doc: docs/dev/reference/frame-pipeline.md#step-rate
# The game-speed float stored times what a step is worth at the current step rate.
def _step_scale_emit(mod, row):
    def store(code):
        return ('{ extern uint32_t step_rate_scale_bits(uint32_t); '
                + re.sub(r'ST32\(ea, (VS32\(\d+\))\)', r'ST32(ea, step_rate_scale_bits(\1))', code) + ' }')
    for off in row:
        yield mod.base + off, Site(store=store)


# doc: docs/dev/reference/frame-pipeline.md#step-counters
# The length of a step in seconds, 1/60 in the game's code, times what a step is worth at the current step rate.
def _step_seconds_emit(mod, row, of='step_rate_seconds_bits'):
    for off, result in row:
        def store(code, result=result):
            return f'{code} {{ extern uint32_t {of}(uint32_t); c->v[{result}] = {of}(VS32({result})); }}'
        yield mod.base + off, Site(store=store)


# doc: docs/dev/reference/frame-pipeline.md#step-counters
# The frame number the shaders take as time, in game steps.
def _step_frame_emit(mod, row):
    return _step_seconds_emit(mod, row, 'step_rate_frame_bits')


# doc: docs/dev/reference/frame-pipeline.md#movements-by-the-step
# kind of STEP_PART_SITES: (the register file of the result, the runtime's function, its arguments); {r} is the result's
# register. The player or the ball is in x19: its old speed at +0x20, the ball's phase at +0x40, the 64ths of its pass
# at +0x41; x23 is what is left of the ball's step.
_OLD, _PHASE, _USED = ('LD32(c->x[19] + 0x20ull)', '(uint32_t)LD8(c->x[19] + 0x40ull)',
                       '(uint32_t)LD8(c->x[19] + 0x41ull)')
# The frame of a stroke's contact, of the player in x20: none in a serve (+0x1DC, it has its own count), a dive's
# (+0x200, +0x1F0), a special shot's (+0x215, +0x21C), else the stroke's (+0x17E, -1: none).
_CONTACT = ('(LD8(c->x[20] + 0x1dcull) ? 0u : LD32(c->x[20] + 0x200ull) ? LD32(c->x[20] + 0x1f0ull) : '
            'LD8(c->x[20] + 0x215ull) ? LD32(c->x[20] + 0x21cull) : (uint32_t)(int16_t)LD16(c->x[20] + 0x17eull))')
STEP_PARTS = {
    'ease': ('v', 'step_rate_ease_bits', ('VS32({r})',)),
    'ease4': ('v4', 'step_rate_ease_bits', ('VS32({r})',)),
    'keep': ('v', 'step_rate_keep_bits', ('VS32({r})',)),
    'push': ('v', 'step_rate_push_bits', ('VS32({r})',)),
    'per4': ('v4', 'step_rate_per_bits', ('VS32({r})',)),
    'part': ('v', 'step_rate_seconds_bits', ('VS32({r})',)),
    'count': ('v', 'step_rate_count_bits', ('VS32({r})', 'VS32(1)')),
    'chance': ('x', 'step_rate_chance', ('(uint32_t)c->x[{r}]',)),
    'record': ('x', 'step_rate_record', ('(uint32_t)c->x[{r}]', '(uint32_t)c->x[9]')),
    'replay': ('x', 'step_rate_replay', ('(uint32_t)c->x[{r}]',)),
    'again': ('x', 'step_rate_again', ('(uint32_t)c->x[{r}]',)),
    'begin': ('x', 'step_rate_begin', ('(uint32_t)c->x[{r}]',)),
    'own': ('v', 'step_rate_own_bits', ('VS32({r})',)),
    'squash-x': ('v', 'step_rate_moved_bits', ('VS32({r})', 'VS32(8)', 'VS32(5)')),
    'squash-yz': ('v', 'step_rate_moved_bits', ('VS32({r})', 'VS32(8)', 'VS32(1)')),
    'walk-speed': ('v', 'step_rate_walk_speed', (_OLD, 'VS32({r})')),
    'walk-place': ('v', 'step_rate_walk_place', ('VS32({r})', 'VS32(0)', _OLD, 'VS32(1)')),
    'walk-cut': ('v', 'step_rate_walk_cut', ('VS32({r})', _OLD, 'VS32(1)')),
    'swing': ('v', 'step_rate_swing', ('VS32({r})', 'VS32(1)', _CONTACT)),
    'swing-serve': ('v', 'step_rate_swing', ('VS32({r})', 'VS32(1)', '9u')),
    'ball-wait': ('x', 'step_rate_ball_wait', ('(uint32_t)c->x[{r}]', _USED)),
    'ball-owed': ('x', 'step_rate_ball_owed', ('(uint32_t)c->x[{r}]', '(uint32_t)c->x[23]')),
    'ball-used': ('x', 'step_rate_ball_used', ('(uint32_t)c->x[{r}]',)),
    'ball-moved': ('v', 'step_rate_ball_moved', ('VS32({r})', _USED)),
    'ball-still': ('x', 'step_rate_ball_still', ('(uint32_t)c->x[{r}]', _PHASE, _USED)),
}


# doc: docs/dev/reference/frame-pipeline.md#movements-by-the-step
# The instruction, then its result for a part of a game step.
def _step_part_emit(mod, row):
    for off, _, kind, r in row:
        regs_, name, args = STEP_PARTS[kind]
        call = f'{name}({", ".join(a.format(r=r) for a in args)})'
        out = (f'{{ uint32_t k = {call}; VW(vu32, 1, {r}, (vu32){{}} + k); }}' if regs_ == 'v4' else
               f'c->{regs_}[{r}] = {call};')

        proto = f'{name}({", ".join(["uint32_t"] * len(args))})'

        def store(code, out=out, proto=proto):
            return f'{code} {{ extern uint32_t {proto}; {out} }}'
        yield mod.base + off, Site(store=store)


# doc: docs/dev/reference/frame-pipeline.md#movements-by-the-step
# A pass of the ball's step that ends no game step passes by the hold's countdown while it runs.
def _step_hold_emit(mod, row):
    leave, rejoin = (mod.base + off for off in row)
    yield leave, Site(rejoin=rejoin, before=lambda spill: (
        '    { extern int step_rate_ball_holds(uint32_t, uint32_t, uint32_t); if (step_rate_ball_holds('
        f'(uint32_t)LD8(c->x[19] + 0x199ull), {_PHASE}, {_USED})) {{ goto L_{rejoin:x}; }} }}'))


# doc: docs/dev/reference/frame-pipeline.md#whole-steps
def _step_whole_emit(mod, row):
    speed = hx(mod.base + row[0])
    for leave, done in row[1]:
        r = mod.base + done
        yield mod.base + leave, Site(rejoin=r, before=lambda spill, r=r: (
            '    { extern int step_rate_whole_begin(uint32_t *); '
            f'if (step_rate_whole_begin((uint32_t *)(uintptr_t){speed})) {{ goto L_{r:x}; }} }}'))
        yield r, Site(before=lambda spill: ('    { extern void step_rate_whole_end(uint32_t *); '
                                            f'step_rate_whole_end((uint32_t *)(uintptr_t){speed}); }}'))


# doc: docs/dev/reference/frame-pipeline.md#ordinary-matches
def _step_kind_emit(mod, row):
    adventure, special, kind, mode, flags_, replay = (hx(mod.base + off) for off in row[1:])
    yield mod.base + row[0], Site(before=lambda spill: (
        '    { extern void step_rate_kind(uint64_t, uint64_t, uint32_t, uint32_t, uint32_t, uint32_t); '
        'step_rate_kind('
        f'LD64({adventure}), LD64({special}), LD32({kind}), LD32({mode}), LD16({flags_}), LD8({replay})); }}'))


# doc: docs/dev/reference/input.md#hit-vibration
def _match_step_emit(mod, row):
    where = ', '.join(hx(mod.base + off) for off in row[2:])
    yield mod.base + row[0], Site(before=lambda spill: (
        '    { extern void match_events_step(uint64_t, uint64_t, uint64_t, uint64_t); '
        f'match_events_step({where}); }}'))


# doc: docs/dev/reference/saves.md#a-save-the-game-cannot-read
def _save_refused_emit(mod, row):
    yield mod.base + row, Site(before=lambda spill: '    { extern void save_refused(void); save_refused(); }')


# doc: docs/dev/reference/audio.md#sound-groups
# The volume loaded for a sound times the gain of the group its number is in; the sound itself says when one starts.
def _sound_gain_emit(mod, row):
    for off, reg, number, serial in row:
        def store(code, reg=reg, number=number, serial=serial):
            gain = (rf'\1sound_group_gain_bits(\2, LD32(c->x[{reg}] + {hx(number)}), c->x[{reg}], '
                    rf'LD32(c->x[{reg}] + {hx(serial)}))')
            return ('{ extern uint32_t sound_group_gain_bits(uint32_t, uint32_t, uint64_t, uint32_t); '
                    + FLOAT_LOAD.sub(gain, code) + ' }')
        yield mod.base + off, Site(store=store)


# doc: docs/dev/reference/fonts.md#changed-while-the-game-runs
# The glyph cache's error, then the runtime's answer: full after a change of the button icons.
def _glyph_cache_emit(mod, row):
    off, result = row
    yield mod.base + off, Site(store=lambda code: (
        f'{code} {{ extern uint32_t glyph_cache_full(uint32_t); c->x[{result}] = '
        f'glyph_cache_full((uint32_t)c->x[{result}]); }}'))


# doc: docs/dev/reference/fonts.md#button-pictures-in-texts
# The place in the list of button pictures, or the address of its entry: the runtime's picture for that button.
def _text_icon_emit(mod, row):
    for off, _word, result, source in row:
        def store(code, result=result, source=source):
            if source is None:
                new = f'c->x[{result}] = text_icon((uint32_t)c->x[{result}]);'
            else:
                place = f'(uint32_t)c->x[{source}] - 0x80'
                new = f'c->x[{result}] += 8 * ((uint64_t)text_icon({place}) - (uint32_t)({place}));'
            return f'{code} {{ extern uint32_t text_icon(uint32_t); {new} }}'
        yield mod.base + off, Site(store=store)


# doc: docs/dev/reference/vi.md#wide-pictures
# The game's answer to "is this layer drawn in a 16:9 viewport", then the runtime's for its kind.
def _layer_shape_emit(mod, row):
    for off, result, layer, kind, done, got, views in row:
        def store(code, result=result, layer=layer, kind=kind, got=got, views=views):
            count = f'LD32(LD64(LD64({hx(mod.base + got)})) + {hx(views)})'
            return (f'{code} {{ extern uint32_t layer_shape(uint32_t, uint32_t, uint32_t); c->x[{result}] = '
                    f'layer_shape(LD32(c->x[{layer}] + {hx(kind)}), (uint32_t)c->x[{result}], {count}); }}')
        yield mod.base + off, Site(store=store)
        yield mod.base + done, Site(before=lambda spill: '    { extern void layer_done(void); layer_done(); }')


# doc: docs/dev/reference/vi.md#wide-pictures
# The rectangle a layer is centred in: the runtime's for a layer both players share.
def _layer_rect_emit(mod, row):
    for off, field in row:
        def store(code, field=field):
            return ('{ extern uint32_t layer_rect_bits(uint32_t, uint32_t); '
                    + FLOAT_LOAD.sub(rf'\1layer_rect_bits(\2, {field})', code) + ' }')
        yield mod.base + off, Site(store=store)


# doc: docs/dev/reference/vi.md#wide-pictures
# The view a layer belongs to: none for a layer both players share.
def _layer_side_emit(mod, row):
    for off, result in row:
        def store(code, result=result):
            return (f'{code} {{ extern uint32_t layer_side(uint32_t); c->x[{result}] = '
                    f'layer_side((uint32_t)c->x[{result}]); }}')
        yield mod.base + off, Site(store=store)


# doc: docs/dev/reference/vi.md#wide-pictures
# The width a place in the 2D is worked out from: the middle 16:9's in a wider picture.
def _hud_width_emit(mod, row):
    def store(code):
        return ('{ extern uint32_t hud_width(uint32_t); ' + WORD_LOAD.sub(r'\1hud_width(\2)', code) + ' }')
    for off in row:
        yield mod.base + off, Site(store=store)


# doc: docs/dev/reference/vi.md#wide-pictures
# A 3D pane's distance from the centre or its width, scaled to the middle 16:9.
def _pane_scale_emit(mod, row):
    for off, result, width, height in row:
        def store(code, result=result, width=width, height=height):
            return (f'{code} {{ extern uint32_t pane_scale_bits(uint32_t, uint32_t, uint32_t); c->v[{result}] = '
                    f'pane_scale_bits(VS32({result}), VS32({width}), VS32({height})); }}')
        yield mod.base + off, Site(store=store)


# doc: docs/dev/reference/vi.md#wide-pictures
# The runtime's commands before and after a full-screen movie's draw.
def _movie_draw_emit(mod, row):
    jumps, (reg, offset), way_out = row
    for off in jumps:
        yield mod.base + off, Site(before=lambda spill: (
            f'    {{ extern void nvn_movie_begin(Cpu *, uint64_t); {spill}'
            f'nvn_movie_begin(c, LD64(c->x[{reg}] + {hx(offset)})); }}'))
    yield mod.base + way_out, Site(before=lambda spill: (
        f'    {{ extern void nvn_movie_end(Cpu *); {spill}nvn_movie_end(c); }}'))


# doc: docs/dev/reference/vi.md#wide-pictures
# The runtime's viewports around the call that draws one text pane.
def _banner_text_emit(mod, row):
    off, reg, offset = row
    for drawn in (0, 1):
        yield mod.base + off + 4 * drawn, Site(before=lambda spill, drawn=drawn: (
            f'    {{ extern void nvn_banner_text(Cpu *, uint64_t, int); {spill}'
            f'nvn_banner_text(c, LD64(c->x[{reg}] + {hx(offset)}), {drawn}); }}'))


# doc: docs/dev/reference/frame-pipeline.md#step-counters
# A step counter's add or sub of #1: on a step that begins no game step (above 60 steps a second) the same instruction
# with immediate 0 (imm12 and its shift cleared).
def _tick_wrap(repl, orig, tick='rt_step_tick'):
    return (f'    {{ extern int {tick}; if (!__atomic_load_n(&{tick}, __ATOMIC_RELAXED)) '
            f'{{ {repl} }} else {{ {orig} }} }}')


def _tick_sites_emit(mod, row):
    for off in row:
        a = mod.base + off
        yield a, Site(words=(mod.word(a) & ~(0x1FFF << 10),), wrap=_tick_wrap)


# doc: docs/dev/reference/frame-pipeline.md#movements-by-the-step
# The same for a counter whose resting value acts: there the game's instruction runs on every step.
def _rest_sites_emit(mod, row):
    for off in row:
        a = mod.base + off
        w = mod.word(a)
        live = f'(int32_t)c->x[{(w >> 5) & 31}] {">" if w >> 30 & 1 else ">="} 0'
        yield a, Site(words=(w & ~(0x1FFF << 10),), wrap=lambda repl, orig, live=live: (
            f'    {{ extern int rt_step_tick; if (!__atomic_load_n(&rt_step_tick, __ATOMIC_RELAXED) && {live}) '
            f'{{ {repl} }} else {{ {orig} }} }}'))


# doc: docs/dev/reference/frame-pipeline.md#step-counters
# A stretch of step-counting code a step that begins no game step passes by.
def _tick_bypasses_emit(mod, row):
    for leave, rejoin in row:
        r = mod.base + rejoin
        yield mod.base + leave, Site(
            rejoin=r,
            before=lambda spill, r=r: ('    { extern int rt_step_tick; if (!__atomic_load_n(&rt_step_tick, '
                                       f'__ATOMIC_RELAXED)) {{ goto L_{r:x}; }} }}'))


# doc: docs/dev/reference/audio.md#sounds-by-the-step
# The pass of the sound: whether the step's job asked for it, and its counts, which stand still in a pass that begins no
# game step.
def _step_sound_emit(mod, row):
    sent, start, ticks, ones = row
    yield mod.base + sent, Site(before=lambda spill: (
        '    { extern void step_rate_sound_sent(void); step_rate_sound_sent(); }'))
    yield mod.base + start, Site(before=lambda spill: (
        '    { extern void step_rate_sound_begin(void); step_rate_sound_begin(); }'))
    for off in ticks:
        a = mod.base + off
        yield a, Site(words=(mod.word(a) & ~(0x1FFF << 10),),
                      wrap=lambda repl, orig: _tick_wrap(repl, orig, 'rt_sound_tick'))
    for off, reg in ones:
        yield mod.base + off, Site(store=lambda code, reg=reg: (
            f'{code} {{ extern int rt_sound_tick; if (!__atomic_load_n(&rt_sound_tick, __ATOMIC_RELAXED)) '
            f'c->v[{reg}] = 0; }}'))


# (name, table, its check, the emitter's stat, the sites a row emits, its emit function): every table keyed by a
# module's build id whose rows the generator emits; the emitter counts each site under its table's stat (gen.py's
# manifest)
TABLES = (
    ('SCENE_SCALE_GATES', SCENE_SCALE_GATES, _scale_gate, 'scene_scale_gates', lambda row: 1, _scale_gate_emit),
    ('DRAW_SKIP_SITES', DRAW_SKIP_SITES, _draw_skip, 'draw_skip_sites',
     lambda row: (row[0] is not None) + (row[1] is not None), _draw_skip_emit),
    ('FRAME_LIMITERS', FRAME_LIMITERS, _limiter, 'frame_limiters', lambda row: 1, _limiter_emit),
    ('STEP_SCALE_SITES', STEP_SCALE_SITES, _step_scale, 'step_scale_sites', len, _step_scale_emit),
    ('STEP_SECONDS_SITES', STEP_SECONDS_SITES, _step_seconds, 'step_seconds_sites', len, _step_seconds_emit),
    ('STEP_FRAME_SITES', STEP_FRAME_SITES, _step_frame, 'step_frame_sites', len, _step_frame_emit),
    ('STEP_PART_SITES', STEP_PART_SITES, _step_part, 'step_part_sites', len, _step_part_emit),
    ('STEP_REST_SITES', STEP_REST_SITES, _rest_sites, 'step_rest_sites', len, _rest_sites_emit),
    ('STEP_HOLD_SITES', STEP_HOLD_SITES, _step_hold, 'step_hold_sites', lambda row: 1, _step_hold_emit),
    ('STEP_WHOLE_SITES', STEP_WHOLE_SITES, _step_whole, 'step_whole_sites', lambda row: 2 * len(row[1]),
     _step_whole_emit),
    ('STEP_KIND_SITES', STEP_KIND_SITES, _step_kind, 'step_kind_sites', lambda row: 1, _step_kind_emit),
    ('MATCH_STEP_SITES', MATCH_STEP_SITES, _match_step, 'match_step_sites', lambda row: 1, _match_step_emit),
    ('SAVE_REFUSED_SITES', SAVE_REFUSED_SITES, _save_refused, 'save_refused_sites', lambda row: 1, _save_refused_emit),
    ('SOUND_GAIN_SITES', SOUND_GAIN_SITES, _sound_gain, 'sound_gain_sites', len, _sound_gain_emit),
    ('GLYPH_CACHE_SITES', GLYPH_CACHE_SITES, _glyph_cache, 'glyph_cache_sites', lambda row: 1, _glyph_cache_emit),
    ('TEXT_ICON_SITES', TEXT_ICON_SITES, _text_icon, 'text_icon_sites', len, _text_icon_emit),
    ('LAYER_SHAPE_SITES', LAYER_SHAPE_SITES, _layer_shape, 'layer_shape_sites',
     lambda row: 2 * len(row), _layer_shape_emit),
    ('LAYER_RECT_SITES', LAYER_RECT_SITES, _layer_rect, 'layer_rect_sites', len, _layer_rect_emit),
    ('LAYER_SIDE_SITES', LAYER_SIDE_SITES, _layer_side, 'layer_side_sites', len, _layer_side_emit),
    ('HUD_WIDTH_SITES', HUD_WIDTH_SITES, _hud_width, 'hud_width_sites', len, _hud_width_emit),
    ('PANE_SCALE_SITES', PANE_SCALE_SITES, _pane_scale, 'pane_scale_sites', len, _pane_scale_emit),
    ('MOVIE_DRAW_SITES', MOVIE_DRAW_SITES, _movie_draw, 'movie_draw_sites',
     lambda row: len(row[0]) + 1, _movie_draw_emit),
    ('BANNER_TEXT_SITES', BANNER_TEXT_SITES, _banner_text, 'banner_text_sites', lambda row: 2, _banner_text_emit),
    ('STEP_TICK_SITES', STEP_TICK_SITES, _tick_sites, 'step_tick_sites', len, _tick_sites_emit),
    ('STEP_SOUND_SITES', STEP_SOUND_SITES, _step_sound, 'step_sound_sites',
     lambda row: 2 + len(row[2]) + len(row[3]), _step_sound_emit),
    ('STEP_TICK_BYPASSES', STEP_TICK_BYPASSES, _tick_bypasses, 'step_tick_bypasses', len, _tick_bypasses_emit),
)


def rows(build_id):
    """{table name: row} of every table with a row for this build id: what the generator emits for the module, and
    what it hands its workers (a plain dict, so a test's rows reach them too)."""
    return {name: table[build_id] for name, table, *_ in TABLES if build_id in table}


def check(mod, starts, patched=(), rows_=None):
    """Every site row of the module (rows_: rows(); None: its build id's) checked against it; PatchError names the
    table and the offset."""
    r = rows(getattr(mod.exe, 'build_id', '')) if rows_ is None else rows_
    m = _Module(mod, starts, patched)
    for name, _table, check_row, *_ in TABLES:
        if name in r:
            check_row(m, r[name])


def missing(rows_):
    """The names of the tables without a row in rows_."""
    return [name for name, *_ in TABLES if name not in rows_]


def expected(rows_):
    """{emitter stat: the sites rows_ emit}, every table's stat (0 without a row)."""
    return {stat: count(rows_[name]) if name in rows_ else 0 for name, _table, _check, stat, count, _emit in TABLES}


def emitted(mod, rows_):
    """{guest address: Site} of every row in rows_ (check() passed them), each Site counted under its table's stat."""
    out = {}
    for name, _table, _check, stat, _count, emit in TABLES:
        for a, site in emit(mod, rows_[name]) if name in rows_ else ():
            out[a] = site._replace(stat=stat)
    return out
