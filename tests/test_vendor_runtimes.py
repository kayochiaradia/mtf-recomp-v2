"""Validate installer pins without fetching binaries.

Run python -m unittest discover -s tests -p test_vendor_runtimes.py.
"""

import json
import tomllib
import unittest
from pathlib import Path, PurePosixPath
from unittest import mock

from tools.setup.vendor_manifest import read

ROOT = Path(__file__).resolve().parents[1]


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
        self.assertEqual(platforms, {("dlss", "windows-x86_64"), ("dlss", "linux-x86_64"),
                                     ("fsr", "windows-x86_64"), ("xess", "windows-x86_64")})
        self.assertTrue({"amd_fidelityfx_loader_vk.dll", "amd_fidelityfx_upscaler_vk.dll",
                         "LICENSE-AMD-FSR-SDK.md", "nvngx_dlss.dll", "nvngx_dlssg.dll", "libnvidia-ngx-dlss.so",
                         "LICENSE-NVIDIA-RTX-SDKs.txt", "libxess.dll", "LICENSE-Intel-XeSS.txt"} <= names)


    def test_launcher_licence_ticks_match_the_platform_pins(self):
        page = (ROOT / "docs/dev/reference/setup-events.md").read_text(encoding="utf-8")
        fragment = page.split("### The RecompLauncher's manifest", 1)[1].split("```json\n", 1)[1].split("\n```", 1)[0]
        options = json.loads("{" + fragment + "}")["prepare"]["options"]
        manifest = json.loads((ROOT / "assets/vendor-runtimes.json").read_text(encoding="utf-8"))
        self.assertEqual(len(options), len(manifest["runtimes"]))
        for row in manifest["runtimes"]:
            platform = row["platform"].split("-")[0]
            args = ["--vendor", row["engine"], "--accept-licenses", row["vendor"]]
            opt, = [item for item in options if item["os"] == [platform] and item["args"] == args]
            self.assertIs(opt["default"], False)
            self.assertEqual(opt["license"], {"name": row["license"], "url": row["license_url"]})
            licence = next(f for f in row["files"] if f["name"] == row["license_file"])
            self.assertIn(row["commit"][:12], opt["id"])
            self.assertIn(licence["sha256"][:12], opt["id"])


    def test_x86_libraries_are_not_selected_on_arm(self):
        with mock.patch("tools.setup.vendor_manifest.platform.machine", return_value="aarch64"):
            self.assertEqual(read("linux")[1], {})
