# tools/coverage

| File | What it does |
|---|---|
| `make.py` | Writes `docs/coverage.tsv` from `build/survey/imports.tsv`, keeping human-edited rows (merged by kind and symbol) and reporting added/removed symbols. Only rows of kind `import` follow the survey; rows of kind `nvn`, `svc` or `ipc` (a service command the host answers, `<interface>#<command id>`) are kept as they are. Reads a table without the `kind` column (phase 0) as all imports. |