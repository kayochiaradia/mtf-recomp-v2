# 0010. The SM86 encoding specification: never fetched on a player's PC; a table of our own is the player's path

Status: accepted (phase 5b, 2026-12-07). Follows `0007-graphics-at-nvn2.md` (the game's shaders are translated
offline to SPIR-V) and the plan's rule that every GPU and Linux work from the start (`AGENTS.md`, "Every GPU").

## Question

The translator ported from mkw-recomp (`sm86/`) decodes each 128-bit Ampere instruction with an encoding
specification (`instructions.json`: every instruction class, its opcode, its fields and their bit positions). mkw-recomp
builds that specification from NVIDIA's `nvdisasm` and never versions or ships it. What exactly does it need, under
what licence, how does a player get it, can a player without an NVIDIA GPU get it, and what must this project do so a
player's PC translates the game's shaders?

## What mkw-recomp does (measured, 6de36c19)

- `sm86/spec/spec.py` downloads two archives of NVIDIA's CUDA 12.8 "redistrib" packages from
  `developer.download.nvidia.com/compute/cuda/redist/`, pinned by SHA-256: `cuda_nvdisasm` 12.8.90 (for `nvdisasm`)
  and `cuda_nvcc` 12.8.93 (for `ptxas`): 126 MB on Windows, 84 MB on Linux. `ptxas` assembles a minimal sm_86 cubin;
  `nvdisasm` is then run on it with a library of DocumentSASS's (`intercept.c`, MIT; on Windows a DLL injected into
  the suspended `nvdisasm.exe` that rewrites the exe's own `memcpy`) that copies out the text NVIDIA's tool holds in
  memory: its own description of the encoding. nvsass-disassembler's parser (MIT) turns that text into
  `instructions.json` (7.35 MB: 999 classes, 272 alternate classes, 643 opcodes).
- The player's setup runs this (`tools/prepare/shaderstep.py` `sm86_spec`, into `<game>/sm86/`) with a C compiler it
  ships (zig). No licence is shown to the player and nothing is accepted by them; the setup downloads the packages
  directly.
- It is a tool, not a GPU feature: the Windows archive holds `bin/nvdisasm.exe` and `LICENSE` only, and the exe imports
  `KERNEL32.dll` and `WS2_32.dll` alone (no NVIDIA driver library; `llvm-objdump -p`, 2026-12-07). NVIDIA publishes the
  package for Windows x86-64, Linux x86-64 and Linux AArch64 (`sbsa`); not for macOS. So an AMD or Intel PC, Linux, and
  the Steam Deck (Linux x86-64) can run it technically.

## The licence (the `LICENSE` inside `cuda_nvdisasm-windows-x86_64-12.8.90-archive.zip`)

NVIDIA's "CUDA Toolkit End User License Agreement", last updated January 12, 2024:

- 1.1.2 (4): "Unless a developer tool is identified in this Agreement as distributable, it is delivered for your
  internal use only." Attachment A (the distributable files) does not name `nvdisasm` or `ptxas`.
- 1.2 (1): "You may not reverse engineer, decompile or disassemble, or remove copyright or other proprietary notices
  from any portion of the SDK". Copying the encoding text out of `nvdisasm`'s memory is extracting an internal part of
  the tool.
- 1.2 (8): "You may not reverse engineer, decompile or disassemble any portion of the output generated using SDK
  elements for the purpose of translating such output artifacts to target a non-NVIDIA platform."
- 2.1: "The SDK is licensed for you to develop applications only for use in systems with NVIDIA GPUs."
- Preface: the agreement is accepted by downloading or using the software; "If you don't accept all the terms and
  conditions of this Agreement, do not download, install or use the SDK."

So on a player's PC the mkw-recomp path downloads software whose licence the player never saw, uses it for an AMD,
Intel or Steam Deck GPU against 2.1, and extracts the tool's internals against 1.2 (1), all on the player's behalf. The
specification is NVIDIA's text: neither it nor anything derived from it may be shipped.

## Options weighed

