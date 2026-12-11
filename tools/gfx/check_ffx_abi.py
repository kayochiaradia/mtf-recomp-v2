"""Compare the runtime's independent C descriptors to a local FSR SDK 2.4.0 header tree.

Use when updating the pin. With clang on PATH or MTF_CLANG set, run
uv run python tools/gfx/check_ffx_abi.py <sdk>/Kits/FidelityFX <Vulkan-Headers>/include.
Only compiles assertions. No vendor library, network, GPU or game files are needed.
"""

import argparse
import os
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
# Each field is ours=SDK, or the shared spelling.
STRUCTS = {
    "FfxHeader ffxApiHeader": "type next=pNext",
    "FfxDevice VkDeviceContext": "device=vkDevice physical=vkPhysicalDevice get_proc=vkDeviceProcAddr",
    "FfxBackend ffxCreateBackendVKDesc": "h=header device=deviceContext",
    "FfxVersions ffxQueryDescGetVersions": "h=header effect=createDescType device count=outputCount "
                                         "ids=versionIds names=versionNames",
    "FfxOverride ffxOverrideVersion": "h=header id=versionId",
    "FfxProvider ffxQueryGetProviderVersion": "h=header id=versionId name=versionName",
    "FfxVersion ffxCreateContextDescUpscaleVersion": "h=header version",
    "FfxSize ffxQueryDescUpscaleGetRenderResolutionFromQualityMode": "h=header width=displayWidth height=displayHeight "
        "mode=qualityMode render_width=pOutRenderWidth render_height=pOutRenderHeight",
    "FfxCreate ffxCreateContextDescUpscale": "h=header flags render=maxRenderSize output=maxUpscaleSize "
                                            "message=fpMessage",
    "FfxResource FfxApiResource": "image=resource type=description.type format=description.format "
        "width=description.width height=description.height depth=description.depth mips=description.mipCount "
        "flags=description.flags usage=description.usage state",
    "FfxDispatch ffxDispatchDescUpscale": "h=header cb=commandList color depth motion=motionVectors exposure reactive "
        "transparency=transparencyAndComposition output jitter=jitterOffset motion_scale=motionVectorScale "
        "render_size=renderSize output_size=upscaleSize sharpen=enableSharpening sharpness delta_ms=frameTimeDelta "
        "pre_exposure=preExposure reset near_plane=cameraNear far_plane=cameraFar vertical_fov=cameraFovAngleVertical "
        "meters=viewSpaceToMetersFactor flags",
}

CONSTANTS = {
    "VERSIONS": "API_QUERY_DESC_TYPE_GET_VERSIONS", "OVERRIDE": "API_DESC_TYPE_OVERRIDE_VERSION",
    "PROVIDER": "API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION", "UPSCALE": "API_CREATE_CONTEXT_DESC_TYPE_UPSCALE",
    "DISPATCH": "API_DISPATCH_DESC_TYPE_UPSCALE",
    "SIZE": "API_QUERY_DESC_TYPE_UPSCALE_GETRENDERRESOLUTIONFROMQUALITYMODE",
    "API_VERSION": "API_CREATE_CONTEXT_DESC_TYPE_UPSCALE_VERSION", "BACKEND": "API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK",
    "SDK": "UPSCALER_VERSION", "HDR": "UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE", "INVERTED": "UPSCALE_ENABLE_DEPTH_INVERTED",
    "INFINITE": "UPSCALE_ENABLE_DEPTH_INFINITE", "AUTO_EXPOSURE": "UPSCALE_ENABLE_AUTO_EXPOSURE",
    "NONLINEAR": "UPSCALE_ENABLE_NON_LINEAR_COLORSPACE", "SRGB": "UPSCALE_FLAG_NON_LINEAR_COLOR_SRGB",
    "COMPUTE_READ": "API_RESOURCE_STATE_COMPUTE_READ", "UAV": "API_RESOURCE_STATE_UNORDERED_ACCESS",
    "TEXTURE2D": "API_RESOURCE_TYPE_TEXTURE2D",
    "STORAGE": "API_RESOURCE_USAGE_UAV", "DEPTH": "API_RESOURCE_USAGE_DEPTHTARGET",
    "RGBA16F": "API_SURFACE_FORMAT_R16G16B16A16_FLOAT", "RG32F": "API_SURFACE_FORMAT_R32G32_FLOAT",
    "RGBA8": "API_SURFACE_FORMAT_R8G8B8A8_UNORM", "RG16F": "API_SURFACE_FORMAT_R16G16_FLOAT",
    "R8": "API_SURFACE_FORMAT_R8_UNORM", "R32F": "API_SURFACE_FORMAT_R32_FLOAT",
}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sdk", type=Path)
    parser.add_argument("vulkan", type=Path)
    args = parser.parse_args()
    lines = ['#include "vk_ffx.h"', '#include "api/include/vk/ffx_api_vk.h"',
             '#include "upscalers/include/ffx_upscale.h"']
    for types, fields in STRUCTS.items():
        ours, sdk = types.split()
        lines.append(f'_Static_assert(sizeof({ours}) == sizeof(struct {sdk}), "{ours}");')
        for field in fields.split():
            left, right = field.split("=") if "=" in field else (field, field)
            same = f'offsetof({ours}, {left}) == offsetof(struct {sdk}, {right})'
            lines.append(f'_Static_assert({same}, "{ours}.{left}");')
    for left, right in CONSTANTS.items():
        lines.append(f'_Static_assert(FFX_{left} == FFX_{right}, "{left}");')
    cmd = [os.getenv("MTF_CLANG", "clang"), "-x", "c", "-std=c11", "-fsyntax-only",
           f"-I{args.sdk}", f"-I{args.vulkan}", f"-I{ROOT / 'runtime/gfx/vk'}", "-"]
    subprocess.run(cmd, input="\n".join(lines), text=True, check=True)
    print(f"FSR SDK 2.4.0: {len(lines) - 3} ABI checks passed")


if __name__ == "__main__":
    main()
