# sm86/table

The project's own SM86 encoding table (decision 0010, option 4): the classes, fields, bit positions and enum values
of the instructions the game's shaders use, written from published sources (Mesa NAK and nouveau's GV100 emitter,
MIT; three facts from nxnative's docs, MIT) and, for the 18 opcodes no published encoder emits, from the game's own
words with the structure NAK gives their siblings (`tools/sm86table/evidence.py` reruns each measurement); every row
with the source it was written from. Data only; loaded by
`sm86/decode/table.py`, chosen by `sm86/decode/locate.py` `load_encoding` (`docs/dev/reference/sm86-table.md`).
Nothing in it comes from NVIDIA's tools or a specification built from them.

| File | Contents |
|---|---|
| `index.toml` | The format's shared parts: `meta` (opcode bits, the class files, the unlisted-bits rule), `sources` (project, file, commit, SHA-256, licence of each cited source), `enums` (values and their source), `groups` (shared field lists), `formsets` (operand forms) |
| `alu.toml` | Float and integer ALU: FADD, FFMA, FMUL, FMNMX, FSET, FSETP, MUFU, HADD2, FSWZADD, IADD3 / IADD3.X, LEA, LOP3, IABS, PRMT, IMNMX, SHF, ISETP, SEL, MOV, IMAD / IMAD.X, FLO, FSEL, R2P, P2R |
| `convert.toml` | F2I, I2F, FRND, I2FP |
| `uniform.toml` | The uniform datapath: UIADD3 / UIADD3.X, ULEA, ULOP3, USHF, UISETP, UIMAD, USEL, UMOV, R2UR, S2UR, VOTEU, UPLOP3, UP2UR |
| `memory.toml` | LDG, STG, LDL, STL, LDS, STS, LDC, ULDC (bound, and with an index register) |
| `texture.toml` | TEX (bound and with a uniform-register handle), TLD4, TMML, TXQ, SULD, SUST (bound) |
| `control.toml` | BRA, BSSY, BSYNC, BREAK, EXIT, KILL, NOP, WARPSYNC, BAR, S2R, CS2R, CALL, RET, BRX, BRXU, DEPBAR |
| `thread.toml` | VOTE, SHFL, PLOP3, IPA, ALD, AST, ISBERD, OUT, and the geometry exit stub's LEPC and BMOV |
