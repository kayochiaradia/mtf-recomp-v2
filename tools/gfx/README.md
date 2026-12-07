# tools/gfx

(Phase 5a.) Tools for the graphics work the runtime records.

| File | What it does |
|---|---|
| `capture_read.py` | Reads a capture file (`--capture N` writes `build/captures/<run>.nvncap`): every record checked, then the frames, submissions, commands, guest memory, objects and shaders by stage, and one line per frame; `--frames N`, `--commands N`, `--json`. The format's second, independent implementation (`docs/dev/reference/gfx-backend.md#capture-files`) |
| `shader_stats.py` | (phase 5a2) The shader inventory: reads `build/shaders` (`--shader-dump`), checks each shader (control section, its key = SHA-256 of control + code, declared size, whole instructions) and prints counts by stage and instruction statistics; `--list`, `--json`; exit 1 when a shader is damaged |
| `frame_stats.py` | (phase 5c) Frame-time statistics per scene of a run with the Vulkan back end: reads `<log>-vk-frames.tsv` and `<log>-frames.tsv`; per `--scene name:first-last` the fps, frame-time p50/p90/p99/max, frames over 17/20/33 ms, GPU work, the presenting thread's CPU, and with `--hitches N` the longest gaps with what the back end did in them (`docs/dev/reference/vk-present.md#frame-statistics`) |

Captures and dumped shaders hold the game's data: they stay under `build/`.
