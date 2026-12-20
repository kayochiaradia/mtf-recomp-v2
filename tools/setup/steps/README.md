# Preparation steps

The runner registers these in `../registry.py`. See the [step reference](../../../docs/dev/reference/setup-steps.md).

| File | Responsibility |
|---|---|
| `environment.py` | Folders writable, path length, tools present, the processor level, a Vulkan device (warning) |
| `check.py` | The copy is the game in this release's version |
| `extract.py` | The ExeFS (`tools/prepare/extract.py`) |
| `romfs.py` | The RomFS index, read in place from the copy (`tools/prepare/romfs.py`) |
| `lift.py` | main and sdk to C (`recomp/gen.py`) |
| `link.py` | The program without the NRO, from the kit |
| `nvn.py` | The NVN tables by the program's probe |
| `capture.py` | The capture boot (`tools/build/nro_setup.py`) |
| `lift_nro.py` | The NRO to C |
| `link_nro.py` | The program with the NRO, under its new name; removes the generated C and objects |
| `shader_extract.py` | Every shader by key (`tools/shaders/extract.py`) |
| `shader_translate.py` | Every shader to SPIR-V (`tools/shaders/translate_all.py`), workers by the memory rule |
| `shader_pack.py` | The pack, renamed into place; removes the loose files and the work folder |
| `graphics.py` | Runs the installed Vulkan preparation and checks the resulting cache against the active driver |
| `finish.py` | The new program over the old, the leftovers removed, `ready.json` last |
| `vendor.py` | Checks consent, retains ownership receipts and publishes verified vendor files after the game is ready. |
| `_link.py` | What the two link steps share: compile the units with counts, link |
| `_tools.py` | What steps share: importing a tool script, the version, the kit's and clang's identity, file identity, removing a folder |
| `__init__.py` | Marks the package |
