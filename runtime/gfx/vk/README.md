# Vulkan runtime

The module inventory and lock order are in [the graphics README](../README.md).

| File | Responsibility |
|---|---|
| `vk_vendor_lib.c/.h` | Find a vendor's files together in the installed layout. |
| `vk_ffx.c/.h` | Bind the optional Windows FidelityFX loader and describe its Vulkan upscaling ABI. |
