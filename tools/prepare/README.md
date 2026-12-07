# tools/prepare

Phase 1, "Entrada": reading the player's copy of the game (decrypted dumps only: a `.nup`, or a folder with `exefs/`
and `romfs/`). Everything it writes goes under `build/`.

| File | What it does |
|---|---|
| `nup.py` | Reader and packer of Switch 2 `.nup` packages (titles, files, hashes, extraction with progress, zstd entries, a block census of a one-frame zstd entry). CLI: `list`, `extract`, `pack` (to build synthetic packages for tests). A package with base game and update holds two titles with the same id; the update's ExeFS and RomFS win, as on the console. |
| `gamesource.py` | `find_game(path)` locates a `.nup` or a folder (base, `updates/<n>/`, `update/`); `check(path)` gives version, where ExeFS and RomFS are, and the RomFS archive's storage (raw or zstd). Refuses NSP/XCI/NCA/NSZ/XCZ (encrypted), other games, other versions, incomplete copies, each with an actionable message. |
| `extract.py` | Copies and verifies the ExeFS to `build/game/<version>/exefs` and records the RomFS location in `state.json`. Idempotent through a state key. |
| `romfs.py` | (phase 3) Builds the RomFS image's header and tables with the console builder's rules and a map of where each file's bytes are (in place, decoded into a side file, or through a block index: the archive
`42`). Output under `build/game/<version>/romfs/` (`docs/dev/reference/fs.md#the-romfs-image`). |

| `zstd_index.py` | (phase 4) A block index and a side file for a file stored as one zstd frame, so it reads at any offset (`build`), and a check of an index against the frame decoded again (`verify`); `docs/dev/reference/archive-42.md`. Needs Python 3.14 (`compression.zstd`). |

Later also the headless `--prepare` used by the RecompLauncher.