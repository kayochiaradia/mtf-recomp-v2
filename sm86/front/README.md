# sm86/front

(Phase 5b.) Shaders as the game stores them, and programs as the translator reads them
(`docs/dev/reference/sm86-shaders.md`, `sm86-translator.md`).

| File | Contents |
|---|---|
| `container.py` | `Shader`: the 0xd8-byte control section, the code, c1; the stage; the key the runtime gives a shader (`shader_key`, `code_length`); the compute shape |
| `bnsh.py` | The BNSH walk: variations, programs, stage descriptors, each checked; control sections outside a BNSH |
| `store.py` | `ShaderStore`: a folder of shaders by key (`<key>.ctl`, `.code`, `.c1`), as a run's dump and the extraction write it; a file that does not hash to its name is refused |
| `program.py` | `Sph` (the program header's fields), `Insn`, `ProgramDecoder` (a program's instructions, decoding stopped where the control section says) |
| `flow.py` | Structured control flow (if / else, do / while) from a program's branches, or `Fail` and the switch stays |
| `flow_sim.py` | The check of a structuring: run against the branch graph on sets of branch outcomes |
