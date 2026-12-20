# Installing MTF Recomp

Open **MTF-Setup.exe** on Windows or **mtf-setup** on Linux from the extracted release.
Keep the package together so setup can find its interpreter, tools and runtime files.

1. Select your language. Welcome estimates the time and space needed for a fresh installation.
2. Drop or choose your decrypted `.nup` or the dump folder containing `exefs` and `romfs`. Setup checks the copy
   as soon as you select it. Keep it in that location after installation.
3. Choose an installation folder. Setup compares free space against the pending steps. An existing marked
   installation offers **Update or repair**.
4. To install an optional graphics engine, read its licence and tick its box. The engine card lists the
   files and download size. You can continue with all boxes empty. On Windows the optional packages are
   DLSS, FSR and XeSS. The [graphics menu](graphics.md#upscaling) checks which ones your GPU can run.
5. Start preparation. **Details** opens the log tail. Cancelling or closing during preparation asks for
   confirmation. Running setup again resumes from the last completed steps.
6. Select **Play** to launch the installed game or **Open folder** to see its files. On failure,
   use **Copy details** to copy the reason and log path. **Retry** starts from the reported step.

RecompLauncher runs the same preparation from the portable package in headless mode.

## Screens

Each pair shows the same synthetic installation in English and Brazilian Portuguese. Select a picture for
the full 1280 by 800 view. The game is never opened to produce these images.

| Screen | English | Português (Brasil) |
|---|---|---|
| Welcome and language | [![Welcome and language, en](../images/setup/en-welcome.png)](../images/setup/en-welcome.png) | [![Welcome and language, pt-BR](../images/setup/pt-BR-welcome.png)](../images/setup/pt-BR-welcome.png) |
| Verified copy | [![Verified copy, en](../images/setup/en-copy-ok.png)](../images/setup/en-copy-ok.png) | [![Verified copy, pt-BR](../images/setup/pt-BR-copy-ok.png)](../images/setup/pt-BR-copy-ok.png) |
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

| Language | Welcome | Preparing | Stopped |
|---|---|---|---|
| 日本語 | [![日本語, welcome](../images/setup/ja-welcome.png)](../images/setup/ja-welcome.png) | [![日本語, progress](../images/setup/ja-progress.png)](../images/setup/ja-progress.png) | [![日本語, failed](../images/setup/ja-failed.png)](../images/setup/ja-failed.png) |
| Русский | [![Русский, welcome](../images/setup/ru-welcome.png)](../images/setup/ru-welcome.png) | [![Русский, progress](../images/setup/ru-progress.png)](../images/setup/ru-progress.png) | [![Русский, failed](../images/setup/ru-failed.png)](../images/setup/ru-failed.png) |
| 简体中文 | [![简体中文, welcome](../images/setup/zh-Hans-welcome.png)](../images/setup/zh-Hans-welcome.png) | [![简体中文, progress](../images/setup/zh-Hans-progress.png)](../images/setup/zh-Hans-progress.png) | [![简体中文, failed](../images/setup/zh-Hans-failed.png)](../images/setup/zh-Hans-failed.png) |
