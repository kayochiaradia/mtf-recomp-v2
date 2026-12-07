# What phase 5b took for the SM86 translator

Read 2026-12-07 for phase 5b (the offline SM86 -> SPIR-V translator, `sm86/`). Facts about the sources and what was
done with them. The rules that resulted are in `../dev/reference/` (`sm86-shaders.md`, `sm86-decoder.md`,
`sm86-translator.md`, `sm86-interface.md`); the encoding specification's question is decision 0010
(`../decisions/0010-sm86-encoding-spec.md`).

## Sources

| Project | Where | Commit | Licence | Use |
|---|---|---|---|---|
| mkw-recomp (Mario Kart World on PC) | https://github.com/adriadam10/mkw-recomp, local copy read-only | 6de36c19aea8e8818a0b20ae403e7e72a40a162a | MIT, Copyright (c) 2026 Adrià | the translator's base, ported (below) |
| nvsass-disassembler | https://github.com/reoLantern/nvsass-disassembler, through mkw-recomp `sm86/decode/` | 28f9064 | MIT, Copyright (c) 2026 Mingyuan Ma (`sm86/decode/LICENSE.nvsass-disassembler`) | the specification's reader and the decoder |
| SavageWindRecomp | https://github.com/Revivedx/SavageWindRecomp, through mkw-recomp's `flow.py` | 663cff16 (as mkw-recomp cites it) | MIT | the idea and cases of the flow structuring (`structure_flow`) |
| Ryujinx 1.3.2 | as vendored in nxnative `dm/third_party/ryujinx` (`Ryujinx.Graphics.Shader`) | 1.3.2 | MIT | facts: the program header's fields (`ShaderHeader.cs`), attribute addresses (`AttributeConsts.cs`, `AttributeMap.cs`), ALD / AST / ISBERD / OUT (`InstEmitAttribute.cs`), special registers (`InstEmitMove.cs`: `SR_INVOCATION_INFO` = vertices << 16, ISBERD as the identity); through mkw-recomp, code in GLSL: the SHFL rules (`HelperFunctionManager.cs` `GenerateShuffle*`) and FSWZADD's table (`SwizzleAdd.glsl`) |
| Mesa NAK | `src/nouveau/compiler/nak_nir_lower_tex.c`, through mkw-recomp's `tex.py` | (as mkw-recomp cites it) | MIT | facts: how TEX / TLD4 sources are packed into registers on SM70+ |
| nxnative | `<home>\MarioKart8DeluxeRecomp\refs\nxnative` | 0dfd81e4 (2026-12-05) | (facts only, by the project's rule) | facts: the BNSH layout (`dm/gfx/tools/shader_split.py` `bnsh_shaders`), its shader key (`shader_split.py`, `shader_binary.py`), its count per folder (35,045), "Indexed texture handles in NVN2 compute c0" (`dm/games/0400D4201C6EA000/README.md`: shader `3032440e5027bbe5`, the compute c0 layout as `QueryAmpereComputeC0Layout`), the 0x5c vertex output dropped, NVN's base-instance driver word |
| eden-nx2 | cited in mkw-recomp's comments (`lower_to_maxwell.h`, `NX2_NOTES.md`, `exit_program.cpp`) | (not read here) | GPL-3 | facts only, as mkw-recomp's comments state them (FSWZADD codes, MUFU.SIN/COS, fragment outputs at EXIT, the texture result split) |
| Longshot | `build/reference/longshot` | 802ab11 | GPL-3 | not used in this phase |
| NVIDIA's CUDA Toolkit EULA, `nvdisasm` | the `LICENSE` of `cuda_nvdisasm-windows-x86_64-12.8.90-archive.zip` (already on this machine) | 12.8.90 | proprietary | read for decision 0010; no NVIDIA tool is downloaded, run or shipped |

## What was taken, and how

| Our file | From mkw-recomp 6de36c19 | How |
|---|---|---|
| `sm86/decode/spec.py` (161 lines) | `sm86/decode/sass_spec.py` (207, nvsass-disassembler `sass_spec.py`) | ported: `EncodingSpec`, loads a path only (no bundled folder), a file that is no specification says so |
| `sm86/decode/decoder.py` (240) | `sm86/decode/sass_decode.py` (349, nvsass-disassembler `sass_decode.py`) | ported: fields by name on the decode, the read plan per specification, no command line |
| `sm86/front/program.py` (169) | `sm86/translate/frontend/program.py` (109) | ported: the decode cache per `ProgramDecoder`, the geometry and tessellation header fields, decode stops at control +0x38 |
| `sm86/front/flow.py` (276), `flow_sim.py` (192) | `sm86/translate/frontend/flow.py` (242), `flow_sim.py` (189) | ported; flow.py gained `_check_gotos` (a jump into another part of an if, which mkw-recomp's code structured wrongly: this game's VS `bbf5b551...`) and takes the number of outcome sets |
| `sm86/glsl/alu.py` (476), `mem.py` (344), `tex.py` (334), `thread.py` (260), `common.py` (229), `subroutines.py` (134) | `sm86/translate/glsl/` same names (460, 481, 295, 262, 193, 129) | ported: no int64 (carries, wide products and funnel shifts on 32-bit pairs), constant words without specialization constants, every fixed constant read recorded, a texture handle used as two types or held in a register refused by name, no task / mesh, the geometry and tessellation special registers, quad operations apart from warp operations (a quad-confined SHFL.BFLY is a quad swap), needs recorded |
| `sm86/glsl/builder.py` (230), `translate.py` (360) | `sm86/translate/glsl/core.py` (560) | split: the Builder (operands, the dispatch as a table) and the program (flow, main, the passthrough geometry program, the at-exit handler check) |
| `sm86/glsl/head.py` (203) | `sm86/translate/glsl/head.py` (366) | in part: the bank word view and its bound, interpolation from the input map; new: the geometry and tessellation layouts, the bindings' interface entries, the descriptor limits |
| `sm86/glsl/attrs.py` (316) | IPA and its w fold from `mem.py` | new: ALD / AST / ISBERD / OUT for every graphics stage, from Ryujinx's facts |
| `sm86/spirv/shaderc.py` (68) | `tools/shaders/shaderc_lib.py` (76) | ported: the library from `sdk.py`, our stage names, no glslc fallback, `-O0` for switch programs (measured) |
| `sm86/front/container.py` | the key and trim (already ported in phase 5a, `runtime/gfx/nvn/nvn_shader.c`), `compute_shape` | the same key in Python, shared by every tool |
| `sm86/front/bnsh.py`, `store.py`, `sm86/decode/locate.py`, `sm86/spirv/sdk.py`, `validate.py`, `features.py`, `sm86/interface.py`, `sm86/pipeline.py`, `tools/shaders/*` | | new |

Not ported: mkw-recomp's specification builder (`sm86/spec/`: the CUDA download, DocumentSASS's interception of
`nvdisasm`, the parser; decision 0010), `bindless.py` (handles from registers: the game's graphics programs have
none), `first_store.py` and `int_hints.py` (Mario Kart World workarounds), and its tools other than `shaderc_lib.py`.

## Facts measured here that differ from the sources

- mkw-recomp's structuring accepted a jump into the other part of an if; its 4-outcome check let it through. The flow
  check with 16 outcome sets found it on one of this game's vertex programs; flow.py now refuses the shape.
- The census's search for look-alike stage records (this project's own, phase 5a3) over-counted `ssg_system` by 98;
  walking the BNSH as nxnative describes gives nxnative's 35,045 exactly.
- The geometry program header's stream mask (word 0 bits 28..31) is 1 in all 97 non-passthrough geometry programs:
  the stream they emit to, not transform feedback (which NVN keeps in the draw's state).
