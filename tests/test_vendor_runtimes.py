"""Validate installer pins without fetching binaries.

Run python -m unittest discover -s tests -p test_vendor_runtimes.py.
"""

import json
import tomllib
import unittest
from pathlib import PurePosixPath

from _load import ROOT


class VendorPins(unittest.TestCase):
    def test_manifest(self):
        manifest = json.loads((ROOT / "assets/vendor-runtimes.json").read_text(encoding="utf-8"))
        self.assertEqual(manifest["schema"], 2)
        self.assertIs(manifest["lfs_pointer_fallback"], True)
        self.assertEqual(set(manifest["allowed_hosts"]), {"raw.githubusercontent.com", "media.githubusercontent.com"})
        settings = tomllib.loads((ROOT / "runtime/core/base/cfg_table.toml").read_text(encoding="utf-8"))
        choices = {r["setting"]: {c["value"] for c in r["choices"]} for r in settings["row"] if "choices" in r}
        names = set()
        platforms = set()
        for runtime in manifest["runtimes"]:
            self.assertRegex(runtime["repository"], r"^https://github\.com/[\w-]+/[\w-]+$")
            self.assertRegex(runtime["commit"], r"^[0-9a-f]{40}$")
            self.assertIn(runtime["commit"], runtime["license_url"])
            self.assertTrue(runtime["tag"] and runtime["license"])
            self.assertEqual(runtime["destination"], "vendor-libs")
            platforms.add((runtime["engine"], runtime["platform"]))
            files = {f["name"]: f for f in runtime["files"]}
            self.assertEqual(len(files), len(runtime["files"]))
            self.assertTrue(runtime["license_url"].endswith("/" + files[runtime["license_file"]]["source"]))
            for file in runtime["files"]:
                if file.get("planned"):
                    self.assertEqual((file["option"], file["provider"]), ("framegen", "dlssg"))
                else:
                    self.assertIn(file["value"], choices[file["option"]])
                names.add(file["name"])
                self.assertEqual(PurePosixPath(file["name"]).name, file["name"])
                src = PurePosixPath(file["source"])
                self.assertTrue(src.parts)
                self.assertFalse(src.is_absolute() or ".." in src.parts)
                self.assertIs(type(file["bytes"]), int)
                self.assertGreater(file["bytes"], 0)
                self.assertRegex(file["sha256"], r"^[0-9a-f]{64}$")
        self.assertEqual(platforms, {("dlss", "windows-x86_64"), ("dlss", "linux-x86_64"), ("fsr", "windows-x86_64")})
        self.assertTrue({"amd_fidelityfx_loader_vk.dll", "amd_fidelityfx_upscaler_vk.dll",
                         "LICENSE-AMD-FSR-SDK.md", "nvngx_dlss.dll", "nvngx_dlssg.dll", "libnvidia-ngx-dlss.so",
                         "LICENSE-NVIDIA-RTX-SDKs.txt"} <= names)
