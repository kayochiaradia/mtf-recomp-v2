# tools/sm86table

The project's own SM86 encoding table (`sm86/table/`, `docs/dev/reference/sm86-table.md`): its sources, its coverage
of the game's shaders, the game's own evidence for the rows no published encoder gives, and its check against a
developer's specification. Everything they write goes under
`build/sm86-table/` or `build/reference/` (never into the tree); at most 12 worker processes.

| File | Contents |
|---|---|
| `fetch_sources.py` | Fetches the files the table's rows cite (Mesa at fec8830e, nxnative at d7a32c04; NIR's op definitions for FMZ) into `build/reference/`, each checked against its pinned SHA-256; `--check` verifies without the network |
| `raw_census.py` | Opcodes (bits 0..11 and 91) of every instruction of a shader folder, with programs, stages and the bits that vary; needs no table and no specification |
| `evidence.py` | Reruns every measurement a row's `source` cites as `game: ... (evidence.py <check>)`: how the game's words of an opcode vary and co-vary with the neighbouring instructions (registers, predicates, branch and call targets, jump tables in bank 1), and checks the 16 claims the rows rest on; needs no specification; exits 1 when a claim fails |
| `census.py` | The folder decoded with the own table alone: classes used (instructions, programs, stages), words no class takes and why, bits set outside a class's fields |
| `compare.py` | The own table against a specification used only as a checker: every word decoded with both and compared as the translator reads it; `--glsl` translates every program with both in one process and compares the GLSL byte for byte; `--spirv` runs the whole pipeline with both and compares the SPIR-V and the interface description. Writes counts and the own table's class names only |
| `speed.py` | The two models' times on the same translation to GLSL: wall time, and summed over the shaders the model's load in each worker, decode and translate, runs alternated; `--load N` the load alone in fresh processes. Needs a specification (one side of the comparison) |
