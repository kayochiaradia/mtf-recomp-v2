"""What the game's NVN2 driver (compiled into its own `sdk`) gives the runtime: the procedure table, which procedures
are pure accessors, and the answers of nvnDeviceGetInteger.

Why: on a Switch 2 the NVN2 driver is not a system module but part of the game's `sdk`, and the game gets every NVN
function through nvnBootstrapLoader / nvnDeviceGetProcAddress, which look names up in the driver's sorted table. The
runtime replaces that boundary (docs/decisions/0007-graphics-at-nvn2.md), so it needs:
  - the table: the names, to check the runtime's own list (runtime/gfx/nvn/nvn_names.inc) against this driver, and
    each procedure's address in `sdk`;
  - which procedures are pure accessors (no call, no system register, no global data, no tail call): for the objects
    the game owns (builders, state objects, views) the runtime hands out the driver's own lifted function, which reads
    and writes exactly the console's layout (runtime/gfx/nvn/nvn_procs.c);
  - the device's answers: the driver's own nvnDeviceGetInteger, run here in Unicorn for each item over a zeroed device
    object; an item that reads the device object is a value the driver fills from the GPU at run time, which a binary
    cannot give: it keeps the value NVN1 gave (docs/dev/reference/nvn-objects.md#device-information).
Facts about the driver, written under build/ (never into git): build/game/<version>/nvn/procs.tsv and devinfo.tsv.
Since stage I2 of the installer the game program writes the same two files itself, byte for byte, by running the lifted
driver (`mtf-recomp --nvn-probe`, docs/dev/reference/nvn-objects.md#the-probe): a player has neither Python packages nor
Unicorn. This survey stays as the developer's cross-check (tools/survey/nvn_probe_check.py compares the two).
Written for mtf-recomp-v2; the table's shape (names without "nvn" as u32 offsets from a name pool, a parallel table of
relocated pointers) was read in mkw-recomp tools/gpu/nvn2_procs.py @ 6de36c19 (MIT), the code is new.

Run: uv run python tools/survey/nvn_driver.py [--game build/game/1.1.1] [--out DIR]
                                               [--check runtime/gfx/nvn/nvn_names.inc]
"""

from __future__ import annotations

import argparse
import re
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
if str(ROOT / "recomp") not in sys.path:
    sys.path.insert(0, str(ROOT / "recomp"))

from executable import load  # noqa: E402

R_AARCH64_GLOB_DAT, R_AARCH64_JUMP_SLOT, R_AARCH64_RELATIVE = 1025, 1026, 1027
IDENT = re.compile(rb"[A-Za-z0-9_]+")
SDK_BASE = 0x7000E00000          # recomp/layout.py's slot; only used inside the Unicorn run
INFO_ITEMS = 0xB4                # past the last item any NVN2 driver answers (0xAF in SDK 20.5)
# The items NVN1 answered for what NVN2 reads from its device object (mkw-recomp's NVN1 table, tools/gpu/
# nvn1_devinfo.txt): the Tegra X1's. No Switch 2 value is known for them (nxnative's notes say the same).
NVN1_DEVICE_ITEMS = {
    0x17: 2, 0x18: 256, 0x2B: 262144, 0x2D: 2048, 0x37: 128, 0x38: 32, 0x3A: 65536, 0x3D: 16384,
    0x3E: 134217728, 0x3F: 2048, 0x40: 16384, 0x41: 16384, 0x62: 0, 0x7D: 0, 0x87: 0, 0x99: 0, 0x9A: 0,
}


class DriverError(ValueError):
    pass


