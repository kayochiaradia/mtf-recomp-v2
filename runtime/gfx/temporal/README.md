# Temporal inputs

Pure per-view mathematics for render-resolution motion. The caller owns history and phase. Only the synthetic
self-tests call the C interface. The runtime has no dispatch for the shader.

| File | Purpose |
|---|---|
| `camera.h` | Declares the camera, depth, reprojection and jitter contracts. |
| `camera.c` | Recovers a validated perspective camera from a record-time VS c5 snapshot. |
| `motion.c` | Builds the shader rows and evaluates their reference pixel displacement. |
| `jitter.c` | Converts a Halton phase to render-pixel, viewport and clip-space offsets. |
| `cut.c` | Classifies discontinuities between consecutive cameras of a single view. |
| `camera_vectors.comp` | Writes one camera motion vector per scene pixel. |
| `camera_vectors_spv.h` | Embeds the offline-compiled compute module as 32-bit words. |
| `object_history.c/.h` | Keeps the previous frame's bytes of each object's position banks, per view, in two fixed arenas; counts every miss by reason (one replay-thread owner per view, no locks) |

See [Camera mathematics](../../../docs/dev/reference/vk-backend.md#camera-mathematics) for the ABI, measurements
and tests. Regenerate the word array from the repository root using the same offline glslang workflow as the Vulkan
overlay. Include the generated header in one translation unit after `<stdint.h>` when a consumer exists.

```
glslangValidator -V -g0 --target-env vulkan1.3 -o build/camera_vectors.spv runtime/gfx/temporal/camera_vectors.comp
spirv-val --target-env vulkan1.3 build/camera_vectors.spv
glslangValidator -V -g0 --target-env vulkan1.3 --vn CAMERA_VECTORS_SPV -o runtime/gfx/temporal/camera_vectors_spv.h runtime/gfx/temporal/camera_vectors.comp
```

The store of previous bank bytes has its own contract: [Object history](../../../docs/dev/reference/vk-backend.md#object-history).
