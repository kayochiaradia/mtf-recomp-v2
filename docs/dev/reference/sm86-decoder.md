# SM86 decoder: words to named fields

## What it is

The step that turns each 128-bit Ampere (SM86) instruction word of a shader into its instruction class and its fields
by name (`Ra`, `Sb_bank`, `fcomp`...), driven by a decoding model, and that writes a decode back to a word for the
round-trip check. The model is the project's own encoding table (`sm86/table/`, `sm86-table.md`), on every PC; a
developer's encoding specification is read only by the checker or on request. Code: `sm86/decode/` (`table.py`,
`spec.py`, `decoder.py`, `locate.py`) and `sm86/front/program.py` (a program: its header and its decoded
instructions). Decision 0010 (`docs/decisions/0010-sm86-encoding-spec.md`) says why this project never fetches or
ships a specification and why the own table is the model.

## How it works

### The model

The decoder reads any object with these attributes: `classes`, `by_opcode`, `opcode_of`, `enum_tables`, `tables`,
`slots`. Two provide them, and `locate.load_encoding` picks one (`sm86-table.md#choosing-the-source`):

- `OwnTable()` (`table.py`), the default: the project's table in `sm86/table/*.toml`, loaded into the same classes,
  slots and enum tables.
- `EncodingSpec(path)` (`spec.py`), when asked for (`--spec PATH`, `MTF_SM86_ENCODING=spec`): an `instructions.json` in
  nvsass-disassembler's format: a catalogue of bit slots (each a list of bit positions in the word), enum tables
  (names to values), tables (field tuples to values, both ways), and per class its mnemonic and its items: constants
  (the opcode and the pinned bits), fields (raw or through an enum) and table calls. Every class keeps its opcode at
  the same slots (one layout for sm_80 and up; a specification with more is refused). `locate.find` looks for it in
  this order: `--spec PATH`, `MTF_SM86_SPEC`, the path written in `build/sm86/spec-path.txt`. Nothing is copied: the
  file is read where it is.

### Decoding a word

The opcode slot picks the candidate classes. A class accepts the word when every constant it pins matches and every
enum field holds a value its table allows (`constraint_failures`). Exactly one primary class must accept it; a word
two primaries accept is `ambiguous`, a word no class accepts `unknown-opcode` or rejected, a word only an alternate
class accepts is decoded by it and marked `alternate-only`. The fields are then read slot by slot (`read_values`)
and kept by name (`Decoded.fields`), enum fields with their names (`ItemValue.symbols`).

