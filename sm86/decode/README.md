# sm86/decode

(Phase 5b.) 128-bit SM86 words to instruction classes and fields by name, driven by an encoding specification
(`docs/dev/reference/sm86-decoder.md`). No specification is in the tree: decision 0010.

| File | Contents |
|---|---|
| `spec.py` | `EncodingSpec`: an `instructions.json` in nvsass-disassembler's format (bit slots, enum tables, tables, classes and their opcode); the interface the project's own table will offer |
| `decoder.py` | `decode` (the one primary class whose pinned values a word meets, its fields by name), `reencode` and `selfcheck` (the round trip on every bit the class covers), `describe` |
| `locate.py` | Where the specification is: `--spec`, `MTF_SM86_SPEC`, or the path in `build/sm86/spec-path.txt`; the message that says how to point at one |
| `LICENSE.nvsass-disassembler` | The MIT licence of the code `spec.py` and `decoder.py` port (THIRD_PARTY_NOTICES.md) |