# doc: docs/dev/reference/nvn-objects.md#the-drivers-procedure-table
def proc_table(sdk) -> tuple[list[str], list[int]]:
    """The driver's procedure names (with "nvn") and their module offsets, in the table's sorted order."""
    img = bytes(sdk.image)
    at = img.find(b"\0QueueFinish\0")
    if at < 0:
        raise DriverError("sdk: no NVN procedure names (\"QueueFinish\") in this module")
    s, e = at + 1, at + 1
    while True:   # the pool's start: the first name of the run (the one before it is not NUL-terminated data)
        p = img.rfind(b"\0", 0, s - 1) + 1
        if not IDENT.fullmatch(img[p:s - 1]):
            break
        s = p
    while True:
        q = img.index(b"\0", e)
        if not IDENT.fullmatch(img[e:q]):
            break
        e = q + 1
    table = (e + 3) & ~3
    second = struct.unpack_from("<I", img, table + 4)[0]
    pool = s - second   # name 1 starts the identifiers found: name 0 runs into the bytes before it
    names, prev = [], b""
    while True:
        off = struct.unpack_from("<I", img, table + 4 * len(names))[0]
        a = pool + off
        if not pool <= a < e:
            break
        name = img[a:img.index(b"\0", a)]
        if names and name <= prev:
            break
        names.append("nvn" + name.decode())
        prev = name
    if len(names) < 100:
        raise DriverError(f"sdk: the NVN name table at {table:#x} holds only {len(names)} sorted names")
    return names, pointer_table(sdk, img, len(names))


def pointer_table(sdk, img: bytes, n: int) -> list[int]:
    """The run of n relocated pointers the driver's lookup reads: referenced by code (adrp + add) and pointing at
    functions, not at the trampolines a second table of the same length holds."""
    rel = {o: a for o, t, _, a in sdk.relocs if t == R_AARCH64_RELATIVE}
    t0, tl = sdk.text
    starts = sorted(o for o, a in rel.items() if t0 <= a < t0 + tl and all(o + 8 * k in rel for k in range(n)))
    refs = code_refs(img, sdk.text, set(starts))
    for o in starts:
        if o not in refs:
            continue
        targets = [rel[o + 8 * k] for k in range(n)]
        if not any(is_trampoline(img, a) for a in targets[:16]):
            return targets
    raise DriverError("sdk: no pointer table of the NVN procedures is referenced by code")


def code_refs(img: bytes, text: tuple[int, int], wanted: set[int]) -> set[int]:
    """Addresses in wanted that an adrp + add pair of .text computes."""
    base, size = text
    page = {}
    found = set()
    words = struct.unpack_from(f"<{size // 4}I", img, base)
    for i, w in enumerate(words):
        pc = base + 4 * i
        if (w & 0x9F000000) == 0x90000000:   # ADRP
            imm = ((w >> 29) & 3) | ((w >> 5) & 0x7FFFF) << 2
            if imm & (1 << 20):
                imm -= 1 << 21
            page[w & 31] = (pc & ~0xFFF) + (imm << 12)
        elif (w & 0xFFC00000) == 0x91000000:   # ADD (immediate, 64-bit, no shift)
            rn, rd = (w >> 5) & 31, w & 31
            if rn in page:
                a = page[rn] + ((w >> 10) & 0xFFF)
                if a in wanted:
                    found.add(a)
                if rd != rn:
                    page.pop(rd, None)
    return found


def is_trampoline(img: bytes, a: int) -> bool:
    w = struct.unpack_from("<4I", img, a)
    return (w[0] & 0x9F000000) == 0x90000000 and (w[3] & 0xFFFFFC1F) == 0xD61F0000


