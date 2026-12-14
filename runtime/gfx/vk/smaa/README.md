# SMAA 1x

`SMAA.hlsl` contains the upstream algorithm. `AreaTex.h` and `SearchTex.h` contain its lookup tables, distributed under `LICENSE.txt`. `pass.comp` calls the algorithm for each pixel in the host frame. `compile.py` builds the seven variants in `programs.h` with glslc.
