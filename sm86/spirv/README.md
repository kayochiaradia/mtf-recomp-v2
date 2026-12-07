# sm86/spirv

(Phase 5b.) GLSL to checked SPIR-V for Vulkan 1.3, in-process, with the Vulkan SDK's libraries
(`docs/dev/reference/sm86-translator.md#the-steps`).

| File | Contents |
|---|---|
| `sdk.py` | Where libshaderc, SPIRV-Tools and the spirv-val program are (`MTF_VULKAN_SDK`, `VULKAN_SDK`, `C:/VulkanSDK/*`, the system's) and what to install when they are missing |
| `shaderc.py` | `Shaderc`: GLSL to SPIR-V through libshaderc (ctypes); `-O` for structured programs, `-O0` for switch programs (measured) |
| `validate.py` | `Validator`: SPIRV-Tools' validator for Vulkan 1.3 through its C API; `cli()` runs the spirv-val program for the cross-check |
| `features.py` | The device needs of a module, read from its capabilities and extensions; vendor extensions, float64 and int64 refused |
