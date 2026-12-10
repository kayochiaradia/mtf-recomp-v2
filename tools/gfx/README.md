# tools/gfx

(Phase 5a.) Tools for the graphics work the runtime records.

| File | What it does |
|---|---|
| `capture_read.py` | Reads a capture file (`--capture N` writes `build/captures/<run>.nvncap`): every record checked, then the frames, submissions, commands, guest memory, objects and shaders by stage, and one line per frame; `--frames N`, `--commands N`, `--json`. The format's second, independent implementation (`docs/dev/reference/gfx-backend.md#capture-files`) |
| `shader_stats.py` | (phase 5a2) The shader inventory: reads `build/shaders` (`--shader-dump`), checks each shader (control section, its key = SHA-256 of control + code, declared size, whole instructions) and prints counts by stage and instruction statistics; `--list`, `--json`; exit 1 when a shader is damaged |
| `frame_stats.py` | (phase 5c) Frame-time statistics per scene of a run with the Vulkan back end: reads `<log>-vk-frames.tsv` and `<log>-frames.tsv`; per `--scene name:first-last` the fps, frame-time p50/p90/p99/max, frames over 17/20/33 ms, GPU work, the presenting thread's CPU, and with `--hitches N` the longest gaps with what the back end did in them (`docs/dev/reference/vk-present.md#frame-statistics`) |
| `hw_measure.py` | Runs a fixed route (`menu`, `practice`, `tournament`, `serve`: a match's serves, the steady match from 99 to 133 s) several times (a run that dies in its first 10 s is started again, up to 3 times; it waits while another `mtf-recomp` runs) and prints the medians of the memory and CPU accounts at the end of the run beside what the system counts from outside (working sets, commit, GPU dedicated and shared memory); `--label`, `--runs`, `--opt` (`docs/dev/reference/memory-budget.md#how-to-measure`) |
| `pacing.py` | Frame pacing of route runs (`hw_measure.py` folders): per run and as medians, the host present interval (mean, p50, p99, max, over 17 and 33.4 ms), the 60 Hz slot steps (pictures held two periods), the wait from done to shown, and the log's late counts and swapchain line; `--group label=dir,dir` compares sides (`docs/dev/reference/vk-present.md#frame-pacing`) |
| `pipe_keys.py` | (plano-8) The pipeline key list the Vulkan back end keeps beside its pipeline cache (`vk-pipeline-keys-<vendor>-<device>.bin`): checks the header and each record's hash as the runtime does, counts pipelines per vertex and fragment shader pair; `--list`, `--json`; exit 1 when the file is damaged (`docs/dev/reference/vk-pipelines.md#the-key-list`) |
| `flicker.py` | Finds flicker in consecutive screenshots (`--shots a-b`): a tile unlike both neighbour frames while those agree; prints frames and regions, writes a contact sheet (`--sheet`) and JSON; exit 1 when anything is flagged |

Captures and dumped shaders hold the game's data: they stay under `build/`.
