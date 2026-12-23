# tools/survey

| File | What it does |
|---|---|
| `imports.py` | Lists every undefined dynamic symbol of an NSO/NRO grouped by namespace; `--names` writes `build/survey/imports.tsv` |
| `nvn_driver.py` | (phase 5a) Reads the game's NVN2 driver in `sdk`: the procedure table, which procedures are pure accessors, the device's answers (its own `nvnDeviceGetInteger` in Unicorn); writes `procs.tsv` and `devinfo.tsv` (`--out`, default `build/game/<v>/nvn/`). Since installer stage I2 the game program writes the same files itself (`mtf-recomp --nvn-probe`); this survey is the developer's cross-check (`nvn-objects.md#the-probe`) |
| `nvn_probe_check.py` | (installer I2) The gate's check that the probe and the survey write the same two files byte for byte; skipped, saying why, without the game copy, a game build or Unicorn (`nvn-objects.md#the-probe`) |
| `nvn_names.py` | (phase 5a) Writes or checks (`--check`, the gate) `runtime/gfx/nvn/nvn_names.inc`: every procedure of the driver with its kind D/H/T (`nvn-objects.md#procedures`) |
| `cra.py` | (phase 5a3) Reads the files inside the archive `42` as the game's NRO does (file table, names, block scrambling, the game's per-file checksum): `list`, `extract PATH... --out DIR`, `verify`, `reads <run>.log` (the files a `--trace-ipc` run read, in order); unpacks NARC members by kind (LZ4, zstd, the game's LZ, zlib/deflate, `MMMM` chunks) for the other tools (`docs/dev/game/movies.md`) |
| `sound_groups.py` | Writes or checks (`--check`) `runtime/audio/sound_groups_table.h`: the game's sound numbers sorted into the groups the player sets the volume of (`docs/dev/reference/audio.md#sound-groups`) |
| `movies.py` | (phase 5a3) Every `.webm` in `42`: container, codec, profile, bit depth, colour, size, frame rate, audio; `--tsv`, `--check` (reads each movie whole). Its result chose libvpx (decision 0009, `docs/dev/game/movies.md`) |
| `shader_census.py` | (phase 5a3) Counts the game's NVN2 shaders without running it: (phase 5b) every BNSH of `42`'s files and the NRO walked as its tables say (`sm86/front/bnsh.py`), each shader keyed as the runtime keys it; `--dump build/shaders` says how many of a run's shaders it holds; `--json` (`docs/dev/game/rendering.md#shaders`) |
| `surface.py` | The system surface without running the game: every service name `sdk` can ask `sm` for, every command its client proxies can send (id and request shape), which the game's imports lead to, every SVC, and the host's state for each; writes `build/survey/surface/*.tsv` and, with `--write`, `docs/system-surface.tsv`; `--check-host` (the gate, no game needed), `--refresh-host`, `--prove-lifted` (`system-surface.md#how-to-regenerate`) |
| `sf_code.py` | For `surface.py`: a module's code as a graph (functions, calls through the PLT, taken addresses, pointer tables, virtual-call slots) and the walk over it |
| `sf_proxies.py` | For `surface.py`: the `CmifProxy` classes of `sdk` by their RTTI names, their vtables, each slot's command id (the thunk's constant, or the method run in Unicorn to its `svcSendSyncRequest`), the request builders' message shapes |
| `sf_runtime.py` | For `surface.py`: what this tree answers (the service registry, the `IpcCommand` tables, the `ipc` and `svc` rows of `docs/coverage.tsv`) and what runs reached (the end reports of the logs) |

The archive's files are the game's data: what these tools write stays under `build/`.