`reencode` writes a decode back (constants from the class, enum fields through their names, table fields through the
table's encode map) and `selfcheck` compares it with the word on every bit the class covers: a field the decoder
dropped or misread shows as a differing bit.

### A program

`ProgramDecoder.program(shader)` reads the program header (`sm86-translator.md#the-program-header`) of a graphics
stage, then decodes 16-byte words from after it to where control +0x38 says the instructions end
(`sm86-shaders.md#the-container`), or to the code's cut, whichever comes first. The first word that decodes to no
single class stops it and is returned with its decode: the translator reports it, never guesses. Decodes are cached per
process by word (20,000 words: shader variants share most of theirs).

## What the game uses

Measured on 07/12/2026 by `tools/shaders/class_census.py` over the 35,045 shaders of the static extraction
(`sm86-shaders.md#finding-them-the-bnsh-walk`), with the developer's specification and again with the own table
(147 of its 212 classes, 81 mnemonics, 139 opcodes, in 75.5 s with 12 workers): 9,818,088 instructions, all decoded, 0 words that do not re-encode, 0 programs stopped by a word with no
single class. The class counts below are the specification's; the own table has its own classes for the same words
(`sm86-table.md`: 147 of its 212 used).

| | |
|---|---|
| Classes used | 156 of the specification's 999 primary classes (no alternate class) |
| Mnemonics | 81 |
| Opcodes | 139 |
| Most frequent | FFMA 28.1%, FMUL 25.7%, MOV 11.9%, FADD 9.7%, NOP 4.1%, MUFU 4.0%, IPA 3.8%, FMNMX 2.3%, TEX 1.9%, FSETP 0.9% |
| Rarest | 18 classes appear in one shader only (SHFL, UP2UR, BRXU, R2UR, VOTE, VOTEU, FLO, LDS, S2UR, ULEA, ULOP3 forms among them) |

Mnemonics per stage:

| Stage | Classes | Mnemonics |
|---|---|---|
| vertex | 86 | ALD AST BRA BRX BRXU BSSY BSYNC CS2R DEPBAR EXIT F2I FADD FFMA FMNMX FMUL FRND FSEL FSET FSETP I2FP IABS IADD3 IMAD IMNMX ISETP LDC LDG LEA LOP3 MOV MUFU NOP P2R PLOP3 R2P SEL SHF TEX UIADD3 UISETP ULDC ULOP3 UMOV UPLOP3 USEL USHF |
| fragment | 111 | BRA BREAK BSSY BSYNC CALL CS2R DEPBAR EXIT F2I FADD FFMA FMNMX FMUL FRND FSEL FSET FSETP FSWZADD HADD2 I2F I2FP IABS IADD3 IMAD IMNMX IPA ISETP KILL LDC LDG LDL LEA LOP3 MOV MUFU NOP P2R PLOP3 R2UR RET SEL SHF SHFL STG STL TEX TLD4 TMML TXQ UIADD3 UIMAD UISETP ULDC ULOP3 UMOV UP2UR UPLOP3 USEL USHF WARPSYNC |
| geometry | 55 | ALD AST BMOV BRA DEPBAR EXIT F2I FADD FFMA FMNMX FMUL FRND FSET FSETP I2FP IADD3 IMAD ISBERD ISETP LDC LEA LEPC LOP3 MOV MUFU NOP OUT PRMT S2R SHF TEX |
| tess control | 50 | ALD AST BRA BSSY BSYNC DEPBAR EXIT F2I FADD FFMA FMNMX FMUL FSEL FSET FSETP I2FP IADD3 IMAD IMNMX ISBERD ISETP LDC LEA LOP3 MOV MUFU NOP PRMT S2R SHF TEX |
| tess eval | 22 | ALD AST BRA EXIT FADD FFMA FMUL IMAD ISBERD ISETP MOV NOP PRMT S2R TEX |
| compute | 89 | BAR BRA BSSY BSYNC CS2R DEPBAR EXIT F2I FADD FFMA FLO FMNMX FMUL FRND FSEL FSETP I2F I2FP IADD3 IMAD IMNMX ISETP LDC LDG LDS LEA LOP3 MOV MUFU NOP PLOP3 PRMT R2P S2R S2UR SEL SHF SHFL STG STS SULD SUST TEX TXQ UIADD3 ULDC ULEA UMOV USHF VOTE VOTEU WARPSYNC |

This was the scope of decision 0010's own table: the 156 classes, with the specification's field names. The class list
with its counts (`build/sm86/classes-shaders-static.tsv`) names the own table's classes (with `--spec`,
`classes-shaders-static-spec.tsv` the specification's) and is regenerated, not kept in the tree. The 686 shaders a run
dumped use 131 of the specification's classes (71 mnemonics).

## What the console does

The GPU runs the words as they are; nothing is decoded before it.

## What we do the same and where we differ

- The decode is the model's own: no hand-written opcode cases. A class the game uses decodes by the same rule as every
  other, and `selfcheck` over every word of the census proves no field is lost (0 of 9,818,088, with either model).
- Not ported from mkw-recomp: its specification builder (`sm86/spec/`: the CUDA download, the interception of
  `nvdisasm`, the parser), for the licence reasons of decision 0010.

## Options

`MTF_SM86_ENCODING` = `own` (the default) | `spec`; `--spec PATH` on every tool that decodes (`translate_all.py`,
`class_census.py`, `sass_list.py`) asks for that specification. Where a specification is found: `MTF_SM86_SPEC`, or
`build/sm86/spec-path.txt` (one line: the path). Outputs made with a specification are named `-spec`.

## How to test it

`python -m unittest discover -s tests -p "test_sm86_decode.py"`: a made-up specification (split slots, a class chosen
by its pinned value, unknown, ambiguous and alternate-only words, the round trip, `selfcheck` finding a wrong table,
refused specifications, `locate`); every class of the own table round-tripped on a word built from its own constants
and field names by name; the same on a real specification when the machine has one. `uv run python tools/shaders/class_census.py` on the game. `uv run python
tools/shaders/sass_list.py <key prefix>` lists one program's decodes (the output is the game's: it is printed, never
written to the tree).

## Known problems

- The census is the shaders the BNSH walk finds; a shader the game builds at run time would not be in it (none is
  known: the 686 a run dumped are all in the census).

## Code files

`sm86/decode/table.py`, `sm86/decode/spec.py`, `sm86/decode/decoder.py`, `sm86/decode/locate.py`, `sm86/front/program.py`,
`tools/shaders/class_census.py`, `tools/shaders/sass_list.py`, `tests/test_sm86_decode.py`, `tests/_sm86.py`.
