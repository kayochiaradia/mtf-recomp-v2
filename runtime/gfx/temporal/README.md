# Temporal inputs

Pure per-view mathematics for render-resolution motion. The caller owns history and phase. Only the synthetic
self-tests call the C interface. The runtime has no dispatch for the shader.

| File | Purpose |
|---|---|
| `camera.h` | Declares the camera, depth, reprojection and jitter contracts. |
| `camera.c` | Recovers a validated perspective camera from a record-time VS c5 snapshot. |
| `motion.c` | Builds the shader rows and evaluates their reference pixel displacement. |
| `jitter.c` | Converts a Halton phase to render-pixel, viewport and clip-space offsets. |
| `cut.c` | Classifies discontinuities between consecutive cameras of a single view; `camera_cut_steps` with the limits grown by the steps of the game between the two poses (`docs/dev/reference/frame-pipeline.md#temporal-data-across-steps-without-a-picture`). |
| `camera_vectors.comp` | Writes one camera motion vector per scene pixel. |
| `camera_vectors_spv.h` | Embeds the offline-compiled compute module as 32-bit words. |
| `object_vectors.frag` | Record the previous projected location at the visible object's depth. |
| `object_vectors_spv.h` | Embed the offline fragment program in the motion pipeline. |
| `object_history.c/.h` | Keeps the previous frame's bytes of each object's position banks, per view, in two fixed arenas; counts every miss by reason (one replay-thread owner per view, no locks) |

See [Camera mathematics](../../../docs/dev/reference/vk-backend.md#camera-mathematics) for the ABI, measurements
and tests. Regenerate the word array from the repository root using the same offline glslang workflow as the Vulkan
overlay. The scene producer and solid motion pass each include the header of their own shader.

```
glslangValidator -V -g0 --target-env vulkan1.3 -o build/camera_vectors.spv runtime/gfx/temporal/camera_vectors.comp
spirv-val --target-env vulkan1.3 build/camera_vectors.spv
glslangValidator -V -g0 --target-env vulkan1.3 --vn CAMERA_VECTORS_SPV -o runtime/gfx/temporal/camera_vectors_spv.h runtime/gfx/temporal/camera_vectors.comp
glslangValidator -V -g0 --target-env vulkan1.3 -o build/object_vectors.spv runtime/gfx/temporal/object_vectors.frag
spirv-val --target-env vulkan1.3 build/object_vectors.spv
glslangValidator -V -g0 --target-env vulkan1.3 --vn OBJECT_VECTORS_SPV -o runtime/gfx/temporal/object_vectors_spv.h runtime/gfx/temporal/object_vectors.frag
```

The store of previous bank bytes has its own contract: [Object history](../../../docs/dev/reference/vk-backend.md#object-history).
