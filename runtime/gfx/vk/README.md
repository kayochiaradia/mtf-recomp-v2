# Vulkan runtime

The module inventory and lock order are in [the graphics README](../README.md).

| File | Responsibility |
|---|---|
| `vk_vendor_lib.c/.h` | Find a vendor's files together in the installed layout. |
| `vk_ffx.c/.h` | Bind the optional Windows FidelityFX loader and describe its Vulkan upscaling ABI. |
| `vk_fsr.c/.h`, `vk_fsr_internal.h` | Negotiate the FidelityFX device session, query sizes and own its worker. |
| `vk_fsr_view.c` | Translate one camera's complete view into FidelityFX creation and dispatch descriptors. |

The device probe publishes through release/acquire state. Replay owns the camera queue and retired list, and allows one background camera creation at a time. A worker holds only copied context parameters. Its completion flag transfers the context back to replay. Shutdown joins workers before closing the DLLs or the device.
