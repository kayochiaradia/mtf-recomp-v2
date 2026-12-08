"""The SDK's IPC client proxies, read out of `sdk`: every interface it can talk to, every command id each interface
can send, and the shape of each request.

Why: decision 0004 answers the system services at the IPC boundary, so the work list of the host is "which
(interface, command) can this SDK send", not the list of imported names. The SDK's client side is generated C++
(nn::sf): one proxy class per interface, with RTTI, one virtual method per command. In SDK 20.5.17 a method is a
thunk that loads the command id into an argument register and jumps to a request builder shared by every command of
the same signature; the builder writes the HIPC header, `SFCI` and the id into the thread's message buffer and calls
the SendSyncRequest wrapper. So:
  - an interface is a vtable whose type name is `...CmifProxy<Interface, ...>...` (the name gives the interface);
  - a builder is a function holding the `SFCI` constant; run in Unicorn over made-up arguments until its SVC, it
    shows the message it builds: which argument carries the command id (or the id itself), the message type, the
    process id flag, the handle and buffer descriptors, the raw size, whether it is a domain message;
  - a command is a vtable slot that reaches a builder with a constant in the builder's id register.
docs/dev/reference/system-surface.md#how-the-surface-is-recovered says what this misses.

Usage: from sf_proxies import survey; proxies, builders = survey(code)   (code: sf_code.Code of `sdk`)
"""

from __future__ import annotations

import re
import struct
from dataclasses import dataclass, field

import numpy as np
from sf_code import Code, sext

SFCI = 0x49434653
FIRST_COMMAND_SLOT = 4     # slots 0-3 are nn::sf::IServiceObject's own (AddReference, Release and two queries)
EMU_LIMIT = 400_000        # instructions before a run is given up
IMG_BASE = 0x7000E00000    # recomp/layout.py's slot for sdk; any free address would do
STUB, FAKE_VT, FAKE_SESSION, FAKE_THIS = 0x20000000, 0x20010000, 0x20020000, 0x20030000
TLS, STACK, END, SELF = 0x21000000, 0x22000000, 0x23000000, 0x24000000
# What the arguments hold in a run, as (base, step, second base): argument i is base + i * step. FAR: each points at
# its own zeroed megabyte. NEAR: small numbers, for the builders that check their arguments as buffer sizes against
# the session's pointer buffer (they still read as pointers: the first 64 KiB are mapped and zero). Every function is
# run with both bases of a kind: an id that follows the argument is a parameter, one that stays is the function's own.
# OBJECT: each points into a region whose every word is the region's own address, so that whatever a method does
# with an argument that is an object (read its vtable, a smart pointer to it, call a method) ends in a call into
# the region, which returns (Emulator._self_call).
FAR, NEAR, OBJECT = (0x30000000, 0x00100000, 0x08000000), (0x1E00, 0x10, 0x400), (SELF + 0x1000, 0x100, 0x4000)
ARGS = 24                  # arguments given a value: x1-x7 and 16 stack slots
RESULT = 0x2F000000
HANDLE = 0x1234


@dataclass
class Shape:
    """One request as its builder writes it."""
    id_arg: int | None = None        # the argument register (1-7), or stack slot (8+), that carries the command id
    id_const: int | None = None      # or the id itself, when the builder holds it
    msg_type: int = 0                # HIPC type: 4 Request, 6 RequestWithContext, 5/7 Control
    domain: bool = False
    send_pid: bool = False
    copy: int = 0
    move: int = 0
    x: int = 0
    a: int = 0
    b: int = 0
    w: int = 0
    c: int = 0                       # the C flag: 0 none, 1 inline, 2 one buffer, n+2 n buffers
    in_objects: int = 0              # domain objects sent
    in_size: int = 0                 # bytes of arguments after the CMIF header
    user_buffer: bool = False        # sent with SendSyncRequestWithUserBuffer
    tipc: bool = False               # a TIPC message: no CMIF header, the command id is the type minus 16

    def text(self) -> str:
        parts = ["TIPC" if self.tipc else f"type {self.msg_type}", f"in {self.in_size:#x}"]
        parts += [f"{k}{v}" for k, v in (("X", self.x), ("A", self.a), ("B", self.b), ("W", self.w)) if v]
        if self.c:
            parts.append(f"C{self.c}")
        parts += [f"{v} {k}" for k, v in (("copy", self.copy), ("move", self.move), ("obj", self.in_objects)) if v]
        flags = (("pid", self.send_pid), ("domain", self.domain), ("user-buffer", self.user_buffer))
        parts += [k for k, v in flags if v]
        return ", ".join(parts)


