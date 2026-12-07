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