1. **mkw-recomp's path on the player's PC.** Works technically everywhere but macOS; refused for the licence reasons
   above, and because the setup would accept NVIDIA's agreement for the player.
2. **Ship the specification, or a table generated from it.** It is NVIDIA's text (1.1.2, 1.2 (2)); refused.
3. **Ship translated SPIR-V.** It is made from the game's code: nothing of the game is distributed (`AGENTS.md`);
   refused.
4. **An encoding table of the project's own**, written from sources whose licences allow it (Mesa NAK's SM70+
   encoder, MIT, which encodes every Ampere instruction NAK emits; the facts nxnative documents per instruction;
   CuAssembler-style published encodings where their licence allows), covering exactly the instruction classes and
   forms the game's 35,045 shaders use (156 classes), with the same field names as the specification so the
   translator does not change. A developer who already has a specification checks the table against it over every
   instruction of the census (the same decode, field by field); the player's PC needs nothing from NVIDIA.
5. **Translate only on a developer machine.** Not a player's path (option 3 again for distribution).

## Choice

Option 4 for the player; for phase 5b, the developer's specification as a local reference:

- This project never downloads, runs or ships `nvdisasm`, `ptxas` or a specification. It carries no spec builder:
  mkw-recomp's `sm86/spec/` (the download, the interception, the parser) is not ported.
- `sm86/decode/` reads a specification through one small interface (`EncodingSpec`: classes by opcode, slots, enums,
  tables) and finds it from `--spec`, `MTF_SM86_SPEC`, or a one-line pointer file `build/sm86/spec-path.txt` that names
  a specification already on the developer's machine. This machine's is the one mkw-recomp's setup built earlier
  (SHA-256 `e94590ff35c832ea3f97491b56e8fdb4a073eb9d4fa95e008065ea6c0f27df15`, two identical copies from 2026-11-20
  and 2026-12-04). It is read in place; no copy enters `build/` or the tree.
- Phase 5b's translation counts (`docs/dev/game/rendering.md`) were measured with that specification. Every check
  that needs one (`tools/shaders/`, the gate's `--check`, the spec-backed unit tests) says so and skips with this
  page's name when none is found.
- The project's own table (option 4) is a phase of its own, before the installer's shader step: until it exists a
  player's PC cannot translate the game's shaders. Its scope is measured: the classes the census decodes to
  (`docs/dev/reference/sm86-decoder.md#what-the-game-uses`).

## Revisit if

- NVIDIA publishes the SM86 encoding under terms that allow redistribution, or its agreement changes 1.2 or 2.1.
- The own table proves impossible for some class (no licence-compatible source states its fields): that class is
  listed with the reason, and the owner decides.

## Follow-up (2026-12-07): the own table, and what it cannot cover

Option 4 is written: `sm86/table/` (data), `sm86/decode/table.py` (`OwnTable`, the same interface as
`EncodingSpec`), `sm86/decode/locate.py` `load_encoding` (`MTF_SM86_ENCODING` = auto | spec | own; auto takes a
specification when one is found, else the own table). Reference: `../dev/reference/sm86-table.md`; sources:
`../research/mesa-nak-sm86.md`. The second "Revisit if" case is met: 18 of the 139 opcodes the game uses have no
allowed source. They are listed below for the owner to decide; none was filled from the specification.

**How each row was derived (the audit trail).**

1. Which opcodes the game uses: `tools/sm86table/raw_census.py` reads bits 0..11 and 91 of every instruction of the
   35,045 programs: no table and no specification involved. 139 opcodes.
2. For each, the encoder function that emits it was looked up in Mesa NAK's `sm70_encode.rs` (MIT, commit fec8830e,
   SHA-256 pinned), else nouveau's GV100 emitter (MIT, same commit), else nxnative's `docs/reference/shaders.md` (MIT,
   d7a32c04, facts only). The row's fields are that function's `set_field` / `set_bit` / `set_*_src` calls, written by
   hand with the same bit ranges; its enums are that function's `match` arms. The row's `source` names the function
   (`nak: OpFFma`), and the loader refuses a source id that `index.toml` does not pin.