# doc: docs/dev/reference/nvn-objects.md#pure-accessors
def is_pure(img: bytes, entry: int, data_start: int) -> bool:
    """A function that only computes from its arguments and the module's constants: every path from entry ends in a
    RET without a call, an indirect branch, a system register, an SVC/BRK, a tail call or an address in .data/.bss."""
    todo, seen = [entry], set()
    while todo:
        pc = todo.pop()
        while pc not in seen:
            if len(seen) > 512 or not entry - 0x100 <= pc < entry + 0x2000:
                return False
            seen.add(pc)
            w = struct.unpack_from("<I", img, pc)[0]
            if (w & 0xFC000000) == 0x14000000:   # B
                off = w & 0x3FFFFFF
                pc += (off - (1 << 26) if off & (1 << 25) else off) * 4
                continue
            if (w & 0xFC000000) == 0x94000000 or (w & 0xFE000000) == 0xD6000000 and w not in (
                    0xD65F03C0, 0xD65F0BFF, 0xD65F0FFF):   # BL, BR/BLR and their PAC forms (not RET)
                return False
            if w in (0xD65F03C0, 0xD65F0BFF, 0xD65F0FFF):   # RET, RETAA, RETAB
                break
            if (w & 0xFFE0001F) in (0xD4000001, 0xD4200000) or (w & 0xFFD00000) == 0xD5100000:
                return False   # SVC, BRK, MRS/MSR
            if (w & 0x9F000000) == 0x90000000:   # ADRP into the writable segments
                imm = ((w >> 29) & 3) | ((w >> 5) & 0x7FFFF) << 2
                if imm & (1 << 20):
                    imm -= 1 << 21
                if (pc & ~0xFFF) + (imm << 12) >= (data_start & ~0xFFF):
                    return False
            if (w & 0xFF000010) == 0x54000000:   # B.cond
                off = (w >> 5) & 0x7FFFF
                todo.append(pc + (off - (1 << 19) if off & (1 << 18) else off) * 4)
            elif (w & 0x7E000000) == 0x34000000:   # CBZ / CBNZ
                off = (w >> 5) & 0x7FFFF
                todo.append(pc + (off - (1 << 19) if off & (1 << 18) else off) * 4)
            elif (w & 0x7E000000) == 0x36000000:   # TBZ / TBNZ
                off = (w >> 5) & 0x3FFF
                todo.append(pc + (off - (1 << 14) if off & (1 << 13) else off) * 4)
            pc += 4
    return True


class Emulator:
    """The relocated sdk in Unicorn, with pages for a device, arguments, a stack and results. Records every access
    outside the code and the stack, so a run shows what a driver function depends on."""

    DEV, ARG, STACK, OUT, END = 0x10000000, 0x18000000, 0x20000000, 0x30000000, 0x40000000

    def __init__(self, sdk, names: list[str], addrs: list[int]):
        from unicorn import UC_ARCH_ARM64, UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE, UC_MODE_ARM, Uc

        img = bytearray(sdk.image)
        for o, t, sym, a in sdk.relocs:
            if t == R_AARCH64_RELATIVE:
                struct.pack_into("<Q", img, o, SDK_BASE + a)
            elif t in (R_AARCH64_GLOB_DAT, R_AARCH64_JUMP_SLOT) and sdk.syms[sym][3]:   # bound inside sdk
                struct.pack_into("<Q", img, o, SDK_BASE + sdk.syms[sym][3] + a)
        for off in range(0, len(img) - 3, 4):   # Unicorn has no pointer authentication: RETAA/RETAB run as RET
            if struct.unpack_from("<I", img, off)[0] in (0xD65F0BFF, 0xD65F0FFF):
                struct.pack_into("<I", img, off, 0xD65F03C0)
        self.uc = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        self.uc.mem_map(SDK_BASE, (len(img) + 0xFFF) & ~0xFFF)
        self.uc.mem_write(SDK_BASE, bytes(img))
        for a in (self.DEV, self.ARG, self.STACK, self.OUT, self.END):
            self.uc.mem_map(a, 0x10000)
        self.fn = {n: SDK_BASE + a for n, a in zip(names, addrs, strict=True)}
        self.data = (SDK_BASE + sdk.data[0], SDK_BASE + sdk.data[0] + sdk.data[1])   # .data; past it .bss
        self.image_end = SDK_BASE + len(img)
        self.reads: list[int] = []
        self.writes: list[int] = []
        self.uc.hook_add(UC_HOOK_MEM_READ, lambda _u, _a, addr, _s, _v, _d: self.reads.append(addr))
        self.uc.hook_add(UC_HOOK_MEM_WRITE, lambda _u, _a, addr, _s, _v, _d: self.writes.append(addr))

    def call(self, name: str, *args: int, floats: tuple[float, ...] = ()) -> int:
        from unicorn.arm64_const import UC_ARM64_REG_LR, UC_ARM64_REG_SP, UC_ARM64_REG_X0

        self.reads.clear()
        self.writes.clear()
        for i, v in enumerate(args):
            self.uc.reg_write(UC_ARM64_REG_X0 + i, v)
        self.uc.reg_write(UC_ARM64_REG_SP, self.STACK + 0x8000)
        self.uc.reg_write(UC_ARM64_REG_LR, self.END)
        self.uc.emu_start(self.fn[name], self.END, count=200000)
        return self.uc.reg_read(UC_ARM64_REG_X0)

    def outside(self) -> list[str]:
        """What the last call touched besides its arguments, results, stack and the module's code and constants."""
        bad = []
        for a in self.reads:
            if self.DEV <= a < self.DEV + 0x10000:
                bad.append(f"read device+{a - self.DEV:#x}")
            elif self.data[1] <= a < self.image_end:
                bad.append(f"read .bss sdk+{a - SDK_BASE:#x}")
        for a in self.writes:
            if not (self.STACK <= a < self.STACK + 0x10000 or self.OUT <= a < self.OUT + 0x10000):
                bad.append(f"write {a:#x}")
        return sorted(set(bad))

    def put(self, addr: int, data: bytes) -> None:
        self.uc.mem_write(addr, data)

    def get(self, addr: int, n: int) -> bytes:
        return bytes(self.uc.mem_read(addr, n))


