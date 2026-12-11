# 0015. A list of pipeline states is shipped in the repository

Status: accepted (2026-12-11, the owner's decision). Adds one narrow exception to AGENTS.md's "nothing of the game in
git": `assets/pipeline-states/pipeline-states.txt`, and only it.

## Question

Each PC makes the pipelines of its own key list ahead of their draws (`vk-pipelines.md#made-ahead`), but that list
knows only what the PC drew. A fresh installation has none, and a court, character or mode the PC never played makes its
pipelines on the replay thread at their first draws: 150 to 196 in a piloted Free Play match, 14 to 27 ms of the replay
thread with the driver's cache warm, single stalls of 50 to 90 ms with it cold (plano-21's runs of 2026-12-11). How
does every installation get the pipelines other PCs have already seen?

The owner (2026-12-11): put it in git the way Longshot does.

## Options weighed

1. **Each PC's own list only** (as before). Every player pays the stalls once per court and mode, and again after
   clearing the cache folder.
2. **A list in the repository, merged from runs, read by every installation.** The game's draw state is the same on
   every PC for the same version, so what one PC listed another can make ahead. This is Longshot's answer
   (`docs/research/pipeline-states-longshot.md`).
3. **A tour on the player's PC at installation**: a scripted route through every court. Minutes of the player's time,
   a route that must keep working through menus, and the same pipelines in the end.
4. **The driver's pipeline cache shipped**: it holds compiled shader code (from the game's shaders) and is tied to one
   vendor, device and driver. Not allowed and not portable.
5. **Every pipeline of every shader made ahead**: pipelines depend on draw state known only at run time
   (`vk-pipelines.md#what-we-do-the-same-and-where-we-differ`).

Choice 2.

## What the file holds, and why it is allowed

One line per pipeline: the SHA-256 keys of its shaders (`sm86-shaders.md#the-key`: hashes of the game's shader words;
a hash gives back nothing of them), the `VkFormat` numbers of its targets, the NVN words of its vertex attributes, its
blend, topology, sample and depth state as numbers. No shader code, no translation, no texture, model, text or any other
byte of the game; nothing a player without the game could use. The same records sit in every player's cache folder
(`vk-pipeline-keys-*.bin`), written by the runtime.

The exception in AGENTS.md is for this one file: lists written by this runtime (a key list) and merged by
`tools/gfx/pipe_states.py`, nothing else. A shader dump, a translation, a driver cache or a list of anything else
stays out of git as before. `tools/git/check_content.py` needs no change: the file is text under `assets/`, under its
2 MiB limit, without the generator's marker.

## Shape

- `assets/pipeline-states/pipeline-states.txt`, sorted text, one pipeline a line, fields named, defaults left out
  (`vk-pipelines.md#the-shipped-list`): git diffs and merges it line by line; Longshot's lists are binary xz files,
  one per contributor.
- The runtime reads it beside this PC's key list and makes the union ahead (`--vk-prewarm-shipped 0` restores this PC's
  list only); this PC's list no longer takes a pipeline the shipped list holds.
- The installation carries it beside the program (`tools/build/build.py` copies it there).
- Records come from runs on devices with D24 depth (NVIDIA): formats are the format table's, mapped per device.
- `tools/gfx/pipe_states.py merge` adds runs' key lists (the union, sorted, checked, without records whose shader keys
  the static extraction lacks); `check` checks the file.

## What would make us revisit

- The file nearing 2 MiB (the content check's limit): split it, or compress it, with a note here.
- A game update: shader keys change; `merge --replace` from new runs, keeping old lines only where their keys still
  exist (the merge drops the others).
- Lists from AMD or Intel devices: their depth formats would need mapping back to the table's before merging.
- Players sending lists: a note per contribution, as Longshot does.
