# assets

Data the runtime and its tools ship that is not code and holds nothing of the game (the pipeline list holds hashes
and numbers of draw state: `docs/decisions/0015-shipped-pipeline-states.md`).

| Folder | Contents |
|---|---|
| `strings/` | (plano-7 M1) The texts of the settings menu, the player's settings page and the launcher, one file per language |
| `pipeline-states/` | The shipped pipeline list: shader keys, formats and state bits of the pipelines the game draws with, made ahead by every installation (`docs/dev/reference/vk-pipelines.md#the-shipped-list`) |
| `vendor-runtimes.json` | Installer pins for optional Windows and Linux graphics libraries and their vendor licences. |