# doc: docs/dev/reference/nvn-objects.md#device-information
def device_info(emu: Emulator) -> list[tuple[int, int, str]]:
    """(item, value, source) of nvnDeviceGetInteger, run over a zeroed device object."""
    rows = []
    for item in range(INFO_ITEMS):
        emu.put(emu.OUT, b"\0\0\0\0")
        emu.call("nvnDeviceGetInteger", emu.DEV, item, emu.OUT)
        value = struct.unpack("<i", emu.get(emu.OUT, 4))[0]
        dev = sorted({a - emu.DEV for a in emu.reads if emu.DEV <= a < emu.DEV + 0x10000})
        if dev:
            fields = ", ".join(f"+{r:#x}" for r in dev)
            if item not in NVN1_DEVICE_ITEMS:
                raise DriverError(f"item {item:#x} reads the device ({fields}) and has no NVN1 value")
            rows.append((item, NVN1_DEVICE_ITEMS[item], f"device field {fields}: NVN1 value"))
        else:
            rows.append((item, value, "driver constant"))
    return rows


# Driver functions with calls in them that the runtime still hands out (kind D in nvn_names.inc), and the device
# fields each may read: the host device object holds the driver's value there (+0x8: the builder's flags; the rest
# zero, the driver's state with no debug layer). Each is run here over several inputs; a read of any other device
# field, of .bss, or a write outside the stack and the result fails the survey.
# doc: docs/dev/reference/nvn-objects.md#driver-code-the-runtime-runs
TB_DEVICE, TB_FLAGS = 8, 0x20
RUN_DEVICE_FIELDS = {"nvnQueueBuilderGetQueueMemorySize": {0x8, 0xB4, 0xBC, 0x10C, 0x1DC0}}


def texture_builder(emu: Emulator, flags: int, target: int, w: int, h: int, d: int, levels: int, fmt: int) -> int:
    emu.call("nvnTextureBuilderSetDefaults", emu.ARG)
    emu.put(emu.ARG + TB_DEVICE, struct.pack("<Q", emu.DEV))
    samples = 4 if target in (5, 6) else 0
    emu.put(emu.ARG + TB_FLAGS, struct.pack("<iiiiiiii", flags, target, w, h, d, levels, fmt, samples))
    return emu.ARG


def run_inputs(emu: Emulator):
    """(function, arguments) pairs; each setup runs the driver's own setters first."""
    for samples in (0, 2, 4, 8, 16):
        emu.call("nvnMultisampleStateSetDefaults", emu.ARG)
        emu.call("nvnMultisampleStateSetSamples", emu.ARG, samples)
        yield "nvnMultisampleStateGetSampleLocationsGrid", (emu.ARG, emu.OUT, emu.OUT + 4)
    for flags, fmt, target in ((0x80, 0x37, 1), (0x20, 0x25, 1), (0x8, 0x25, 4), (0x50, 0x25, 1), (0x200, 0x42, 2)):
        for fn in ("nvnTextureBuilderGetRawStorageClass", "nvnTextureBuilderGetZCullStorageSize",
                   "nvnTextureBuilderGetSparseTileLayout"):
            yield fn, (texture_builder(emu, flags, target, 300, 200, 4, 3, fmt), emu.OUT)
    for size, flags in ((0, 0), (0x20000, 0), (0x40000, 1), (0, 8)):
        emu.call("nvnQueueBuilderSetDefaults", emu.ARG)
        emu.put(emu.ARG + 8, struct.pack("<Q", emu.DEV))
        emu.call("nvnQueueBuilderSetCommandMemorySize", emu.ARG, size)
        emu.call("nvnQueueBuilderSetFlags", emu.ARG, flags)
        yield "nvnQueueBuilderGetQueueMemorySize", (emu.ARG,)


