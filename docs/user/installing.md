# Installing MTF Recomp

For Windows only: there is no Linux or Steam Deck package yet. MTF Recomp is unofficial, not affiliated with Nintendo or
Camelot, and holds nothing of the game: you bring your own decrypted copy.

Open **MTF-Setup.exe** from the extracted release.
Keep the package together so setup can find its interpreter, tools and runtime files. The game goes to a folder of its
own, without the setup program: once installed you can delete the package, and extract it again to update or repair.

1. The first page has everything. Setup looks for your decrypted copy of the game in your Downloads, Desktop, Documents
   and Games folders and at the top of each drive, and checks it. If it finds none, drop your `.nup` file or the dump
   folder with `exefs` and `romfs` on the window, or choose it. Keep it in that location after installation.
2. Choose another installation folder if you want. Setup compares its free space with what is needed. An existing
   installation offers **Update or repair**.
3. Leave ticked the shortcuts you want, on the desktop and in the Start menu. The language is at the bottom left.
   To play [between PCs](multiplayer.md), tick the box about the private network: Windows asks for an administrator once
   and gets a rule for this game alone. Without it nothing in the firewall changes.
4. To install an optional graphics engine, read its licence and tick its box. The engine card lists the
   files and download size. You can continue with all boxes empty. The optional packages are
   DLSS, FSR and XeSS. The [graphics menu](graphics.md#upscaling) checks which ones your GPU can run.
5. Start preparation. **Details** opens the log tail. Cancelling or closing during preparation asks for
   confirmation. Running setup again resumes from the last completed steps.
6. Select **Play** to open [the launcher](launcher.md) or **Open folder** to see its files. On failure,
   use **Copy details** to copy the reason and log path. **Retry** starts from the reported step.

To take the firewall rule away, run `MTF-Setup.exe --firewall-remove` from the package, adding `--install "<folder>"`
if you chose another folder, or delete "MTF Recomp (<folder>)" among the inbound rules of Windows Defender Firewall.

RecompLauncher runs the same preparation from the portable package in headless mode.

## Screens

Each pair shows the same synthetic installation in English and Brazilian Portuguese. Select a picture for
the full 1280 by 800 view. The game is never opened to produce these images.

| Screen | English | Português (Brasil) |
|---|---|---|
| First page | [![Welcome and language, en](../images/setup/en-welcome.png)](../images/setup/en-welcome.png) | [![Welcome and language, pt-BR](../images/setup/pt-BR-welcome.png)](../images/setup/pt-BR-welcome.png) |
| Looking for the copy | [![Looking for the copy, en](../images/setup/en-searching.png)](../images/setup/en-searching.png) | [![Looking for the copy, pt-BR](../images/setup/pt-BR-searching.png)](../images/setup/pt-BR-searching.png) |
| Copy found and verified | [![Verified copy, en](../images/setup/en-copy-ok.png)](../images/setup/en-copy-ok.png) | [![Verified copy, pt-BR](../images/setup/pt-BR-copy-ok.png)](../images/setup/pt-BR-copy-ok.png) |
| Copy missing | [![Copy missing, en](../images/setup/en-copy-not-found.png)](../images/setup/en-copy-not-found.png) | [![Copy missing, pt-BR](../images/setup/pt-BR-copy-not-found.png)](../images/setup/pt-BR-copy-not-found.png) |
| Encrypted copy | [![Encrypted copy, en](../images/setup/en-copy-encrypted.png)](../images/setup/en-copy-encrypted.png) | [![Encrypted copy, pt-BR](../images/setup/pt-BR-copy-encrypted.png)](../images/setup/pt-BR-copy-encrypted.png) |
| Different game | [![Different game, en](../images/setup/en-copy-wrong-game.png)](../images/setup/en-copy-wrong-game.png) | [![Different game, pt-BR](../images/setup/pt-BR-copy-wrong-game.png)](../images/setup/pt-BR-copy-wrong-game.png) |
| Different version | [![Different version, en](../images/setup/en-copy-wrong-version.png)](../images/setup/en-copy-wrong-version.png) | [![Different version, pt-BR](../images/setup/pt-BR-copy-wrong-version.png)](../images/setup/pt-BR-copy-wrong-version.png) |
| Incomplete dump | [![Incomplete dump, en](../images/setup/en-copy-incomplete.png)](../images/setup/en-copy-incomplete.png) | [![Incomplete dump, pt-BR](../images/setup/pt-BR-copy-incomplete.png)](../images/setup/pt-BR-copy-incomplete.png) |
| Damaged copy | [![Damaged copy, en](../images/setup/en-copy-damaged.png)](../images/setup/en-copy-damaged.png) | [![Damaged copy, pt-BR](../images/setup/pt-BR-copy-damaged.png)](../images/setup/pt-BR-copy-damaged.png) |
| Recorded copy moved | [![Recorded copy moved, en](../images/setup/en-copy-moved.png)](../images/setup/en-copy-moved.png) | [![Recorded copy moved, pt-BR](../images/setup/pt-BR-copy-moved.png)](../images/setup/pt-BR-copy-moved.png) |
| Insufficient free space | [![Insufficient free space, en](../images/setup/en-location-space.png)](../images/setup/en-location-space.png) | [![Insufficient free space, pt-BR](../images/setup/pt-BR-location-space.png)](../images/setup/pt-BR-location-space.png) |
| Optional engines and licences | [![Optional engines and licences, en](../images/setup/en-engines.png)](../images/setup/en-engines.png) | [![Optional engines and licences, pt-BR](../images/setup/pt-BR-engines.png)](../images/setup/pt-BR-engines.png) |
| Translating shaders | [![Translating shaders, en](../images/setup/en-progress.png)](../images/setup/en-progress.png) | [![Translating shaders, pt-BR](../images/setup/pt-BR-progress.png)](../images/setup/pt-BR-progress.png) |
| Preparation warning | [![Preparation warning, en](../images/setup/en-progress-warning.png)](../images/setup/en-progress-warning.png) | [![Preparation warning, pt-BR](../images/setup/pt-BR-progress-warning.png)](../images/setup/pt-BR-progress-warning.png) |
| Cancel confirmation | [![Cancel confirmation, en](../images/setup/en-cancel.png)](../images/setup/en-cancel.png) | [![Cancel confirmation, pt-BR](../images/setup/pt-BR-cancel.png)](../images/setup/pt-BR-cancel.png) |
| Ready to play | [![Ready to play, en](../images/setup/en-done.png)](../images/setup/en-done.png) | [![Ready to play, pt-BR](../images/setup/pt-BR-done.png)](../images/setup/pt-BR-done.png) |
| Ready with a download warning | [![Ready with a download warning, en](../images/setup/en-done-warning.png)](../images/setup/en-done-warning.png) | [![Ready with a download warning, pt-BR](../images/setup/pt-BR-done-warning.png)](../images/setup/pt-BR-done-warning.png) |
| Failed step and retry | [![Failed step and retry, en](../images/setup/en-failed.png)](../images/setup/en-failed.png) | [![Failed step and retry, pt-BR](../images/setup/pt-BR-failed.png)](../images/setup/pt-BR-failed.png) |

### More languages

| Language | First page | Preparing | Stopped |
|---|---|---|---|
| 日本語 | [![日本語, welcome](../images/setup/ja-welcome.png)](../images/setup/ja-welcome.png) | [![日本語, progress](../images/setup/ja-progress.png)](../images/setup/ja-progress.png) | [![日本語, failed](../images/setup/ja-failed.png)](../images/setup/ja-failed.png) |
| Русский | [![Русский, welcome](../images/setup/ru-welcome.png)](../images/setup/ru-welcome.png) | [![Русский, progress](../images/setup/ru-progress.png)](../images/setup/ru-progress.png) | [![Русский, failed](../images/setup/ru-failed.png)](../images/setup/ru-failed.png) |
| 简体中文 | [![简体中文, welcome](../images/setup/zh-Hans-welcome.png)](../images/setup/zh-Hans-welcome.png) | [![简体中文, progress](../images/setup/zh-Hans-progress.png)](../images/setup/zh-Hans-progress.png) | [![简体中文, failed](../images/setup/zh-Hans-failed.png)](../images/setup/zh-Hans-failed.png) |
