"""Does this processor have every feature of x86-64-v3, the one CPU level the game is built for (decision 0016)?

Why: the environment step refuses a PC whose processor cannot run the program it is about to build, before any
step spends minutes on it. The features are the runtime's (runtime/app/cpucheck.c) and the launcher's
(launcher/core/src/cpu.rs): AVX, AVX2, BMI1, BMI2, F16C, FMA, LZCNT, MOVBE, XSAVE. Python cannot read CPUID, so it
asks the shipped clang what `-march=native` turns on (its predefined macros), or reads /proc/cpuinfo on Linux.
doc: docs/dev/reference/setup-steps.md#the-steps

Usage: lacking(clang) -> (the features this processor lacks, how it was told); ([], "not checked: ...") when
neither way works (the runtime refuses at its start with exit 4 then).
"""

from __future__ import annotations

import subprocess
from pathlib import Path

# feature: (clang's macro with -march=native, Linux's /proc/cpuinfo flag)
V3 = {
    "AVX": ("__AVX__", "avx"), "AVX2": ("__AVX2__", "avx2"), "BMI1": ("__BMI__", "bmi1"),
    "BMI2": ("__BMI2__", "bmi2"), "F16C": ("__F16C__", "f16c"), "FMA": ("__FMA__", "fma"),
    "LZCNT": ("__LZCNT__", "abm"), "MOVBE": ("__MOVBE__", "movbe"), "XSAVE": ("__XSAVE__", "xsave"),
}  # fmt: skip


def from_macros(text: str) -> list[str]:
    macros = {line.split()[1] for line in text.splitlines() if line.startswith("#define ")}
    return [f for f, (m, _) in V3.items() if m not in macros]


def from_cpuinfo(text: str) -> list[str]:
    flags: set[str] = set()
    for line in text.splitlines():
        if line.startswith("flags"):
            flags = set(line.split(":", 1)[1].split())
            break
    return [f for f, (_, flag) in V3.items() if flag not in flags]


def lacking(clang: str) -> tuple[list[str], str]:
    if clang:
        try:
            r = subprocess.run([clang, "-march=native", "-dM", "-E", "-x", "c", "-"], input="", capture_output=True,
                               text=True, timeout=60, check=False)  # fmt: skip
            if r.returncode == 0 and "__x86_64__" in r.stdout:
                return from_macros(r.stdout), f"{clang} -march=native"
        except (OSError, subprocess.TimeoutExpired):
            pass
    info = Path("/proc/cpuinfo")
    if info.is_file():
        return from_cpuinfo(info.read_text(errors="replace")), "/proc/cpuinfo"
    return [], "not checked: no clang to ask and no /proc/cpuinfo"
