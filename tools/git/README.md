# tools/git

| File | What it does |
|---|---|
| `check_content.py` | Refuses files that look like game content: NSO/NRO/NCA/NSP/XCI/.nup by magic or extension, BNSH and SPIR-V, files carrying the generated-file marker (`recomp/layout.py`), files over 2 MiB, PNG outside `docs/images/`, anything under `build/`. Staged files by default, `--all` for the whole index |
| `pre-commit` | The hook: runs `check_content.py` |

Install in a fresh clone: `git config core.hooksPath tools/git` (mark the hook executable with
`git update-index --chmod=+x tools/git/pre-commit`).