@dataclass
class Command:
    slot: int                        # index in the vtable
    fn: int                          # the method's address
    cmd: int | None                  # the command id (None: the slot reaches no builder this survey could read)
    shape: Shape | None = None
    children: list[str] = field(default_factory=list)   # interfaces whose proxy the method can create
    how: str = ""                    # "thunk", "builder", "emulated", or why it is unresolved


@dataclass
class Proxy:
    interface: str
    type_name: str
    vtable: int                      # address of slot 0
    slots: list[int]
    commands: list[Command] = field(default_factory=list)


# ---- names

def interface_of(type_name: str) -> str:
    """`nn::ns::IName` from a proxy's mangled type name: the first template argument of CmifProxy. S_ is `nn` and S0_
    `nn::sf` in every name of this family (they start `N2nn2sf...`); another substitution is left as written."""
    m = re.search(r"CmifProxy(?:Impl)?I(N.*)", type_name)
    if not m:
        return type_name
    s, parts, i = m.group(1), [], 1
    if s.startswith("S_", i):
        parts, i = ["nn"], i + 2
    elif s.startswith("S0_", i):
        parts, i = ["nn", "sf"], i + 3
    elif re.match(r"S[0-9A-Z]+_", s[i:]):
        sub = re.match(r"S[0-9A-Z]+_", s[i:]).group(0)
        parts, i = [f"<{sub}>"], i + len(sub)
    while i < len(s) and s[i].isdigit():
        j = i
        while s[j].isdigit():
            j += 1
        n = int(s[i:j])
        parts.append(s[j:j + n])
        i = j + n
    return "::".join(parts)


# ---- vtables

# doc: docs/dev/reference/system-surface.md#how-the-surface-is-recovered
def find_proxies(code: Code) -> list[Proxy]:
    """Every proxy class with a vtable: a type_info whose name holds `CmifProxy`, and the vtable group that points at
    it with offset-to-top 0 (the primary one; the secondary groups of the other bases repeat the methods as thunks)."""
    names: dict[int, str] = {}
    ptr = code.pointers()
    for slot, target in ptr.items():
        s = code.cstr(target, 4096)
        if s and s.startswith(b"N2nn") and b"CmifProxy" in s:
            names[slot - 8] = s.decode("ascii", "replace")
    out = []
    for slot, target in sorted(ptr.items()):
        if target not in names or slot - 8 in ptr or code.image[slot - 8:slot] != bytes(8):
            continue
        fns, a = [], slot + 8
        while a in ptr and code.in_text(ptr[a]):
            fns.append(ptr[a])
            a += 8
        if fns:
            out.append(Proxy(interface_of(names[target]), names[target], slot + 8, fns))
    return out


def svc_wrappers(code: Code) -> dict[int, int]:
    """SVC number -> the function that holds its `svc` instruction (the SDK has one wrapper per number)."""
    w = code.words
    return {int(w[i]) >> 5 & 0xFFFF: code.func_of(code.lo + 4 * int(i))
            for i in np.flatnonzero((w & 0xFFE0001F) == 0xD4000001).tolist()}


def find_builders(code: Code) -> list[int]:
    """The functions that write a request: those that hold the `SFCI` constant (MOVZ #0x4653 then MOVK #0x4943,
    LSL 16), and every caller of a function that calls the SendSyncRequest wrappers directly (the three send helpers
    of nn::sf::hipc and of the TIPC clients), which also finds the requests that are not CMIF."""
    w = code.words
    hit = np.flatnonzero(((w[:-1] & 0x7FFFFFE0) == (0x52800000 | (SFCI & 0xFFFF) << 5))
                         & ((w[1:] & 0x7FFFFFE0) == (0x72A00000 | (SFCI >> 16) << 5)))
    out = {code.func_of(code.lo + 4 * int(i)) for i in hit}
    wrappers = svc_wrappers(code)
    send = {wrappers[n] for n in (0x21, 0x22) if n in wrappers}
    helpers = {f for f, callees in code.calls.items() if callees & send}
    out |= {f for f, callees in code.calls.items() if callees & helpers}
    return sorted(out - helpers - send)


# ---- messages

