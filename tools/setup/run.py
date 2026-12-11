"""Starts the step runner as a script: `python tools/setup/run.py --install FOLDER ...` (tools/setup/runner.py says
the options). The way an installation runs it, with the Python it brings: no package needs to be installed.

Why a script beside the package: the embedded interpreter of a release runs files, and this folder's own names
must not stand first on the import path (it is replaced by the code root before anything is imported).
doc: docs/dev/reference/setup-steps.md#running-it
"""

from __future__ import annotations

import sys
from pathlib import Path

sys.path[0] = str(Path(__file__).resolve().parents[2])

from tools.setup.runner import main  # noqa: E402

if __name__ == "__main__":
    raise SystemExit(main())