3. Field and enum names are the ones the translator (`sm86/glsl`, `sm86/front`) already reads, taken from its code,
   so it runs unchanged.
4. Where a source gives a position without a meaning, or a meaning only by analogy, the row or enum says "inferred"
   (8 cases, `../dev/reference/sm86-table.md#how-each-row-was-written`).
5. Only then was the developer's specification used, as a checker: `tools/sm86table/compare.py` decodes every word
   with both and reports, per own class, pass or fail and which field (name and kind of difference). When a row
   failed, it was rewritten from the allowed source (examples: IADD3's bit 74 is a negation and IADD3.X's a bitwise
   not, per NAK's source types; uniform instructions keep a UPg guard, per NAK's `legalize.rs`). No row, slot, enum
   value or opcode was copied from the specification; the checker writes only counts and own class names, under
   `build/sm86-table/`.

**Measured** (Intel64 Family 6 Model 167, 16 logical CPUs, 6 workers, 2026-12-07 16:10-16:12):

| | `build/shaders` (735 dumped) | `build/shaders-static` (all 35,045) |
|---|---|---|
| Opcodes used / covered by the own table | 119 / 105 | 139 / 121 |
| Instructions decoded by the own table | 148,916 of 151,904 | 9,698,956 of 9,818,088 (98.8 %) |
| Programs decoded whole | 307 | 7,182 |
| Decode compare: same / differ where the translator does not read / differ | 75,242 / 73,674 / 0 | 4,381,945 / 5,317,011 / 0 |
| Specification classes used / every word also decoded by the own table | 132 / 118 | 156 / 138 |
| GLSL, both models in one process: identical / own table cannot decode | 307 / 428 | 7,182 / 27,863 |
| Words with a bit outside their class's fields | 0 | 0 |

**Not covered, and why** (counted without any table or specification by `tools/sm86table/raw_census.py`):

| Opcode (bits 0..11, + 0x1000 for bit 91) | Instructions | Programs | Stages | What the allowed sources say |
|---|---|---|---|---|
| 0x91a | 66,088 | 24,337 | all but tessellation evaluation | nothing: no encoder in `sm70_encode.rs` or the GV100 emitter emits it |
| 0x245 | 33,444 | 14,047 | all but tessellation evaluation | nothing |
| 0xa45 | 2,621 | 2,572 | vertex, fragment | nothing |
| 0x1c45 | 591 | 591 | fragment | nothing |
| 0x208 | 7,654 | 3,089 | vertex, tessellation control, fragment, compute | nothing |
| 0x808 | 4,558 | 2,105 | vertex, fragment, compute | nothing |
| 0xa08 | 114 | 34 | vertex, fragment | nothing |
| 0x804 | 2,565 | 1,510 | vertex, compute | nothing |
| 0x1abb | 696 | 110 | vertex, fragment, compute | nothing for this opcode (nxnative's bindless constant operand is described for 0xab9 and 0x582, not 0xabb) |
| 0x944 | 256 | 255 | fragment | nothing |
| 0x357, 0x957 | 104 each | 104 | geometry | nxnative: a geometry shader's exit stub is set up with 0x357 and runs 0x957 before its exit, neither doing anything per thread; no fields. NAK's nearest, `OpBMov`, is 0x355 / 0x356 |
| 0x803 | 177 | 127 | vertex, fragment | nothing |
| 0x34e | 104 | 104 | geometry | nothing for the opcode (nxnative names the instruction that sets up the exit stub, without its opcode) |
| 0x949 | 35 | 13 | vertex | nothing |
| 0x1883 | 14 | 1 | fragment | nxnative: UP2UR is 0x883 (bit 91 set as on every uniform instruction) and what it computes; not its fields |
| 0x1958 | 5 | 1 | vertex | nothing |
| 0x950 | 2 | 2 | fragment | nothing |

No name is given to them here: no allowed source pairs these opcodes with instruction names, and the pairing
the checker can report is the specification's, which is not to be written into the tree.

What could supply them, for the owner to rule on (none was read or used):

- nxnative's own Ampere decoder, `dm/third_party/ryujinx/src/Ryujinx.Graphics.Shader/Decoders/DecoderAmpere.cs` with
  `AmpereOp.cs` and `InstEmitAmpere*.cs` (commit d7a32c04, under its `dm/third_party/ryujinx/LICENSE.txt`; seen in the
  file list only, not opened). It is code, which this page and `THIRD_PARTY_NOTICES.md` keep out (nxnative: facts
  only), and nxnative's text says its field positions follow "CuAssembler's sm_86 tables", which are taken from
  `nvdisasm`'s output.
- CuAssembler and turingas (MIT): their tables are learned from `nvdisasm`'s output, excluded by this decision.
- The game's own words: the opcodes and the bits that vary are measured without any table
  (`build/sm86-table/raw-census-shaders-static.tsv`), and NVIDIA's public instruction-set list names what each
  mnemonic does. Writing rows from that would be a new derivation method (the meaning of each field still has to come
  from somewhere); not done.

The same provenance question applies, in a smaller way, to the 8 facts already taken from nxnative's text (cited in
10 places, each `nxnative:`): its text credits CuAssembler for some positions. They are listed in
`../research/mesa-nak-sm86.md#sources` so they can be dropped if the owner rules so.

