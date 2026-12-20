"""Is there a Vulkan 1.3 device on this PC? Asks the system's Vulkan loader through ctypes and prints one JSON line.

Why: the preparation does not need a GPU, but the game does; the environment step warns early (vulkan-missing)
when the game will not start here, instead of after half an hour of preparing. It runs in a process of its own
(a driver that crashes while it is asked takes only this process with it) and only warns: the runtime's own
check at its start stays the one that decides (docs/dev/reference/vk-backend.md).
doc: docs/dev/reference/setup-steps.md#the-steps

Usage: python tools/setup/vulkan.py  ->  {"ok": true|false, "devices": [{"name": ..., "api": "1.3.280"}], "why": ...}
"""

from __future__ import annotations

import ctypes
import json
import os
import sys

API_1_3 = (1 << 22) | (3 << 12)
LOADER = "vulkan-1.dll" if os.name == "nt" else "libvulkan.so.1"


class AppInfo(ctypes.Structure):
    _fields_ = [("sType", ctypes.c_int), ("pNext", ctypes.c_void_p), ("pApplicationName", ctypes.c_char_p),
                ("applicationVersion", ctypes.c_uint32), ("pEngineName", ctypes.c_char_p),
                ("engineVersion", ctypes.c_uint32), ("apiVersion", ctypes.c_uint32)]  # fmt: skip


class InstanceInfo(ctypes.Structure):
    _fields_ = [("sType", ctypes.c_int), ("pNext", ctypes.c_void_p), ("flags", ctypes.c_uint32),
                ("pApplicationInfo", ctypes.POINTER(AppInfo)), ("enabledLayerCount", ctypes.c_uint32),
                ("ppEnabledLayerNames", ctypes.c_void_p), ("enabledExtensionCount", ctypes.c_uint32),
                ("ppEnabledExtensionNames", ctypes.c_void_p)]  # fmt: skip


def version(v: int) -> str:
    return f"{v >> 22}.{(v >> 12) & 0x3FF}.{v & 0xFFF}"


def probe() -> dict:
    try:
        vk = ctypes.CDLL(LOADER)
    except OSError as e:
        return {"ok": False, "devices": [], "why": f"no Vulkan loader ({LOADER}): {e}"}
    app = AppInfo(0, None, b"mtf-recomp setup", 1, b"mtf-recomp", 1, API_1_3)
    info = InstanceInfo(1, None, 0, ctypes.pointer(app), 0, None, 0, None)
    inst = ctypes.c_void_p()
    rc = vk.vkCreateInstance(ctypes.byref(info), None, ctypes.byref(inst))
    if rc != 0:
        return {"ok": False, "devices": [], "why": f"vkCreateInstance failed ({rc}): no Vulkan driver"}
    try:
        count = ctypes.c_uint32()
        vk.vkEnumeratePhysicalDevices(inst, ctypes.byref(count), None)
        devs = (ctypes.c_void_p * max(count.value, 1))()
        vk.vkEnumeratePhysicalDevices(inst, ctypes.byref(count), devs)
        found = []
        for i in range(count.value):
            props = ctypes.create_string_buffer(2048)   # VkPhysicalDeviceProperties: apiVersion first, name at 20
            vk.vkGetPhysicalDeviceProperties(ctypes.c_void_p(devs[i]), props)
            api = int.from_bytes(props.raw[0:4], "little")
            name = props.raw[20:276].split(b"\0", 1)[0].decode("utf-8", "replace")
            # The fixed prefix of VkPhysicalDeviceProperties. Match vk_pipe_cache_load, including the
            # driver's version and pipelineCacheUUID, so a driver upgrade invalidates only this step.
            driver = int.from_bytes(props.raw[4:8], "little")
            vendor = int.from_bytes(props.raw[8:12], "little")
            device = int.from_bytes(props.raw[12:16], "little")
            uuid = props.raw[276:292].hex()
            cache = f"vk-pipelines-{vendor:04x}-{device:04x}-{driver:08x}-{uuid[:16]}.bin"
            found.append({"name": name, "api": version(api), "ok": api >= API_1_3, "cache": cache, "uuid": uuid})
    finally:
        vk.vkDestroyInstance.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
        vk.vkDestroyInstance(inst, None)
    ok = any(d["ok"] for d in found)
    why = "" if ok else ("no Vulkan device" if not found else "no device supports Vulkan 1.3: " +
                         ", ".join(f"{d['name']} ({d['api']})" for d in found))  # fmt: skip
    return {"ok": ok, "devices": found, "why": why}


if __name__ == "__main__":
    print(json.dumps(probe()))
    sys.exit(0)
