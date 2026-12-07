# sm86/glsl

(Phase 5b.) One SM86 program to GLSL 4.6 (`docs/dev/reference/sm86-translator.md`). The Builder turns an instruction
into statements and records what the program uses; its methods are grouped by family in mixins.

| File | Contents |
|---|---|
| `translate.py` | `translate()`: the program's control flow (switch on the pc or structured), main, the passthrough geometry program; `Options` (draw-time state the GLSL needs) and `Translation` |
| `builder.py` | `Builder`: registers, operands, the dispatch table (mnemonic to method), the float and move cases, what the program uses |
| `alu.py` | Integer, float, compare, conversion and packing instructions |
| `mem.py` | Constant banks, global memory as storage buffers, shared and local memory |
| `tex.py` | Textures (TEX, TLD4, TMML, TXQ) and images (SULD, SUST, SURED, SUATOM), named by the constant word holding their handle |
| `thread.py` | Special registers, warp and quad operations, barriers, EXIT and the fragment outputs |
| `attrs.py` | Inputs and outputs of every graphics stage: IPA and its w fold, ALD / AST, ISBERD, OUT, the passthrough program's outputs |
| `head.py` | The lines before main(): extensions, the stage's layout, helpers, inputs and outputs, bindings and their interface entries, the descriptor limits |
| `subroutines.py` | Subroutines called from several places, copied into each call so the program can be structured |
| `common.py` | `Unsupported`, operand names, compare and rounding tables, the GLSL helper functions (warp, quad, 64-bit pairs, SHFL...) |