Until the owner decides, `auto` keeps the developer's specification first: the own table alone translates 7,182 of
the 35,045 programs.

## Follow-up, round 2 (2026-12-07): the 18 opcodes from the game's own words

The owner's coordinator allowed a new method for the 18 opcodes above: derive each row from the game's own
instruction words (which bits vary, their values, how they co-vary with the neighbouring instructions' registers,
predicates and targets), the structure the allowed sources give the same operation's siblings (NAK's ALU forms and
operand positions, `OpSel`, `OpI2F`, `OpBra`, `OpBMov`, `OpLdc`, the GV100 emitter's `emitBRA`), nxnative's text for
the exit stub, and behaviour: the translated program must be right (branch, call and return targets on instruction
boundaries, the flow check passing, def-use consistent with the neighbours). The specification stayed a checker only,
run after the rows were written.

**Audit trail.** Every measurement a row rests on is rerun by `tools/sm86table/evidence.py` (16 claims, no table or
specification needed beyond the opcode key; exits 1 when a claim fails), and the row's `source` names the check
(`game: ... (evidence.py fsel)`); `index.toml` has a `game` source for them. The per-row derivation is the table in
`../dev/reference/sm86-table.md#how-each-row-was-written`.

**What the evidence could not fix, and how the row handles it.**

- RET's `addr` (REL): both RET words give a base of 0 and a register holding the return address, so the target is
  Ra + base; where a non-relative form would be encoded no word shows. The row implies it (a field over no bits).
- CALL's and RET's depth mode at bit 86 lists only the value the game uses (NOINC / NODEC, by behaviour); a word
  with 86 clear is refused.
- DEPBAR's bit 47 is set in every word; its meaning is not determined. Pinned to 1; the translator ignores DEPBAR.
- P2R / UP2UR `insert` is placed at R2P's byte select by analogy; it is zero in every word.

