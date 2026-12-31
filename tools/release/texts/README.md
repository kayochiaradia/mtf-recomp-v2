# tools/release/texts

Licence texts of upstream projects, copied unchanged (line ends apart: LF), for what a release carries but the build has
no text of: it comes as a binary (the Vulkan SDK's two libraries, the libraries inside CPython) or as a crate published
without its licence file. `tools/release/licences.py` puts them in the package's `licences/`. Fetched 2026-12-30. A new
version of a component here means fetching its text again from the new tag.

| Folder | Of | From |
|---|---|---|
| `shaderc/` | shaderc, in `shaderc_shared.dll` | google/shaderc @ v2026.4, `LICENSE` (the same in v2026.2 and v2026.5; the DLL does not say its version) |
| `spirv-tools/` | SPIRV-Tools, `SPIRV-Tools-shared.dll` and inside shaderc | KhronosGroup/SPIRV-Tools @ vulkan-sdk-1.4.363.0, `LICENSE` |
| `spirv-headers/` | SPIRV-Headers, compiled into both | KhronosGroup/SPIRV-Headers @ vulkan-sdk-1.4.363.0, `LICENSE` |
| `glslang/` | glslang, inside shaderc | KhronosGroup/glslang @ vulkan-sdk-1.4.363.0, `LICENSE.txt` |
| `python/LICENSE.<library>.txt` | OpenSSL 3, SQLite, libffi, zlib, bzip2, liblzma, mpdecimal, Expat: the libraries of the CPython `uv` installs | astral-sh/python-build-standalone @ 20260901, the same names |
| `python/LICENSE.zstd.txt` | Zstandard, inside `_zstd.pyd` | facebook/zstd @ v1.5.7, `LICENSE` |
| `python/cpython-incorporated.rst` | the code of others in CPython itself | python/cpython @ v3.14.7, `Doc/license.rst` |
| `accesskit/` | the `accesskit*` crates | AccessKit/accesskit @ 6d0a5fef, `LICENSE-MIT`, `LICENSE-APACHE`, `LICENSE.chromium` |
| `egui/` | the crates `egui`, `egui-winit`, `epaint`, `emath`, `ecolor` | emilk/egui @ 21a8dcf4, `LICENSE-MIT`, `LICENSE-APACHE` |
| `clipboard-win/` | the crate `clipboard-win` | DoumanAsh/clipboard-win @ a71229f8, `LICENSE` |
| `profiling/` | the crate `profiling` | aclysma/profiling @ 82715511, `LICENSE-MIT`, `LICENSE-APACHE` |
