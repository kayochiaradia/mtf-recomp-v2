# tests

Unit tests (`python -m unittest discover -s tests`), run by the gate. They use temporary folders and made-up files
only; no game files.

| File | Covers |
|---|---|
| `_load.py` | Helper that loads a tool script by path (registered in `sys.modules`, as an import would) |
| `_fake.py` | Builders of made-up game files: tiny NSOs (raw and lz4) and NROs, optionally holding given instruction words, an npdm, a game folder; puts `recomp/` and `tools/prepare/` on the path |
| `test_check_content.py` | `tools/git/check_content.py` |
| `test_coverage_make.py` | `tools/coverage/make.py` (merge, kinds, migration of a table without `kind`) |
| `test_gate.py` | the coverage check and the `doc:` reference check of `tools/gate.py` |
| `test_nup.py` | `tools/prepare/nup.py`: base only, base + update, zstd entries, hash mismatch, truncated or damaged packages, CLI |
| `test_nso_versions.py` | `recomp/nso.py` (lz4 decoder, segments, MOD0, symbols, errors) and `recomp/versions.py` (detection and its errors) |
| `test_gamesource_extract.py` | `tools/prepare/gamesource.py` and `extract.py`: packages and folders, update layouts, refusals, idempotent extraction |
| `test_lifter.py` | `recomp/lifter.py` on synthetic words: memory order of every atomic and barrier, PAC as identity, MTE, system registers, refused encodings |
| `test_lift_diff.py` | `tools/cpu/lift_diff.py`: the differential test per class against Unicorn (each ARMv8.1-8.5 class, flags, SIMD), and that it catches a wrong result. Skipped, with the reason, without clang or Unicorn |
| `test_gen.py` | `recomp/gen.py` end to end on a made-up ExeFS: chunks, manifest, marker, spin gates, one module alone, an NRO in its slot, `lift_coverage.py` and `spin_waits.py` on the same module; compiles the C when clang is found |
| `test_modules_layout.py` | `recomp/executable.py`, `recomp/nro.py`, `recomp/layout.py`, `recomp/branches.py`, `tools/cpu/insn_class.py` |
| `test_patches_spins.py` | `recomp/patches.py` and `tools/cpu/spin_waits.py` |
| `test_build.py` | (phase 3) `tools/build/build.py`: the CPU variants and their flags, the source lists, staleness (dependency files with drive colons and escaped spaces), WSL paths, the synthetic guest program (`tools/build/synth_guest.py`) against `runtime/tests/test_guest.c` and compiled in both variants, the start-up CPU check with a simulated older CPU |
| `test_romfs_prepare.py` | (phase 3, 4) `tools/prepare/romfs.py`: an independent reader follows the image's hash chains; lookup, alignment and order from a folder; a synthetic `.nup` with a decoded zstd side file, a block-indexed zstd entry read back through its index, raw entries; an unchanged copy skips the step |
| `test_gfx_tools.py` | (phase 5a) `tools/gfx/capture_read.py` on capture files written record by record (every record type, an unfinished file, cut files, refused records); `tools/survey/nvn_names.py`'s kinds and check |
| `test_hw_tools.py` | `tools/gfx/flicker.py` on frames made here (a flash is flagged, motion and a cut are not, a flash inside a scrolling picture, the PNG reader and writer) and `tools/gfx/hw_measure.py`'s medians on made-up runs |
| `test_prof_report.py` | `tools/perf/prof_report.py` on a profile written record by record: the records and a file cut short, chains named innermost first (a lifted function by guest module, offset and export), a waiting run split over a slow frame by time, the tables and the folded stacks |
| `test_zstd_index.py` | (phase 4) `tools/prepare/zstd_index.py`: a frame put together block by block (raw, RLE, compressed): records, side file, random ranges against the decoder, staleness, `verify`, refused frames and a damaged index |
| `test_cra_members.py` | (phase 5a3) `tools/survey/cra.py`'s member formats (NARC, the packing kinds, the game's LZ, the reads of a run's log) and (phase 5b) `tools/survey/shader_census.py`'s folders and keys over a made-up BNSH (the walk itself: `test_sm86_front.py`) |
| `_sm86.py` | (phase 5b) The SM86 test helpers: the project's own table (`table()`, the model the tests build and decode words with), the developer's encoding specification if one is found (`spec()`, for the tests of its reader; the reason when not), instruction words built from a class's field names, program headers by field, made-up shaders, control sections and BNSH files holding them |
| `test_sm86_decode.py` | (phase 5b) `sm86/decode/` on a made-up specification (split slots, class choice by pinned value, unknown, ambiguous and alternate-only words, the round trip, `selfcheck` finding a wrong table, refused specifications, `locate`), every class of the own table round-tripped on a word built by field name, and the same on a real specification, skipped with the reason without one |
| `test_sm86_table.py` | The project's own SM86 table (`sm86/decode/table.py`, `sm86/table/`): the file format and its refusals on made-up tables, words of representative classes built bit by bit from the layouts the rows cite and decoded with the real table (forms, .X and its bitwise not, the uniform guard, unlisted bits, the rows written from the game's words: FSEL, I2FP, R2P, P2R, UP2UR, the indexed ULDC, DEPBAR, CALL, RET with its implied `addr`, BRXU, the exit stub), the choice of model (`locate.load_encoding`). Needs no specification |
| `test_surface.py` | The system-surface survey (`tools/survey/surface.py`, `sf_code.py`, `sf_proxies.py`, `sf_runtime.py`) on made-up inputs: the NPDM's service list, names, CMIF / domain / TIPC messages, the constant before a thunk's branch, the walk and the senders on a made-up NSO, host states from a made-up runtime and coverage table, a run's report, the versioned table's check |
| `test_sm86_front.py` | (phase 5b) `sm86/front/`: the key and the trim, c1, refused control sections, the compute shape, the shader store, a made-up BNSH walked (and a look-alike stage record ignored), the program header's fields, decoding stopped by the control section and by an undecodable word |
| `test_sm86_flow.py` | (phase 5b) `sm86/front/flow.py` and `flow_sim.py`: if, if / else, loops, a flagged jump to a later join, the refusal of a jump into another part, the simulation's check |
| `test_sm86_translate.py` | (phase 5b) The translator on synthetic programs (words built with the own table): vertex outputs, carries and 64-bit shifts without int64, the w fold, geometry inputs and emission, the passthrough program and its at-exit handler, tessellation levels, patch locations and coordinates, texture handles and the descriptor limit, quad and warp shuffles, the needs table, the validator against spirv-val, a vertex program's interface. Compiles and validates when the Vulkan SDK is found |
| `test_settings.py` | (plano-7 M1) `tools/settings/`: the table's refusals on a made-up table, menu order and flags, the text keys, the strings and hooks checks, the C table, the launcher's block and the player page, check mode on a made-up repository; the real table's outputs against the committed files |
| `test_fonts.py` | `tools/fonts/`: the text fonts' code points and metrics, `buttons.toml` (every code point of the console's range once, every glyph, shape and base it names, the face layouts, the keyboard names against `runtime/input/pad_map.c`), the button font's hand-written character map read back by fontTools, `glyph_map.py` applying a family and the keyboard, the set's layout and file names against `pl_fonts.c`. Made-up data and the project's sources only: no download, no build |
| `test_font_compare.py` | `tools/fonts/compare_console.py` on tiny made-up fonts (the "console" side wrapped as a BFTTF here): the unwrapping, the same set within the thresholds, smaller letters, narrower digits and a missing code point over them, the Windows box rule, sheets refused inside the repository outside `build/` and pictures only, a missing font as a usage error. No firmware is read |

The differential and compile parts need a clang: set `MTF_CLANG` (any clang; on Windows llvm-mingw), or put one on
`PATH`. The gate fails without one, so those tests cannot be skipped unnoticed. The SM86 tests' SPIR-V parts need the
Vulkan SDK (`sm86/spirv/sdk.py`); the gate fails without it too. Their specification parts need an SM86 encoding
specification on the machine (decision 0010): without one they are skipped and the gate says so.
