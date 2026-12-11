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
