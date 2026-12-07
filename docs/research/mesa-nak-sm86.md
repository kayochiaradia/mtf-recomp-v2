# What the own SM86 table was written from

Read 2026-12-07 for the project's own SM86 encoding table (`sm86/table/`, decision 0010's option 4 and its
follow-up). Facts about the sources, the exact files, and what was done with them. The table's rules are in
`../dev/reference/sm86-table.md`; the licence question is `../decisions/0010-sm86-encoding-spec.md`.

## Sources

| Project | Where | Commit | Licence | Use |
|---|---|---|---|---|
| Mesa NAK (the Rust SM70+ back end) | https://gitlab.freedesktop.org/mesa/mesa, `src/nouveau/compiler/nak/` | fec8830e9c94b1d67f3d8469467d5529fb2978cd (tag mesa-26.3.1) | MIT (Copyright 2022 Collabora, Ltd.; `docs/license.rst` lists NAK under MIT) | facts: the bit position of every field of the classes the game uses, the operand forms (`encode_alu_base`), the enum values (`set_rnd_mode`, `set_float_cmp_op`, `set_mem_type`...), which modifier a source takes (`ir.rs` source types: I32 negation, B32 bitwise not), the uniform guard (`legalize.rs`); for the opcodes it does not emit, the layout of their siblings (`OpSel`'s condition, `OpI2F`'s fields, `OpBra`'s offset and condition, `OpBMov` 0x356's source register, `OpIAdd3X`'s carry, the SM100 `OpLdc` / `OpTex` uniform-register operand at 24 / 40); FMZ from `from_nir.rs` (`dnz` for `fmulz` / `ffmaz`) |
| Mesa NAK system values | `src/nouveau/compiler/nak_private.h` (`NAK_SV_*`) | same | MIT | facts: the S2R / S2UR / CS2R register numbers |
| nouveau codegen, GV100 emitter | `src/gallium/drivers/nouveau/codegen/nv50_ir_emit_gv100.cpp` | same | MIT (Copyright 2020 Red Hat Inc.) | facts: FMUL's scale field (`emitPDIV`), BAR's mode, reduction and immediate barrier (`emitBAR`), the 16 float compares (`emitCond4`), the branch family's depth mode from bit 86 (`emitBRA`, CALL's and RET's NOINC / NODEC) |
| nxnative | https://github.com/seedds/nxnative, `docs/reference/shaders.md` | d7a32c04b969f8fa9cf4a0dc7e12da7126025de5 | MIT (Copyright 2026 seedds; `LICENSE`) | facts only, no code: the geometry exit stub (LEPC writes its own address; 0x357 / 0x957 do nothing per thread), cited by the rows `lepc`, `bmov_dst64_reg`, `bmov_dst64_imm`. The other facts taken from it in the first round are now written from NAK and the game's words (below) |
| Mesa NIR op definitions | `src/compiler/nir/nir_opcodes.py` | fec8830e | MIT | facts: `fmulz` / `ffmaz` are multiplies where zero times anything is +0 (the translator's FMZ) |
| the game's own words | `build/shaders-static`, `build/shaders` (never in the tree) | the extracted programs | measurements of the game's code | which bits of an opcode vary, their values, how they co-vary with the neighbouring instructions' registers, predicates, branch targets and bank-1 jump tables: `tools/sm86table/evidence.py` reruns every one a row cites |
| this project's translator | `sm86/glsl/*.py`, `sm86/front/program.py` | working tree | MIT | names only: the field names, enum names and class-name tokens it reads, so the decode is what it expects |

Not used, and why: `nvdisasm`, its output and anything built from it (NVIDIA's licence, decision 0010); the
developer's `instructions.json` (only as a checker: `tools/sm86table/compare.py`); mkw-recomp's specification builder;
Longshot (GPL-3); CuAssembler and turingas (their sm_86 tables are taken from `nvdisasm`'s output); Eden and Ryujinx
(their decoders are Maxwell's: no Ampere table); Eglantine, Lichii, Fritchii (GPL).

nxnative's own text says its field positions "follow Mesa NAK's SM70 encoder, CuAssembler's sm_86 tables and the facts
of other projects (Eglantine)" (`docs/reference/shaders.md`, the Ampere entry). Of the facts the first round took
from it, all but the exit stub's are now written from NAK and the game's words alone (the table in
`../decisions/0010-sm86-encoding-spec.md`, round 2); the three rows that still cite it say `nxnative:` in their
`source`, so they can be dropped or replaced if the owner rules that this inherited provenance is not acceptable.

## The files

`tools/sm86table/fetch_sources.py` fetches each into `build/reference/<project>-<commit>/` (never into the tree) and
refuses a file whose SHA-256 differs; `--check` verifies what is there without the network.

| File | SHA-256 | Role |
|---|---|---|
| `src/nouveau/compiler/nak/sm70_encode.rs` | cd45b5d3690316da9b991a5e5919c68833ab54ea04575c9f14cab41ea6784cd0 | source `nak` |
| `src/nouveau/compiler/nak_private.h` | 6a4654372c24e0ca2a103b429c11babedef6ce21cc75731339a28e61ce83736a | source `nak-sv` |
| `src/gallium/drivers/nouveau/codegen/nv50_ir_emit_gv100.cpp` | 9ba4be369c36fc721b456771d465ee7cfbf86752460ddc682cf2e1a8285d80a5 | source `gv100` |
| nxnative `docs/reference/shaders.md` | 1069dfbac04d071ee3195ab9d576ed2e30efe7f3a0a1cdb14a25ced1a9817e43 | source `nxnative` |
| `src/nouveau/compiler/nak/ir.rs` | d297a3b1c2148d0f9875d6c099e34e4c9780afc56f49998468be509dc4e75485 | context: ops, source types, `is_uniform` |
| `src/nouveau/compiler/nak/legalize.rs` | 17138fae49dfd7841bfea9d8b94c555ef9f9fee2d855783f567c408af1452efa | context: a uniform guard kept only by uniform instructions |
| `src/nouveau/compiler/nak/sm70.rs` | 49a9ea75eff9ceabf457a45a914769f13229155183bb647507e38c43c4313080 | context |
| `src/nouveau/compiler/nak/from_nir.rs` | 28b9b1e07654d32d9b8c3fdd2e26c5bde698f6960346f411e35c7e497ed0e7a0 | context: `dnz` set for `fmulz` / `ffmaz` |
| `src/compiler/nir/nir_opcodes.py` | 3befc2994c6ba737a1f5652aca06013f3025792bfadeb144b39bb70b4c5de8a8 | context: `fmulz` / `ffmaz` defined |
| `src/nouveau/compiler/nak.h` | 0b444d48b336df925f2bb3f7fd560851258f8e054d217aa916a896a82f0f0a8b | context |
| `src/gallium/drivers/nouveau/codegen/nv50_ir_emit_gv100.h` | aecdc0b8a4445f0f8f6c9c3fae2fe7232fc36e8d8f6b98af54dfebbb44966415 | context: `emitInsn`, `emitField` |
| Mesa `docs/license.rst` | 0d1a0472ecc81830e75c20d59b0ea02841e3db21255e0ebad97ab682c54d6615 | the licence statement |
| nxnative `LICENSE` | a65554a74de59bf4d2210f3d4381c67d6fc6fa78f237f83c85543773319efa7b | the licence |

## What was done with them

Facts, not code: no line of Rust or C++ was copied. A row is a field list written by hand from the encoder function
its `source` names (`nak: OpFFma` is `impl SM70Op for OpFFma` in `sm70_encode.rs`); a position written there as
`set_field(78..80, ...)` is written `78..80` in the table (same half-open range). Enum values are the encoder's own
`match` arms. Where the source gave a position but no meaning, or a meaning only by analogy, the row says "inferred"
(the list: `../dev/reference/sm86-table.md#how-each-row-was-written`).

What none of the published sources covers (18 of the 139 opcodes the game uses, 119,132 of its 9,818,088
instructions) was written in round 2 from the game's own words, the layouts NAK gives the same operations' siblings
and the GV100 emitter (decision 0010's follow-up, round 2; the per-row table in
`../dev/reference/sm86-table.md#how-each-row-was-written`). No other published permissive source found states their
encodings without having taken them from `nvdisasm` (above).
