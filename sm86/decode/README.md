# sm86/decode

(Phase 5b.) 128-bit SM86 words to instruction classes and fields by name, driven by an encoding specification
(`docs/dev/reference/sm86-decoder.md`), or by the project's own table (`sm86/table/`,
`docs/dev/reference/sm86-table.md`). No specification is in the tree: decision 0010.

| File | Contents |
|---|---|
| `spec.py` | `EncodingSpec`: an `instructions.json` in nvsass-disassembler's format (bit slots, enum tables, tables, classes and their opcode); the interface the project's own table offers too |
| `table.py` | `OwnTable`: the own table (`sm86/table/*.toml`) loaded into the same classes and slots `EncodingSpec` builds (Adapter), with operand forms expanded, unlisted bits pinned to zero and fields over no bits (`-`, a value the class implies); `parse_bits`, `bits_text`, `TableError` |
| `decoder.py` | `decode` (the one primary class whose pinned values a word meets, its fields by name), `reencode` and `selfcheck` (the round trip on every bit the class covers), `describe` |
| `locate.py` | `load_encoding`: which model the decoder reads, the own table unless a specification is asked for (`MTF_SM86_ENCODING` = own, the default, or spec; `--spec PATH`), `resolve_choice`, `output_suffix` (`-spec` on a specification's outputs), `is_own`, `describe_encoding`; where a specification is (`--spec`, `MTF_SM86_SPEC`, or the path in `build/sm86/spec-path.txt`) and the message that says how to point at one |
| `LICENSE.nvsass-disassembler` | The MIT licence of the code `spec.py` and `decoder.py` port (THIRD_PARTY_NOTICES.md) |
