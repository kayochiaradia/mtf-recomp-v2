# SMAA 1x and ambient occlusion

`gtao.comp` reconstructs local geometry from scene depth and outputs occlusion and reciprocal distance.
Its four push constants are the maximum radius in near-plane units (zero for an unmatched camera),
the view-space size of a pixel at unit distance, the width and the height.
`gtao_filter.comp` filters the mask across nearby surfaces and multiplies the original colour at each pixel.
Both are embedded in `programs.h`.

`SMAA.hlsl` contains the upstream algorithm. `AreaTex.h` and `SearchTex.h` contain its lookup tables, distributed under `LICENSE.txt`. `pass.comp` calls the algorithm for each pixel in the host frame. `compile.py` builds the seven SMAA variants and the two GTAO programs in `programs.h` with glslc.
