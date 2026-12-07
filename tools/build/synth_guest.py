"""The self-tests' synthetic guest program: a few AArch64 functions, assembled here and lifted by recomp/gen.py's
emitter, the same pipeline the game's code goes through.

Why: the runtime's self-tests (runtime/tests/) must show that lifted code reaches the kernel the way the game's will:
SVCs from lifted code, a thread it creates and starts, an event across threads, TLS, a direct call and an indirect
call through the dispatch table, a guest return into host code. No game code is involved.
doc: docs/dev/reference/kernel.md#self-tests

The program (guest addresses from BASE; the host passes x0 = a results block, see runtime/tests/test_guest.c):
  synth_main   CreateEvent, CreateThread(synth_child, results), StartThread, WaitSynchronization on the readable
               event, reads TPIDRRO, calls synth_double through BLR, stores every result in the block, returns.
  synth_child  stores its TPIDRRO and 0x1234, signals the event, ExitThread.
  synth_double x0 + x0.

Usage: uv run python tools/build/synth_guest.py --out build/obj/<tag>/synth/synth_guest.c
"""

from __future__ import annotations

import argparse
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "recomp"))
import gen  # noqa: E402
from module import Module  # noqa: E402

BASE = 0x6F00000000  # away from every region of runtime/core/memory and from the game's modules
RESULTS = {  # offsets in the results block (runtime/tests/test_guest.c reads the same)
    "event_rc": 0, "stack_top": 8, "create_rc": 16, "write_handle": 24, "start_rc": 32, "wait_handles": 40,
    "wait_rc": 48, "child_value": 56, "main_tls": 64, "double": 72, "child_tls": 80,
}  # fmt: skip