# doc: docs/dev/reference/system-surface.md#request-shapes
def parse_message(msg: bytes) -> tuple[int | None, Shape]:
    """(command id, shape) of a HIPC request: a CMIF message (`SFCI` where the headers say the raw data starts, after
    a domain header or not), or a TIPC one (type 16 and up: the id is the type minus 16). None for anything else."""
    w0, w1 = struct.unpack_from("<II", msg, 0)
    sh = Shape(msg_type=w0 & 0xFFFF, x=w0 >> 16 & 15, a=w0 >> 20 & 15, b=w0 >> 24 & 15, w=w0 >> 28, c=w1 >> 10 & 15)
    raw_words, off = w1 & 0x3FF, 8
    if sh.msg_type >= 16:
        sh.tipc, sh.in_size = True, raw_words * 4
        if w1 >> 31:
            h = struct.unpack_from("<I", msg, off)[0]
            sh.send_pid, sh.copy, sh.move = bool(h & 1), h >> 1 & 15, h >> 5 & 15
        return sh.msg_type - 16, sh
    if w1 >> 31:
        h = struct.unpack_from("<I", msg, off)[0]
        sh.send_pid, sh.copy, sh.move = bool(h & 1), h >> 1 & 15, h >> 5 & 15
        off += 4 + (8 if sh.send_pid else 0) + 4 * (sh.copy + sh.move)
    off += 8 * sh.x + 12 * (sh.a + sh.b + sh.w)
    data = (off + 15) & ~15
    payload = raw_words * 4 - 16                       # the raw data without its 16 bytes of padding
    if data + 16 > len(msg):
        return None, sh
    if struct.unpack_from("<I", msg, data)[0] != SFCI:
        if data + 32 <= len(msg) and struct.unpack_from("<I", msg, data + 16)[0] == SFCI:
            sh.domain = True
            sh.in_objects = msg[data + 1]
            payload = struct.unpack_from("<H", msg, data + 2)[0]
            data += 16
        else:
            return None, sh
    sh.in_size = max(payload - 16, 0)
    if not sh.domain and sh.c >= 2:                    # the u16 sizes of the C buffers end the raw data
        sh.in_size = max(sh.in_size - ((2 * (sh.c - 2 if sh.c > 2 else 1) + 3) & ~3), 0)
    return struct.unpack_from("<Q", msg, data + 8)[0] & 0xFFFFFFFF, sh


# ---- emulation

