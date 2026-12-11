"""Writes or checks runtime/gfx/nvn/nvn_names.inc: every NVN2 procedure of the game's driver and its kind.

doc: docs/dev/reference/nvn-objects.md#procedures

The kinds (runtime/gfx/nvn/nvn_procs.c):
  H  the front end defines `NVN_HOST(name)` (a host function), or records it as a command (nvn_cmd_sig.inc);
  D  the driver's own lifted code: a procedure the survey found pure (tools/survey/nvn_driver.py) of a plain-data
     family (builders, state objects, texture views, buffers, events, samplers...), or one of the few procedures of
     a host object that never read the object (ALLOW_D);
  T  everything else: a trap that ends the run naming the procedure.

    uv run python tools/survey/nvn_names.py            # writes the file from build/game/<v>/nvn/procs.tsv
    uv run python tools/survey/nvn_names.py --check    # the file matches the sources and the survey (gate)
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
NVN = ROOT / "runtime" / "gfx" / "nvn"
INC = NVN / "nvn_names.inc"
PROCS = ROOT / "build" / "game" / "1.1.1" / "nvn" / "procs.tsv"

# Families whose objects are plain data the game owns: the driver's code only formats their bytes.
PLAIN = re.compile(
    r"^nvn(\w+Builder|BlendState|ChannelMaskState|ColorState|DepthStencilState|MultisampleState|PolygonState"
    r"|VertexAttribState|VertexStreamState|TextureView|DirtyTileMapParameters|DlssParameters|DeviceCommandBuffer"
    r"|Buffer(?!Builder)|Event(?!Builder)|Sampler(?!Pool|Builder))[A-Z]"
)
# Procedures of host objects whose driver code reads only their arguments (tools/survey disassembly, 07/12/2026):
# handle arithmetic, empty functions of the release driver, and the window's field accessors, whose fields
# nvnWindowInitialize writes as the driver does (nvn_window.c).
ALLOW_D = {
    "nvnCommandBufferInsertCheckpointDynamic", "nvnCommandBufferInsertCheckpointStatic",
    "nvnDeviceFinalizeCommandHandle", "nvnDeviceGetCommandHandleMemorySize", "nvnDeviceGetImageHandle",
    "nvnDeviceGetSeparateSamplerHandle", "nvnDeviceGetSeparateTextureHandle", "nvnDeviceGetTexelFetchHandle",
    "nvnDeviceGetTextureHandle", "nvnDeviceGetUniformBufferHandle", "nvnDeviceInstallDebugCallback",
    "nvnDeviceIsExternalDebuggerAttached", "nvnDeviceSetAutomaticCheckpointsByDebugGroup",
    "nvnDeviceSetAutomaticCheckpointsEnable", "nvnDeviceSetAutomaticCheckpointsMask",
    "nvnDeviceSetAutomaticCheckpointsSamplingInterval", "nvnDeviceSetCheckpointCallStacksEnable",
    "nvnDeviceSetCheckpointMaxCallStacksDepth", "nvnDeviceSetIntermediateShaderCache", "nvnDeviceWalkDebugDatabase",
    "nvnDeviceMessageBufferSetDefaults", "nvnDeviceMessageBufferSetDevice", "nvnDeviceMessageBufferSetStorage",
    "nvnDeviceMessageBufferEndMessages", "nvnTextureGetDebugID",
    "nvnWindowGetCrop", "nvnWindowGetHdrContentMetadata", "nvnWindowGetHdrDisplayMetadata", "nvnWindowGetNativeWindow",
    "nvnWindowGetNumActiveTextures", "nvnWindowGetNumTextures", "nvnWindowGetPresentInterval", "nvnWindowSetCrop",
    "nvnWindowSetNumActiveTextures",
}  # fmt: skip
# Plain-data procedures that reach a host object through a pointer field (the device message buffer reads its
# memory pool's first word): not the driver's code here.
DENY_D = {"nvnDeviceMessageBufferBeginMessages", "nvnDeviceMessageBufferGetNextMessage", "nvnDeviceMessageBufferReset"}


def read_procs(path: Path) -> dict[str, int]:
    out: dict[str, int] = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        if line.startswith("#") or not line.strip():
            continue
        name, _off, pure = line.split("\t")[:3]
        out[name] = int(pure)
    return out


def host_names() -> set[str]:
    """Names with a host function: NVN_HOST(...) in the sources and NVN_CMD rows of the signature table."""
    names: set[str] = set()
    for f in NVN.glob("*.c"):
        names |= set(re.findall(r"^NVN_HOST\((nvn\w+)\)", f.read_text(encoding="utf-8"), re.M))
    sig = (NVN / "nvn_cmd_sig.inc").read_text(encoding="utf-8")
    names |= set(re.findall(r"^NVN_CMD\((nvn\w+),", sig, re.M))
    return names


def kinds(procs: dict[str, int], hosts: set[str]) -> dict[str, str]:
    out = {}
    for name, pure in procs.items():
        if name in hosts:
            out[name] = "H"
        elif pure and name not in DENY_D and (PLAIN.match(name) or name in ALLOW_D):
            out[name] = "D"
        else:
            out[name] = "T"
    return out


def render(k: dict[str, str]) -> str:
    head = (
        "// Every procedure of the game's NVN2 driver (sdk), sorted, with its kind (D driver code, H host, T trap).\n"
        "// Written by tools/survey/nvn_names.py from build/game/<v>/nvn/procs.tsv and the front end's sources;\n"
        "// do not edit by hand. doc: docs/dev/reference/nvn-objects.md#procedures\n"
    )
    return head + "".join(f"NVN_NAME({n}, {k[n]})\n" for n in sorted(k, key=lambda s: s.encode()))


def read_inc() -> dict[str, str]:
    text = INC.read_text(encoding="utf-8") if INC.exists() else ""
    return dict(re.findall(r"^NVN_NAME\((nvn\w+),\s*([DHT])\)", text, re.M))


def check() -> list[str]:
    errors = []
    inc = read_inc()
    names = list(inc)
    if names != sorted(names, key=lambda s: s.encode()):
        errors.append("nvn_names.inc is not sorted (nvn_procs.c looks names up by binary search)")
    hosts = host_names()
    for n in sorted(hosts - {k for k, v in inc.items() if v == "H"}):
        errors.append(f"{n} has a host function but is not kind H in nvn_names.inc")
    if PROCS.exists():
        procs = read_procs(PROCS)
        want = kinds(procs, hosts)
        for n in sorted(set(want) ^ set(inc)):
            errors.append(f"{n}: in {'the survey' if n in want else 'nvn_names.inc'} only")
        for n in sorted(set(want) & set(inc)):
            if want[n] != inc[n]:
                errors.append(f"{n}: kind {inc[n]} in nvn_names.inc, {want[n]} by the rules (run this tool)")
    return errors


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--check", action="store_true", help="check the file instead of writing it")
    ap.add_argument("--procs", type=Path, default=PROCS, help="the survey's procs.tsv")
    a = ap.parse_args()
    if a.check:
        errors = check()
        for e in errors:
            print(f"nvn_names: {e}")
        print(f"nvn_names: {'FAILED' if errors else 'ok'} ({len(read_inc())} procedures)")
        return 1 if errors else 0
    if not a.procs.exists():
        print(f"nvn_names: {a.procs} is missing: run `mtf-recomp --nvn-probe` (tools/build/build.py does) or "
              "tools/survey/nvn_driver.py first", file=sys.stderr)
        return 2
    k = kinds(read_procs(a.procs), host_names())
    INC.write_text(render(k), encoding="utf-8", newline="\n")
    count = {x: sum(1 for v in k.values() if v == x) for x in "DHT"}
    print(f"nvn_names: {len(k)} procedures: {count['D']} D, {count['H']} H, {count['T']} T -> {INC}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
