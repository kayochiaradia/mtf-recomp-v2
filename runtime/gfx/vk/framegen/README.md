# Frame generation shaders

The compute programs of `../vk_framegen.c` (`docs/dev/reference/vk-framegen.md`), adapted from mkw-recomp's (MIT, see
`THIRD_PARTY_NOTICES.md`).

| File | Contents |
|---|---|
| `fg_luma.comp` | One level of the luma pyramid: the picture's luma, or a level reduced to a quarter of its size |
| `fg_flow.comp` | The block search on one level, one vector per block; at full size it counts the blocks without a match |
| `fg_median.comp` | The 3x3 median of the vectors |
| `fg_synth.comp` | One picture at a time between the two |
| `compile.py` | Builds the four into `programs.h` with glslc |
| `programs.h` | The generated SPIR-V |
