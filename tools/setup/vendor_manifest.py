"""Read and validate the vendor pins before using them as URLs or local filenames.

Used by tools/setup/run.py --vendor fsr,dlss,xess. Only the packaged manifest supplies download locations.
"""

from __future__ import annotations

import json
import platform
import re
from pathlib import Path

from tools.setup.toolbox import CODE_ROOT

MANIFEST = CODE_ROOT / "assets" / "vendor-runtimes.json"
ENGINES = {"dlss": "nvidia", "fsr": "amd", "xess": "intel"}
DEVICE_NAMES = {"CON", "NUL", "AUX", "PRN"} | {f"{p}{i}" for p in ("COM", "LPT") for i in range(1, 10)}


# doc: docs/dev/reference/setup-steps.md#security-review
def safe_name(name: str) -> str:
    if (not isinstance(name, str) or not re.fullmatch(r"[A-Za-z0-9_-][A-Za-z0-9_.-]*", name)
            or name.endswith(".") or name.split(".", 1)[0].upper() in DEVICE_NAMES):
        raise ValueError(f"unsafe vendor filename {name!r}")
    return name


# doc: docs/dev/reference/setup-steps.md#optional-vendor-downloads
def urls(row: dict, file: dict) -> tuple[str, ...]:
    repo = row["repository"].removeprefix("https://github.com/")
    path = f"{repo}/{row['commit']}/{file['source']}"
    raw = f"https://raw.githubusercontent.com/{path}"
    return (raw, f"https://media.githubusercontent.com/media/{path}") if row["lfs_pointer_fallback"] else (raw,)


# doc: docs/dev/reference/setup-steps.md#optional-vendor-downloads
def read(target: str, path: Path = MANIFEST) -> tuple[set[str], dict]:
    data = json.loads(path.read_text(encoding="utf-8"))
    if data["schema"] != 2:
        raise ValueError("unknown vendor manifest schema")
    hosts = set(data["allowed_hosts"])
    if not hosts or any(not re.fullmatch(r"[a-z0-9.-]+", h) for h in hosts):
        raise ValueError("invalid HTTPS allow-list")
    rows = {}
    names = set()
    if type(data["lfs_pointer_fallback"]) is not bool:
        raise ValueError("invalid LFS fallback flag")
    machine = platform.machine().lower()
    architecture = "x86_64" if machine == "amd64" else machine
    for row in data["runtimes"]:
        row = row | {"lfs_pointer_fallback": data["lfs_pointer_fallback"]}
        if row["platform"] != f"{target}-{architecture}":
            continue
        if (not re.fullmatch(r"https://github\.com/[\w-]+/[\w-]+", row["repository"], re.ASCII)
                or not re.fullmatch("[0-9a-f]{40}", row["commit"]) or row["destination"] != "vendor-libs"):
            raise ValueError("invalid vendor repository, commit or destination")
        files = [f for f in row["files"] if not f.get("planned")]
        for f in files:
            name = safe_name(f["name"]).lower()
            for part in f["source"].split("/"):
                safe_name(part)
            if (name in names or not re.fullmatch("[0-9a-f]{64}", f["sha256"])
                    or type(f["bytes"]) is not int or f["bytes"] <= 0
                    or (f["option"], f["value"]) != ("upscaler", row["engine"])):
                raise ValueError(f"invalid pin for {name}")
            names.add(name)
        license_file = next((f for f in files if f["name"] == row["license_file"]), None)
        if not license_file or row["license_url"] != urls(row, license_file)[0]:
            raise ValueError("licence URL must identify the pinned licence file")
        if row["engine"] in rows or ENGINES.get(row["engine"]) != row["vendor"] or row["engine"] not in ENGINES:
            raise ValueError("invalid vendor or duplicate engine")
        rows[row["engine"]] = row | {"files": [license_file, *(f for f in files if f != license_file)]}
    return hosts, rows
