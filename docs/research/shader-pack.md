# The shader pack and the preload: what was read in mkw-recomp

(plano-15 P1/P2 and plano-21 batch S1.) How mkw-recomp keeps shader loading off the frames, and what this project took.
mkw-recomp is MIT, so code may be ported with a `THIRD_PARTY_NOTICES.md` row; the row is there. Longshot and Recompia
(GPL) were not opened for this change: only the ideas already written in the plans were used from them.

| Project | Commit | Licence | Files read |
|---|---|---|---|
| mkw-recomp | 8bd338a | MIT (Copyright (c) 2026 Adrià) | `runtime/gfx/nvn/host/gfx_shader_pack.c` (`gfx_shader_pack_open`, `_read`, `_keys`), `tools/shaders/pack.py`, `runtime/gfx/nvn/host/gfx_shader.c` (`gfx_shader_preload_start`, `prepared_load`, the release of SPIR-V after the prewarm) |

## What it does there

- One file, `spirv/shaders.pack`, holds each program's `.spv`, `.res.json` and `.cs.spv`, behind an index of 72-byte
  entries sorted by key (offset and length of the three files). Its measurement: 23,124 loose files read in 24.0 s cold
  on a Windows PC, the same bytes as one file in 0.68 s.
- The pack is used only if the folder was not written after it (the folder's last write time against the pack's);
  otherwise, or for a key the pack lacks, the loose files are read.
- `gfx_shader_preload_start` starts one thread at boot that loads every program of the pack while the device is made;
  the pairs prewarm joins it first.
- The SPIR-V is freed after the prewarm (306 MiB there), because most programs are never drawn in a session.

## What this project took, and what differs

| Idea | Here |
|---|---|
| one file, an index sorted by key, found by binary search | taken: `tools/shaders/pack.py`, `vk_shader_pack.c`; 56-byte entries (the key, the offset, the SPIR-V and record sizes, the loose `.json`'s size, the stage) |
| the pack replaces the loose files at load time | taken, with a binary record of the interface (`VkIface`) in place of the `.json`: the runtime parses no JSON when a pack serves a key (`vk-shaders.md#the-pack`) |
| valid only while the folder was not written after it | changed: the platform layer has no write times and a folder's time moves with any file written, so the check is the loose files' sizes against the sizes the pack recorded; a key the pack lacks is read loose, a loose file of another size makes the pack unused with the reason logged. translate_all writes the pack again after every run, so it is never older than its files |
| a loader thread at boot | taken, several: threads by machine as the prewarm's (`--vk-prewarm-threads`, half the logical processors less one, 1 to 6), below normal priority, started once the device exists; a draw that needs a key no thread has reached loads it itself, one being loaded is waited for (`vk-shaders.md#loaded-at-the-start`) |
| a pack read with `pread` per program | not taken: this folder is 10.5 MiB, so the file is read whole in one call and given back when the last thread is done; no handle stays open (a pack written again while the game runs replaces the file without a lock) |
| SPIR-V freed after the prewarm | not taken: 16 MB here (rule: no effect, no port); the pack's memory is given back after the preload, the modules keep their own copy |
| pairs of programs computed at install, the "warm" install step | not in this change (plano-21 batch for pipelines) |

## Measured

See `docs/dev/reference/vk-shaders.md#timing-the-translated-shader-load` for this project's own numbers.
