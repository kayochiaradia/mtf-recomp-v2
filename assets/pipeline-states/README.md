# assets/pipeline-states

The shipped pipeline list: the one file of `AGENTS.md`'s exception to "nothing of the game in git"
(`docs/decisions/0015-shipped-pipeline-states.md`).

| File | Contents |
|---|---|
| `pipeline-states.txt` | One line per pipeline the runtime made for the game's draws: the SHA-256 keys of its shaders, its formats and its state bits, never shader code or the game's data (format: `docs/dev/reference/vk-pipelines.md#the-shipped-list`). Written by `tools/gfx/pipe_states.py merge` from runs' key lists, never by hand. The runtime reads it beside each PC's own key list; `tools/build/build.py` copies it beside each executable. |

Adding runs: `uv run python tools/gfx/pipe_states.py merge RUN/cache/vk-pipeline-keys-*.bin ...` (from runs on an
NVIDIA GPU, whose depth formats are the table's), then `uv run python tools/gfx/pipe_states.py check`; what the runs
covered goes in `docs/dev/reference/vk-pipelines.md#the-shipped-list`. A new game version starts again with
`merge --replace`.
