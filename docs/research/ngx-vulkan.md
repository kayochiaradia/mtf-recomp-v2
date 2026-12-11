# Vulkan NGX sources

The owner's `MarioTennisFeverRecomp` checkout at `cf470a7` (MIT) and the supplied `vk_dlaa.c/.h` provided the two-library
layout, platform parameter-method order and the observation that NGX initialisation can take seconds. Its
`libs_fetch.c/.h` provided the Windows model filename, byte count, hash and release pin. The new provider has a
device-scoped worker, explicit availability requirements, one history per camera and a driver size query.

NVIDIA's proprietary DLSS SDK release 310.9.16, commit `9981c63`, defines API version 0x15. The Vulkan declarations,
resource layout, parameter overloads, super-sampling flags, render presets, mode numbers and optimal-settings
callback were checked against the tagged public headers. The installer plan pins the separate feature download.
The repository and package contain independently declared call interfaces. [Release](https://github.com/NVIDIA/DLSS/releases/tag/v310.9.16)
and [tagged headers](https://github.com/NVIDIA/DLSS/tree/v310.9.16/include).

On Windows the NGX driver core exports `NVSDK_NGX_VULKAN_Init_ProjectID_Ext` with the version before the common
info pointer. The core's device shutdown also takes writable reference-count storage. The RTX 5080 probe checked the
driver exports and loaded the specified external feature. A host fault in the first shutdown test and inspection
of the driver call identified the extra shutdown argument. With that argument, a thread trace on driver 621.47
showed teardown waiting inside NVIDIA's telemetry module. Fake-driver teardown verifies ownership independently.

## Sharpening

DLSS 310.9.16 has no sharpening input. Its `include/nvsdk_ngx_defs.h` (commit
`9981c6350dc58c0ce21f024fd65e31e851c31689`) declares the super-sampling flag
`NVSDK_NGX_DLSS_Feature_Flags_DoSharpening SR_DEPRECATED_SHARPENING = 1 << 5`, commented "Sharpness is not
supported", with `#define SR_DEPRECATED_SHARPENING [[deprecated("Sharpness is not supported")]]`. The provider never
sets the flag, and the menu's Sharpness row is FSR's only (`vk-backend.md#the-upscaler-row`). The same header's
render-preset comments give the model choices of the DLSS model row: E and F deprecated; J like K with slightly less
ghosting and more flicker, K recommended over it; K the default for DLAA, Quality and Balanced (transformer, best
quality, higher cost); L the default for Ultra Performance; M the default for Performance; Default "may or may not
change after OTA". [Header](https://github.com/NVIDIA/DLSS/blob/v310.9.16/include/nvsdk_ngx_defs.h)