class Emulator:
    """`sdk` relocated at IMG_BASE in Unicorn, set up so that a proxy method or a builder runs to its SVC: `this`
    is an object whose every word points at a session object whose every virtual method returns a handle; every
    argument points at its own zeroed region; a null pointer and unmapped data read as zero."""

    def __init__(self, code: Code):
        import unicorn  # noqa: PLC0415  (a dev dependency: the gate needs it, a plain import of this file does not)
        import unicorn.arm64_const as uca  # noqa: PLC0415

        self.code, self.uca, self.unicorn = code, uca, unicorn
        uc = self.uc = unicorn.Uc(unicorn.UC_ARCH_ARM64, unicorn.UC_MODE_ARM)
        uc.ctl_set_cpu_model(uca.UC_CPU_ARM64_MAX)      # PAC and the other v8.x instructions this SDK uses
        img = bytearray(code.image)
        for slot, target in code.rel.items():
            struct.pack_into("<Q", img, slot, IMG_BASE + target)
        for slot, (_name, value) in code.symslot.items():
            struct.pack_into("<Q", img, slot, IMG_BASE + value if value is not None else STUB + 8)
        self.size = (len(img) + 0xFFF) & ~0xFFF
        self.pristine = bytes(img) + bytes(self.size - len(img))
        uc.mem_map(IMG_BASE, self.size)
        uc.mem_write(IMG_BASE, self.pristine)
        for base in (0, STUB, FAKE_VT, FAKE_SESSION, FAKE_THIS, TLS, SELF):
            uc.mem_map(base, 0x10000)
        uc.mem_map(STACK, 0x100000)
        # STUB: `mov w0, #HANDLE; ret` (a session's virtual methods); STUB + 8: `mov x0, #0; ret` (an import)
        uc.mem_write(STUB, struct.pack("<4I", 0x52800000 | HANDLE << 5, 0xD65F03C0, 0xD2800000, 0xD65F03C0))
        # every word of the session object is a vtable pointer whose low 16 bits also read as a large pointer-buffer
        # size (a builder refuses to send when its X descriptors do not fit the session's pointer buffer)
        self.fixed = {FAKE_VT: struct.pack("<Q", STUB) * 0x2000,
                      FAKE_SESSION: struct.pack("<Q", FAKE_VT + 0xF000) * 0x2000,
                      FAKE_THIS: struct.pack("<Q", FAKE_SESSION) * 0x2000, 0: bytes(0x10000),
                      # the thread's nn::os::ThreadType pointer (TLS + 0x1F8) names a zeroed object further up
                      TLS: bytes(0x1F8) + struct.pack("<Q", TLS + 0x4000) + bytes(0x10000 - 0x200),
                      SELF: struct.pack("<Q", SELF) * 0x2000}
        self.extra: set[int] = set()       # pages mapped on demand
        self.dirty: set[int] = set()       # image pages written
        self.message: bytes | None = None
        self.user_buffer = False
        uc.hook_add(unicorn.UC_HOOK_MEM_READ_UNMAPPED | unicorn.UC_HOOK_MEM_WRITE_UNMAPPED, self._unmapped)
        uc.hook_add(unicorn.UC_HOOK_MEM_WRITE, self._write, begin=IMG_BASE, end=IMG_BASE + self.size)
        uc.hook_add(unicorn.UC_HOOK_INTR, self._intr)
        uc.hook_add(unicorn.UC_HOOK_CODE, self._self_call, begin=SELF, end=SELF + 0x10000)

    def _unmapped(self, uc, _access, addr, _size, _value, _data):
        page = addr & ~0xFFFF
        if page in self.extra or not 0x10000 <= addr < 1 << 47:
            return False
        try:
            uc.mem_map(page, 0x10000)
        except self.unicorn.UcError:
            return False
        self.extra.add(page)
        return True

    def _write(self, _uc, _access, addr, _size, _value, _data):
        self.dirty.add((addr - IMG_BASE) & ~0xFFF)

    def _self_call(self, uc, _addr, _size, _data):
        """A call into the self-pointing region (a method of an argument object): return the region, which reads
        as an object again (a builder asks an object it sends for its proxy, and that for its object id)."""
        uc.reg_write(self.uca.UC_ARM64_REG_X0, SELF)
        uc.reg_write(self.uca.UC_ARM64_REG_PC, uc.reg_read(self.uca.UC_ARM64_REG_LR))

    def _intr(self, uc, _intno, _data):
        uca = self.uca
        pc = uc.reg_read(uca.UC_ARM64_REG_PC)
        word = struct.unpack("<I", uc.mem_read(pc - 4, 4))[0]
        num = word >> 5 & 0xFFFF if word & 0xFFE0001F == 0xD4000001 else -1
        if num == 0x21:
            self.message = bytes(uc.mem_read(TLS, 0x100))
            if self.message[0] in (5, 7):
                # a control request first (a method that sizes its buffers asks QueryPointerBufferSize): answer it
                # with success and a large size, and go on to the request the method is there to send
                uc.mem_write(TLS, struct.pack("<II8xIIIIQ", 0, 6, 0x4F434653, 0, 0, 0, 0x8000))
                uc.reg_write(uca.UC_ARM64_REG_X0, 0)
                self.message = None
                return
        elif num == 0x22:
            at, size = uc.reg_read(uca.UC_ARM64_REG_X0), uc.reg_read(uca.UC_ARM64_REG_X1)
            self.message, self.user_buffer = bytes(uc.mem_read(at, min(max(size, 0x100), 0x2000))), True
        elif num >= 0:
            uc.reg_write(uca.UC_ARM64_REG_X0, 0)     # any other SVC on the way: success, and go on
            return
        uc.emu_stop()

    def run(self, fn: int, base: int = FAR[0], step: int = FAR[1]) -> bytes | None:
        """The message fn sends first (None: it stopped, faulted or ran out before any SendSyncRequest). Argument i
        (registers x1-x7, then the stack) holds base + i * step."""
        uc, uca = self.uc, self.uca
        for off in self.dirty:
            uc.mem_write(IMG_BASE + off, self.pristine[off:off + 0x1000])
        self.dirty.clear()
        for page in self.extra:
            uc.mem_write(page, bytes(0x10000))
        for at, data in self.fixed.items():
            uc.mem_write(at, data)
        uc.mem_write(STACK, bytes(0x100000))
        sp = STACK + 0x80000
        uc.mem_write(sp, b"".join(struct.pack("<Q", base + i * step) for i in range(8, ARGS)))
        uc.reg_write(uca.UC_ARM64_REG_X0, FAKE_THIS + 0x1000)
        for i in range(1, 29):
            uc.reg_write(uca.UC_ARM64_REG_X0 + i, base + i * step if i < 8 else 0)
        uc.reg_write(uca.UC_ARM64_REG_X8, RESULT)   # the indirect result pointer, when used
        uc.reg_write(uca.UC_ARM64_REG_X29, 0)
        uc.reg_write(uca.UC_ARM64_REG_LR, END)
        uc.reg_write(uca.UC_ARM64_REG_SP, sp)
        uc.reg_write(uca.UC_ARM64_REG_TPIDRRO_EL0, TLS)
        uc.reg_write(uca.UC_ARM64_REG_TPIDR_EL0, TLS + 0x8000)
        self.message, self.user_buffer = None, False
        try:
            uc.emu_start(IMG_BASE + fn, END, count=EMU_LIMIT)
        except self.unicorn.UcError:
            pass
        return self.message

    def shape_of(self, fn: int) -> tuple[int | None, Shape | None]:
        """(command id as sent, shape) of the request fn builds; the id is an argument's sentinel when fn takes it as
        a parameter, which Shape.id_arg then names."""
        for kind in (FAR, NEAR, OBJECT):
            seen = []
            for base, step in ((kind[0], kind[1]), (kind[0] + kind[2], kind[1])):
                msg = self.run(fn, base, step)
                cmd, shape = parse_message(msg) if msg is not None else (None, None)
                if cmd is None:
                    break
                shape.user_buffer = self.user_buffer
                arg, rem = divmod(cmd - base, step)
                seen.append((cmd, arg if rem == 0 and 1 <= arg < ARGS else None, shape))
            if len(seen) < 2:
                continue
            (cmd, arg, shape), (cmd2, arg2, _) = seen
            if cmd == cmd2:                  # the same id whatever the arguments hold: the function's own
                shape.id_const = cmd
                return cmd, shape
            if arg is not None and arg == arg2:
                shape.id_arg = arg
                return cmd, shape
        return None, None