A row was rewritten twice after the checker failed it (first run: 295 words in 3 classes), each time from the
evidence, not from the specification: P2R and UP2UR lacked `insert` (the translator reads it; added at R2P's
position), the 0x357 row lacked its source register (NAK's `OpBMov` 0x356 places it at 32..40; R0 in every word).

**The 8 facts from nxnative's text (task 2).** Each was re-derived from NAK plus the game's words and its nxnative
citation dropped: FMZ (NAK `dnz` at 76, `from_nir.rs`, NIR's `fmulz` / `ffmaz`), IMAD's only negation on C, IMAD.X's
.X and carry, TEX 0x1f60's uniform-register handle, the SULD / SUST bound forms, OUT type 0 as FINAL, VOTEU's
destination, TEX's half-packed results. nxnative is still cited only by the three exit-stub rows (LEPC, 0x357,
0x957), as the round-2 brief asked.

**Measured** (Intel64 Family 6 Model 167, 16 logical CPUs, 12 workers, 2026-12-07 17:03-17:06):

| | `build/shaders` (735 dumped) | `build/shaders-static` (all 35,045) |
|---|---|---|
| Opcodes used / covered by the own table | 119 / 119 | 139 / 139 |
| Instructions decoded by the own table | 151,904 of 151,904 | 9,818,088 of 9,818,088 |
| Programs decoded whole | 735 | 35,045 |
| Decode compare: same / differ where the translator does not read / differ | 78,230 / 73,674 / 0 | 4,501,077 / 5,317,011 / 0 |
| Specification classes used / every word also decoded by the own table | 132 / 132 | 156 / 156 |
| GLSL, both models in one process: identical / same failure with both | 734 / 1 | 35,044 / 1 |
| Words with a bit outside their class's fields | 0 | 0 |

The one failure is the same program in both sets (a texture handle picked at run time, the translator's
`KNOWN_GAPS`), with the same step and text whichever model decodes it. With `MTF_SM86_ENCODING=own`,
`tools/shaders/translate_all.py --check` passes on the dumped shaders (734 of 735, the known gap). The gate runs the
own-table steps (step 12 of `tools/gate.py`).

`auto` still takes a specification first when one is found. With the own table now decoding and translating every
program as a specification does, whether `auto` should prefer the own table, and whether the remaining nxnative
citations stay, are the owner's calls.

## Follow-up 3 (2026-12-07): the own table always

**The owner's decision**, in his words: "deixa a tabela própria sempre, desde que não tenha nenhuma perda e não seja
tão lenta" (keep the own table always, as long as nothing is lost and it is not that slow).

**The two conditions, measured** on commit 5a3abeb (the table, decoder and translator as committed), Intel Core
i9-11900K (8 cores, 16 threads), 64 GB, Windows 11, 12 worker processes, with the developer's specification as the
other side (details: `../dev/reference/sm86-table.md#what-we-do-the-same-and-where-we-differ`):

- No loss. All 35,045 programs (9,818,088 instructions): no word decodes differently where the translator reads;
  35,044 programs translate to byte-identical GLSL and, through the whole pipeline, byte-identical SPIR-V and
  interface descriptions with either model, decoded and translated in the same worker; the one left fails the same way
  with both (a translator gap, `KNOWN_GAPS`). The route's 735 dumped programs: 734 identical, the same 1. The
  translation outputs already under `build/sm86/out/`, made with the specification, are byte for byte what the own
  table gives (1,468 and 70,088 files matched), so they were kept.
- Not slower. The full static translation to GLSL, three runs per model alternated: wall time 62.1 s with the own
  table against 65.7 s (5.4 % faster); summed over the programs, decode 394.5 s against 443.2 s (11 % faster), the
  translation 308.4 s against 303.7 s (1.5 %, within the runs' own spread of about 2 %); the model's load 48 ms per
  worker against 195 ms, and 26.1 ms against 104.8 ms alone in a fresh process.

**What changed.** `locate.load_encoding` returns the own table unless a specification is asked for (`--spec PATH` or
`MTF_SM86_ENCODING=spec`); the `auto` choice is gone, and a leftover `MTF_SM86_ENCODING=auto` is refused with a message
naming the two choices. The outputs the runtime and the gate read (`build/sm86/out/shaders`, `shaders-static`,
`build/sm86/results-<folder>.tsv`) are the own table's; a run with a specification writes `-spec`-suffixed ones beside
them. The gate's translation check (step 11) decodes with the own table and needs no specification; step 12 keeps
the table's own checks (sources, census, evidence) and runs the checker only when a specification is found. The SM86
tests build their words with the own table; only the tests of the specification's reader need one.

A specification stays what this decision always allowed: a file a developer already has, read where it is, now only
to check the table against (`tools/sm86table/compare.py`, `speed.py`).
