# tools/shaders

(Phase 5b.) The SM86 translator (`sm86/`) run over the game's shaders. Everything these tools write is the game's (its
shaders, their translations, their decodes) and stays under `build/`.

| File | What it does |
|---|---|
| `programs.py` | Parses the FSHA input dictionary and keeps BNSH graphics stage combinations in the player's `programs.bin`. |
| `extract.py` | Every shader of the game, without running it, into `build/shaders-static` by key (`<key>.ctl`, `.code`, `.c1`) with `index.tsv` (stage, folder, first file, nxnative's key); `extract_all()` is the installer's step (I3); the BNSH walk of `sm86/front/bnsh.py` (`docs/dev/reference/sm86-shaders.md#finding-them-the-bnsh-walk`) |
| `translate_all.py` | A folder of shaders to checked SPIR-V in parallel: `<key>.spv` and `<key>.json` under `build/sm86/out/<folder>`, a results table and a summary (`build/sm86/results-<folder>.tsv`, `summary-<folder>.json`): counts by cause, time per shader and step, sizes, needs, the flow check, `--cli N` the spirv-val program on a sample; `--check` is the gate's step (`docs/dev/reference/sm86-translator.md#failures`); `translate_folder()` the installer's step (I3): own results table, translations written whole, a stopped run resumes |
| `pack.py` | A folder of translations into `<folder>/shaders.pack`: one file with each translation's SPIR-V and its interface as a binary record, which the runtime reads at the start (`docs/dev/reference/vk-shaders.md#the-pack`); `translate_all.py` runs it after each run |
| `memory.py` | (installer I3) `peak_bytes()`: the process's peak memory, which each extraction and translation worker reports with its results, for the shader steps' worker count (`docs/dev/reference/setup-steps.md#the-memory-rule`) |
| `class_census.py` | The instruction classes a folder of shaders uses, by stage, with the decoder's round trip on every word (`build/sm86/classes-<folder>.tsv`; `docs/dev/reference/sm86-decoder.md#what-the-game-uses`) |
| `sass_list.py` | One program's decodes, word by word (printed, never written to the tree) |

They decode with the project's own encoding table (`sm86/table/`, `docs/dev/reference/sm86-table.md`); none needs a
specification. `--spec PATH` or `MTF_SM86_ENCODING=spec` decodes with a developer's specification instead (decision
0010), and those outputs are named `-spec` (`build/sm86/out/<folder>-spec`, `results-<folder>-spec.tsv`) so they never
replace the own table's, which the runtime and the gate read. `translate_all.py` also needs the Vulkan SDK
(`sm86/spirv/sdk.py`).
