# Vulkan runtime

The module inventory and lock order are in [the graphics README](../README.md).

| File | Responsibility |
|---|---|
| `vk_temporal.c/.h` | Record the replay thread's per-draw temporal census in the run log folder. |
| `vk_position_inputs.c/.h` | Find all possible vertex Position sources through SSA, memory, calls and control flow. |
| `vk_position_module.c/.h` | Index the SPIR-V interface and resolve direct access-chain byte layouts. |
| `vk_position_exact.c` | Compute the comparison masks for a single provable path through the vertex shader. |
| `vk_spirv_prev.c/.h` | Rewrite a translated vertex module to emit a second clip position using caller-selected previous banks. |
| `vk_vendor_lib.c/.h` | Find a vendor's files together in the installed layout. |
| `vk_present_slot.c/.h` | The provider display grid (held phase, bound, misses), the newest-completed choice and the cost percentiles, on the host clock. |
| `vk_latency.c/.h`, `vk_reflex.c`, `vk_anti_lag.c` | Driver latency providers (Reflex, Anti-Lag 2), submit and present ids; the interface is `base/latency.h` (`docs/dev/reference/latency.md`). |
| `vk_ffx.c/.h` | Bind the optional Windows FidelityFX loader and describe its Vulkan upscaling ABI. |
| `vk_fsr.c/.h`, `vk_fsr_internal.h` | Negotiate the FidelityFX device session, query sizes and own its worker. |
| `vk_fsr_view.c` | Translate one camera's complete view into FidelityFX creation and dispatch descriptors. |

The device probe publishes through release/acquire state. Replay owns the camera queue and retired list, and allows one background camera creation at a time. A worker holds only copied context parameters. Its completion flag transfers the context back to replay. Shutdown joins workers before closing the DLLs or the device.

`vk_smaa.c` runs optional spatial anti-aliasing on the composed picture with the shaders and lookup tables in `smaa/`.
