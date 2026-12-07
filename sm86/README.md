# sm86

(Phase 5b.) Offline translator of the game's 35,045 SM86 (Ampere) shader programs to Vulkan 1.3 SPIR-V, every stage
the game has (vertex, tessellation control and evaluation, geometry, fragment, compute), each with a description the
Vulkan back end reads (`docs/dev/reference/sm86-interface.md`). Standard SPIR-V only: no vendor extension, no float64
or int64, no subgroup size assumed. Decoding reads the project's own encoding table in `table/` (written from published sources and the game's
own words; it decodes every instruction the game uses, and the translation is byte for byte the one a developer's
specification gives: `docs/dev/reference/sm86-table.md`). A specification already on a developer's machine is read only
by the checker or on request (decision 0010: never fetched or shipped). Dependencies point one way:
`decode` <- `front` <- `glsl` <- `pipeline`; `spirv` and `interface` sit beside `glsl`.

| Folder / file | Contents |
|---|---|
| `decode/` | The encoding specification's reader (`spec.py`), the own table's reader (`table.py`), the table-driven decoder and its round trip (`decoder.py`), where the specification is found and which model is used (`locate.py`) (`docs/dev/reference/sm86-decoder.md`) |
| `table/` | The project's own encoding table: classes, fields and enums as data, each row with its source (`docs/dev/reference/sm86-table.md`) |
| `front/` | A shader as the game stores it and its key (`container.py`), the BNSH walk that finds them (`bnsh.py`), a folder of shaders by key (`store.py`), a program's header and decoded instructions (`program.py`), the flow structuring and its check by simulation (`flow.py`, `flow_sim.py`) (`docs/dev/reference/sm86-shaders.md`) |
| `glsl/` | Program to GLSL 4.6: the Builder and its instruction families (`builder.py`, `alu.py`, `mem.py`, `tex.py`, `thread.py`, `attrs.py`), the declarations (`head.py`), the program and its flow (`translate.py`, `subroutines.py`), shared helpers (`common.py`) (`docs/dev/reference/sm86-translator.md`) |
| `spirv/` | The Vulkan SDK's libraries (`sdk.py`), GLSL to SPIR-V in-process with libshaderc (`shaderc.py`), validation with SPIRV-Tools (`validate.py`), the device needs read from a module (`features.py`) |
| `interface.py` | The per-shader description (`<key>.json`) |
| `pipeline.py` | One shader through every step (decode, translate, compile, validate, needs), timed, with the step and reason of a failure |

The tools that run it over the game are in `tools/shaders/`; everything they write is the game's and stays under
`build/`.