# ---- a tiny assembler: only the encodings the program uses
def movz(rd, imm, sh=0):
    return 0xD2800000 | (sh // 16) << 21 | imm << 5 | rd


def movn(rd, imm):
    return 0x92800000 | imm << 5 | rd


def mov(rd, rm):
    return 0xAA0003E0 | rm << 16 | rd


def add_imm(rd, rn, imm):
    return 0x91000000 | imm << 10 | rn << 5 | rd


def add_reg(rd, rn, rm):
    return 0x8B000000 | rm << 16 | rn << 5 | rd


def str_x(rt, rn, off):
    return 0xF9000000 | (off // 8) << 10 | rn << 5 | rt


def ldr_x(rt, rn, off):
    return 0xF9400000 | (off // 8) << 10 | rn << 5 | rt


def svc(imm):
    return 0xD4000001 | imm << 5


def mrs_tpidrro(rd):
    return 0xD53BD060 | rd


def blr(rn):
    return 0xD63F0000 | rn << 5


STP_FP_LR = 0xA9BF7BFD  # stp x29, x30, [sp, #-16]!
LDP_FP_LR = 0xA8C17BFD  # ldp x29, x30, [sp], #16
RET = 0xD65F03C0
STP_19_20 = 0xA9BF53F3  # stp x19, x20, [sp, #-16]!
LDP_19_20 = 0xA8C153F3  # ldp x19, x20, [sp], #16
STP_21_22 = 0xA9BF5BF5  # stp x21, x22, [sp, #-16]!
LDP_21_22 = 0xA8C15BF5  # ldp x21, x22, [sp], #16


def adr(rd, here, target):
    d = target - here
    return 0x10000000 | (d & 3) << 29 | ((d >> 2) & 0x7FFFF) << 5 | rd


def program() -> tuple[list[int], dict[str, int]]:
    """The words and the function starts (name -> guest address)."""
    r = RESULTS
    main_len, child_len = 40, 8
    starts = {"synth_main": BASE, "synth_child": BASE + 4 * main_len, "synth_double": BASE + 4 * (main_len + child_len)}
    w: list[int] = []

    def emit(*ws):
        w.extend(ws)

    here = lambda: BASE + 4 * len(w)  # noqa: E731
    emit(STP_FP_LR, STP_19_20, STP_21_22)
    emit(mov(19, 0))  # x19 = results
    emit(svc(0x45))  # CreateEvent -> w0, w1 write, w2 read
    emit(str_x(0, 19, r["event_rc"]), mov(20, 1), mov(21, 2))
    emit(adr(1, here(), starts["synth_child"]))  # x1 = entry
    emit(mov(2, 19))  # x2 = argument: the results block
    emit(ldr_x(3, 19, r["stack_top"]))  # x3 = stack top
    emit(movz(4, 44))  # w4 = priority 44
    emit(movn(5, 1))  # w5 = -2: the process's default core
    emit(svc(0x08))  # CreateThread -> w0, w1 handle
    emit(str_x(0, 19, r["create_rc"]), mov(22, 1))
    emit(str_x(20, 19, r["write_handle"]))
    emit(mov(0, 22), svc(0x09))  # StartThread
    emit(str_x(0, 19, r["start_rc"]))
    emit(str_x(21, 19, r["wait_handles"]))
    emit(add_imm(1, 19, r["wait_handles"]), movz(2, 1), movn(3, 0))  # handles, 1, timeout -1
    emit(svc(0x18))  # WaitSynchronization -> w0, w1 index
    emit(str_x(0, 19, r["wait_rc"]))
    emit(mrs_tpidrro(0), str_x(0, 19, r["main_tls"]))
    emit(movz(0, 20), adr(9, here() + 4, starts["synth_double"]), blr(9))
    emit(str_x(0, 19, r["double"]))
    emit(mov(0, 22), svc(0x16))  # CloseHandle(thread)
    emit(LDP_21_22, LDP_19_20, LDP_FP_LR, RET)
    assert len(w) <= main_len, len(w)
    while len(w) < main_len:
        w.append(0xD503201F)  # nop
    # synth_child (x0 = results)
    emit(mrs_tpidrro(1), str_x(1, 0, r["child_tls"]))
    emit(movz(2, 0x1234), str_x(2, 0, r["child_value"]))
    emit(ldr_x(0, 0, r["write_handle"]), svc(0x11))  # SignalEvent
    emit(svc(0x0A))  # ExitThread
    assert len(w) <= main_len + child_len
    while len(w) < main_len + child_len:
        w.append(0xD503201F)
    emit(add_reg(0, 0, 0), RET)
    return w, starts


class Synthetic:
    """The program as an in-memory module (recomp/executable.py's interface): text only, no symbols."""

    kind, build_id, eh_start, syms, relocs, init, fini = "nso", "synth-guest", 0, [], [], 0, 0

    def __init__(self, words):
        self.image = bytearray(b"".join(struct.pack("<I", x) for x in words))
        self.image += bytes(-len(self.image) % 0x1000)
        self.text = (0, len(self.image))
        self.rodata = self.data = (len(self.image), 0)
        self.size = len(self.image)


def generate() -> str:
    words, starts = program()
    mod = Module("synth", Synthetic(words), BASE)
    entries = sorted(starts.values())
    em = gen.Emitter(mod, set(entries))
    ends = entries[1:] + [BASE + 4 * len(words)]
    body = []
    for e, end in zip(entries, ends, strict=True):
        lines, _ = em.function(e, end)
        body.append("\n".join(lines))
    protos = "".join(f"void {gen.fname(e)}(Cpu *c);\n" for e in entries)
    names = ", ".join(gen.fname(e) for e in entries)
    addrs = ", ".join(f"{e:#x}ull" for e in entries)
    code = "\n".join(f"    0x{x:08x}," for x in words)
    defs = "".join(f"#define SYNTH_{k.upper()} {v:#x}ull\n" for k, v in starts.items())
    offs = "".join(f"#define SYNTH_R_{k.upper()} {v}\n" for k, v in RESULTS.items())
    return (
        "// Written by tools/build/synth_guest.py: the self-tests' synthetic guest program, lifted by recomp/gen.py.\n"
        '#include "cpu.h"\n#include "dispatch.h"\n\n'
        f"#define SYNTH_BASE {BASE:#x}ull\n{defs}{offs}\n"
        f"const uint32_t synth_words[] = {{\n{code}\n}};\nconst uint64_t synth_word_count = {len(words)};\n\n"
        f"{protos}\n" + "\n\n".join(body) + "\n\n"
        f"const uint64_t synth_fn_addrs[] = {{{addrs}}};\nconst GuestFn synth_fn_ptrs[] = {{{names}}};\n"
        f"const uint64_t synth_fn_count = {len(entries)};\n"
        f"const uint64_t synth_base = {BASE:#x}ull;\n"
        "const uint64_t synth_main = SYNTH_SYNTH_MAIN;\n"
    )


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--out", type=Path, required=True)
    args = ap.parse_args(argv)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(generate(), encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
