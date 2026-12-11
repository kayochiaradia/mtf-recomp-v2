# The shipped pipeline list: what Longshot's pipeline state lists taught

Read 2026-12-11 for the shipped pipeline list (`../dev/reference/vk-pipelines.md#the-shipped-list`, decision
`../decisions/0015-shipped-pipeline-states.md`). Ideas only: no code, no text, no record layout and no file of the
source below was copied, and none of its lists was opened as data.

## Source

| Project | Where | Version or commit | Licence | Use |
|---|---|---|---|---|
| Longshot (a static recompilation of another console game, not this one) | the reference checkout under the main tree's `build/reference/longshot` (ignored by git) | local `main` at 8fd3b3b (2026-12-10) | GPL-3.0 | its `assets/pipeline_states/README.md` and the descriptions at the top of `scripts/pipeline_states.py` and `scripts/pipeline_tour.py`, read for what they do; no code read for its shape |

## What Longshot does

- **Pipeline states in the repository.** `assets/pipeline_states/` holds lists of the pipelines its renderer made while
  someone played: shader hashes, target and vertex formats, the draw state; no shader code. Its README says, first,
  that they are not the console maker's files and hold no game code or data, and that only lists written by its own
  renderer and tool go there.
- **Merged into one shipped file at every build.** Its builder merges every list into one file beside the game, and the
  first start builds those pipelines before the title screen. The merge is deterministic: the tour's list first, then
  the contributed ones by name, each pipeline once; the same files give the same bytes.
- **A tour and contributions.** A scripted tour (`scripts/pipeline_tour.py`) writes one list, replaced whole by each
  tour; each contributor adds a list of their own (`contrib/<name>`, about 100 of them on 8fd3b3b), with a note beside
  it: who, GPU and driver, build, settings, route and count. A contributed list keeps only what no other contributed
  list holds.
- **A run does not list what the shipped list built.** The player's own list holds only what the shipped one misses,
  so a contribution is new pipelines only.
- **Compute programs** are records too: one shader hash and nothing else, the same on every GPU, counted apart, with a
  cap (the game keeps memory per listed program).
- **Formats stay the game's.** Its README says a record holds the target and vertex formats it was built with; the
  lists come from many GPUs (NVIDIA and AMD names among the contributions), and each player's build maps them.
- **A list is checked before it is taken**: magic, record size, whole records, known kinds, a compute record holding
  only its hash, a size and a count limit; a sent list is only compared and counted, never run.

## What was taken, and what differs

| Longshot | Here | Why |
|---|---|---|
| lists in the repository, merged, made ahead at the first start | the same idea | the owner's decision (2026-12-11): "put it in git the way Longshot does" |
| one binary xz list per source, merged at every build into a binary file | one sorted text file, merged by the tool (`tools/gfx/pipe_states.py merge`), read as it is by the runtime | a text line per pipeline diffs and merges in git line by line; at about 240 bytes a pipeline the file stays far under the content check's 2 MiB; nothing to build |
| a note per list (who, GPU, route) | the tour's coverage and each merge's source written in the reference page and the commit | one list, one maintainer for now; a contributed list would bring a note the same way |
| the tour replaced whole, contributions added | `merge` adds by default, `--replace` starts again | the same two uses |
| runs do not list what the shipped list built | `vk_keys_hold_back`: this PC's key list does not take a pipeline the shipped list holds | a PC's list is then what the shipped list lacks |
| compute records with a cap | compute records (`cs=`), the key list's own limit of 32,768 records | a key list of a Free Play run (2026-12-11) holds 15 compute pipelines among 2,646 |
| formats mapped per GPU | the format table's formats, D24 depth mapped to D32 on a device without it (`vk_format_device`) | this runtime picks the only device-dependent formats itself; lists are merged from devices with D24 |
| checks before a list is taken | every line checked as the key list's records are (`vk_keys_rec_check`), refused alone | the same rule as the key list's: a bad record never reaches the driver |

Not taken: its record layout, its tour script, its builder, its menu's "save my pipeline list" and its sharing flow,
its texts. Those would be the next steps if players sent lists; nothing here needs them yet.
