# SM86 encoding table: the project's own

## What it is

The decoding model of the game's Ampere (SM86) instructions written by this project without a developer's
specification (decision 0010, option 4, and its follow-ups): which bits of a 128-bit word are the opcode, which are
each field, which values an enum field may hold and what they are called. It lives in the tree as data
(`sm86/table/*.toml`), is loaded by `sm86/decode/table.py` (`OwnTable`) and is read by the same decoder as a
developer's specification (`sm86-decoder.md`), so the front end and the translator do not change. Every tool decodes
with it, on a player's PC and on a developer's (decision 0010, third follow-up: the owner's decision, after no loss
and no slowdown were measured, below); nothing from NVIDIA is needed. A specification already on a developer's
machine is only the checker's.

It decodes every instruction of the game's 35,045 programs (9,818,088 words, 139 opcodes, 212 classes). Most rows
come from published encoders (Mesa NAK, nouveau's GV100 emitter); 18 opcodes no published encoder emits were written
from the game's own words (which bits vary, how they co-vary with the neighbouring instructions) and the structure the
encoders give their siblings, each with the measurement that settles it (`tools/sm86table/evidence.py`).

## How it works

### The file format

`sm86/table/index.toml` holds what the rows share; the class files (`alu.toml`, `convert.toml`, `uniform.toml`,
`memory.toml`, `texture.toml`, `control.toml`, `thread.toml`, listed in `meta.files`) hold one `[[class]]` per row.

- `[meta]`: `opcode_bits` (`"0..12,91"`: bits 0..11 and bit 91, the same 13-bit key the specification and the raw
  census use), `files`, `unlisted_bits` (below).
- `[sources.<id>]`: every source a row may cite. Published files carry project, file, commit, SHA-256 and licence;
  `translator` (names only) and `game` (the measurements `evidence.py` reruns) are this project's. A row's `source`
  starts with one of these ids (`"nak: OpFFma"`); the loader refuses any other.
- `[enums.<name>]`: `values` (name to value) and the `source` the values come from. The names are the ones the
  translator compares against; `""` is "no modifier". An enum lists only the values its source gives: a word with
  another value there is not that class.
- `[groups]`: named lists of field lines shared by many rows (`sched`, `guard`, `uguard`, `rd`, the operand groups).
- `[formsets.<name>]`: operand forms (next section).

A field line is `<name> <bits> [<enum> | call:<NAME>] [=<constant>]`. Bits are half-open ranges and single bits as
the source writes them (`78..80` is bits 78 and 79, as Rust's `78..80`); a list (`64..67,72..77`) puts field bit i at
the i-th listed position; `a|b` gives a call two slots (the constant-bank pair, `ConstBankAddress(Sb_bank,Sb_addr)
54..59|40..54 call:ConstBankAddress`, read raw as bank and offset). `=<value>` makes a constant: the class only takes
words with that value there. Bits `-` make a field over no bits: a value the row implies for every word it accepts
(its enum's value 0), used only where behaviour fixes the value the translator reads but no word shows where it is
encoded (RET's `addr`). A class row has `name`, `mnemonic`, `opcode`, `use` (groups), `fields`, `source`, and
optionally `formset` / `forms` and `alternate`.

The loader refuses, naming the file and the class: an unknown enum, group, formset or source; two fields on one bit;
a field defined twice; a class name used twice; a malformed line; a formset row whose opcode is not 9 bits.

### Operand forms

ALU instructions keep a 9-bit opcode and put the operand form in bits 9..11 (nak: `encode_alu_base`): 1 register
operands, 2 an immediate as C, 3 a constant as C, 4 an immediate as B, 5 a constant as B, 6 a uniform register as B,
7 a uniform register as C (6 and 7 set bit 91). Where C is the immediate, constant or uniform register it sits at bits
32.., and the register B moves to 64..71. A row with `formset` becomes one class per form, named
`<name>__<token>` (`ffma__RCR`), its opcode the 9-bit opcode with the form and bit 91, its operand groups the form's;
`forms` keeps only the forms the source (or the game) gives. Uniform-datapath rows (`u3`, `u2`...) use forms 1, 2 and
4 with bit 91 always set (nak: `encode_ualu`).

### Unlisted bits

`unlisted_bits = "zero"`: each class gets a constant 0 over every bit none of its fields describes. A word with such a
bit set is not that class, so a modifier the table does not know makes the word undecodable instead of decoding
without it. This is what makes a row written from the game's words safe: a field whose other values the game never
shows is either listed with only the values seen or left unlisted, so a word unlike the game's is refused, not read
wrongly. Measured on the 9,818,088 instructions of the game's 35,045 programs (`tools/sm86table/census.py`,
2026-12-07): every word decoded, none refused by its opcode's classes, no bit set outside a class's fields.

### Choosing the source

The own table is always the model, on a player's PC and on a developer's (the owner's decision, decision 0010's third
follow-up). `sm86/decode/locate.py` `load_encoding(choice, explicit_spec)` returns it unless a specification is asked
for: by `choice`, else "spec" when a specification path is passed (`--spec PATH`), else `MTF_SM86_ENCODING`, else
`own`:

| Choice | Model |
|---|---|
| `own` (the default) | the own table (`sm86/table/`) |
| `spec` | the developer's specification, found by `find()` (`--spec`, `MTF_SM86_SPEC`, `build/sm86/spec-path.txt`); `SpecMissing` with the three ways to point at one when there is none. For the checker (`tools/sm86table/compare.py`) and a developer's explicit request |

Another value, a leftover `auto` included (removed with that decision), fails with a `ValueError` naming the two
choices. A specification in use is loaded and read exactly as before; the choice only picks the file.
`describe_encoding(model)` names the model for logs, `is_own(model)` tells them apart. The tools that decode
(`tools/shaders/class_census.py`, `sass_list.py`, `translate_all.py`) take the model from `load_encoding`; their
outputs with the own table have the plain names the runtime and the gate read (`build/sm86/out/shaders`,
`build/sm86/out/shaders-static`, `build/sm86/results-<folder>.tsv`), and a run with a specification appends
`locate.output_suffix(model)`, `-spec`, so it never overwrites them. The SM86 tests build their words with the own
table (`tests/_sm86.py` `table()`); only the tests of the specification's reader on a real specification need one
(`spec()`) and skip without it.

### How each row was written

Every row names its source; the rules:

- Bit positions and forms: copied by hand from the encoder function the row names in Mesa NAK's `sm70_encode.rs`
  (`nak: OpLdc` is `impl SM70Op for OpLdc`) or the GV100 emitter (`gv100: emitBAR`).
- Enum values: the encoder's own `match` arms (`set_rnd_mode`, `set_mem_type`, `set_tex_dim`...); the S2R register
  numbers from `NAK_SV_*`.
- Names (fields, enum names, class-name tokens such as `Ra32`, `sImm`, `mov__RI`, `r2p__RIR`, `tex_scr_urc_`,
  `bmov_dst64`): the translator's (`sm86/glsl`, `sm86/front`, `tools/shaders/translate_all.py`), so it reads the decode
  unchanged. Where the translator has no name (`uldc_index`, `depbar`'s fields), the name is descriptive and ours.
- Which meaning a modifier bit has: NAK's source types (`ir.rs`): an I32 source's bit is a negation, a B32 source's a
  bitwise not, so IADD3 and IADD3.X are two classes on bit 74 (`iadd3`, `iadd3_x`).
- The guard of an instruction whose results are all uniform is a uniform predicate (`uguard`: `UPg`): NAK keeps a
  uniform guard only on such instructions (`legalize.rs`).

**Rows written from the game's words.** No published encoder emits 18 of the opcodes the game uses. For those, and
for facts the encoders leave open, the row is written from: the game's own words (which bits vary, their values, and
how they co-vary with the neighbouring instructions' registers, predicates and targets); the layout NAK gives the
same operation's siblings (its ALU forms and operand positions, `OpSel`, `OpI2F`, `OpBra`, `OpBMov`, `OpLdc`); the
GV100 emitter; and, for three rows, nxnative's text. The hypothesis has to make the translated program right: every
branch, call and return target lands on an instruction, the register and predicate a field names is the one the
neighbouring instructions write or read, and the translated program is the same with the table as with any other
reading. `tools/sm86table/evidence.py` reruns every measurement below (`game: ... (evidence.py <check>)` in the
row's `source`) and fails when a claim stops holding.

| Row (opcodes) | Layout from | The game's words (evidence.py check, shaders-static) | Fixed by behaviour | Left open |
|---|---|---|---|---|
| `fsel` (0x208, 0x808, 0xa08) | NAK ALU forms 1/4/5; condition at 87..90 (not 90) as `OpSel` (0x007); F32 source modifiers (A 72/73, B 63/62) | `fsel`: forms 1, 4, 5 only (7,654 / 4,558 / 114); all 4,558 immediates read as F32 constants; the condition is a predicate written before in all 12,326; Rd read by F32 instructions in 11,916 of 12,199 read | float select | the abs bits are never set |
| `i2fp` (0x245, 0xa45, 0x1c45) | `OpI2F` (0x106): srcfmt 84..86,74, dstfmt 75..77, rnd 78..80; forms 1/5/6 | `i2fp`: in all 36,656 words 76 and 85 are set (F32 from a 32-bit integer) and 60..62 clear; signed bit set in 31,474; rnd 0 or 3; Rd read by F32 instructions or F2I in 36,653 | | |
| `r2p__RIR` (0x804) | form 4: Ra 24, mask at 32..64 | `r2p`: byte select 76..77 = 0, 1, 2; of 601 R2P reading a value an earlier R2P read, 317 would read the same bits again if 76..77 were not a byte select, none does because of it | byte select | |
| `p2r__RIR` (0x803), `up2ur__UIU` (0x1883) | form 4 (uniform: `encode_ualu`); `insert` at R2P's 76..78 | `p2r`: all 177 / 14 masks are one bit naming a predicate written before, from RZ / URZ, 76..77 zero; results read by ISETP.NE / UISETP.NE against zero (57 / 12) | | `insert`'s position (inferred from R2P; zero in every word) |
| `uldc_index` (0x1abb) | the 0xab9 row plus a uniform register at 24..30 and bit 91 (NAK's SM100 LDCU names its offset register at 24) | `uldc-index`: 696 words, URa written by UIMAD (690), USHF (5), ULEA (1); 64-bit loads (294) into even registers; the BRXU table it loads holds instruction pcs (595 of 595) | | |
| `depbar` (0x91a) | count 38..43, scoreboard 44..47 (NAK's 3-bit scoreboards) | `depbar`: 44..48 = 13 in all 66,088; operations issued on scoreboard 5 since its last wait above the count at 65,893, equal at 25, below at 170, each after a branch target | (the translator ignores DEPBAR) | bit 47's meaning (pinned to 1); bit 43 (unlisted) |
| `call` (0x944) | `OpBra`: offset 34..82, condition 87..90; depth mode from 86 (`gv100: emitBRA`, "./.INC/.DEC") | `call-ret`: all 256 targets are instructions; bit 86 set in every CALL and RET word and in no BRA, BSSY, BSYNC, BREAK, EXIT, BRX, BRXU word; the 2 unguarded calls store pc + 16 in a register just before | `depth` NOINC (the program keeps its own return address) | only that value is listed |
| `ret` (0x950) | `OpBra`'s offset and condition; Ra 24; depth 86 | `call-ret`: both words' base pc + 16 + 4 * offset is 0 and Ra holds the CALL's pc + 16 | `depth` NODEC, `addr` REL (the target is Ra + base) | `addr`'s position: none shown, so a field over no bits |
| `brx` (0x949), `brxu` (0x1958) | `OpBra`'s offset and condition; Ra 24 / URa 24 with bit 91 | `brx`: base 0 in all 35 / 5; the index comes from bank 1 (LDC / `uldc_index`) and 6,470 of the 6,585 words from the table on (the rest are other constants) / 595 of 595 are instruction pcs | | |
| `lepc` (0x34e), `bmov_dst64_reg` (0x357), `bmov_dst64_imm` (0x957) | Rd 16; 0x357's source register at 32..40 (`OpBMov` 0x356); 0x357 / 0x957 forms 1 / 4 | `exit-stub`: in all 104 geometry programs LEPC at pc 0 writes R0, a MOV immediate and a 64-bit add build R0:R1, 0x357 reads R0; at pc 0 + immediate: OUT type 0, 0x957 (operand bits zero), EXIT | nxnative: LEPC writes its own address, 0x357 / 0x957 do nothing per thread | every other bit pinned (only the stub's words decode) |

Facts the encoders leave open in rows that are otherwise NAK's, re-derived the same way:

| Fact | From |
|---|---|
| FMUL / FFMA bit 76 is FMZ | nak: `set_bit(76, dnz)`, set for NIR's `fmulz` / `ffmaz` (`from_nir.rs`), which `nir_opcodes.py` defines as a multiply where zero times anything is +0 |
| IMAD has only C's negation | nak's ALU negation bits; game (`imad-negation`): C's set in 58 words, A's and B's in none |
| IMAD.X: .X at 74, carry predicate at 87..90 | nak `OpIAdd3X` (sibling); game (`imad-x`): in all 19 words the carry names the carry-out of the IADD3 that wrote the low half |
| TEX bit 79 packs results as half pairs (`f16rm`) | game (`tex-f16`): set in 3 words, each first read by HADD2; clear in every word read first by another instruction |
| TEX 0x1f60 takes its handle in a uniform register at 40..46 | nak forms (5 constant -> 7 uniform register + bit 91), SM100 TEX's handle at 40; game (`tex-urc`): the 1 word names the register a 0x1abb just loaded |
| SULD / SUST bound forms 0xb97 / 0xb9b | nak `OpSuLd` / `OpSuSt` formatted fields; game (`surface`): 0xb97 writes a register read later, 0xb9b writes none and stores TEX results, both name a bank-0 word |
| OUT type 0 is FINAL | game (`exit-stub`): the 104 type-0 words are exactly the exit-stub targets |
| VOTEU's 81..84 named `UPu` | nak `OpVote` gives the position; the name is the translator's; game (`voteu`): both words write PT there, so the register file cannot show |

Inferred (each marked "inferred" in its row or enum):

| What | Why it is inferred | Checked |
|---|---|---|
| FSET's `bop` at 74..76 | NAK's OpFSet leaves it 0; position as OpFSetP | equal on the game's 28,551 FSET words |
| `pop` 0 named POR | NAK writes bit 80 `false // .PAND` only | equal on 16,406 LOP3 words |
| I2F's `bsel` at 60..62, values B0..B3 | NAK writes `set_field(60..62, 0) // TODO: subop` | equal on the game's 73 I2F words |
| IMAD.X's C bit a bitwise not | by analogy with NAK OpIAdd3X; no source states it for IMAD | equal on the game's 19 IMAD.X words |
| SULD / SUST bound forms: the constant word packed as TEX's (`tsPtrIdx` 40..54, `bank5` 54..59) | the game's words give a bank-0 word at 40..59, not its packing | equal on 7 words |
| P2R / UP2UR `insert` at 76..78 | R2P's byte select (the reverse operation); zero in every word | equal on 191 words |
| `ipaop` value 2 named SC, `evict` names, `isbbase` names | NAK's names differ; the translator's are used | equal |
| LEA / IMAD bits 87..90 a raw field (`carry0`) | NAK leaves them unwritten without .X; the game's compiler writes !PT | not read by the translator |

## What the console does

The GPU decodes the same words in hardware; NVIDIA does not publish the encoding. What is known publicly is what open
compilers emit (Mesa NAK for SM70+, nouveau's GV100 emitter), what projects documented while running Switch 2 code,
and what the game's own code shows about itself.

## What we do the same and where we differ

The decode is meant to equal the specification's for every field the translator reads, and the translation to be the
same. The owner made the own table the only model on two conditions: no loss, and not much slower (decision 0010,
third follow-up). Both measured with the developer's specification as the checker on commit 5a3abeb (the table, the
decoder and the translator as committed; the uncommitted changes of that day touch only the model choice, the tools
and the tests), 2026-12-07, Intel Core i9-11900K (8 cores, 16 threads), 64 GB, Windows 11, 12 workers.

**No loss.** Every word decoded by both and compared as the translator reads it; every program translated by both in
the same worker process and compared byte for byte, as GLSL and, through the whole pipeline (`sm86/pipeline.py`:
libshaderc, validation, needs), as SPIR-V with its interface description (`compare.py --glsl --spirv`):

| Folder | Programs | Instructions | Same | Differ only in bits the translator does not read | Differ | Own table cannot decode | GLSL identical / same failure | SPIR-V and interface identical / same failure |
|---|---|---|---|---|---|---|---|---|
| `build/shaders` (dumped in play) | 735 | 151,904 | 78,230 | 73,674 | 0 | 0 | 734 / 1 | 734 / 1 |
| `build/shaders-static` (all) | 35,045 | 9,818,088 | 4,501,077 | 5,317,011 | 0 | 0 | 35,044 / 1 | 35,044 / 1 |

The one failure is the same program in both folders (the static set holds every dumped one): a texture handle picked
at run time, a translator gap (`KNOWN_GAPS`) that fails at the same step with the same text whichever model decodes
it. The compared SPIR-V and interface files came to 733,785,068 bytes for the static set (11,758,306 for the dumped
one). The translation outputs already on disk, made with the specification, are byte for byte what the own table
gives: each folder translated again with the own table into a scratch folder matched all its files (`shaders`
1,468, `shaders-static` 70,088 `.spv` and `.json`), so they need no retranslation; no file records which model made it.

**Not slower** (`tools/sm86table/speed.py`): the full static set (35,045 programs) decoded and translated to GLSL with
each model, 12 worker processes, three runs each alternated (own, spec, spec, own, own, spec) so a warmer cache does
not decide; the step times are summed over the programs, the model's load once per worker. Medians of the three:

| | Own table | Specification | Own against the specification |
|---|---|---|---|
| Wall time (workers started, model loaded in each, decode, translate) | 62.1 s (61.1, 62.3, 62.1) | 65.7 s (66.0, 65.0, 65.7) | 5.4 % faster |
| Model load, per worker | 48 ms (47-50) | 195 ms (192-198) | 4.0 times faster |
| Decode, summed | 394.5 s (392.0, 398.5, 394.5) | 443.2 s (447.8, 441.7, 443.2) | 11 % faster |
| Translate to GLSL, summed | 308.4 s (302.9, 310.1, 308.4) | 303.7 s (306.3, 300.6, 303.7) | 1.5 % slower, within the runs' own spread (2.4 % and 1.9 %): this step reads the decode the same way whichever model made it |
| Model load alone, a fresh process (imports included), median of 7 | 26.1 ms (25.8-27.1) | 104.8 ms (103.8-106.7) | 4.0 times faster |

The TOML table loads faster than the specification's JSON: 212 classes against 1,271 (999 primary). Decoding is
faster too, most likely for the same reason: weighted by the game's instruction counts, a word's opcode gives 1.01
candidate classes to test in the own table against 1.37 in the specification (measured; that this is the cause is
inferred). Nothing in the loader needed caching.

Which differences the translator cannot see is decided from the translator's own code, in its names
(`tools/sm86table/compare.py`: `EXPLAINED`, a field one method does not read; `READS_ONLY`, the names a method reads;
`_SAME`, names the translator treats as one), never from what the specification calls a field.

## Options

- `MTF_SM86_ENCODING` = `own` (the default) | `spec` (above).
- `tools/sm86table/compare.py --spec PATH` checks against a given specification; `tools/sm86table/speed.py --spec
  PATH` times both models.

## How to test it

- `python -m unittest tests.test_sm86_table` (from `tests/`, or `discover -s tests -p test_sm86_table.py`): the file
  format and its refusals on made-up tables, and words of representative classes built bit by bit from the layouts
  the rows cite (FFMA register and constant forms, IADD3 and IADD3.X, UMOV with a uniform guard, LDG with a uniform
  base, TEX, BRA's offset, S2R, PLOP3's third source, FSEL, I2FP, R2P, P2R, UP2UR, the indexed ULDC, DEPBAR, CALL,
  RET's implied `addr`, BRXU, the exit-stub words, an unlisted bit), decoded with the real table; the model choice.
- `tools/sm86table/census.py --shaders build/shaders-static`: needs no specification. Which own classes the programs
  use, the words no class takes and why, the bits outside a class's fields. Exits 1 when a word whose opcode has a
  class is refused by all of them, or a class's words set a bit outside its fields.
- `tools/sm86table/evidence.py --shaders build/shaders-static`: needs no specification. Reruns every measurement a
  row's `source` cites from the game's words and checks the claim it rests on (16 claims); exits 1 when one fails.
- `tools/shaders/translate_all.py --check` (the gate's step 11, with the own table): the translator's check (decode,
  translate, compile, validate, flow) on the dumped shaders: on 2026-12-07, 734 of 735, the other one the known gap
  `tex_scr_urc_`; flow: 620 straight, 101 structured, 13 switch, no difference.
- `tools/sm86table/compare.py --shaders <folder> [--glsl] [--spirv]`: needs a specification, used as a checker only
  (exits 2 without one). Per word both decodes as the translator sees them (`Interface.view`: symbols it can tell
  apart, defaults of its `.v` calls, class-name tokens for the instructions it tests them on); with `--glsl` both
  translations; with `--spirv` the whole pipeline with both (the SPIR-V bytes and the interface description). Exits 1
  on a word that differs where the translator reads, or a program whose two translations differ (the same failure
  with both is accepted: a translator gap). Writes counts and own class names under `build/sm86-table/`; never a row,
  slot or enum value of the specification.
- `tools/sm86table/speed.py`: needs a specification too: the two models' times on the same translation (next
  section).
- `tools/sm86table/fetch_sources.py --check`: the cited files, by SHA-256.
- The gate runs the translation check (step 11) and the table's checks (step 12: sources, census, evidence, and the
  checker with `--glsl` when a specification is on the machine), each when its inputs are there; it passes with no
  specification reachable.

## Known problems

- Values fixed by behaviour where the game shows no position: RET's `addr` (REL) is implied by the class; CALL's and
  RET's depth mode lists only the value seen (a word with bit 86 clear is not decoded); DEPBAR's bit 47 is pinned to
  1 with no meaning given. A word unlike the game's is refused, not misread, but a second game could need these
  rows widened from its own evidence.
- Some rows rest on few words: TEX 0x1f60 (1), TEX's `f16rm` (3 set), SULD / SUST bound (3 / 4), RET (2), BRXU (5),
  UP2UR (14), IMAD.X (19).
- Three rows still cite nxnative's text (the exit stub: LEPC writes its own address, 0x357 / 0x957 do nothing per
  thread); nxnative credits CuAssembler for some positions (decision 0010's follow-up).

## Code files

- `sm86/table/index.toml`, `sm86/table/*.toml`: the table.
- `sm86/decode/table.py`: `OwnTable`, `parse_bits`, `bits_text`, `TableError`.
- `sm86/decode/locate.py`: `load_encoding`, `resolve_choice`, `output_suffix`, `describe_encoding`, `is_own`,
  `ENCODING_ENV`.
- `tools/sm86table/`: `census.py`, `evidence.py`, `compare.py`, `speed.py`, `raw_census.py`, `fetch_sources.py`.
- `tests/test_sm86_table.py`; `tests/_sm86.py` (`table()`: the words every SM86 test builds).