def run_checks(emu: Emulator) -> dict[str, list[str]]:
    """Each function above: what its runs touched beyond what it may (empty: only its arguments)."""
    out: dict[str, set[str]] = {}
    for fn, args in run_inputs(emu):
        emu.call(fn, *args)
        allowed = {f"read device+{f:#x}" for f in RUN_DEVICE_FIELDS.get(fn, ())}
        out.setdefault(fn, set()).update(set(emu.outside()) - allowed)
    return {k: sorted(v) for k, v in out.items()}


def read_names(path: Path) -> list[str]:
    return re.findall(r"^NVN_NAME\((nvn\w+),\s*[DHT]\)", path.read_text(encoding="utf-8"), re.M)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--game", default=str(ROOT / "build" / "game" / "1.1.1"), help="the prepared game folder")
    ap.add_argument("--out", default="", help="the folder for the two tables (default: <game>/nvn)")
    ap.add_argument("--check", default=str(ROOT / "runtime" / "gfx" / "nvn" / "nvn_names.inc"),
                    help="the runtime's procedure list to compare with the driver's")
    args = ap.parse_args(argv)
    game = Path(args.game)
    sdk = load(game / "exefs" / "sdk")
    names, addrs = proc_table(sdk)
    data_start = sdk.data[0]
    img = bytes(sdk.image)
    out = Path(args.out) if args.out else game / "nvn"
    out.mkdir(parents=True, exist_ok=True)
    pure = [int(is_pure(img, a, data_start)) for a in addrs]
    emu = Emulator(sdk, names, addrs)
    checks = run_checks(emu)
    for name, bad in checks.items():
        print(f"run check {name}: " + ("as expected" if not bad else "TOUCHES " + ", ".join(bad[:8])))
        pure[names.index(name)] = 0 if bad else 2
    with open(out / "procs.tsv", "w", encoding="utf-8", newline="\n") as f:
        f.write(f"# NVN2 procedures of sdk {sdk.build_id} (tools/survey/nvn_driver.py)\n"
                "# name\toffset\tpure (1: no call, no global data; 2: has calls, run here on its arguments only)\n")
        for n, a, p in zip(names, addrs, pure, strict=True):
            f.write(f"{n}\t{a:#x}\t{p}\n")
    rows = device_info(emu)
    with open(out / "devinfo.tsv", "w", encoding="utf-8", newline="\n") as f:
        f.write(f"# nvnDeviceGetInteger of sdk {sdk.build_id} (tools/survey/nvn_driver.py)\n# item\tvalue\tsource\n")
        for item, value, src in rows:
            f.write(f"{item:#04x}\t{value}\t{src}\n")
    print(f"{out / 'procs.tsv'}: {len(names)} procedures, {sum(1 for p in pure if p == 1)} pure accessors, "
          f"{sum(1 for p in pure if p == 2)} checked by run")
    if any(checks.values()):
        print("a driver function the runtime runs depends on more than it may", file=sys.stderr)
        return 1
    print(f"{out / 'devinfo.tsv'}: {len(rows)} items, API {rows[0][1]}.{rows[1][1]}, "
          f"{sum(1 for r in rows if r[2] != 'driver constant')} device fields with NVN1 values")
    ours = read_names(Path(args.check)) if Path(args.check).is_file() else []
    if ours:
        missing, extra = sorted(set(names) - set(ours)), sorted(set(ours) - set(names))
        if missing or extra:
            print(f"the runtime's list differs from the driver's: missing {missing}, not in the driver {extra}")
            return 1
        print(f"{args.check}: the same {len(ours)} names as the driver")
    return 0


if __name__ == "__main__":
    sys.exit(main())