# ---- constants before a call

def decode_bitmask(n: int, immr: int, imms: int, bits: int) -> int | None:
    """The value of an AArch64 logical immediate (None: a reserved encoding)."""
    length = (n << 6 | (~imms & 0x3F)).bit_length() - 1
    if length < 1:
        return None
    size = 1 << length
    s, r = imms & (size - 1), immr & (size - 1)
    if s == size - 1:
        return None
    pattern = (1 << (s + 1)) - 1
    pattern = (pattern >> r | pattern << (size - r)) & ((1 << size) - 1)
    out = 0
    for i in range(0, bits, size):
        out |= pattern << i
    return out & ((1 << bits) - 1)


# doc: docs/dev/reference/system-surface.md#how-the-surface-is-recovered
def constant_before(code: Code, site: int, reg: int, start: int) -> int | None:
    """The 32-bit constant register reg holds at address site, read backwards through the straight-line code from
    site to the function's start: MOVZ / MOVN / MOVK, `mov wN, #bitmask`, `mov wN, wzr`, and a register move (which
    continues with the source). None when something else writes it first or nothing does (the method's own argument)."""
    keep: dict[int, int] = {}          # MOVK parts met on the way back, by shift
    a = site - 4
    while a >= start:
        x = code.word(a)
        a -= 4
        rd = x & 31
        if rd != reg:
            continue
        if x & 0x7F800000 == 0x72800000:                               # movk
            keep.setdefault((x >> 21 & 3) * 16, x >> 5 & 0xFFFF)
            continue
        if x & 0x7F800000 == 0x52800000:                               # movz
            v = (x >> 5 & 0xFFFF) << ((x >> 21 & 3) * 16)
        elif x & 0x7F800000 == 0x12800000:                             # movn
            v = ~((x >> 5 & 0xFFFF) << ((x >> 21 & 3) * 16))
        elif x & 0x7F8003E0 == 0x320003E0:                             # orr wd, wzr, #imm
            v = decode_bitmask(x >> 22 & 1, x >> 16 & 0x3F, x >> 10 & 0x3F, 64 if x >> 31 else 32)
            if v is None:
                return None
        elif x & 0x7FE0FFE0 == 0x2A0003E0:                             # orr wd, wzr, wm: mov
            rm = x >> 16 & 31
            if rm == 31:
                v = 0
            else:
                if keep:
                    return None
                reg = rm
                continue
        else:
            return None
        for shift, part in keep.items():
            v = v & ~(0xFFFF << shift) | part << shift
        return v & 0xFFFFFFFF
    return None


