# tools/survey

| File | What it does |
|---|---|
| `imports.py` | Lists every undefined dynamic symbol of an NSO/NRO grouped by namespace; `--names` writes `build/survey/imports.tsv` |
| `nvn_driver.py` | (phase 5a) Reads the game's NVN2 driver in `sdk`: the procedure table, which procedures are pure accessors, the device's answers (its own `nvnDeviceGetInteger` in Unicorn); writes `build/game/<v>/nvn/procs.tsv` and `devinfo.tsv`; the build runs it when they are stale (`nvn-objects.md#the-drivers-procedure-table`) |
| `nvn_names.py` | (phase 5a) Writes or checks (`--check`, the gate) `runtime/gfx/nvn/nvn_names.inc`: every procedure of the driver with its kind D/H/T (`nvn-objects.md#procedures`) |
| `cra.py` | (phase 5a3) Reads the files inside the archive `42` as the game's NRO does (file table, names, block scrambling, the game's per-file checksum): `list`, `extract PATH... --out DIR`, `verify`, `reads <run>.log` (the files a `--trace-ipc` run read, in order); unpacks NARC members by kind (LZ4, zstd, the game's LZ, zlib/deflate, `MMMM` chunks) for the other tools (`docs/dev/game/movies.md`) |
| `movies.py` | (phase 5a3) Every `.webm` in `42`: container, codec, profile, bit depth, colour, size, frame rate, audio; `--tsv`, `--check` (reads each movie whole). Its result chose libvpx (decision 0009, `docs/dev/game/movies.md`) |
| `shader_census.py` | (phase 5a3) Counts the game's NVN2 shaders without running it: (phase 5b) every BNSH of `42`'s files and the NRO walked as its tables say (`sm86/front/bnsh.py`), each shader keyed as the runtime keys it; `--dump build/shaders` says how many of a run's shaders it holds; `--json` (`docs/dev/game/rendering.md#shaders`) |

The archive's files are the game's data: what these tools write stays under `build/`.
