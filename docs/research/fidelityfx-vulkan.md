# FidelityFX upscaling on Vulkan

AMD FSR SDK v2.4.0, commit `7539ae8b6568ad29ed78a753404351daf3b5cca7`, publishes FSR 4.1.2 and 3.1.6.
AMD requires the signed binary distribution for FSR 4. The public API headers are MIT-licensed. The signed DLLs
have AMD's separate binary licence. The installer supplies the Windows pair after acceptance for its pin.
[AMD release](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/releases/tag/v2.4.0) ·
[Licence at the pin](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/7539ae8b6568ad29ed78a753404351daf3b5cca7/Kits/FidelityFX/docs/license.md)

## What the interface supplies

The version query takes a Vulkan device context. A count query precedes one query for both names and IDs.
AMD's override descriptor accepts the returned ID at creation. A separate descriptor declares the **API** version
the caller used. The created context can report its actual provider and compute render dimensions. The adapter
stores the creation descriptor chain for the context's lifetime. The dispatch descriptor describes individual
images, with render and output sizes but no origin for a subrectangle. The provider therefore accepts dedicated
per-view images. [API guide at the pin](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/7539ae8b6568ad29ed78a753404351daf3b5cca7/Kits/FidelityFX/docs/getting-started/ffx-api.md) ·
[FSR 4 inputs](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/7539ae8b6568ad29ed78a753404351daf3b5cca7/Kits/FidelityFX/docs/techniques/super-resolution-ml.md)

The project's C header describes the subset it calls. To repeat the compiler comparison, point the checker at the
external SDK's `Kits/FidelityFX` directory and the Vulkan headers used for the build.

```sh
uv run python tools/gfx/check_ffx_abi.py <FidelityFX-directory> <Vulkan-Headers-include-directory>
```

The check covers structure sizes, field offsets including both booleans in dispatch, resource description fields,
structure tags, creation flags, dispatch flags, resource states and surface formats. The SDK and optional vendor
libraries are outside the project's build and packaging dependencies.

The SDK's Vulkan sample enables available cooperative matrix, FP8 matrix and compute-derivative features during device creation. The runtime exposes these to the library only on the selected FSR path, using capability rows for the advertised features. [AMD device setup at the pin](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/7539ae8b6568ad29ed78a753404351daf3b5cca7/Kits/Cauldron2/framework/render/vk/device_vk.cpp)

## Installation references

| Source | Pin and licence | Facts used |
|---|---|---|
| Owner's MarioTennisFeverRecomp, `libs_fetch.c` and `vk_fsr3.cpp` | `cf470a7a753d3ee1b8ea165717ed3923d40baa3d`, MIT | Both AMD DLL names, sizes and SHA-256 values, both DLSS DLL pins, API calls and format requirements. |
| Longshot, `scripts/fetch.py` and its Vulkan FSR integration | `8fd3b3beab772a38d0dd5c660281a3ad2a9e9951`, GPL-3.0. Ideas and facts only. | Commit-specific acceptance, adjacent AMD licence, exact hash of that licence and the version list on the actual device. |
| NVIDIA DLSS SDK | `9981c6350dc58c0ce21f024fd65e31e851c31689`, v310.9.16, NVIDIA RTX SDKs licence | Release library paths and licence location. The DLSS-G manifest entry is for planned frame generation. |

Longshot also has a stand-in for AMD's model eligibility checks. The owner declined that approach here because it
rewrites a vendor binary's behaviour. AMD's published list controls selection. A GPU that receives only 3.1
from the API can use 3.1. Linux has no AMD Vulkan runtime at this pin.
[Longshot source](https://git.magicbean.dev/MagicBeanDev/Longshot) ·
[DLSS ABI research](ngx-vulkan.md)

## Evidence

On 2026-12-11, Windows x86-64-v3, Core i9-11900K, RTX 5080, NVIDIA 621.47, synthetic views on `fsr-provider` at `b046de0`:
the fake runtime checked both provider families, context parameters, the frame dispatch and its layout transitions,
separate camera histories, cuts, resize, retirement during a pending creation, and device restart. All seven
synthetic replay frames matched Original with FSR refused. The C ABI comparison passed 101 checks. The final no-game suite reported 189 tests, 19,259 checks and zero failures. The FSR fake accounted for 868 checks. The real probe enabled cooperative matrix, FP8 matrix and compute derivatives on the RTX and confirmed RGBA16 UNORM storage. The installed search locations lacked the DLL pair. Real-library negotiation and output remain
unverified on this machine. AMD, Intel, integrated GPUs and Linux were not tested. No game was run.