# ---- commands

def _near(code: Code, fn: int, builders: set[int], depth: int) -> tuple[set[int], set[int]]:
    """(functions, taken data addresses) within depth direct calls of fn, not walking into a builder."""
    seen, data, level = {fn}, set(), [fn]
    for _ in range(depth + 1):
        nxt = []
        for f in level:
            data |= {a for a in code.takes.get(f, ()) if not code.in_text(a)}
            if f in builders and f != fn:
                continue
            for g in code.calls.get(f, ()):
                if g not in seen:
                    seen.add(g)
                    nxt.append(g)
        level = nxt
    return seen, data


def _call_sites(code: Code, fn: int) -> list[tuple[int, int]]:
    """(address, callee) of every B and BL in fn that leaves it for a function of this module."""
    out = []
    for a in range(fn, code.func_end(fn), 4):
        x = code.word(a)
        if x & 0x7C000000 == 0x14000000:
            t = code.resolve(a + (sext(x & 0x3FFFFFF, 26) << 2))
            if isinstance(t, int) and t in code.start_set and t != fn:
                out.append((a, t))
    return out


# doc: docs/dev/reference/system-surface.md#how-the-surface-is-recovered
def survey(code: Code, emulate: bool = True) -> tuple[list[Proxy], dict[int, Shape]]:
    """(proxies with their commands, builder address -> shape). With emulate False (no Unicorn) the builders have no
    shape and only the slots that are found by constants are resolved, with the id register unknown: the tests of the
    static part use it."""
    proxies = find_proxies(code)
    builders = set(find_builders(code))
    emu = Emulator(code) if emulate else None
    shapes: dict[int, Shape] = {}
    if emu:
        for b in sorted(builders):
            _cmd, shape = emu.shape_of(b)
            if shape is not None:
                shapes[b] = shape
    vt_owner = {p.vtable: p.interface for p in proxies}
    resolved: dict[int, tuple[int | None, Shape | None, str]] = {}
    senders: dict[int, Shape | None] = {}

    def sender(fn: int) -> Shape | None:
        """The shape of the request fn sends, when fn takes the command id as an argument: a builder, or a wrapper
        around one (the methods that return an object call theirs through one)."""
        if fn not in senders:
            sh = shapes.get(fn)
            if sh is None and emu and fn not in builders:
                _cmd, sh = emu.shape_of(fn)
            senders[fn] = sh if sh is not None and sh.id_arg is not None and sh.id_arg <= 7 else None
        return senders[fn]

    def resolve(fn: int) -> tuple[int | None, Shape | None, str]:
        if fn in resolved:
            return resolved[fn]
        out: tuple[int | None, Shape | None, str] = (None, None, "no request found")
        if fn in builders:
            sh = shapes.get(fn)
            out = (sh.id_const, sh, "builder") if sh and sh.id_const is not None else (None, sh, "builder without id")
        else:
            sites = _call_sites(code, fn)
            for want_builder in (True, False):       # the cheap case first: a thunk straight into a builder
                for site, callee in sites:
                    if want_builder != (callee in builders):
                        continue
                    sh = sender(callee)
                    v = constant_before(code, site, sh.id_arg, fn) if sh else None
                    if v is not None:
                        out = (v, sh, "thunk")
                        break
                if out[0] is not None:
                    break
            if out[0] is None and emu:
                cmd, sh = emu.shape_of(fn)
                if sh is not None and sh.id_const is not None:
                    out = (cmd, sh, "emulated")
        resolved[fn] = out
        return out

    for p in proxies:
        for i, fn in enumerate(p.slots):
            if i < FIRST_COMMAND_SLOT:
                continue
            cmd, sh, how = resolve(fn)
            _fns, data = _near(code, fn, builders, 3)
            kids = sorted({vt_owner[a] for a in data if a in vt_owner})
            p.commands.append(Command(i, fn, cmd, sh, kids, how))
        # the last slot of every proxy returns the inner object (`add x0, x0, #8; ret`): not a command
        if p.commands and p.commands[-1].cmd is None:
            p.commands.pop()
    return proxies, shapes
