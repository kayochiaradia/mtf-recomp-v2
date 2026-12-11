"""Validate installer pins without fetching binaries.

Run python -m unittest discover -s tests -p test_vendor_runtimes.py.
"""

import json
import re
import tomllib
import unittest
from pathlib import PurePosixPath

from _load import ROOT


class VendorPins(unittest.TestCase):
    def test_manifest(self):
        manifest = json.loads((ROOT / "assets/vendor-runtimes.json").read_text(encoding="utf-8"))
        self.assertEqual(manifest["schema"], 1)
        settings = tomllib.loads((ROOT / "runtime/core/base/cfg_table.toml").read_text(encoding="utf-8"))
        choices = {r["setting"]: {c["value"] for c in r["choices"]} for r in settings["row"] if "choices" in r}
        names = set()
        for runtime in manifest["runtimes"]:
            self.assertRegex(runtime["repository"], r"^https://github\.com/[\w-]+/[\w-]+$")
            self.assertRegex(runtime["commit"], r"^[0-9a-f]{40}$")
            self.assertIn(runtime["commit"], runtime["license_url"])
            self.assertTrue(runtime["tag"] and runtime["license"])
            self.assertEqual(runtime["destination"], "vendor-libs")
            self.assertEqual(runtime["platform"], "windows-x86_64")
            for file in runtime["files"]:
                if file.get("planned"):
                    self.assertEqual((file["option"], file["provider"]), ("framegen", "dlssg"))
                else:
                    self.assertIn(file["value"], choices[file["option"]])
                self.assertNotIn(file["name"], names)
                names.add(file["name"])
                self.assertEqual(PurePosixPath(file["name"]).name, file["name"])
                src = PurePosixPath(file["source"])
                self.assertTrue(src.parts)
                self.assertFalse(src.is_absolute() or ".." in src.parts)
                for field in ("bytes", "sha256"):
                    value = file[field]
                    if value == "unverified":
                        self.assertTrue(file["unverified_reason"].strip())
                    elif field == "bytes":
                        self.assertIs(type(value), int)
                        self.assertGreater(value, 0)
                    else:
                        self.assertIsNotNone(re.fullmatch("[0-9a-f]{64}", value))
        self.assertTrue({"amd_fidelityfx_loader_vk.dll", "amd_fidelityfx_upscaler_vk.dll",
                         "LICENSE-AMD-FSR-SDK.md", "nvngx_dlss.dll", "nvngx_dlssg.dll"} <= names)
