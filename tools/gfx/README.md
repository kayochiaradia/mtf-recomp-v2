# tools/gfx

(Phase 5a.) Tools for the graphics work the runtime records.

| File | What it does |
|---|---|
| `frame_link.py` | Joins HID sample, consuming step, first eligible picture and WSI flip in a run’s frame-link TSV and reports press p10/p50/p90. |
| `frame_passes.py` | Reads a Vulkan frame trace and writes TSV in command order with target and viewport sizes, sampled views, formats, transfers and the next observed reader. Use `--per-draw` for individual draws (`docs/dev/reference/vk-backend.md#the-frame-trace`). |
| `capture_read.py` | Reads a capture file (`--capture N` writes `build/captures/<run>.nvncap`): every record checked, then the frames, submissions, commands, guest memory, objects and shaders by stage, and one line per frame; `--frames N`, `--commands N`, `--json`. The format's second, independent implementation (`docs/dev/reference/gfx-backend.md#capture-files`) |
| `shader_stats.py` | (phase 5a2) The shader inventory: reads `build/shaders` (`--shader-dump`), checks each shader (control section, its key = SHA-256 of control + code, declared size, whole instructions) and prints counts by stage and instruction statistics; `--list`, `--json`; exit 1 when a shader is damaged |
| `frame_stats.py` | Frame-time statistics per scene from `<log>-vk-frames.tsv` and `<log>-frames.tsv`. Each `--scene name:first-last` gives fps, frame-time p50/p90/p99/max, frames over 17/20/33 ms, GPU work and presenting-thread CPU time. `--hitches N` shows the longest gaps with back-end work, recorded kernel waits and the display attempt from acquisition through the final fence when available; frames near a monitor removal named in the log are marked and the maximum is given with and without them (`docs/dev/reference/vk-present.md#frame-statistics`). |
| `hw_measure.py` | Runs a fixed route (`menu`, `practice`, `tournament`, `serve`: a match's serves, the steady match from 99 to 133 s) several times (a run that dies in its first 10 s is started again, up to 3 times; it waits while another `mtf-recomp` runs) and prints the medians of the memory and CPU accounts at the end of the run beside what the system counts from outside (working sets, commit, GPU dedicated and shared memory); `--label`, `--runs`, `--opt` (`docs/dev/reference/memory-budget.md#how-to-measure`) |
| `pacing.py` | Frame pacing of route runs (`hw_measure.py` folders): per run and as medians, the host present interval (mean, p50, p99, max, over 17 and 33.4 ms), the 60 Hz slot steps (pictures held two periods), the wait from done to shown, and the log's late counts and swapchain line; `--group label=dir,dir` compares sides (`docs/dev/reference/vk-present.md#frame-pacing`) |
| `pipe_keys.py` | (plano-8) The pipeline key list the Vulkan back end keeps beside its pipeline cache (`vk-pipeline-keys-<vendor>-<device>.bin`): checks the header and each record's hash as the runtime does, counts pipelines per vertex and fragment shader pair; `--list`, `--json`; exit 1 when the file is damaged (`docs/dev/reference/vk-pipelines.md#the-key-list`) |
| `pipe_states.py` | The shipped pipeline list (`assets/pipeline-states/pipeline-states.txt`, decision 0015): `merge` adds key lists (`.bin`, version 1 or 2, or text lists) to it, the union sorted, each record once and checked as the runtime checks it, without records whose shader keys the static extraction's `shaders.pack` lacks; `check` reads it as the runtime does and says whether it is sorted, unique and in the writer's form (`docs/dev/reference/vk-pipelines.md#the-shipped-list`) |
| `flicker.py` | Finds flicker in consecutive screenshots (`--shots a-b`): a tile unlike both neighbour frames while those agree; prints frames and regions, writes a contact sheet (`--sheet`) and JSON; exit 1 when anything is flagged |

Captures and dumped shaders hold the game's data: they stay under `build/`.

`check_ffx_abi.py` compiles size, offset and constant checks against local AMD SDK headers.

`temporal_facts.py` summarises temporal draws by attachment family, compares possible and exact Position inputs, ranks unknowns and checks consecutive-frame identity candidates.
