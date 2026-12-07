"""Fetch the published sources the own SM86 table (sm86/table/) was written from, pinned by commit and SHA-256, into
build/reference/ (never into the tree): so anyone can audit a row against the exact file it names.

Why: decision 0010's licence line. Each row's `source` names one of these files; the hashes here and in
sm86/table/index.toml [sources] are the same, and this tool refuses a file whose bytes differ.

Usage: uv run python tools/sm86table/fetch_sources.py [--check]
  --check  only verify what is already in build/reference/ (no network)
"""

from __future__ import annotations

import argparse
import hashlib
import sys
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
REFERENCE = ROOT / "build" / "reference"

MESA = "fec8830e9c94b1d67f3d8469467d5529fb2978cd"  # tag mesa-26.3.1
NXNATIVE = "d7a32c04b969f8fa9cf4a0dc7e12da7126025de5"

# doc: docs/research/mesa-nak-sm86.md#the-files
# (folder under build/reference, url, path, sha256, what it is used for)
FILES = [
    (
        f"mesa-{MESA}",
        f"https://gitlab.freedesktop.org/mesa/mesa/-/raw/{MESA}/",
        "docs/license.rst",
        "0d1a0472ecc81830e75c20d59b0ea02841e3db21255e0ebad97ab682c54d6615",
        "Mesa's licence statement (MIT for NAK)",
    ),
    (
        f"mesa-{MESA}",
        f"https://gitlab.freedesktop.org/mesa/mesa/-/raw/{MESA}/",
        "src/nouveau/compiler/nak/sm70_encode.rs",
        "cd45b5d3690316da9b991a5e5919c68833ab54ea04575c9f14cab41ea6784cd0",
        "source nak: the SM70+ encoder",
    ),
    (
        f"mesa-{MESA}",
        f"https://gitlab.freedesktop.org/mesa/mesa/-/raw/{MESA}/",
        "src/nouveau/compiler/nak_private.h",
        "6a4654372c24e0ca2a103b429c11babedef6ce21cc75731339a28e61ce83736a",
        "source nak-sv: system value numbers",
    ),
    (
        f"mesa-{MESA}",
        f"https://gitlab.freedesktop.org/mesa/mesa/-/raw/{MESA}/",
        "src/gallium/drivers/nouveau/codegen/nv50_ir_emit_gv100.cpp",
        "9ba4be369c36fc721b456771d465ee7cfbf86752460ddc682cf2e1a8285d80a5",
        "source gv100: the Volta emitter",
    ),
    (
        f"mesa-{MESA}",
        f"https://gitlab.freedesktop.org/mesa/mesa/-/raw/{MESA}/",
        "src/gallium/drivers/nouveau/codegen/nv50_ir_emit_gv100.h",
        "aecdc0b8a4445f0f8f6c9c3fae2fe7232fc36e8d8f6b98af54dfebbb44966415",
        "context: gv100 emitter declarations",
    ),
    (
        f"mesa-{MESA}",
        f"https://gitlab.freedesktop.org/mesa/mesa/-/raw/{MESA}/",
        "src/nouveau/compiler/nak/ir.rs",
        "d297a3b1c2148d0f9875d6c099e34e4c9780afc56f49998468be509dc4e75485",
        "context: NAK's op and enum definitions",
    ),
    (
        f"mesa-{MESA}",
        f"https://gitlab.freedesktop.org/mesa/mesa/-/raw/{MESA}/",
        "src/nouveau/compiler/nak/sm70.rs",
        "49a9ea75eff9ceabf457a45a914769f13229155183bb647507e38c43c4313080",
        "context: NAK's SM70 shader model",
    ),
    (
        f"mesa-{MESA}",
        f"https://gitlab.freedesktop.org/mesa/mesa/-/raw/{MESA}/",
        "src/nouveau/compiler/nak/legalize.rs",
        "17138fae49dfd7841bfea9d8b94c555ef9f9fee2d855783f567c408af1452efa",
        "context: which operand forms NAK emits",
    ),
    (
        f"mesa-{MESA}",
        f"https://gitlab.freedesktop.org/mesa/mesa/-/raw/{MESA}/",
        "src/nouveau/compiler/nak/from_nir.rs",
        "28b9b1e07654d32d9b8c3fdd2e26c5bde698f6960346f411e35c7e497ed0e7a0",
        "context: what NAK emits for each NIR op",
    ),
    (
        f"mesa-{MESA}",
        f"https://gitlab.freedesktop.org/mesa/mesa/-/raw/{MESA}/",
        "src/compiler/nir/nir_opcodes.py",
        "3befc2994c6ba737a1f5652aca06013f3025792bfadeb144b39bb70b4c5de8a8",
        "context: NIR's op definitions (fmulz / ffmaz, for FMZ)",
    ),
    (
        f"mesa-{MESA}",
        f"https://gitlab.freedesktop.org/mesa/mesa/-/raw/{MESA}/",
        "src/nouveau/compiler/nak.h",
        "0b444d48b336df925f2bb3f7fd560851258f8e054d217aa916a896a82f0f0a8b",
        "context: NAK's public header",
    ),
    (
        f"nxnative-{NXNATIVE}",
        f"https://raw.githubusercontent.com/seedds/nxnative/{NXNATIVE}/",
        "docs/reference/shaders.md",
        "1069dfbac04d071ee3195ab9d576ed2e30efe7f3a0a1cdb14a25ced1a9817e43",
        "source nxnative: facts only",
    ),
    (
        f"nxnative-{NXNATIVE}",
        f"https://raw.githubusercontent.com/seedds/nxnative/{NXNATIVE}/",
        "LICENSE",
        "a65554a74de59bf4d2210f3d4381c67d6fc6fa78f237f83c85543773319efa7b",
        "nxnative's licence (MIT)",
    ),
]


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--check", action="store_true", help="verify the files already fetched; no network")
    args = ap.parse_args(argv)
    bad = 0
    for folder, base, path, want, what in FILES:
        dest = REFERENCE / folder / path
        if dest.exists():
            data = dest.read_bytes()
        elif args.check:
            print(f"missing  {folder}/{path}: run without --check to fetch it")
            bad += 1
            continue
        else:
            with urllib.request.urlopen(base + path, timeout=60) as r:  # noqa: S310 (fixed https URLs above)
                data = r.read()
        got = sha256(data)
        if got != want:
            print(
                f"MISMATCH {folder}/{path}: sha256 {got}, pinned {want}. Delete the file and fetch again; if it "
                f"still differs the published file changed: stop and compare before updating the pin."
            )
            bad += 1
            continue
        if not dest.exists():
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(data)
        print(f"ok       {folder}/{path} {got[:16]}  ({what})")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
